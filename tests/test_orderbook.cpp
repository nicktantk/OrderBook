#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <memory>

#include "orderbook.hpp"

using namespace ob;

// OrderBook is ~64 MB (1M-slot pool + level arrays). Stack-allocating it
// overflows macOS's 8 MB main-thread stack. Always heap-allocate via this
// helper. Phase 4 will refactor OrderBook to allocate its internals on the
// heap so this isn't needed.
static std::unique_ptr<OrderBook> make_book() {
   return std::make_unique<OrderBook>();
}

// ===========================================================================
// 1. Empty book queries
// ===========================================================================

TEST_CASE("empty: best_bid is SENTINEL") {
   auto book = make_book();
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("empty: best_ask is SENTINEL") {
   auto book = make_book();
   CHECK(book->best_ask() == SENTINEL);
}

TEST_CASE("empty: spread is SENTINEL") {
   auto book = make_book();
   CHECK(book->spread() == SENTINEL);
}

// ===========================================================================
// 2. add_order: happy paths
// ===========================================================================

TEST_CASE("add: first bid sets best_bid, leaves ask side empty") {
   auto book = make_book();
   REQUIRE(book->add_order(1, Side::Buy, 15000, 100, 1) == true);
   CHECK(book->best_bid() == 15000);
   CHECK(book->best_ask() == SENTINEL);
}

TEST_CASE("add: first ask sets best_ask, leaves bid side empty") {
   auto book = make_book();
   REQUIRE(book->add_order(1, Side::Sell, 15025, 100, 1) == true);
   CHECK(book->best_ask() == 15025);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("add: bid at higher price replaces best_bid") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 14900, 100, 1);
   book->add_order(2, Side::Buy, 15000, 100, 2);
   CHECK(book->best_bid() == 15000);
}

TEST_CASE("add: bid at lower price does not change best_bid") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   book->add_order(2, Side::Buy, 14900, 100, 2);
   CHECK(book->best_bid() == 15000);
}

TEST_CASE("add: bid at same price as best does not change best_bid (time priority)") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   book->add_order(2, Side::Buy, 15000, 100, 2);
   CHECK(book->best_bid() == 15000);
   // Both should still be cancellable
   CHECK(book->cancel_order(1) == true);
   CHECK(book->cancel_order(2) == true);
}

TEST_CASE("add: ask at lower price replaces best_ask") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15100, 100, 1);
   book->add_order(2, Side::Sell, 15050, 100, 2);
   CHECK(book->best_ask() == 15050);
}

TEST_CASE("add: ask at higher price does not change best_ask") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15050, 100, 1);
   book->add_order(2, Side::Sell, 15100, 100, 2);
   CHECK(book->best_ask() == 15050);
}

TEST_CASE("add: at minimum valid price (BASE_PRICE)") {
   auto book = make_book();
   REQUIRE(book->add_order(1, Side::Buy, BASE_PRICE, 100, 1) == true);
   CHECK(book->best_bid() == BASE_PRICE);
}

TEST_CASE("add: at maximum valid price (BASE_PRICE + LEVEL_COUNT - 1)") {
   auto book = make_book();
   REQUIRE(book->add_order(1, Side::Sell, BASE_PRICE + LEVEL_COUNT - 1, 100, 1) == true);
   CHECK(book->best_ask() == BASE_PRICE + LEVEL_COUNT - 1);
}

// ===========================================================================
// 3. add_order: rejection paths
// ===========================================================================

TEST_CASE("add: rejects price below BASE_PRICE") {
   auto book = make_book();
   CHECK(book->add_order(1, Side::Buy, BASE_PRICE - 1, 100, 1) == false);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("add: rejects price >= BASE_PRICE + LEVEL_COUNT") {
   auto book = make_book();
   CHECK(book->add_order(1, Side::Sell, BASE_PRICE + LEVEL_COUNT, 100, 1) == false);
   CHECK(book->best_ask() == SENTINEL);
}

TEST_CASE("add: rejects duplicate order id, leaves original untouched") {
   auto book = make_book();
   REQUIRE(book->add_order(1, Side::Buy, 15000, 100, 1) == true);
   CHECK(book->add_order(1, Side::Buy, 15001, 50, 2) == false);
   CHECK(book->best_bid() == 15000);
   // Original order is still cancellable
   CHECK(book->cancel_order(1) == true);
}

TEST_CASE("add: rejects buy that would cross the best ask (equal price)") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   CHECK(book->add_order(2, Side::Buy, 15000, 100, 2) == false);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("add: rejects buy that would cross the best ask (above)") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   CHECK(book->add_order(2, Side::Buy, 15050, 100, 2) == false);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("add: rejects sell that would cross the best bid (equal price)") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   CHECK(book->add_order(2, Side::Sell, 15000, 100, 2) == false);
   CHECK(book->best_ask() == SENTINEL);
}

