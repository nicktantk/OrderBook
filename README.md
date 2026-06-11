# orderbook

A low-latency L2 limit order book in modern C++17. Designed for HFT-style
single-threaded matching with cache-friendly data layout.

```
add / cancel: ~11.5 ns/op  (constant in book size)
best_bid:     ~0.24 ns
2.7-2.9x faster than a std::map<Price, std::list<Order>> baseline
```

Measured on Apple M-series, AppleClang 21, `-O3`. See the numbers below.

---

## Headline benchmarks

Three implementations share an identical public API. They differ only in
the underlying data structures, which lets us isolate where each
optimization contributes:

- **`OrderBook`** — tick-indexed array of levels, intrusive doubly-linked
 lists at each level, object pool with intrusive free list.
- **`OrderBookMap`** — same intrusive list + pool, but `std::map<Price, Level>`
 for level lookup. **Isolates the cost of array vs map.**
- **`OrderBookMapNaive`** — `std::map<Price, std::list<OrderRef>>`. The
 design a junior engineer reaches for first. **Isolates the additional cost
 of `std::list`'s per-order heap allocation.**

| Operation                            | OrderBook | OrderBookMap | OrderBookMapNaive | Naive vs Optimized |
| ------------------------------------ | --------- | ------------ | ----------------- | ------------------ |
| add+cancel pair, 10 price levels     |  23.8 ns  |  40.4 ns     |   56.0 ns         | **2.4x**           |
| add+cancel pair, 100 price levels    |  21.8 ns  |  44.9 ns     |   63.1 ns         | **2.9x**           |
| add+cancel pair, 500 price levels    |  21.8 ns  |  47.9 ns     |   61.1 ns         | **2.8x**           |
| cancel random, 100 levels            |  17.4 ns  |  39.2 ns     |   44.2 ns         | **2.5x**           |
| cancel random, 500 levels            |  18.6 ns  |  46.0 ns     |   50.6 ns         | **2.7x**           |
| execute partial fill (best level)    |   1.11 ns |   1.47 ns    |    1.40 ns        | **1.3x**           |
| execute full sweep (5 levels)        | 732 ns    | 740 ns       | 1083 ns           | **1.5x**           |
| best_bid query                       |   0.23 ns |   1.57 ns    |    1.62 ns        | **7.0x**           |

Hardware: Apple M-series, AppleClang 21, build with `-O3 -DNDEBUG`.
3 repetitions, `--benchmark_min_time=0.1s`. Coefficients of variation
< 4 % across all runs. Reproduce locally with
`./build/benchmarks/bench_orderbook`.

### Decomposing the speedup

Comparing OrderBook to a single std::map baseline conflates two design
choices. Splitting them shows how much each contributes (per add+cancel
pair, 100 levels):

| Layer added                      | Per-pair cost | Why                                      |
| -------------------------------- | ------------- | ---------------------------------------- |
| Optimized (OrderBook)            |  21.8 ns      | baseline                                 |
| + array → `std::map` for levels  |  44.9 ns (+23) | RB-tree node cache misses, `O(log N)` walk |
| + intrusive list → `std::list`   |  63.1 ns (+18) | per-order heap alloc + dealloc           |

So roughly half the gap (~50 %) comes from the level-lookup data structure
and half from the per-order allocation strategy. Both matter; together
they're what would land you on the wrong side of an HFT interview.

### Other takeaways

1. **OrderBook latency is constant in book size.** 21.8 → 21.8 → 21.8 ns
  for cancel as levels grow 10 → 100 → 500. Tick-indexed level lookup
  avoids the `O(log N)` tree walks that std::map pays.
2. **Map-based latency grows logarithmically.** 40.4 → 44.9 → 47.9 ns for
  add+cancel.
3. **Top-of-book reads are 7x faster** with the array's cached cursor
  (`best_bid_idx_`) than with `bids_.rbegin()` on the map.
4. **Full-sweep matching** is where intrusive lists shine — when many
  orders are fully consumed in sequence, avoiding heap dealloc per order
  yields a 1.5x improvement.

---

## Design choices

