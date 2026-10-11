#include <benchmark/benchmark.h>

#include <algorithm>
#include <memory>
#include <numeric>
#include <random>
#include <thread>
#include <vector>

#include "orderbook.hpp"
#include "orderbook_map.hpp"
#include "orderbook_map_naive.hpp"
#include "spsc_ring.hpp"

using namespace ob;

// All books are heap-allocated (the pool is tens of MB).
//
// Benchmarks that mutate the book run a fixed number of iterations, so the
// book never runs out of orders to cancel or pool slots to add into, and no
// state has to be restored inside the timed loop.

static constexpr Price MID_PRICE = BASE_PRICE + LEVEL_COUNT / 2;
static constexpr int   kOps      = 10'000;

// ---------------------------------------------------------------------------
// Populate a book with n_levels per side, orders_per_level at each.
// Ids are 1..N: bids first (1..N/2, best bid first), then asks (N/2+1..N,
// best ask first). Every order is 100 lots.
// ---------------------------------------------------------------------------
template <typename Book>
static void populate_book(Book& book, int n_levels, int orders_per_level) {
   OrderId id = 1;
   for (int i = 0; i < n_levels; ++i)
       for (int j = 0; j < orders_per_level; ++j, ++id)
           book.add_order(id, Side::Buy, MID_PRICE - 1 - i, 100, id);
   for (int i = 0; i < n_levels; ++i)
       for (int j = 0; j < orders_per_level; ++j, ++id)
           book.add_order(id, Side::Sell, MID_PRICE + 1 + i, 100, id);
}

// {levels per side, orders per level}: 20k, 200k and 800k resting orders,
// so the largest books do not fit in cache.
static void book_sizes(benchmark::internal::Benchmark* b) {
   b->Args({1000, 10})->Args({1000, 100})->Args({4000, 100})->Iterations(kOps);
}

// kOps new orders alternating buy/sell at random levels inside the populated
// band, with ids continuing after the populated ones. Precomputed so the RNG
// is not timed.
struct AddMsg {
   OrderId id;
   Price   price;
   Side    side;
};

static std::vector<AddMsg> random_adds(int n_levels, int per_level) {
   std::mt19937 rng(42);
   std::uniform_int_distribution<int> level(1, n_levels);
   std::vector<AddMsg> adds(kOps);
   OrderId id = static_cast<OrderId>(n_levels) * per_level * 2 + 1;
   for (int i = 0; i < kOps; ++i, ++id) {
       const bool buy = i % 2 == 0;
       adds[i] = {id, buy ? MID_PRICE - level(rng) : MID_PRICE + level(rng),
                  buy ? Side::Buy : Side::Sell};
   }
   return adds;
}

// ---------------------------------------------------------------------------
// 1. Add: kOps new orders into a populated book.
// ---------------------------------------------------------------------------
template <typename Book>
static void BM_Add(benchmark::State& state) {
   const int n_levels  = static_cast<int>(state.range(0));
   const int per_level = static_cast<int>(state.range(1));
   auto book = std::make_unique<Book>();
   populate_book(*book, n_levels, per_level);
   const auto adds = random_adds(n_levels, per_level);

   int i = 0;
   for (auto _ : state) {
       const AddMsg& m = adds[i++];
       benchmark::DoNotOptimize(book->add_order(m.id, m.side, m.price, 100, m.id));
   }
}
BENCHMARK_TEMPLATE(BM_Add, OrderBook)->Apply(book_sizes);
BENCHMARK_TEMPLATE(BM_Add, OrderBookMap)->Apply(book_sizes);
BENCHMARK_TEMPLATE(BM_Add, OrderBookMapNaive)->Apply(book_sizes);

// ---------------------------------------------------------------------------
// 1b. Add via SPSC queue: the same adds as BM_Add, but a feed thread pushes
// them through a lock-free SPSC ring and this thread (which owns the book)
// pops and applies them. The difference from BM_Add is the queue hop.
// ---------------------------------------------------------------------------
template <typename Book>
static void BM_AddViaQueue(benchmark::State& state) {
   const int n_levels  = static_cast<int>(state.range(0));
   const int per_level = static_cast<int>(state.range(1));
   auto book = std::make_unique<Book>();
   populate_book(*book, n_levels, per_level);
   const auto adds = random_adds(n_levels, per_level);

   auto ring = std::make_unique<SPSCRing<AddMsg, 1024>>();
   std::thread feed([&] {
       for (const AddMsg& m : adds) {
           while (!ring->try_push(m)) {}
       }
   });

   AddMsg m{};
   for (auto _ : state) {
       while (!ring->try_pop(m)) {}
       benchmark::DoNotOptimize(book->add_order(m.id, m.side, m.price, 100, m.id));
   }
   feed.join();
}
BENCHMARK_TEMPLATE(BM_AddViaQueue, OrderBook)->Apply(book_sizes)->UseRealTime();
BENCHMARK_TEMPLATE(BM_AddViaQueue, OrderBookMap)->Apply(book_sizes)->UseRealTime();
BENCHMARK_TEMPLATE(BM_AddViaQueue, OrderBookMapNaive)->Apply(book_sizes)->UseRealTime();

