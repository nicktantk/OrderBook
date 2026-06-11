#pragma once

#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <unordered_map>

namespace ob {

using Price     = uint32_t;
using Quantity  = uint32_t;
using OrderId   = uint64_t;
using Timestamp = uint64_t;

enum class Side : uint8_t { Buy, Sell };

constexpr uint32_t SENTINEL = std::numeric_limits<uint32_t>::max();

// Default configuration. Used as the default template arguments for
// OrderBook and OrderPool below; also exposed as namespace constants for
// backward compatibility with code that uses the default-templated type.
constexpr Price    BASE_PRICE  = 100'00;     // $100.00 in cents
constexpr uint32_t LEVEL_COUNT = 100'00;     // covers $100.00 -> $200.00
constexpr uint32_t POOL_SIZE   = 1'000'000;

// Convenience helpers for the default base price. Member orderbooks use
// their own templated versions; these exist for callers that work in the
// default tick band (tests, benches, OrderBookMap reference impl).
inline uint32_t price_to_index(Price p) noexcept { return p - BASE_PRICE; }
inline Price    index_to_price(uint32_t i) noexcept { return i + BASE_PRICE; }

// One Order per cache line. prev/next are intrusive list pointers.
struct alignas(64) Order { // total 41 bytes
   OrderId   order_id;
   Timestamp timestamp;
   Price     price;
   Quantity  quantity;
   Order*    prev;
   Order*    next;
   Side      side;
};
static_assert(sizeof(Order) == 64, "Order must be one cache line");

// FIFO queue of orders at one price.
struct Level {
   Order*   head{nullptr};
   Order*   tail{nullptr};
   Quantity total_qty{0};
   uint32_t order_count{0};
};

// Object pool with intrusive free list. Free slots store the next-free index
// in their own bytes (zero metadata overhead). Allocate/release are O(1).
// Pool storage lives on the heap so the pool object itself is small.
class OrderPool {
   std::unique_ptr<Order[]> pool_;
   uint32_t free_head_;

public:
   OrderPool() : pool_(std::make_unique<Order[]>(POOL_SIZE)) {
       for (uint32_t i = 0; i + 1 < POOL_SIZE; ++i) {
           uint32_t next = i + 1;
           std::memcpy(&pool_[i], &next, sizeof(uint32_t));
       }
       uint32_t end = SENTINEL;
       std::memcpy(&pool_[POOL_SIZE - 1], &end, sizeof(uint32_t));
       free_head_ = 0;
   }

   Order* allocate() noexcept {
       if (free_head_ == SENTINEL) return nullptr;
       uint32_t idx = free_head_;
       std::memcpy(&free_head_, &pool_[idx], sizeof(uint32_t));
       return &pool_[idx];
   }

   void release(Order* o) noexcept {
       uint32_t idx = static_cast<uint32_t>(o - pool_.get());
       std::memcpy(&pool_[idx], &free_head_, sizeof(uint32_t));
       free_head_ = idx;
   }
};

class OrderBook {
   OrderPool pool_;
   std::unique_ptr<Level[]> bids_;
   std::unique_ptr<Level[]> asks_;
   uint32_t best_bid_idx_{SENTINEL};
   uint32_t best_ask_idx_{SENTINEL};
   std::unordered_map<OrderId, Order*> id_map_;

   static constexpr uint32_t price_to_idx_(Price p) noexcept { return p - BASE_PRICE; }
   static constexpr Price    idx_to_price_(uint32_t i) noexcept { return i + BASE_PRICE; }

   // Splice `order` from `level`, update aggregates, cascade the best
   // cursor if the level emptied, and return the slot to the pool.
   void unlink_and_release_(Order* order, uint32_t idx, Level& level) noexcept {
       if (level.head == order && level.tail == order) {
           level.head = nullptr;
           level.tail = nullptr;
       } else if (level.head == order) {
           level.head = order->next;
           level.head->prev = nullptr;
       } else if (level.tail == order) {
           level.tail = order->prev;
           level.tail->next = nullptr;
       } else {
           order->next->prev = order->prev;
           order->prev->next = order->next;
       }

       --level.order_count;
       level.total_qty -= order->quantity;

       // If the level empties
       if (level.head == nullptr) {
           if (order->side == Side::Buy && idx == best_bid_idx_) {
               if (idx == 0) {
                   best_bid_idx_ = SENTINEL;
               } else {
                   uint32_t cur = idx - 1;
                   while (cur > 0 && bids_[cur].head == nullptr) --cur;
                   best_bid_idx_ = (bids_[cur].head != nullptr) ? cur : SENTINEL;
               }
           } else if (order->side == Side::Sell && idx == best_ask_idx_) {
               uint32_t cur = idx + 1;
               while (cur < LEVEL_COUNT && asks_[cur].head == nullptr) ++cur;
               best_ask_idx_ = (cur < LEVEL_COUNT) ? cur : SENTINEL;
           }
       }

       pool_.release(order);
   }

public:
   OrderBook()
       : bids_(std::make_unique<Level[]>(LEVEL_COUNT))
       , asks_(std::make_unique<Level[]>(LEVEL_COUNT)) {
       id_map_.reserve(POOL_SIZE);
   }

