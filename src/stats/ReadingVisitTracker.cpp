#include "ReadingVisitTracker.h"

#include <algorithm>

namespace readingStats {
namespace {

uint32_t asMilliseconds(const uint64_t microseconds) {
  return static_cast<uint32_t>(std::min<uint64_t>(microseconds / 1000, UINT32_MAX));
}

uint32_t observedMilliseconds(const uint64_t microseconds) {
  return microseconds > 0 ? std::max<uint32_t>(1, asMilliseconds(microseconds)) : 0;
}

void count(uint16_t& total) {
  if (total < UINT16_MAX) ++total;
}

ReadingVisitClock clockQuality(const uint64_t utcSeconds) {
  return utcSeconds > 0 ? ReadingVisitClock::Trusted : ReadingVisitClock::Unknown;
}

}  // namespace

void ReadingVisitTracker::pause(const uint64_t nowUs, const ReadingVisitPageEnd reason) {
  if (!visible) return;
  const uint64_t interval = nowUs > visibleSinceUs ? nowUs - visibleSinceUs : 0;
  foregroundUs += interval;
  visiblePageUs += interval;
  visible = false;
  visit.finalPageEnd = reason;
}

void ReadingVisitTracker::navigate(const uint64_t nowUs, const PageNavigation navigation) {
  if (!open) return;
  pause(nowUs, ReadingVisitPageEnd::Navigation);
  if (pending == PageNavigation::None || navigation == PageNavigation::Jump) {
    pending = navigation;
  } else if (pending != PageNavigation::Jump) {
    // Several changes may land before a frame. Their individual results were never presented.
    pending = PageNavigation::Unresolved;
  }
}

void ReadingVisitTracker::recordNavigation(const VisitPage destination) {
  const bool forward = destination.chapter > visiblePage.chapter ||
                       (destination.chapter == visiblePage.chapter && destination.page > visiblePage.page);
  switch (pending) {
    case PageNavigation::None:
      break;
    case PageNavigation::Manual:
      count(forward ? visit.manualForwardTurns : visit.manualBackwardTurns);
      if (forward) manualForwardUs += visiblePageUs;
      break;
    case PageNavigation::Automatic:
      count(forward ? visit.automaticForwardTurns : visit.unresolvedBackwardTurns);
      if (forward) automaticForwardUs += visiblePageUs;
      break;
    case PageNavigation::Unresolved:
      count(forward ? visit.unresolvedForwardTurns : visit.unresolvedBackwardTurns);
      break;
    case PageNavigation::Jump:
      count(visit.jumps);
      break;
  }
  if (forward && pending != PageNavigation::None && pending != PageNavigation::Jump) {
    forwardUs += visiblePageUs;
  }
}

void ReadingVisitTracker::present(const uint64_t nowUs, const VisitPage position, const uint16_t progressBp,
                                  const uint64_t utcSeconds) {
  if (!open) {
    visit = {};
    foregroundUs = 0;
    visiblePageUs = 0;
    forwardUs = 0;
    manualForwardUs = 0;
    automaticForwardUs = 0;
    open = true;
    openedAtUs = nowUs;
    visit.startUnixSeconds = utcSeconds;
    visit.startClock = clockQuality(utcSeconds);
    visit.startProgressBp = progressBp;
  } else if (position != visiblePage && pending != PageNavigation::None) {
    pause(nowUs, ReadingVisitPageEnd::Navigation);
    recordNavigation(position);
    visiblePageUs = 0;
  }
  // A changed layout without a navigation action is the same reading position.
  visiblePage = position;
  pending = PageNavigation::None;
  if (!visible) {
    visibleSinceUs = nowUs;
    visible = true;
  }
  visit.endProgressBp = progressBp;
  if (progressBp != UNKNOWN_PROGRESS_BP &&
      (visit.furthestProgressBp == UNKNOWN_PROGRESS_BP || progressBp > visit.furthestProgressBp)) {
    visit.furthestProgressBp = progressBp;
  }
}

void ReadingVisitTracker::showBookEnd(const uint64_t nowUs) {
  pause(nowUs, ReadingVisitPageEnd::NonContent);
  // The suggestion screen is a navigation result, outside ordinary book-page turns.
  if (pending != PageNavigation::None) count(visit.jumps);
  pending = PageNavigation::None;
}

bool ReadingVisitTracker::close(const uint64_t nowUs, const uint64_t utcSeconds, const ReadingVisitEnd reason,
                                ReadingVisit& result) {
  if (!open || nowUs < openedAtUs) return false;
  pause(nowUs, ReadingVisitPageEnd::VisitClosed);
  visit.openTimeMs = observedMilliseconds(nowUs - openedAtUs);
  visit.foregroundTimeMs = observedMilliseconds(foregroundUs);
  visit.creditedForwardMs = asMilliseconds(forwardUs);
  visit.manualForwardCreditedMs = std::min(asMilliseconds(manualForwardUs), visit.creditedForwardMs);
  visit.automaticForwardCreditedMs =
      std::min(asMilliseconds(automaticForwardUs), visit.creditedForwardMs - visit.manualForwardCreditedMs);
  visit.finalPageForegroundMs =
      std::min(asMilliseconds(visiblePageUs), visit.foregroundTimeMs - visit.creditedForwardMs);
  visit.endUnixSeconds = utcSeconds;
  visit.endClock = clockQuality(utcSeconds);
  visit.endReason = reason;
  result = visit;
  open = false;
  visiblePageUs = 0;
  pending = PageNavigation::None;
  return true;
}

}  // namespace readingStats