TEST_CASE("add: rejects sell that would cross the best bid (below)") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   CHECK(book->add_order(2, Side::Sell, 14950, 100, 2) == false);
   CHECK(book->best_ask() == SENTINEL);
}

TEST_CASE("add: buy strictly below best ask is allowed (passive limit)") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15050, 100, 1);
   REQUIRE(book->add_order(2, Side::Buy, 15000, 100, 2) == true);
   CHECK(book->best_bid() == 15000);
   CHECK(book->best_ask() == 15050);
}

// ===========================================================================
// 4. cancel_order: happy paths
// ===========================================================================

TEST_CASE("cancel: only order at level -> level empty, cursor SENTINEL") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   REQUIRE(book->cancel_order(1) == true);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("cancel: head of multi-order level (others remain at same price)") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   book->add_order(2, Side::Buy, 15000, 200, 2);
   book->add_order(3, Side::Buy, 15000, 300, 3);
   REQUIRE(book->cancel_order(1) == true);
   CHECK(book->best_bid() == 15000);
   REQUIRE(book->cancel_order(2) == true);
   CHECK(book->best_bid() == 15000);
   REQUIRE(book->cancel_order(3) == true);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("cancel: tail of multi-order level") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   book->add_order(2, Side::Buy, 15000, 200, 2);
   book->add_order(3, Side::Buy, 15000, 300, 3);
   REQUIRE(book->cancel_order(3) == true);  // current tail
   REQUIRE(book->cancel_order(2) == true);  // new tail
   REQUIRE(book->cancel_order(1) == true);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("cancel: middle of multi-order level (3 orders, cancel #2)") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   book->add_order(2, Side::Buy, 15000, 200, 2);
   book->add_order(3, Side::Buy, 15000, 300, 3);
   REQUIRE(book->cancel_order(2) == true);
   CHECK(book->best_bid() == 15000);
   REQUIRE(book->cancel_order(1) == true);
   REQUIRE(book->cancel_order(3) == true);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("cancel: head removal then cancel new head (dangling pointer guard)") {
   // If level.head->prev wasn't nulled after head splice, a second head
   // cancel could corrupt state. This test exercises the path.
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   book->add_order(2, Side::Buy, 15000, 200, 2);
   book->add_order(3, Side::Buy, 15000, 300, 3);
   REQUIRE(book->cancel_order(1) == true);  // head
   REQUIRE(book->cancel_order(2) == true);  // new head
   REQUIRE(book->cancel_order(3) == true);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("cancel: tail removal then cancel new tail (dangling pointer guard)") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   book->add_order(2, Side::Buy, 15000, 200, 2);
   book->add_order(3, Side::Buy, 15000, 300, 3);
   REQUIRE(book->cancel_order(3) == true);  // tail
   REQUIRE(book->cancel_order(2) == true);  // new tail
   REQUIRE(book->cancel_order(1) == true);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("cancel: best bid level emptied -> cascades to next bid level") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 14900, 100, 1);
   book->add_order(2, Side::Buy, 15000, 100, 2);  // best
   REQUIRE(book->best_bid() == 15000);
   REQUIRE(book->cancel_order(2) == true);
   CHECK(book->best_bid() == 14900);
}

TEST_CASE("cancel: best ask level emptied -> cascades to next ask level") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15100, 100, 1);
   book->add_order(2, Side::Sell, 15050, 100, 2);  // best
   REQUIRE(book->best_ask() == 15050);
   REQUIRE(book->cancel_order(2) == true);
   CHECK(book->best_ask() == 15100);
}

TEST_CASE("cancel: cascade walks past several empty levels (bid)") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 14900, 100, 1);
   book->add_order(2, Side::Buy, 15000, 100, 2);  // best, big gap below
   REQUIRE(book->cancel_order(2) == true);
   CHECK(book->best_bid() == 14900);  // cascade walked ~100 ticks
}

TEST_CASE("cancel: cascade walks past several empty levels (ask)") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15500, 100, 1);
   book->add_order(2, Side::Sell, 15050, 100, 2);  // best
   REQUIRE(book->cancel_order(2) == true);
   CHECK(book->best_ask() == 15500);
}

