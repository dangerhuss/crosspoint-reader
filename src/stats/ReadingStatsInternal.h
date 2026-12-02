#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "ReadingStats.h"

namespace readingStats::internal {

using Id = std::array<uint8_t, 16>;

// Fields have a fixed on-card representation on the supported little-endian boards.
struct Record {
  uint64_t start;
  uint64_t end;
  Id origin;
  Id card;
  Id consent;
  Id id;
  Id localBook;
  uint32_t magic;
  uint32_t sequence;
  uint32_t openMs;
  uint32_t foregroundMs;
  uint32_t creditedMs;
  uint32_t manualCreditedMs;
  uint32_t automaticCreditedMs;
  uint32_t finalPageMs;
  uint32_t bookId;
  uint32_t lostRecords;
  uint32_t localDay;
  uint32_t timeZone;
  uint16_t manualForward;
  uint16_t manualBackward;
  uint16_t automaticForward;
  uint16_t unresolvedForward;
  uint16_t unresolvedBackward;
  uint16_t jumps;
  uint16_t startBp;
  uint16_t endBp;
  uint16_t furthestBp;
  uint8_t endReason;
  uint8_t finalPageEnd;
  uint32_t checksum;
};

struct Enrollment {
  Enrollment() = default;
  ~Enrollment();
  Enrollment(const Enrollment&) = delete;
  Enrollment& operator=(const Enrollment&) = delete;

  Id consent{};
  bool bookLinkage = false;
  char token[129] = {};

  void clearToken();
};

struct PairingRequest {
  char origin[33] = {};
  char card[33] = {};
  char consent[33] = {};
  char tokenHash[65] = {};
};

enum class PairingReply { Accepted, Retired };

bool preparePairing(const Status& expected, PairingRequest& request, const std::function<bool()>& shouldAbort = {});
PairingResult finishPairing(const PairingRequest& request, PairingReply reply);

enum class RemoteDisposition { Accepted, Quarantined, Unknown };

RemoteDisposition classifyRemoteReply(int status, std::string_view expectedId, std::string_view recordId,
                                      std::string_view disposition);
void formatId(const Id& id, char (&out)[33]);
UploadResult nextPending(Record& row, Enrollment& enrollment);
bool retire(const Record& row, RemoteDisposition disposition, uint64_t when);

}  // namespace readingStats::internal
