#include <benchmark/benchmark.h>

#include <algorithm>
#include <memory>
#include <random>
#include <vector>

#include "orderbook.hpp"
#include "orderbook_map.hpp"
#include "orderbook_map_naive.hpp"

using namespace ob;

// All books are heap-allocated (~64 MB pool in OrderBook exceeds the macOS stack)

// ---------------------------------------------------------------------------
// Helper: populate a book with N levels per side, M orders per level.
// Bids are below MID, asks above. MID is inside the bounded price band.
// ---------------------------------------------------------------------------

static constexpr Price MID_PRICE = BASE_PRICE + LEVEL_COUNT / 2;

template <typename Book>
static OrderId populate_book(Book& book, int n_levels, int orders_per_level) {
   OrderId id = 1;
   for (int i = 0; i < n_levels; ++i) {
       Price bid_price = MID_PRICE - 1 - i;
       for (int j = 0; j < orders_per_level; ++j) {
           book.add_order(id, Side::Buy, bid_price, 100, id);
           ++id;
       }
   }
   for (int i = 0; i < n_levels; ++i) {
       Price ask_price = MID_PRICE + 1 + i;
       for (int j = 0; j < orders_per_level; ++j) {
           book.add_order(id, Side::Sell, ask_price, 100, id);
           ++id;
       }
   }
   return id;  // next available id
}

// ---------------------------------------------------------------------------
// 1. Add+cancel pair, steady-state book
// Each iteration adds a deep passive order then cancels it. The book's size
// stays constant. Per-iteration time = add + cancel; divide by 2 for a
// rough per-op number. (Reported separately is more honest.)
// ---------------------------------------------------------------------------

template <typename Book>
static void BM_AddCancelPair(benchmark::State& state) {
   int n_levels         = state.range(0);
   int orders_per_level = state.range(1);
   auto book = std::make_unique<Book>();
   OrderId next_id = populate_book(*book, n_levels, orders_per_level);

   // Place new orders deeper than any existing bid so we don't touch the
   // best cursor (isolates raw add/cancel cost from cascade work).
   Price target = MID_PRICE - n_levels - 5;

   for (auto _ : state) {
       bool added = book->add_order(next_id, Side::Buy, target, 100, next_id);
       benchmark::DoNotOptimize(added);
       bool cancelled = book->cancel_order(next_id);
       benchmark::DoNotOptimize(cancelled);
       ++next_id;
   }
   state.SetItemsProcessed(state.iterations() * 2);  // 2 ops per iter
}
BENCHMARK_TEMPLATE(BM_AddCancelPair, OrderBook)
   ->Args({10, 10})->Args({100, 10})->Args({500, 10});
BENCHMARK_TEMPLATE(BM_AddCancelPair, OrderBookMap)
   ->Args({10, 10})->Args({100, 10})->Args({500, 10});
BENCHMARK_TEMPLATE(BM_AddCancelPair, OrderBookMapNaive)
   ->Args({10, 10})->Args({100, 10})->Args({500, 10});

// ---------------------------------------------------------------------------
// 2. Cancel random order from populated book
// Pre-populate, record ids, cancel them in random order. When ids run out,
// pause and re-populate. The pause overhead is excluded from the measurement.
// ---------------------------------------------------------------------------

template <typename Book>
static void BM_CancelRandom(benchmark::State& state) {
   int n_levels         = state.range(0);
   int orders_per_level = state.range(1);
   int total_orders     = n_levels * orders_per_level * 2;

   auto book = std::make_unique<Book>();
   populate_book(*book, n_levels, orders_per_level);

   std::vector<OrderId> ids(total_orders);
   for (int i = 0; i < total_orders; ++i) ids[i] = static_cast<OrderId>(i + 1);
   std::mt19937 rng(42);
   std::shuffle(ids.begin(), ids.end(), rng);

   std::size_t cursor = 0;

   for (auto _ : state) {
       if (cursor >= ids.size()) {
           state.PauseTiming();
           book = std::make_unique<Book>();
           populate_book(*book, n_levels, orders_per_level);
           std::shuffle(ids.begin(), ids.end(), rng);
           cursor = 0;
           state.ResumeTiming();
       }
       bool ok = book->cancel_order(ids[cursor++]);
       benchmark::DoNotOptimize(ok);
   }
}
BENCHMARK_TEMPLATE(BM_CancelRandom, OrderBook)
   ->Args({10, 10})->Args({100, 10})->Args({500, 10});
