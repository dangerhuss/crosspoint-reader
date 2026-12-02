#pragma once

#include <cstdint>

namespace readingStats {

constexpr uint16_t UNKNOWN_PROGRESS_BP = UINT16_MAX;

enum class ReadingVisitClock : uint8_t { Unknown = 0, Trusted = 1 };
enum class ReadingVisitPageEnd : uint8_t { VisitClosed = 0, Overlay = 1, Navigation = 2, NonContent = 3 };
enum class ReadingVisitEnd : uint8_t { Exit = 0, Sleep = 1, BookSwitch = 2, Sync = 3, Restart = 4 };

struct ReadingVisit {
  uint64_t startUnixSeconds = 0;
  uint64_t endUnixSeconds = 0;
  uint32_t openTimeMs = 0;
  uint32_t foregroundTimeMs = 0;
  uint32_t creditedForwardMs = 0;
  uint32_t manualForwardCreditedMs = 0;
  uint32_t automaticForwardCreditedMs = 0;
  uint32_t finalPageForegroundMs = 0;
  uint16_t manualForwardTurns = 0;
  uint16_t manualBackwardTurns = 0;
  uint16_t automaticForwardTurns = 0;
  uint16_t unresolvedForwardTurns = 0;
  uint16_t unresolvedBackwardTurns = 0;
  uint16_t jumps = 0;
  uint16_t startProgressBp = UNKNOWN_PROGRESS_BP;
  uint16_t endProgressBp = UNKNOWN_PROGRESS_BP;
  uint16_t furthestProgressBp = UNKNOWN_PROGRESS_BP;
  ReadingVisitClock startClock = ReadingVisitClock::Unknown;
  ReadingVisitClock endClock = ReadingVisitClock::Unknown;
  ReadingVisitEnd endReason = ReadingVisitEnd::Exit;
  ReadingVisitPageEnd finalPageEnd = ReadingVisitPageEnd::VisitClosed;
};

}  // namespace readingStats