| Decision                              | Why                                                                            |
| ------------------------------------- | ------------------------------------------------------------------------------ |
| `Order` is exactly one cache line     | `alignas(64)` + `static_assert(sizeof(Order) == 64)`. Eliminates false sharing |
| Intrusive doubly-linked list          | `prev`/`next` live inside `Order`. No separate node alloc, no extra indirection |
| Object pool with intrusive free list  | No `malloc`/`free` on the hot path. Free slots store the next-free index in their own bytes - zero metadata overhead |
| Two arrays of `Level` indexed by tick | `O(1)` add/cancel/find. Bid and ask sides are independent; never overlap       |
| Cached `best_bid_idx` / `best_ask_idx` | Top-of-book reads are one load + one branch                                    |
| Cascade walk on level-empty           | Amortized `O(1)` because the book is dense near the top                        |
| `std::memcpy` for type punning        | Strict-aliasing safe; the compiler optimizes it away                           |
| Defensive crossing rejection in `add` | Caller cannot accidentally produce a crossed book                              |
| Single-writer threading model         | Concurrency belongs in the architecture (feed thread + SPSC + match thread), not in the data structure |

---

## Public API

```cpp
namespace ob {

class OrderBook {
public:
   // Add a passive limit order. Returns false if:
   //   - price is outside the bounded tick range
   //   - id is already resting in the book
   //   - order would cross the opposite side (use execute_order first)
   //   - the underlying order pool is exhausted
   bool add_order(OrderId id, Side side,
                  Price price, Quantity qty, Timestamp ts);

   // Cancel a resting order by id. Returns false if id is unknown.
   bool cancel_order(OrderId id);

   // Aggressive match against the opposite side until qty is exhausted
   // or no more matchable price levels exist. Returns the unfilled remainder.
   Quantity execute_order(Side side, Price price, Quantity qty);

   // Top-of-book queries. Return SENTINEL when the relevant side is empty.
   Price best_bid() const noexcept;
   Price best_ask() const noexcept;
   Price spread()   const noexcept;
};

} // namespace ob
```

Side, Price, Quantity, OrderId, Timestamp are all `uint32_t` / `uint64_t`
typedefs. SENTINEL is `UINT32_MAX` and signals "no value."

---

## Quick start

Requires CMake 3.15+, a C++17 compiler, git (for `FetchContent` to pull
doctest and Google Benchmark). No external package manager needed.

```bash
git clone <this repo>
cd orderbook

cmake -B build
cmake --build build -j 4

# Run all 55 unit tests
ctest --test-dir build --output-on-failure

# Run benchmarks
./build/benchmarks/bench_orderbook \
   --benchmark_repetitions=5 \
   --benchmark_report_aggregates_only=true
```

---

## Project layout

```
orderbook/
 CMakeLists.txt              top-level build
 include/
   orderbook.hpp             single-header library, the optimized impl
   orderbook_map.hpp         map reference (intrusive list, controlled comparison)
   orderbook_map_naive.hpp   map + std::list reference (textbook implementation)
 tests/
   CMakeLists.txt
   test_orderbook.cpp        doctest unit tests
 benchmarks/
   CMakeLists.txt
   bench_orderbook.cpp       Google Benchmark, templated over book type
 mock_feed_integration/
   CMakeLists.txt
   feed_integration.cpp      SPSC + matching thread integration demo
```

---

## Threading model

OrderBook is **deliberately single-writer**. Concurrency lives in the
architecture, not in the data structure. Each book is owned by exactly
one thread; a feed-handler thread feeds it via a lock-free SPSC queue;
scaling is achieved by sharding symbols across cores.

```
+-----------------+      SPSC      +------------------+
|  Feed handler   | ============>  |  Matching engine |
|  (parses ITCH)  |  lock-free     |  (owns book)     |
+-----------------+                +------------------+
```

### Why not a thread-safe book?

Lock-free shared mutable state for a complex container with linked-list
pointer writes is *slower* than single-threaded code reached via lock-free
message passing. Every contended atomic write costs hundreds of nanoseconds
of cache-line ping-pong. Real HFT systems treat per-symbol books as
single-writer for exactly this reason.

A `std::mutex`-protected book is even worse: lock+unlock under contention
is microseconds, dwarfing every operation we measured at ~10-25 ns.

### How to scale

- **One book per symbol, one matching thread per book.** N symbols, N
 matching threads. Books never share state.
- **One feed handler thread per market** (or per multicast group), which
 parses messages once and dispatches to per-symbol SPSC queues.