TEST_CASE("cancel: at idx 0 (BASE_PRICE) does not underflow") {
   auto book = make_book();
   REQUIRE(book->add_order(1, Side::Buy, BASE_PRICE, 100, 1) == true);
   REQUIRE(book->cancel_order(1) == true);
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("cancel: at idx 0 with another bid above (cascade hits idx 0)") {
   auto book = make_book();
   book->add_order(1, Side::Buy, BASE_PRICE, 100, 1);
   book->add_order(2, Side::Buy, 15000, 100, 2);
   REQUIRE(book->cancel_order(2) == true);
   CHECK(book->best_bid() == BASE_PRICE);
}

TEST_CASE("cancel: at top of range (LEVEL_COUNT - 1)") {
   auto book = make_book();
   REQUIRE(book->add_order(1, Side::Sell, BASE_PRICE + LEVEL_COUNT - 1, 100, 1) == true);
   REQUIRE(book->cancel_order(1) == true);
   CHECK(book->best_ask() == SENTINEL);
}

// ===========================================================================
// 5. cancel_order: rejection paths
// ===========================================================================

TEST_CASE("cancel: unknown id returns false") {
   auto book = make_book();
   CHECK(book->cancel_order(999) == false);
}

TEST_CASE("cancel: same id twice -> second returns false") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   CHECK(book->cancel_order(1) == true);
   CHECK(book->cancel_order(1) == false);
}

// ===========================================================================
// 6. execute_order
// ===========================================================================

TEST_CASE("execute: empty book returns full qty unfilled") {
   auto book = make_book();
   CHECK(book->execute_order(Side::Buy, 15000, 100) == 100);
}

TEST_CASE("execute: best ask too high -> no match, full qty unfilled, ask intact") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15100, 100, 1);
   CHECK(book->execute_order(Side::Buy, 15000, 100) == 100);
   CHECK(book->best_ask() == 15100);
}

TEST_CASE("execute: best bid too low -> no match, full qty unfilled") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 14900, 100, 1);
   CHECK(book->execute_order(Side::Sell, 15000, 100) == 100);
   CHECK(book->best_bid() == 14900);
}

TEST_CASE("execute: full consume of single ask") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   CHECK(book->execute_order(Side::Buy, 15000, 100) == 0);
   CHECK(book->best_ask() == SENTINEL);
}

TEST_CASE("execute: partial consume of single ask leaves it resting") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   CHECK(book->execute_order(Side::Buy, 15000, 30) == 0);
   CHECK(book->best_ask() == 15000);
   // Cancellable -- order id 1 still in id_map
   CHECK(book->cancel_order(1) == true);
}

TEST_CASE("execute: returns leftover when book has less than incoming qty") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   CHECK(book->execute_order(Side::Buy, 15000, 250) == 150);
   CHECK(book->best_ask() == SENTINEL);
}

TEST_CASE("execute: walks across multiple ask levels") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 200, 1);
   book->add_order(2, Side::Sell, 15025, 500, 2);
   // Buy 1000 at 15025 consumes both (700) and reports 300 unfilled
   CHECK(book->execute_order(Side::Buy, 15025, 1000) == 300);
   CHECK(book->best_ask() == SENTINEL);
}

TEST_CASE("execute: stops at price limit, leaves higher levels alone") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   book->add_order(2, Side::Sell, 15025, 100, 2);
   // Buy 1000 at 15000 consumes only the 15000 level
   CHECK(book->execute_order(Side::Buy, 15000, 1000) == 900);
   CHECK(book->best_ask() == 15025);
}

TEST_CASE("execute: FIFO order at single level") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   book->add_order(2, Side::Sell, 15000, 200, 2);
   // Buy 100 should consume order 1 fully (FIFO)
   CHECK(book->execute_order(Side::Buy, 15000, 100) == 0);
   CHECK(book->cancel_order(1) == false);  // already consumed
   CHECK(book->cancel_order(2) == true);
}

TEST_CASE("execute: sell side matches against bids") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 200, 1);
   CHECK(book->execute_order(Side::Sell, 15000, 100) == 0);
   CHECK(book->best_bid() == 15000);  // 100 still resting
}

TEST_CASE("execute: sell sweeps multiple bid levels") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 200, 1);
   book->add_order(2, Side::Buy, 14975, 500, 2);
   CHECK(book->execute_order(Side::Sell, 14975, 1000) == 300);
   CHECK(book->best_bid() == SENTINEL);
}

// ===========================================================================
// 7. spread
// ===========================================================================

TEST_CASE("spread: with both sides populated") {
   auto book = make_book();
   book->add_order(1, Side::Buy,  15000, 100, 1);
   book->add_order(2, Side::Sell, 15025, 100, 2);
   CHECK(book->spread() == 25);
}

TEST_CASE("spread: only bid side -> SENTINEL") {
   auto book = make_book();
   book->add_order(1, Side::Buy, 15000, 100, 1);
   CHECK(book->spread() == SENTINEL);
}

TEST_CASE("spread: only ask side -> SENTINEL") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   CHECK(book->spread() == SENTINEL);
}

TEST_CASE("spread: minimum non-zero (one tick)") {
   auto book = make_book();
   book->add_order(1, Side::Buy,  15000, 100, 1);
   book->add_order(2, Side::Sell, 15001, 100, 2);
   CHECK(book->spread() == 1);
}