// ---------------------------------------------------------------------------
// 2. Cancel: kOps resting orders, chosen uniformly at random from ids 1..N.
// ---------------------------------------------------------------------------
template <typename Book>
static void BM_Cancel(benchmark::State& state) {
   const int n_levels = static_cast<int>(state.range(0));
   const int per_level = static_cast<int>(state.range(1));
   auto book = std::make_unique<Book>();
   populate_book(*book, n_levels, per_level);

   std::vector<OrderId> ids(static_cast<std::size_t>(n_levels) * per_level * 2);
   std::iota(ids.begin(), ids.end(), OrderId{1});
   std::shuffle(ids.begin(), ids.end(), std::mt19937(42));

   int i = 0;
   for (auto _ : state) {
       benchmark::DoNotOptimize(book->cancel_order(ids[i++]));
   }
}
BENCHMARK_TEMPLATE(BM_Cancel, OrderBook)->Apply(book_sizes);
BENCHMARK_TEMPLATE(BM_Cancel, OrderBookMap)->Apply(book_sizes);
BENCHMARK_TEMPLATE(BM_Cancel, OrderBookMapNaive)->Apply(book_sizes);

// ---------------------------------------------------------------------------
// 3. Execute: partial fill against one large resting order.
// A whale ask with enough quantity for every iteration sits alone at the
// best price, so each iteration is a real partial fill.
// ---------------------------------------------------------------------------
static constexpr int kFills = 1'000'000;

template <typename Book>
static void BM_ExecutePartial(benchmark::State& state) {
   constexpr Price kPx = MID_PRICE + 1;
   auto book = std::make_unique<Book>();
   populate_book(*book, 100, 10);
   book->execute_order(Side::Buy, kPx, 10 * 100);   // clear the normal orders at kPx
   book->add_order(10'000'000, Side::Sell, kPx, 100 * kFills + 1, 10'000'000);

   for (auto _ : state) {
       benchmark::DoNotOptimize(book->execute_order(Side::Buy, kPx, 100));
   }
}
BENCHMARK_TEMPLATE(BM_ExecutePartial, OrderBook)->Iterations(kFills);
BENCHMARK_TEMPLATE(BM_ExecutePartial, OrderBookMap)->Iterations(kFills);
BENCHMARK_TEMPLATE(BM_ExecutePartial, OrderBookMapNaive)->Iterations(kFills);

// ---------------------------------------------------------------------------
// 4. Execute: sweep 5 full ask levels (50 fills, unlinks and cursor moves).
// 4000 levels per side covers 800 sweeps; 500 are run.
// ---------------------------------------------------------------------------
template <typename Book>
static void BM_ExecuteSweep(benchmark::State& state) {
   auto book = std::make_unique<Book>();
   populate_book(*book, 4000, 10);

   for (auto _ : state) {
       benchmark::DoNotOptimize(book->execute_order(Side::Buy, BASE_PRICE + LEVEL_COUNT - 1, 5 * 10 * 100));
   }
}
BENCHMARK_TEMPLATE(BM_ExecuteSweep, OrderBook)->Iterations(500);
BENCHMARK_TEMPLATE(BM_ExecuteSweep, OrderBookMap)->Iterations(500);
BENCHMARK_TEMPLATE(BM_ExecuteSweep, OrderBookMapNaive)->Iterations(500);

// ---------------------------------------------------------------------------
// 5. Top-of-book update: add a new best bid, read it, cancel it (the cursor
// walks back to the previous best), read again. A loop of best_bid() alone
// only measures one L1-hot load overlapping with itself.
// ---------------------------------------------------------------------------
template <typename Book>
static void BM_TopOfBookUpdate(benchmark::State& state) {
   auto book = std::make_unique<Book>();
   populate_book(*book, 100, 10);

   OrderId id = 10'000'000;
   for (auto _ : state) {
       book->add_order(id, Side::Buy, MID_PRICE, 100, id);
       benchmark::DoNotOptimize(book->best_bid());
       book->cancel_order(id);
       benchmark::DoNotOptimize(book->best_bid());
       ++id;
   }
}
BENCHMARK_TEMPLATE(BM_TopOfBookUpdate, OrderBook);
BENCHMARK_TEMPLATE(BM_TopOfBookUpdate, OrderBookMap);
BENCHMARK_TEMPLATE(BM_TopOfBookUpdate, OrderBookMapNaive);

BENCHMARK_MAIN();