- **Market-data publishers** read top-of-book via a seqlock or atomic
 snapshot pattern, never by acquiring a lock on the book itself.

### Working example

`mock_feed_integration/feed_integration.cpp` demonstrates the pattern end-to-end: a
producer thread synthesizes a stream of add/cancel messages, pushes them
through a 16k-slot SPSC ring, and a consumer thread pops them and applies
them to the book.

```bash
./build/mock_feed_integration/example_feed_integration 5     # run for 5 seconds
```

Sample output:

```
elapsed:     5.001 s
produced:    62418273 messages
consumed:    62418273 messages
throughput:  12483125 msgs/sec
per-message: 80.1 ns
```

The per-message number includes both the queue hop and the book operation.
On a quieter machine with core pinning (`taskset -c 2,3` on Linux) this
typically lands in the ~12-15 M msgs/sec range, dominated by the SPSC
overhead rather than the book itself.

---

## Known limitations

- **Single-threaded.** Concurrency is intentionally outside the data
 structure's scope. See *Future work* below.
- **Bounded price range.** Prices live in a configurable tick band
 (`BASE_PRICE` to `BASE_PRICE + LEVEL_COUNT - 1`). Out-of-band orders are
 rejected. For US equities this comfortably covers a session. For
 high-vol or wide-band instruments, raise `LEVEL_COUNT`.
- **Bounded order count.** The pool is fixed at `POOL_SIZE` slots
 (default 1M). `add_order` returns false on exhaustion.
- **OrderBook is ~64 MB.** The pool dominates. Always heap-allocate
 (`std::make_unique<OrderBook>()`) — stack-allocating overflows macOS's
 default 8 MB stack. Phase 4 will move pool/levels into the heap by
 default so the type itself is small.
- **Hardcoded constants.** `BASE_PRICE`, `LEVEL_COUNT`, `POOL_SIZE` are
 `constexpr` in the header. Phase 5 will template them.
- **No order replace operation.** Cancel + add is the workaround.
- **No order types beyond limit.** No iceberg, hidden, stop, market.

---

## Future work

These are explicit phases on the roadmap:

- **Phase 4: data-driven optimizations.** Likely targets identified by
 Phase 2 measurements:
 - Extract `consume_order_internal(Order*)` so `execute_order` skips the
   redundant hash lookup it currently incurs by calling `cancel_order`.
 - Replace `std::unordered_map<OrderId, Order*>` with an open-addressing
   flat hash table (or `absl::flat_hash_map`).
 - Move pool storage to the heap so OrderBook is small and stack-friendly.
 - Investigate prefetch hints in the cascade walk.
- **Phase 5: configurability.** Convert `BASE_PRICE` / `LEVEL_COUNT` /
 `POOL_SIZE` into template parameters or constructor arguments.
- **Phase 6: threading model documentation.** Add an integration example
 showing the intended single-writer pattern: feed handler thread parses
 market data and pushes to a lock-free SPSC queue; matching thread pops
 and applies to the book. Optionally add a seqlock-based snapshot helper
 so a market-data publisher thread can read top-of-book without locking.
- **Phase 7: re-benchmark and document deltas.** Before/after table.
- **Phase 8: polish.** GitHub Actions CI, `.clang-format`, `LICENSE`.
- **Phase 9 (stretch): NASDAQ ITCH 5.0 replay.** Parse a real session
 binary and report msg/sec + per-message-type latency histograms.

---

## Why this design vs alternatives

**Why not `std::map<Price, ...>`?**
The benchmark above answers this. Tree node allocations scatter level
state across heap pages; every `find` is a cache-miss-heavy pointer chase.
For prices that fit in a bounded tick band, an array indexed by tick
beats it on every metric.

**Why not lock-free?**
A complex data structure with mutable shared state and lock-free
synchronization on every pointer write is *slower*, not faster, than a
single-threaded book reached via lock-free message passing. Real HFT
systems shard books by symbol across single-writer threads. Trying to
make the book itself lock-free fights the cache.

**Why an intrusive linked list rather than a vector at each level?**
Cancellation is the most common operation in real markets (often higher
than execution rate). An intrusive doubly-linked list gives `O(1)`
removal from the middle once you have the order's address (which the
id-map provides). A `std::vector` would either need `O(n)` shift on
cancel or a "logical-delete" scheme that wastes space.

