#pragma once

// Lock-free single-producer single-consumer ring buffer.

#include <atomic>
#include <cstddef>
#include <new>          // std::hardware_destructive_interference_size

namespace ob {

template <typename T, std::size_t N>
class SPSCRing {
   static_assert((N & (N - 1)) == 0, "N must be a power of two (for fast modulo via bitwise AND)");
   static constexpr std::size_t CL = std::hardware_destructive_interference_size;

   // Producer-side cache line. Producer reads/writes both members; consumer
   // only reads pushCursor_ (rarely, on its slow path).
   alignas(CL) std::atomic<std::size_t> pushCursor_{0};
               std::size_t              cachedPopCursor_{0};

   // Consumer-side cache line.
   alignas(CL) std::atomic<std::size_t> popCursor_{0};
               std::size_t              cachedPushCursor_{0};

   // The ring storage on its own cache-line-aligned region.
   alignas(CL) T ring_[N];

public:
   bool try_push(const T& item) noexcept {
       const auto pushCursor = pushCursor_.load(std::memory_order_relaxed);
       if (pushCursor - cachedPopCursor_ == N) {                       // looks full
           cachedPopCursor_ = popCursor_.load(std::memory_order_acquire);
           if (pushCursor - cachedPopCursor_ == N) return false;       // truly full
       }
       ring_[pushCursor & (N - 1)] = item;
       pushCursor_.store(pushCursor + 1, std::memory_order_release);
       return true;
   }

   bool try_pop(T& out) noexcept {
       const auto popCursor = popCursor_.load(std::memory_order_relaxed);
       if (popCursor == cachedPushCursor_) {                           // looks empty
           cachedPushCursor_ = pushCursor_.load(std::memory_order_acquire);
           if (popCursor == cachedPushCursor_) return false;           // truly empty
       }
       out = ring_[popCursor & (N - 1)];
       popCursor_.store(popCursor + 1, std::memory_order_release);
       return true;
   }
};

} // namespace ob

