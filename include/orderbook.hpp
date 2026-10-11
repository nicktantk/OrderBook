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

constexpr Price    BASE_PRICE  = 100'00;     // $100.00 in cents
constexpr uint32_t LEVEL_COUNT = 100'00;     // covers $100.00 -> $200.00
constexpr uint32_t POOL_SIZE   = 1'000'000;

inline uint32_t price_to_index(Price p) noexcept { return p - BASE_PRICE; }
inline Price    index_to_price(uint32_t i) noexcept { return i + BASE_PRICE; }

// Pool slot index used in place of a pointer; SENTINEL means null. Four
// bytes instead of eight is what gets Order down to 32 bytes.
using OrderIdx = uint32_t;

// 25 bytes of data, padded to 32 by order_id's 8-byte alignment: two orders
// per cache line, never split across two. No timestamp: time priority is
// the order's position in its level's FIFO list.
struct Order {
   OrderId  order_id;
   Price    price;
   Quantity quantity;
   OrderIdx prev;
   OrderIdx next;
   Side     side;
};
static_assert(sizeof(Order) == 32, "Order must pack into 32 bytes");

// FIFO queue of orders at one price.
struct Level {
   OrderIdx head{SENTINEL};
   OrderIdx tail{SENTINEL};
   Quantity total_qty{0};
   uint32_t order_count{0};
};

// Object pool with intrusive free list. Free slots store the next-free index
// in their own bytes (zero metadata overhead). Allocate/release are O(1).
// Pool storage lives on the heap so the pool object itself is small.
class OrderPool {
   std::unique_ptr<Order[]> pool_;
   OrderIdx free_head_;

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

   // Returns SENTINEL when the pool is exhausted.
   OrderIdx allocate() noexcept {
       if (free_head_ == SENTINEL) return SENTINEL;
       OrderIdx idx = free_head_;
       std::memcpy(&free_head_, &pool_[idx], sizeof(uint32_t));
       return idx;
   }

   void release(OrderIdx idx) noexcept {
       std::memcpy(&pool_[idx], &free_head_, sizeof(uint32_t));
       free_head_ = idx;
   }

   Order&       operator[](OrderIdx i) noexcept       { return pool_[i]; }
   const Order& operator[](OrderIdx i) const noexcept { return pool_[i]; }
};

class OrderBook {
   OrderPool pool_;
   std::unique_ptr<Level[]> bids_;
   std::unique_ptr<Level[]> asks_;
   uint32_t                 best_bid_idx_{SENTINEL};
   uint32_t                 best_ask_idx_{SENTINEL};
   std::unordered_map<OrderId, OrderIdx> id_map_;

   static constexpr uint32_t price_to_idx_(Price p) noexcept { return p - BASE_PRICE; }
   static constexpr Price    idx_to_price_(uint32_t i) noexcept { return i + BASE_PRICE; }

   // Splice order `i` from `level`, update aggregates, cascade the best
   // cursor if the level emptied, and return the slot to the pool.
   // Caller is responsible for removing the entry from id_map_.
   void unlink_and_release_(OrderIdx i, uint32_t idx, Level& level) noexcept {
       const Order& order = pool_[i];
       if (order.prev != SENTINEL) pool_[order.prev].next = order.next;
       else                        level.head = order.next;
       if (order.next != SENTINEL) pool_[order.next].prev = order.prev;
       else                        level.tail = order.prev;

       --level.order_count;
       level.total_qty -= order.quantity;

       // Walk to the next non-empty level. Cost is the gap to that level:
       // O(1) when the book is dense near the touch, O(LEVEL_COUNT) worst case.
       if (level.head == SENTINEL) {
           if (order.side == Side::Buy && idx == best_bid_idx_) {
               if (idx == 0) {
                   best_bid_idx_ = SENTINEL;
               } else {
                   uint32_t cur = idx - 1;
                   while (cur > 0 && bids_[cur].head == SENTINEL) --cur;
                   best_bid_idx_ = (bids_[cur].head != SENTINEL) ? cur : SENTINEL;
               }
           } else if (order.side == Side::Sell && idx == best_ask_idx_) {
               uint32_t cur = idx + 1;
               while (cur < LEVEL_COUNT && asks_[cur].head == SENTINEL) ++cur;
               best_ask_idx_ = (cur < LEVEL_COUNT) ? cur : SENTINEL;
           }
       }

       pool_.release(i);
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

   // The timestamp is accepted for API compatibility but not stored; FIFO
   // position within the level already encodes time priority.
   bool add_order(OrderId id, Side side, Price price, Quantity qty, Timestamp /*ts*/) {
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

       OrderIdx i = pool_.allocate();
       if (i == SENTINEL) return false;
       uint32_t idx = price_to_idx_(price);
       Level& level = (side == Side::Buy) ? bids_[idx] : asks_[idx];

       pool_[i] = Order{id, price, qty, level.tail, SENTINEL, side};
       if (level.tail == SENTINEL) level.head = i;
       else                        pool_[level.tail].next = i;
       level.tail = i;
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
       id_map_[id] = i;
       return true;
   }

   bool cancel_order(OrderId id) {
       auto it = id_map_.find(id);
       if (it == id_map_.end()) return false;
       OrderIdx i = it->second;
       const Order& order = pool_[i];
       uint32_t idx = price_to_idx_(order.price);
       Level& level = (order.side == Side::Buy) ? bids_[idx] : asks_[idx];
       id_map_.erase(it);
       unlink_and_release_(i, idx, level);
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

           while (qty > 0 && level.head != SENTINEL) {
               Order& resting = pool_[level.head];
               if (qty >= resting.quantity) {
                   qty -= resting.quantity;
                   id_map_.erase(resting.order_id);
                   unlink_and_release_(level.head, idx, level);
               } else {
                   resting.quantity -= qty;
                   level.total_qty  -= qty;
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
