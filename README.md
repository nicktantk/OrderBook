# orderbook

An L3 (market-by-order) limit order book in C++17. The aim is to benchmark
three implementations that share one public API and differ only in their data
structures, so each design choice can be measured on its own:

- `OrderBookMapNaive` (`include/orderbook_map_naive.hpp`)
- `OrderBookMap` (`include/orderbook_map.hpp`)
- `OrderBook` (`include/orderbook.hpp`)

---

## Implementations

**`OrderBookMapNaive`** - the textbook design. Each side is a
`std::map<Price, std::list<OrderRef>>`, and an `std::unordered_map` maps order
id to its list iterator for cancels. Every order is its own `std::list` node,
so every add allocates and every cancel frees.

**`OrderBookMap`** - same `std::map` of price levels, but each level is an
intrusive doubly-linked list of orders allocated from a fixed object pool.
Compared with the naive book this **isolates the cost of per-order heap
allocation**.

**`OrderBook`** - same intrusive lists and pool, but levels live in two flat
arrays indexed by tick, so finding a level is an index, not a tree walk.
Compared with `OrderBookMap` this **isolates the cost of array vs map**.

| Design choice                          | Why                                                                         |
| -------------------------------------- | --------------------------------------------------------------------------- |
| `Order` packs into 32 bytes            | `prev`/`next` are 4-byte pool indices, not pointers, and there is no timestamp (FIFO position is time priority). Two orders per cache line |
| Intrusive doubly-linked list per level | `O(1)` unlink from anywhere in the queue; no separate node per order        |
| Object pool with intrusive free list   | Orders never touch `malloc`/`free`; free slots store the next-free index in their own bytes |
| Two `Level` arrays indexed by tick     | `O(1)` level lookup on add, cancel and execute                              |
| Cached best bid / best ask index       | Top-of-book read is one load                                                |
| Cursor walk when the best level empties | Walks to the next non-empty level: `O(1)` when the book is dense near the touch, `O(LEVEL_COUNT)` worst case |
| Crossing orders rejected in `add`      | A passive add can never produce a crossed book                              |

---

## Benchmarks

`benchmarks/bench_orderbook.cpp` (Google Benchmark) runs every benchmark on all
three books:

| Benchmark            | Measures                                                                |
| -------------------- | ----------------------------------------------------------------------- |
| `BM_Add`             | Adds at random price levels                                             |
| `BM_AddViaQueue`     | The same adds, delivered by a feed thread through a lock-free SPSC ring |
| `BM_Cancel`          | Cancels of resting orders chosen uniformly at random                    |
| `BM_ExecutePartial`  | An aggressive order partially filling one large resting order           |
| `BM_ExecuteSweep`    | An aggressive order consuming 5 full levels (50 fills)                  |
| `BM_TopOfBookUpdate` | New best bid, read it, cancel it, read again                            |

Add and cancel run against books of 20k, 200k and 800k resting orders, so the
larger books don't fit in cache. Each mutating benchmark runs a fixed number of
iterations, so nothing is rebuilt or restored inside the timed loop.

### Results

Median of 5 repetitions, ns per operation. Intel Core i7-9700 (8 cores, no SMT,
12 MB L3), GCC 14.2 `-O3`, Ubuntu 24.04, exclusive node, pinned with `taskset`.

| Operation                       | `OrderBook` | `OrderBookMap` | `OrderBookMapNaive` |
| ------------------------------- | ----------: | -------------: | ------------------: |
| Add, 20k resting                |          41 |            112 |                 144 |
| Add, 800k resting               |          44 |            217 |                 244 |
| Add via SPSC queue, 800k        |         103 |            252 |                 286 |
| Cancel, 20k resting             |          70 |            143 |                 154 |
| Cancel, 200k resting            |         178 |            272 |                 270 |
| Cancel, 800k resting            |         240 |            415 |                 431 |
| Partial fill                    |         1.9 |            1.9 |                 1.2 |
| Sweep 5 levels (50 fills)       |       1,373 |          1,566 |               1,991 |
| Top-of-book update              |          58 |             85 |                 102 |

- **Array vs map matters most for add**: 2.7x faster at 20k, 5x at 800k.
  `OrderBook` add cost stays flat as the book grows; the map versions grow
  with tree depth.
- **Cancel gets slower with book size for every design**, `OrderBook` included
  (70 -> 240 ns). The id lookup and the order itself fall out of cache; the
  array only removes the tree walk. `OrderBook` is still 1.5-2x faster.
- **Packing `Order` from 64 to 32 bytes** made cancels 8-22% faster at every
  book size (same node, before/after run back to back).
- **The SPSC hop costs ~35-60 ns per message**, which for `OrderBook` is more
  than the add itself. A single-writer book fed by a queue is the intended deployment.
- **Partial fills are ~1-2 ns everywhere**: the path touches one hot order, so
  the designs don't differ there.

---

## Public API

```cpp
namespace ob {

class OrderBook {
public:
   // Add a passive limit order. Returns false if the price is outside the
   // tick band, the id is already resting, the order would cross, or the
   // pool is exhausted. The timestamp is accepted but not stored.
   bool add_order(OrderId id, Side side, Price price, Quantity qty, Timestamp ts);

   // Cancel a resting order by id. Returns false if the id is unknown.
   bool cancel_order(OrderId id);

   // Match against the opposite side until qty is filled or no level at an
   // acceptable price remains. Returns the unfilled remainder.
   Quantity execute_order(Side side, Price price, Quantity qty);

   // Top of book. SENTINEL (UINT32_MAX) when the side is empty.
   Price best_bid() const noexcept;
   Price best_ask() const noexcept;
   Price spread()   const noexcept;
};

} // namespace ob
```

---

## Quick start

Requires CMake 3.15+, a C++17 compiler and git (`FetchContent` pulls doctest
and Google Benchmark).

```bash
git clone https://github.com/nicktantk/OrderBook.git
cd orderbook

cmake -B build
cmake --build build --config Release -j 4

ctest --test-dir build -C Release --output-on-failure

./build/benchmarks/bench_orderbook \
   --benchmark_repetitions=5 \
   --benchmark_report_aggregates_only=true
```

With Visual Studio, `--config Release` is required (otherwise you benchmark a
Debug build) and binaries land in `build/benchmarks/Release/`.

---

## Project layout

```
orderbook/
 CMakeLists.txt
 include/
   orderbook.hpp             array of levels + intrusive lists + pool
   orderbook_map.hpp         std::map of levels + intrusive lists + pool
   orderbook_map_naive.hpp   std::map of std::list
   spsc_ring.hpp             lock-free single-producer single-consumer ring
 tests/
   test_orderbook.cpp        doctest unit tests
 benchmarks/
   bench_orderbook.cpp       Google Benchmark, all three books
```

---

## Known limitations

- **Bounded price range and order count.** Prices must fall in
  `[BASE_PRICE, BASE_PRICE + LEVEL_COUNT)`; the pool holds `POOL_SIZE` (1M)
  orders. Both are `constexpr` in the header.
- **The id map allocates.** `std::unordered_map` allocates a node per add and
  frees one per cancel, so the hot path is not allocation-free.
- **Worst-case cursor walk is `O(LEVEL_COUNT)`** when the best level empties
  and the next one is far away.
- **Limit orders only.** No replace, market, stop, iceberg or hidden orders.
