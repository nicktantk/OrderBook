add_executable(example_feed_integration
   feed_integration.cpp
)

target_link_libraries(example_feed_integration
   PRIVATE
       orderbook
)

# Examples are about deployment patterns - always optimize so reported
# throughput numbers are meaningful.
target_compile_options(example_feed_integration PRIVATE -O3 -DNDEBUG)

# Threading
find_package(Threads REQUIRED)
target_link_libraries(example_feed_integration PRIVATE Threads::Threads)

