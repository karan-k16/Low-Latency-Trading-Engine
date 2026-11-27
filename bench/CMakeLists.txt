add_executable(lle_bench bench_micro.cpp)
target_link_libraries(lle_bench PRIVATE lle::lle benchmark::benchmark)

add_executable(e2e_latency e2e_latency.cpp)
target_link_libraries(e2e_latency PRIVATE lle::lle)
target_include_directories(e2e_latency PRIVATE ${PROJECT_SOURCE_DIR}/cpp/src/apps)
