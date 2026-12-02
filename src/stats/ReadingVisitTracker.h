#pragma once

#include "ReadingVisit.h"

namespace readingStats {

enum class PageNavigation : uint8_t { None, Manual, Automatic, Unresolved, Jump };

struct VisitPage {
  // XTC uses chapter zero. EPUB pages are numbered within their spine item.
  uint32_t chapter;
  uint32_t page;

  bool operator==(const VisitPage&) const = default;
};

class ReadingVisitTracker {
  ReadingVisit visit;
  VisitPage visiblePage{};
  uint64_t openedAtUs = 0;
  uint64_t visibleSinceUs = 0;
  uint64_t visiblePageUs = 0;
  uint64_t foregroundUs = 0;
  uint64_t forwardUs = 0;
  uint64_t manualForwardUs = 0;
  uint64_t automaticForwardUs = 0;
  PageNavigation pending = PageNavigation::None;
  bool open = false;
  bool visible = false;

  void recordNavigation(VisitPage destination);

 public:
  bool active() const { return open; }
  void present(uint64_t nowUs, VisitPage position, uint16_t progressBp, uint64_t utcSeconds = 0);
  void pause(uint64_t nowUs, ReadingVisitPageEnd reason);
  void navigate(uint64_t nowUs, PageNavigation navigation);
  void showBookEnd(uint64_t nowUs);
  // Returns true once for each positively observed visit and leaves its closed record in result.
  bool close(uint64_t nowUs, uint64_t utcSeconds, ReadingVisitEnd reason, ReadingVisit& result);
};

}  // namespace readingStats
