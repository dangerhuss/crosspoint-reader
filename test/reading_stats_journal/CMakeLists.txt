add_executable(ReadingStatsJournalTest
  ReadingStatsJournalTest.cpp
  ${REPO_ROOT}/src/stats/ReadingStats.cpp
)
target_include_directories(ReadingStatsJournalTest PRIVATE
  stubs
  ${REPO_ROOT}/src/stats
  ${REPO_ROOT}/lib/DeviceSecret
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/TrustedTime
)
target_link_libraries(ReadingStatsJournalTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ReadingStatsJournalTest)
