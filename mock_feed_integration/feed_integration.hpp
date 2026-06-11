// ----------------------------------------------------------------------------
// Feed-handler / matching-engine integration example.
//
// Demonstrates the intended deployment model: the OrderBook is single-writer,
// living inside a matching thread that pops messages from a lock-free SPSC
// queue. A separate feed-handler thread produces messages.
//
//                   +-----------------+      SPSC      +------------------+
//                   |  Feed handler   | ============>  |   Matching       |
//                   |  (network I/O,  |  lock-free     |   engine         |
//                   |   ITCH parser)  |    queue       |   (owns book)    |
//                   +-----------------+                +------------------+
//
// ----------------------------------------------------------------------------

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <random>
#include <thread>

#include "orderbook.hpp"
#include "spsc_ring.hpp"

using namespace ob;

enum class MsgType : uint8_t { Add, Cancel };

struct FeedMsg {
   MsgType   type;
   Side      side;
   OrderId   id;
   Price     price;
   Quantity  qty;
   Timestamp ts;
};

constexpr std::size_t QUEUE_CAPACITY = 1u << 14;   // 16k slots

// ----------------------------------------------------------------------------
// Producer: synthesizes a steady stream of orders. Each tick adds a fresh
// order id and (when we have orders outstanding) occasionally cancels an
// older one, so the book stays at a roughly steady population.
// ----------------------------------------------------------------------------
static void feed_thread(SPSCRing<FeedMsg, QUEUE_CAPACITY>& queue,
                       std::atomic<bool>& stop,
                       std::atomic<uint64_t>& produced) {
   std::mt19937_64 rng(42);
   std::uniform_int_distribution<uint32_t> bid_price(14900, 14999);
   std::uniform_int_distribution<uint32_t> ask_price(15001, 15100);
   std::uniform_int_distribution<uint32_t> qty_dist(50, 500);
   std::uniform_int_distribution<uint32_t> coin(0, 99);

   OrderId next_id   = 1;
   OrderId oldest_id = 1;

   while (!stop.load(std::memory_order_relaxed)) {
       FeedMsg msg{};
       const bool is_buy = coin(rng) < 50;

       // 70% adds, 30% cancels of older orders (rough mix of a real feed).
       if (coin(rng) < 70 || next_id - oldest_id < 10) {
           msg.type  = MsgType::Add;
           msg.side  = is_buy ? Side::Buy : Side::Sell;
           msg.id    = next_id++;
           msg.price = is_buy ? bid_price(rng) : ask_price(rng);
           msg.qty   = qty_dist(rng);
           msg.ts    = static_cast<Timestamp>(msg.id);
       } else {
           msg.type  = MsgType::Cancel;
           msg.id    = oldest_id++;
       }

       // Spin until the consumer drains a slot. In production, a feed
       // handler would either block-and-yield or drop messages depending
       // on the SLA.
       while (!queue.try_push(msg)) {
           if (stop.load(std::memory_order_relaxed)) return;
       }
       produced.fetch_add(1, std::memory_order_relaxed);
   }
}

// ----------------------------------------------------------------------------
// Consumer: owns the OrderBook. Pops messages and applies them.
// This is the only thread that ever touches `book`.
// ----------------------------------------------------------------------------
static void match_thread(SPSCRing<FeedMsg, QUEUE_CAPACITY>& queue,
                        std::atomic<bool>& stop,
                        std::atomic<uint64_t>& consumed) {
   auto book = std::make_unique<OrderBook>();
   FeedMsg msg{};

   while (!stop.load(std::memory_order_relaxed)) {
       if (queue.try_pop(msg)) {
           switch (msg.type) {
               case MsgType::Add:
                   book->add_order(msg.id, msg.side, msg.price, msg.qty, msg.ts);
                   break;
               case MsgType::Cancel:
                   book->cancel_order(msg.id);
                   break;
           }
           consumed.fetch_add(1, std::memory_order_relaxed);
       }
       // Note: no yield. Tight spin = lowest latency. In production
       // pin this thread to an isolated core (isolcpus on Linux).
   }

   // Drain any messages still in the queue so produced/consumed match.
   while (queue.try_pop(msg)) {
       consumed.fetch_add(1, std::memory_order_relaxed);
   }
}

// ----------------------------------------------------------------------------
int main(int argc, char** argv) {
   int seconds = (argc > 1) ? std::atoi(argv[1]) : 5;
   if (seconds <= 0) seconds = 5;

   auto queue = std::make_unique<SPSCRing<FeedMsg, QUEUE_CAPACITY>>();
   std::atomic<bool>     stop{false};
   std::atomic<uint64_t> produced{0};
   std::atomic<uint64_t> consumed{0};

   const auto t0 = std::chrono::steady_clock::now();

   std::thread t_feed(feed_thread,  std::ref(*queue), std::ref(stop), std::ref(produced));
   std::thread t_match(match_thread, std::ref(*queue), std::ref(stop), std::ref(consumed));

   std::this_thread::sleep_for(std::chrono::seconds(seconds));
   stop.store(true, std::memory_order_relaxed);

   t_feed.join();
   t_match.join();

   const auto t1 = std::chrono::steady_clock::now();
   const double elapsed_s =
       std::chrono::duration<double>(t1 - t0).count();

   const uint64_t p = produced.load();
   const uint64_t c = consumed.load();

   std::cout << "elapsed:     " << elapsed_s << " s\n";
   std::cout << "produced:    " << p << " messages\n";
   std::cout << "consumed:    " << c << " messages\n";
   std::cout << "throughput:  " << static_cast<uint64_t>(c / elapsed_s) << " msgs/sec\n";
   std::cout << "per-message: " << (elapsed_s * 1e9 / static_cast<double>(c)) << " ns\n";
   return 0;
}

