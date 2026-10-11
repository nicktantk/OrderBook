find_package(Threads REQUIRED)

# Optimization comes from the Release config (-O3 -DNDEBUG on GCC/Clang,
# /O2 /DNDEBUG on MSVC). Hardcoding -O3 here would be ignored by MSVC.

# Per-operation latency of each book implementation, plus one SPSC-fed variant.
add_executable(bench_orderbook
   bench_orderbook.cpp
)

target_link_libraries(bench_orderbook
   PRIVATE
       orderbook
       benchmark::benchmark
       Threads::Threads
)
