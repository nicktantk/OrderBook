#pragma once

// Controlled-comparison reference: same as OrderBook except levels are
// looked up via std::map<Price, Level> instead of an array indexed by tick.
// Orders remain in intrusive doubly-linked lists allocated from an OrderPool,
// so the only difference vs OrderBook is the level-lookup data structure.
//
// OrderBook    vs OrderBookMap       => isolates "array vs map"
// OrderBookMap vs OrderBookMapNaive  => isolates "intrusive list + pool vs std::list"
// OrderBook    vs OrderBookMapNaive  => total cost of both naivetes combined

#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <unordered_map>

#include "orderbook.hpp"  // for Order, Level, OrderPool, Side, Price, etc.

namespace ob {

class OrderBookMap {
   using LevelMap = std::map<Price, Level>;

   OrderPool pool_;
   LevelMap  bids_;   // ascending key order; best bid = rbegin()
   LevelMap  asks_;   // ascending key order; best ask = begin()
   std::unordered_map<OrderId, OrderIdx> id_map_;

   // Splice order `i` from `level`'s intrusive list, update level aggregates,
   // and return the slot to the pool. Caller is responsible for erasing
   // `id` from id_map_ AND for erasing the now-empty level from its map.
   void unlink_and_release_(OrderIdx i, Level& level) noexcept {
       const Order& order = pool_[i];
       if (order.prev != SENTINEL) pool_[order.prev].next = order.next;
       else                        level.head = order.next;
       if (order.next != SENTINEL) pool_[order.next].prev = order.prev;
       else                        level.tail = order.prev;

       --level.order_count;
       level.total_qty -= order.quantity;
       pool_.release(i);
   }

public:
   OrderBookMap() {
       id_map_.reserve(POOL_SIZE);
   }

   // Compile-time accessors for callers that want to know the band.
   static constexpr Price    base_price()  noexcept { return BASE_PRICE; }
   static constexpr uint32_t level_count() noexcept { return LEVEL_COUNT; }
   static constexpr uint32_t pool_size()   noexcept { return POOL_SIZE; }

   bool add_order(OrderId id, Side side, Price price, Quantity qty, Timestamp /*ts*/) {
       // Range and duplicate-id rejection
       if (price < BASE_PRICE || price >= BASE_PRICE + LEVEL_COUNT
           || id_map_.find(id) != id_map_.end()) {
           return false;
       }
       // Crossing rejection - empty() check first to avoid UB on rbegin/begin
       if (side == Side::Buy
           && !asks_.empty()
           && price >= asks_.begin()->first) {
           return false;
       }
       if (side == Side::Sell
           && !bids_.empty()
           && price <= bids_.rbegin()->first) {
           return false;
       }

       OrderIdx i = pool_.allocate();
       if (i == SENTINEL) return false;

       // operator[] creates a default Level{} if the key doesn't exist
       Level& level = (side == Side::Buy) ? bids_[price] : asks_[price];
       pool_[i] = Order{id, price, qty, level.tail, SENTINEL, side};
       if (level.tail == SENTINEL) level.head = i;
       else                        pool_[level.tail].next = i;
       level.tail = i;
       level.total_qty += qty;
       ++level.order_count;

       id_map_[id] = i;
       return true;
   }

   bool cancel_order(OrderId id) {
       auto it = id_map_.find(id);
       if (it == id_map_.end()) return false;
       OrderIdx i = it->second;
       const Order& order = pool_[i];

       auto& level_map = (order.side == Side::Buy) ? bids_ : asks_;
       auto  map_it    = level_map.find(order.price);
       Level& level    = map_it->second;

       id_map_.erase(it);
       unlink_and_release_(i, level);

       // If this was the last order at the price, drop the empty entry
       // so the map stays compact. (The array version skipped this since
       // empty array slots cost nothing.)
       if (level.head == SENTINEL) {
           level_map.erase(map_it);
       }
       return true;
   }

   Quantity execute_order(Side side, Price price, Quantity qty) {
       auto& opp_map = (side == Side::Buy) ? asks_ : bids_;
       while (qty > 0 && !opp_map.empty()) {
           // Lowest ask = begin(); highest bid = prev(end())
           auto best_it = (side == Side::Buy)
               ? opp_map.begin()
               : std::prev(opp_map.end());
           Price best_price = best_it->first;
           if (side == Side::Buy  && best_price > price) break;
           if (side == Side::Sell && best_price < price) break;

           Level& level = best_it->second;
           while (qty > 0 && level.head != SENTINEL) {
               Order& resting = pool_[level.head];
               if (qty >= resting.quantity) {
                   qty -= resting.quantity;
                   id_map_.erase(resting.order_id);
                   unlink_and_release_(level.head, level);
               } else {
                   resting.quantity -= qty;
                   level.total_qty  -= qty;
                   qty = 0;
               }
           }
           if (level.head == SENTINEL) {
               opp_map.erase(best_it);
           }
       }
       return qty;
   }

   Price best_bid() const noexcept {
       return bids_.empty() ? SENTINEL : bids_.rbegin()->first;
   }
   Price best_ask() const noexcept {
       return asks_.empty() ? SENTINEL : asks_.begin()->first;
   }
   Price spread() const noexcept {
       return (bids_.empty() || asks_.empty())
           ? SENTINEL
           : asks_.begin()->first - bids_.rbegin()->first;
   }
};

} // namespace ob

