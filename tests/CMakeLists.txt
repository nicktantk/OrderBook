add_executable(test_orderbook
   test_orderbook.cpp
)

target_link_libraries(test_orderbook
   PRIVATE
       orderbook
       doctest::doctest
)

# Register each TEST_CASE individually with CTest so failures are visible
# at per-case granularity (not just one all-or-nothing binary result).
include(${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake)
doctest_discover_tests(test_orderbook)

