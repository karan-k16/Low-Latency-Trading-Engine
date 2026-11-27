add_executable(lle_tests
  test_core.cpp
  test_itch.cpp
  test_mold.cpp
  test_book.cpp
  test_backtest.cpp
  test_feed.cpp
)
target_link_libraries(lle_tests PRIVATE lle::lle GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(lle_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 120)