TEST_CASE("spread: bid at idx 0") {
   auto book = make_book();
   book->add_order(1, Side::Buy,  BASE_PRICE, 100, 1);
   book->add_order(2, Side::Sell, 15000, 100, 2);
   CHECK(book->spread() == 15000 - BASE_PRICE);
}

// ===========================================================================
// 8. Integration / multi-step scenarios
// ===========================================================================

TEST_CASE("integration: 100 bids ascending, then cancel in reverse") {
   auto book = make_book();
   for (uint64_t i = 1; i <= 100; ++i) {
       REQUIRE(book->add_order(i, Side::Buy,
                               static_cast<Price>(14900 + i),
                               100, i) == true);
   }
   CHECK(book->best_bid() == 14900 + 100);
   for (uint64_t i = 100; i >= 1; --i) {
       REQUIRE(book->cancel_order(i) == true);
   }
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("integration: alternating cancel pattern stresses cascade") {
   auto book = make_book();
   for (uint64_t i = 0; i < 50; ++i) {
       REQUIRE(book->add_order(i, Side::Buy,
                               static_cast<Price>(15000 - i),
                               100, i) == true);
   }
   // Cancel even-indexed orders (some at best, some not)
   for (uint64_t i = 0; i < 50; i += 2) {
       REQUIRE(book->cancel_order(i) == true);
   }
   CHECK(book->best_bid() != SENTINEL);
   // Cancel odd-indexed orders
   for (uint64_t i = 1; i < 50; i += 2) {
       REQUIRE(book->cancel_order(i) == true);
   }
   CHECK(book->best_bid() == SENTINEL);
}

TEST_CASE("integration: add, partial fill, cancel remainder") {
   auto book = make_book();
   book->add_order(1, Side::Sell, 15000, 100, 1);
   CHECK(book->execute_order(Side::Buy, 15000, 30) == 0);
   // 70 remaining at id=1, should still be cancellable
   REQUIRE(book->cancel_order(1) == true);
   CHECK(book->best_ask() == SENTINEL);
}

// ===========================================================================
// 9. Template configurability - non-default params produce a working book
// ===========================================================================

// A small high-price book: base $500, only 100 ticks wide, 1k orders max.
using SmallHighPriceBook = OrderBookT<50000, 100, 1000>;

TEST_CASE("template: non-default config exposes correct compile-time accessors") {
   CHECK(SmallHighPriceBook::base_price()  == 50000);
   CHECK(SmallHighPriceBook::level_count() == 100);
   CHECK(SmallHighPriceBook::pool_size()   == 1000);
}

TEST_CASE("template: non-default config respects its own price band") {
   auto book = std::make_unique<SmallHighPriceBook>();
   // Below the band -> reject
   CHECK(book->add_order(1, Side::Buy, 49999, 100, 1) == false);
   // At the lowest valid price -> accept
   CHECK(book->add_order(2, Side::Buy, 50000, 100, 2) == true);
   CHECK(book->best_bid() == 50000);
   // Above the band -> reject
   CHECK(book->add_order(3, Side::Sell, 50100, 100, 3) == false);
   // At the highest valid price -> accept
   CHECK(book->add_order(4, Side::Sell, 50099, 100, 4) == true);
   CHECK(book->best_ask() == 50099);
   CHECK(book->spread()   == 99);
}

TEST_CASE("template: non-default config full lifecycle works") {
   auto book = std::make_unique<SmallHighPriceBook>();
   book->add_order(1, Side::Buy,  50000, 100, 1);
   book->add_order(2, Side::Sell, 50050, 200, 2);
   CHECK(book->execute_order(Side::Buy, 50050, 75) == 0);
   CHECK(book->best_ask() == 50050);
   CHECK(book->cancel_order(1) == true);
   CHECK(book->cancel_order(2) == true);
   CHECK(book->best_bid() == SENTINEL);
   CHECK(book->best_ask() == SENTINEL);
}

// ===========================================================================
// 8. Integration / multi-step scenarios (continued)
// ===========================================================================

TEST_CASE("integration: full book lifecycle - add bids/asks, match, query, cancel rest") {
   auto book = make_book();
   book->add_order(1, Side::Buy,  14950, 100, 1);
   book->add_order(2, Side::Buy,  15000, 200, 2);
   book->add_order(3, Side::Sell, 15025, 150, 3);
   book->add_order(4, Side::Sell, 15050, 300, 4);
   CHECK(book->best_bid() == 15000);
   CHECK(book->best_ask() == 15025);
   CHECK(book->spread() == 25);
   // Aggressive buy hits the 15025 level (full) then crosses into 15050 partially
   CHECK(book->execute_order(Side::Buy, 15050, 200) == 0);
   CHECK(book->best_ask() == 15050);   // 250 remaining at 15050
   REQUIRE(book->cancel_order(4) == true);
   CHECK(b