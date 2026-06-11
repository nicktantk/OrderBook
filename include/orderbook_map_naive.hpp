#pragma once

// Changes:
// - Orderbook: array of levels -> map of levels
// - Intrusive list at level -> std::list<OrderRef>

#include <cstdint>
#include <list>
#include <map>
#include <unordered_map>
#include <utility>

#include "orderbook.hpp"  // for Side, Price, Quantity, OrderId, Timestamp, SENTINEL, BASE_PRICE, LEVEL_COUNT

namespace ob {

class OrderBookMapNaive {
public:
   struct OrderRef {
       OrderId order_id;
       Side side;
       Price price;
       Quantity quantity;
       Timestamp timestamp;
   };

private:
   using OrderList = std::list<OrderRef>;
   using LevelMap = std::map<Price, OrderList>;

   LevelMap bids_; // ascending; best bid is begin()
   LevelMap asks_; // ascending; best ask is begin()
   std::unordered_map<OrderId, std::pair<Side, OrderList::iterator>> id_map_;

public:
   bool add_order(OrderId id, Side side, Price price, Quantity qty, Timestamp ts) {
       if (price < BASE_PRICE || price >= BASE_PRICE + LEVEL_COUNT) return false;
       if (id_map_.find(id) != id_map_.end()) return false;
       // Crossing rejection
       if (side == Side::Buy && !asks_.empty() && price >= asks_.begin()->first) return false;
       if (side == Side::Sell && !bids_.empty() && price <= bids_.rbegin()->first) return false;

       auto& level_map = (side == Side::Buy) ? bids_ : asks_;
       auto& level    = level_map[price];  // creates if missing
       level.push_back({id, side, price, qty, ts});
       id_map_.emplace(id, std::make_pair(side, std::prev(level.end())));
       return true;
   }

   bool cancel_order(OrderId id) {
       auto it = id_map_.find(id);
       if (it == id_map_.end()) return false;

       auto [side, list_it] = it->second;
       Price price = list_it->price;
       auto& level_map = (side == Side::Buy) ? bids_ : asks_;
       auto map_it = level_map.find(price);
       map_it->second.erase(list_it);
       if (map_it->second.empty()) {
           level_map.erase(map_it);
       }
       id_map_.erase(it);
       return true;
   }

   Quantity execute_order(Side side, Price price, Quantity qty) {
       auto& opp_map = (side == Side::Buy) ? asks_ : bids_;
       while (qty > 0 && !opp_map.empty()) {
           auto best_it = (side == Side::Buy)
               ? opp_map.begin()
               : std::prev(opp_map.end());
           Price best_price = best_it->first;
           if (side == Side::Buy  && best_price > price) break;
           if (side == Side::Sell && best_price < price) break;

           auto& level = best_it->second;
           while (qty > 0 && !level.empty()) {
               auto& resting = level.front();
               if (qty >= resting.quantity) {
                   qty -= resting.quantity;
                   id_map_.erase(resting.order_id);
                   level.pop_front();
               } else {
                   resting.quantity -= qty;
                   qty = 0;
               }
           }
           if (level.empty()) {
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
       if (bids_.empty() || asks_.empty()) return SENTINEL;
       return asks_.begin()->first - bids_.rbegin()->first;
   }
};

} // namespace ob


