cmake_minimum_required(VERSION 3.15) # refuses to run on CMake older than 3.15
project(orderbook CXX) # names the project "orderbook" and declares it's C++ only

set(CMAKE_CXX_STANDARD 17) # compile everything as C++17
set(CMAKE_CXX_STANDARD_REQUIRED ON) # fail the build if the compiler can't do C++17
set(CMAKE_CXX_EXTENSIONS OFF) # use strict standard, not GNU extensions

# Default to Release if no build type given - benchmarks need optimization
if(NOT CMAKE_BUILD_TYPE)
   set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# This is the modern CMake way to declare a header-only library. tests and benchmarks alter link to orderbook adn automatically get the include path.
add_library(orderbook INTERFACE)
target_include_directories(orderbook INTERFACE
   ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
   target_compile_options(orderbook INTERFACE
       -Wall -Wextra -Wpedantic
   )
endif()

include(CTest) # pulls in CMake's built-in test runner module
enable_testing() # turns on test discovery for this project. Without this, add_test() calls woudl be ignored.

include(FetchContent) # CMake's built-in dependency-fetching module. FetchContent lets us declare third-party libraries by their gir URL, and CMake clones + build them as part of our build. No system package manager needed.

# CMake 4.x dropped support for cmake_minimum_required(VERSION < 3.5).
# Older releases of doctest and benchmark still ship with such legacy
# values, so we force a policy floor of 3.5 for fetched dependencies.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)

FetchContent_Declare(
   doctest
   GIT_REPOSITORY https://github.com/doctest/doctest.git
   GIT_TAG        v2.4.11
) # record the source location and version tag
FetchContent_MakeAvailable(doctest) # actually clone

FetchContent_Declare(
   benchmark
   GIT_REPOSITORY https://github.com/google/benchmark.git
   GIT_TAG        v1.8.3
) # record the source location and version tag
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(benchmark) # actually clone

# for each named directory, look for a CMakeLists.txt inside and process it.
add_subdirectory(tests)
add_subdirectory(benchmarks)
add_subdirectory(examples)

