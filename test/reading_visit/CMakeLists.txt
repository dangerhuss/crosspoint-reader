add_executable(ReadingVisitTrackerTest
  ReadingVisitTrackerTest.cpp
  ${REPO_ROOT}/src/stats/ReadingVisitTracker.cpp
)
target_include_directories(ReadingVisitTrackerTest PRIVATE ${REPO_ROOT}/src/stats)
target_link_libraries(ReadingVisitTrackerTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ReadingVisitTrackerTest)
