cmake_minimum_required(VERSION 3.16)
project(affinity_bench CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  message(FATAL_ERROR "This bench needs x86-64 Linux: it uses sched_setaffinity, rdtsc and generated x86 code.")
endif()

find_package(Threads REQUIRED)
add_executable(affinity-bench
  src/main.cpp src/cache.cpp src/pingpong.cpp src/migrate.cpp src/noise.cpp src/thermal.cpp)
target_compile_options(affinity-bench PRIVATE -Wall -Wextra)
target_link_libraries(affinity-bench PRIVATE Threads::Threads)

enable_testing()
add_test(NAME selftest COMMAND affinity-bench selftest)
