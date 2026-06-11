add_executable(bench_orderbook
   bench_orderbook.cpp
)

target_link_libraries(bench_orderbook
   PRIVATE
       orderbook
       benchmark::benchmark
)

# Always optimize benchmark binary regardless of top-level build type
target_compile_options(bench_orderbook PRIVATE -O3 -DNDEBUG)