BENCHMARK_TEMPLATE(BM_CancelRandom, OrderBookMap)
   ->Args({10, 10})->Args({100, 10})->Args({500, 10});
BENCHMARK_TEMPLATE(BM_CancelRandom, OrderBookMapNaive)
   ->Args({10, 10})->Args({100, 10})->Args({500, 10});

// ---------------------------------------------------------------------------
// 3. Execute order: partial fill against one large resting order
// One whale order sits at the best ask. Each iteration consumes a tiny slice;
// the whale absorbs all the partials. Loop terminates when whale is drained.
// ---------------------------------------------------------------------------

template <typename Book>
static void BM_ExecutePartial(benchmark::State& state) {
   auto book = std::make_unique<Book>();
   populate_book(*book, 100, 10);
   // Place a whale ask large enough to absorb the whole bench run
   OrderId whale_id = 10'000'000;
   book->add_order(whale_id, Side::Sell, MID_PRICE + 1, 1'000'000'000, whale_id);
   for (auto _ : state) {
       Quantity left = book->execute_order(Side::Buy, MID_PRICE + 1, 100);
       benchmark::DoNotOptimize(left);
   }
}
BENCHMARK_TEMPLATE(BM_ExecutePartial, OrderBook);
BENCHMARK_TEMPLATE(BM_ExecutePartial, OrderBookMap);
BENCHMARK_TEMPLATE(BM_ExecutePartial, OrderBookMapNaive);

// ---------------------------------------------------------------------------
// 3b. Execute order: full sweep across multiple price levels
// Each iteration sweeps several full price levels (full consumes -> repeated
// cancel-equivalent work + cascade). When the opposing side is exhausted,
// re-populate. Pause/resume excludes the rebuild from measurement.
// This is the path where the redundant hash lookup inside cancel_order
// (called from execute_order) shows up.
// ---------------------------------------------------------------------------

template <typename Book>
static void BM_ExecuteFullSweep(benchmark::State& state) {
   constexpr int kLevels         = 100;
   constexpr int kOrdersPerLevel = 10;
   constexpr int kSweepLevels    = 5;            // levels consumed per iter
   constexpr int kSweepQty       = kSweepLevels * kOrdersPerLevel * 100;

   auto book = std::make_unique<Book>();
   populate_book(*book, kLevels, kOrdersPerLevel);

   int sweeps_remaining = kLevels / kSweepLevels;

   for (auto _ : state) {
       if (sweeps_remaining <= 0) {
           state.PauseTiming();
           book = std::make_unique<Book>();
           populate_book(*book, kLevels, kOrdersPerLevel);
           sweeps_remaining = kLevels / kSweepLevels;
           state.ResumeTiming();
       }
       // Aggressive buy that consumes the lowest kSweepLevels ask levels
       Quantity left = book->execute_order(Side::Buy,
                                           BASE_PRICE + LEVEL_COUNT - 1,
                                           kSweepQty);
       benchmark::DoNotOptimize(left);
       --sweeps_remaining;
   }
}
BENCHMARK_TEMPLATE(BM_ExecuteFullSweep, OrderBook);
BENCHMARK_TEMPLATE(BM_ExecuteFullSweep, OrderBookMap);
BENCHMARK_TEMPLATE(BM_ExecuteFullSweep, OrderBookMapNaive);

// ---------------------------------------------------------------------------
// 4. best_bid query (top-of-book read)
// ---------------------------------------------------------------------------

template <typename Book>
static void BM_BestBid(benchmark::State& state) {
   auto book = std::make_unique<Book>();
   populate_book(*book, 100, 10);
   for (auto _ : state) {
       benchmark::DoNotOptimize(book->best_bid());
   }
}
BENCHMARK_TEMPLATE(BM_BestBid, OrderBook);
BENCHMARK_TEMPLATE(BM_BestBid, OrderBookMap);
BENCHMARK_TEMPLATE(BM_BestBid, OrderBookMapNaive);

BENCHMARK_MAIN();

