cmake_minimum_required(VERSION 3.20)

project(lle
  VERSION 0.1.0
  DESCRIPTION "Low-latency NASDAQ ITCH market data engine and market-making backtester"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LLE_BUILD_TESTS  "Build unit tests"                         ON)
option(LLE_BUILD_BENCH  "Build benchmarks"                         ON)
option(LLE_BUILD_APPS   "Build feed handler, replay and tools"     ON)
option(LLE_BUILD_PYTHON "Build pybind11 Python module"             OFF)
option(LLE_WITH_DPDK    "Build the DPDK receive path (Linux only)" OFF)
option(LLE_NATIVE       "Compile with -march=native / -mcpu=native" ON)
option(LLE_LTO          "Enable link-time optimization"            OFF)
option(LLE_PROFILE_FRAMES "Do not force-inline the hot path (flame graphs only)" OFF)
set(LLE_SANITIZE "" CACHE STRING "Sanitizers to enable, e.g. address,undefined (empty = off)")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerFlags)
include(Dependencies)

find_package(Threads REQUIRED)

add_library(lle
  cpp/src/core/affinity.cpp
  cpp/src/net/pcap.cpp
  cpp/src/net/udp_receiver.cpp
  cpp/src/itch/file_source.cpp
  cpp/src/gen/itch_generator.cpp
  cpp/src/backtest/risk.cpp
  cpp/src/backtest/sim_exchange.cpp
  cpp/src/backtest/backtester.cpp
  cpp/src/backtest/market_maker.cpp
)
add_library(lle::lle ALIAS lle)
target_include_directories(lle PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cpp/include>)
target_link_libraries(lle PUBLIC Threads::Threads lle_compile_options)
set_target_properties(lle PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(LLE_WITH_DPDK)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "LLE_WITH_DPDK requires Linux")
  endif()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(DPDK REQUIRED IMPORTED_TARGET libdpdk)
  target_sources(lle PRIVATE cpp/src/net/dpdk_receiver.cpp)
  target_link_libraries(lle PUBLIC PkgConfig::DPDK)
  target_compile_definitions(lle PUBLIC LLE_HAS_DPDK=1)
endif()

if(LLE_BUILD_APPS)
  add_subdirectory(cpp/src/apps)
  add_subdirectory(tools)
endif()

if(LLE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(LLE_BUILD_BENCH)
  add_subdirectory(bench)
endif()

if(LLE_BUILD_PYTHON)
  add_subdirectory(python)
endif()