   // Compile-time accessors for callers that want to know the band.
   static constexpr Price    base_price()  noexcept { return BASE_PRICE; }
   static constexpr uint32_t level_count() noexcept { return LEVEL_COUNT; }
   static constexpr uint32_t pool_size()   noexcept { return POOL_SIZE; }

   bool add_order(OrderId id, Side side, Price price, Quantity qty, Timestamp ts) {
       if (price < BASE_PRICE || price >= BASE_PRICE + LEVEL_COUNT
           || id_map_.find(id) != id_map_.end()) {
           return false;
       }
       if (side == Side::Buy
           && best_ask_idx_ != SENTINEL
           && price >= idx_to_price_(best_ask_idx_)) {
           return false;
       }
       if (side == Side::Sell
           && best_bid_idx_ != SENTINEL
           && price <= idx_to_price_(best_bid_idx_)) {
           return false;
       }

       Order* ptr = pool_.allocate();
       if (ptr == nullptr) return false;
       Order* order = new (ptr) Order{id, ts, price, qty, nullptr, nullptr, side};
       uint32_t idx = price_to_idx_(price);

       Level& level = (side == Side::Buy) ? bids_[idx] : asks_[idx];
       if (level.tail == nullptr) {
           level.head = order;
           level.tail = order;
       } else {
           level.tail->next = order;
           order->prev = level.tail;
           level.tail = order;
       }
       level.total_qty += qty;
       ++level.order_count;

       if (side == Side::Buy) {
           if (best_bid_idx_ == SENTINEL || idx > best_bid_idx_) {
               best_bid_idx_ = idx;
           }
       } else {
           if (best_ask_idx_ == SENTINEL || idx < best_ask_idx_) {
               best_ask_idx_ = idx;
           }
       }
       id_map_[id] = order;
       return true;
   }

   bool cancel_order(OrderId id) {
       auto it = id_map_.find(id);
       if (it == id_map_.end()) return false;
       Order* order = it->second;
       uint32_t idx = price_to_idx_(order->price);
       Level& level = (order->side == Side::Buy) ? bids_[idx] : asks_[idx];
       id_map_.erase(it);
       unlink_and_release_(order, idx, level);
       return true;
   }

   Quantity execute_order(Side side, Price price, Quantity qty) {
       while (qty > 0) {
           if (side == Side::Buy) {
               if (best_ask_idx_ == SENTINEL) break;
               if (idx_to_price_(best_ask_idx_) > price) break;
           } else {
               if (best_bid_idx_ == SENTINEL) break;
               if (idx_to_price_(best_bid_idx_) < price) break;
           }

           uint32_t idx   = (side == Side::Buy) ? best_ask_idx_ : best_bid_idx_;
           Level&   level = (side == Side::Buy) ? asks_[idx]    : bids_[idx];

           while (qty > 0 && level.head != nullptr) {
               Order* resting = level.head;
               if (qty >= resting->quantity) {
                   qty -= resting->quantity;
                   id_map_.erase(resting->order_id);
                   unlink_and_release_(resting, idx, level);
               } else {
                   resting->quantity -= qty;
                   level.total_qty   -= qty;
                   qty = 0;
               }
           }
       }
       return qty;
   }

   Price best_bid() const noexcept {
       return best_bid_idx_ != SENTINEL ? idx_to_price_(best_bid_idx_) : SENTINEL;
   }
   Price best_ask() const noexcept {
       return best_ask_idx_ != SENTINEL ? idx_to_price_(best_ask_idx_) : SENTINEL;
   }
   Price spread() const noexcept {
       return (best_ask_idx_ != SENTINEL && best_bid_idx_ != SENTINEL)
           ? best_ask_idx_ - best_bid_idx_
           : SENTINEL;
   }
};
} // namespace ob

