#include <gtest/gtest.h>

#include "ReadingVisitTracker.h"

namespace {

using namespace readingStats;

constexpr uint64_t SECOND = 1000000;
constexpr uint64_t UTC = 1796000000;
constexpr VisitPage PAGE_ONE{1, 1};
constexpr VisitPage PAGE_TWO{1, 2};
constexpr VisitPage PAGE_THREE{1, 3};

TEST(ReadingVisitTracker, CapturesShortAndStationaryVisitsAtTheStrictThreshold) {
  for (const uint32_t durationMs : {6000u, 9999u, 10000u, 10001u, 25000u}) {
    ReadingVisitTracker tracker;
    tracker.present(501, PAGE_ONE, 1000, UTC);
    ReadingVisit visit;
    ASSERT_TRUE(tracker.close(501 + durationMs * 1000u, UTC + durationMs / 1000u, ReadingVisitEnd::Sleep, visit));
    EXPECT_EQ(visit.openTimeMs, durationMs);
    EXPECT_EQ(visit.foregroundTimeMs, durationMs);
    EXPECT_EQ(visit.finalPageForegroundMs, durationMs);
    EXPECT_EQ(visit.creditedForwardMs, 0u);
    EXPECT_EQ(visit.manualForwardTurns + visit.manualBackwardTurns + visit.automaticForwardTurns, 0);
    EXPECT_EQ(visit.jumps, 0u);
    EXPECT_EQ(visit.endReason, ReadingVisitEnd::Sleep);
    EXPECT_EQ(visit.finalPageEnd, ReadingVisitPageEnd::VisitClosed);
    EXPECT_FALSE(tracker.close(30 * SECOND, UTC + 30, ReadingVisitEnd::Exit, visit));
  }
}

TEST(ReadingVisitTracker, PositiveSubmillisecondVisitsSurviveAndRoundingFollowsDuration) {
  ReadingVisitTracker tracker;
  ReadingVisit visit;
  tracker.present(999, PAGE_ONE, 1000);
  ASSERT_TRUE(tracker.close(1000, 0, ReadingVisitEnd::Exit, visit));
  EXPECT_EQ(visit.openTimeMs, 1u);
  EXPECT_EQ(visit.foregroundTimeMs, 1u);
  tracker.present(1000999, PAGE_ONE, 1000);
  ASSERT_TRUE(tracker.close(11000998, 0, ReadingVisitEnd::Exit, visit));
  EXPECT_EQ(visit.openTimeMs, 9999u);
}

TEST(ReadingVisitTracker, ExcludesOverlayAndRenderTimeAndResumesSamePageAcrossReflow) {
  ReadingVisitTracker tracker;
  ReadingVisit visit;
  tracker.present(0, PAGE_ONE, 1000, UTC);
  tracker.present(SECOND, PAGE_ONE, 1000);
  tracker.pause(3 * SECOND, ReadingVisitPageEnd::Overlay);
  tracker.present(63 * SECOND, PAGE_TWO, 1000);
  tracker.navigate(66 * SECOND, PageNavigation::Manual);
  tracker.present(67 * SECOND, PAGE_THREE, 1100);
  ASSERT_TRUE(tracker.close(69 * SECOND, UTC + 69, ReadingVisitEnd::Sleep, visit));
  EXPECT_EQ(visit.openTimeMs, 69000u);
  EXPECT_EQ(visit.foregroundTimeMs, 8000u);
  EXPECT_EQ(visit.creditedForwardMs, 6000u);
  EXPECT_EQ(visit.manualForwardCreditedMs, 6000u);
  EXPECT_EQ(visit.finalPageForegroundMs, 2000u);
  EXPECT_EQ(visit.manualForwardTurns, 1u);
}

TEST(ReadingVisitTracker, MeasuresConfirmedTurnDirectionsCausesAndJumpSeparately) {
  ReadingVisitTracker tracker;
  ReadingVisit visit;
  tracker.present(SECOND, PAGE_ONE, 1000);
  tracker.navigate(3 * SECOND, PageNavigation::Automatic);
  tracker.present(3 * SECOND, PAGE_TWO, 1200);
  tracker.navigate(4 * SECOND, PageNavigation::Manual);
  tracker.present(4 * SECOND, PAGE_ONE, 1000);
  tracker.navigate(5 * SECOND, PageNavigation::Manual);
  tracker.navigate(5 * SECOND, PageNavigation::Automatic);
  tracker.present(5 * SECOND, PAGE_THREE, 1900);
  tracker.navigate(6 * SECOND, PageNavigation::Jump);
  tracker.present(6 * SECOND, PAGE_TWO, 1200);
  ASSERT_TRUE(tracker.close(7 * SECOND, UTC, ReadingVisitEnd::BookSwitch, visit));
  EXPECT_EQ(visit.creditedForwardMs, 3000u);
  EXPECT_EQ(visit.automaticForwardCreditedMs, 2000u);
  EXPECT_EQ(visit.manualForwardCreditedMs, 0u);
  EXPECT_EQ(visit.automaticForwardTurns, 1u);
  EXPECT_EQ(visit.manualBackwardTurns, 1u);
  EXPECT_EQ(visit.manualForwardTurns, 0u);
  EXPECT_EQ(visit.unresolvedForwardTurns, 1u);
  EXPECT_EQ(visit.jumps, 1u);
  EXPECT_EQ(visit.startProgressBp, 1000u);
  EXPECT_EQ(visit.endProgressBp, 1200u);
  EXPECT_EQ(visit.furthestProgressBp, 1900u);
  EXPECT_EQ(visit.startClock, ReadingVisitClock::Unknown);
  EXPECT_EQ(visit.endClock, ReadingVisitClock::Trusted);
}

TEST(ReadingVisitTracker, OpeningErrorsAndFailedTurnsDoNotInventObservations) {
  ReadingVisitTracker tracker;
  ReadingVisit visit;
  tracker.pause(SECOND, ReadingVisitPageEnd::NonContent);
  ASSERT_FALSE(tracker.close(2 * SECOND, 0, ReadingVisitEnd::Exit, visit));
  tracker.present(3 * SECOND, PAGE_ONE, 1000);
  tracker.navigate(6 * SECOND, PageNavigation::Manual);
  tracker.present(8 * SECOND, PAGE_ONE, 1000);
  tracker.pause(9 * SECOND, ReadingVisitPageEnd::Overlay);
  ASSERT_TRUE(tracker.close(10 * SECOND, 0, ReadingVisitEnd::Sleep, visit));
  EXPECT_EQ(visit.manualForwardTurns, 0u);
  EXPECT_EQ(visit.creditedForwardMs, 0u);
  EXPECT_EQ(visit.foregroundTimeMs, 4000u);
  EXPECT_EQ(visit.finalPageForegroundMs, 4000u);
  EXPECT_EQ(visit.finalPageEnd, ReadingVisitPageEnd::Overlay);
}

TEST(ReadingVisitTracker, EndSuggestionsCountAsNavigationAndDoNotBecomeBookTime) {
  ReadingVisitTracker tracker;
  ReadingVisit visit;
  tracker.present(0, PAGE_ONE, 9900);
  tracker.navigate(4 * SECOND, PageNavigation::Manual);
  tracker.showBookEnd(5 * SECOND);
  tracker.showBookEnd(6 * SECOND);
  ASSERT_TRUE(tracker.close(10 * SECOND, 0, ReadingVisitEnd::Exit, visit));
  EXPECT_EQ(visit.manualForwardTurns, 0u);
  EXPECT_EQ(visit.jumps, 1u);
  EXPECT_EQ(visit.creditedForwardMs, 0u);
  EXPECT_EQ(visit.foregroundTimeMs, 4000u);
  EXPECT_EQ(visit.finalPageEnd, ReadingVisitPageEnd::Navigation);
}

}  // namespace
