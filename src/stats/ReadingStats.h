#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "ReadingVisit.h"

namespace readingStats {

bool captureEnabled();
bool setCaptureEnabled(bool enabled);
bool appendVisit(const ReadingVisit& visit, const std::string& bookPath);

enum class Period { Today, ThisWeek, ThisBook };

struct Totals {
  uint64_t creditedMs = 0;
  uint64_t foregroundMs = 0;
  uint32_t visits = 0;
  uint32_t shortVisits = 0;
  uint32_t lowCreditVisits = 0;
  uint32_t zeroTurnVisits = 0;
  uint32_t unknownTimeVisits = 0;
  uint32_t unavailableRecords = 0;
  bool clockAvailable = false;
};

enum class SummaryProgress { More, Done, Unavailable };

// A query uses the selected timezone at start and a fixed range of journal sequences.
// Call readSummaryPage once per activity-loop pass until Done or Unavailable.
class SummaryQuery {
 public:
  bool begin(Period period, const std::string& bookPath = {});
  SummaryProgress readSummaryPage();
  const Totals& totals() const { return result; }

 private:
  Period period = Period::Today;
  Totals result;
  uint64_t from = 0;
  uint64_t until = 0;
  uint32_t current = 0;
  uint32_t end = 0;
  uint8_t card[16] = {};
  uint8_t localBook[16] = {};
};

struct SleepSnapshot {
  uint64_t creditedMs = 0;
  uint32_t visits = 0;
  uint32_t shortVisits = 0;
  char date[11] = {};
};

// Reads only the journal checkpoint and any one recoverable append.
bool readSleepSnapshot(SleepSnapshot& out);

struct Status {
  bool captureEnabled = false;
  bool uploadEnrolled = false;
  bool storageAvailable = false;
  uint32_t pending = 0;
  uint32_t quarantined = 0;
  uint32_t lostRecords = 0;
  uint32_t expiredLocalRecords = 0;
  uint64_t oldestPendingUnixSeconds = 0;
  uint64_t lastAckUnixSeconds = 0;
  char origin[33] = {};
  char cardId[33] = {};
};

Status status();

// Check whether the active enrollment has a queued visit before starting Wi-Fi.
bool hasPendingUpload();

enum class PairingResult { Paired, Retired, Unavailable, Retry, NeedsApproval, Conflict, StorageError, Cancelled };

// Use the Setup status shown before Wi-Fi selection to bind the action to that reader and journal.
PairingResult pairUpload(const Status& expected, const std::function<bool()>& shouldAbort = {});

enum class UploadResult { Uploaded, NothingPending, NotEnrolled, Offline, Retry, Rejected, StorageError, Cancelled };

// All modes use an existing Wi-Fi station connection. Sleep has a short time
// budget like the clock-sync opportunity, but can send more than one visit.
UploadResult uploadPending(const std::function<bool()>& shouldAbort = {});
void uploadOnlineOpportunity(const std::function<bool()>& shouldAbort);
void uploadBeforeSleep();

}  // namespace readingStats
