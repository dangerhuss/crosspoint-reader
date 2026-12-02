#include <Arduino.h>
#include <ArduinoJson.h>
#include <KOReaderCredentialStore.h>
#include <Logging.h>
#include <Memory.h>
#include <ReaderEgress.h>
#include <ReaderTunnel.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <mbedtls/platform_util.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "ReadingStats.h"
#include "ReadingStatsInternal.h"
#include "network/WifiPowerSaveGuard.h"

namespace readingStats {
namespace {
using namespace internal;

constexpr char ENDPOINT[] = "https://crusty.dangerhuss.com/reading/v2/visits";
constexpr char PAIR_ENDPOINT[] = "https://crusty.dangerhuss.com/reading/v2/pair";
constexpr uint32_t MANUAL_BUDGET_MS = 15000;
constexpr uint32_t OPPORTUNITY_BUDGET_MS = 5000;
constexpr uint32_t REQUEST_TIMEOUT_MS = 4500;
constexpr uint32_t MAX_UPLOAD_RECORDS = 4;

std::mutex deliveryLock;

struct Transfer {
  char body[768] = {};
  char response[128] = {};
  char authorization[sizeof("Bearer ") + sizeof(Enrollment::token)] = {};

  ~Transfer() { clearAuthorization(); }
  void clearAuthorization() { mbedtls_platform_zeroize(authorization, sizeof(authorization)); }
};

struct ReplyInput {
  std::string_view remaining;

  int read() {
    if (remaining.empty()) return -1;
    const auto byte = static_cast<unsigned char>(remaining.front());
    remaining.remove_prefix(1);
    return byte;
  }

  size_t readBytes(char* out, const size_t length) {
    const size_t count = std::min(length, remaining.size());
    if (count) memcpy(out, remaining.data(), count);
    remaining.remove_prefix(count);
    return count;
  }
};

size_t serializeVisit(const Record& row, char* out, const size_t capacity, char (&id)[33]) {
  char origin[33];
  char consent[33];
  formatId(row.origin, origin);
  formatId(row.id, id);
  formatId(row.consent, consent);
  int length =
      snprintf(out, capacity,
               "{\"schema\":2,\"origin\":\"%s\",\"record_id\":\"%s\",\"consent_generation\":\"%s\","
               "\"start_unix_s\":%llu,\"end_unix_s\":%llu,\"start_clock\":%u,\"end_clock\":%u,"
               "\"open_ms\":%lu,\"foreground_ms\":%lu,\"credited_ms\":%lu,\"manual_credited_ms\":%lu,"
               "\"automatic_credited_ms\":%lu,\"final_page_ms\":%lu,\"manual_forward\":%u,\"manual_backward\":%u,"
               "\"automatic_forward\":%u,\"unresolved_forward\":%u,\"unresolved_backward\":%u,\"jumps\":%u,"
               "\"start_bp\":%u,\"end_bp\":%u,\"furthest_bp\":%u,\"end_reason\":%u,\"final_page_end\":%u,"
               "\"lost_records\":%lu",
               origin, id, consent, static_cast<unsigned long long>(row.start),
               static_cast<unsigned long long>(row.end), static_cast<unsigned>(row.start != 0),
               static_cast<unsigned>(row.end != 0), static_cast<unsigned long>(row.openMs),
               static_cast<unsigned long>(row.foregroundMs), static_cast<unsigned long>(row.creditedMs),
               static_cast<unsigned long>(row.manualCreditedMs), static_cast<unsigned long>(row.automaticCreditedMs),
               static_cast<unsigned long>(row.finalPageMs), static_cast<unsigned>(row.manualForward),
               static_cast<unsigned>(row.manualBackward), static_cast<unsigned>(row.automaticForward),
               static_cast<unsigned>(row.unresolvedForward), static_cast<unsigned>(row.unresolvedBackward),
               static_cast<unsigned>(row.jumps), static_cast<unsigned>(row.startBp), static_cast<unsigned>(row.endBp),
               static_cast<unsigned>(row.furthestBp), static_cast<unsigned>(row.endReason),
               static_cast<unsigned>(row.finalPageEnd), static_cast<unsigned long>(row.lostRecords));
  if (length < 0 || static_cast<size_t>(length) >= capacity) return 0;
  if (row.bookId) {
    const int extra =
        snprintf(out + length, capacity - length, ",\"book_id\":%lu}", static_cast<unsigned long>(row.bookId));
    if (extra < 0 || static_cast<size_t>(extra) >= capacity - length) return 0;
    return length + extra;
  }
  if (static_cast<size_t>(length + 1) >= capacity) return 0;
  out[length++] = '}';
  out[length] = '\0';
  return length;
}

void addAccessHeaders(freeink::SecureHttpClient& http) {
  // Only reuse the Cloudflare Access pair already scoped to this HTTPS origin.
  // The native progress account, passwords and other custom headers are separate.
  const auto url = KOREADER_STORE.getBaseUrl();
  const auto host = readerEgress::allowedUrlHost(url);
  if (host.empty() || !readerEgress::equalsIgnoreCase(host, readerEgress::allowedUrlHost(ENDPOINT))) return;
  const HttpHeader* clientId = nullptr;
  const HttpHeader* clientSecret = nullptr;
  for (const auto& header : KOREADER_STORE.getCustomHeaders()) {
    if (header.value.empty() || header.value.size() > 512 || !readerEgress::isHeaderValue(header.value)) continue;
    if (readerEgress::equalsIgnoreCase(header.name, "CF-Access-Client-Id")) clientId = &header;
    if (readerEgress::equalsIgnoreCase(header.name, "CF-Access-Client-Secret")) clientSecret = &header;
  }
  if (clientId && clientSecret) {
    http.addHeader("CF-Access-Client-Id", clientId->value);
    http.addHeader("CF-Access-Client-Secret", clientSecret->value);
  }
}

UploadResult sendVisit(freeink::SecureHttpClient& http, Transfer& transfer, const Record& row,
                       const std::function<bool()>& shouldAbort, RemoteDisposition& disposition) {
  char id[33];
  const size_t length = serializeVisit(row, transfer.body, sizeof(transfer.body), id);
  if (!length || !http.begin(ENDPOINT)) return UploadResult::StorageError;
  if (!http.connect(shouldAbort)) return shouldAbort() ? UploadResult::Cancelled : UploadResult::Retry;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", transfer.authorization);
  transfer.clearAuthorization();
  addAccessHeaders(http);

  size_t responseLength = 0;
  const int code = http.sendRequest(
      "POST", reinterpret_cast<const uint8_t*>(transfer.body), length,
      [&](const uint8_t* data, const size_t size) {
        const int status = http.getStatus();
        if (status != 200 && status != 201 && status != 409 && status != 422) return false;
        if (size >= sizeof(transfer.response) - responseLength) return false;
        memcpy(transfer.response + responseLength, data, size);
        responseLength += size;
        return true;
      },
      shouldAbort);

  if (http.aborted()) return UploadResult::Cancelled;
  if (http.responseComplete() && responseLength) {
    ReplyInput input{{transfer.response, responseLength}};
    JsonDocument ack;
    if (!deserializeJson(ack, input, DeserializationOption::NestingLimit(2)) &&
        input.remaining.find_first_not_of(" \t\r\n") == std::string_view::npos) {
      const JsonString observedId = ack["record_id"].as<JsonString>();
      const JsonString reportedDisposition = ack["disposition"].as<JsonString>();
      if (!observedId.isNull()) {
        const std::string_view reason = reportedDisposition.isNull()
                                            ? std::string_view{}
                                            : std::string_view(reportedDisposition.c_str(), reportedDisposition.size());
        disposition = classifyRemoteReply(code, id, {observedId.c_str(), observedId.size()}, reason);
      }
    }
  }
  if (disposition == RemoteDisposition::Accepted) return UploadResult::Uploaded;
  if (code == 401 || code == 403 || code == 409 || code == 422) return UploadResult::Rejected;
  return UploadResult::Retry;
}

UploadResult upload(const std::function<bool()>& cancel, const uint32_t maxRecords, const uint32_t budgetMs) {
  if (WiFi.status() != WL_CONNECTED) return UploadResult::Offline;
  std::unique_lock<std::mutex> delivery(deliveryLock, std::try_to_lock);
  if (!delivery.owns_lock()) return UploadResult::Retry;
  if (readerTunnel::classifyUrl(ENDPOINT) != readerTunnel::Transport::READER_TUNNEL) return UploadResult::Retry;

  const uint32_t started = millis();
  const auto shouldAbort = [&] {
    return millis() - started >= budgetMs || WiFi.status() != WL_CONNECTED || (cancel && cancel());
  };
  if (shouldAbort()) return UploadResult::Cancelled;

  Record row;
  Enrollment enrollment;
  UploadResult pending = nextPending(row, enrollment);
  if (pending != UploadResult::Uploaded) return pending;

  const auto transfer = makeUniqueNoThrow<Transfer>();
  if (!transfer) {
    LOG_ERR("RVS", "Out of memory for a %u-byte visit upload", static_cast<unsigned>(sizeof(Transfer)));
    return UploadResult::Retry;
  }
  WifiPowerSaveGuard powerSave;
  freeink::SecureHttpClient http;
  http.setUserAgent("CrossPoint");
  for (uint32_t sent = 0; sent < maxRecords; ++sent) {
    if (sent) pending = nextPending(row, enrollment);
    if (pending == UploadResult::NothingPending) return UploadResult::Uploaded;
    if (pending != UploadResult::Uploaded) return pending;
    if (shouldAbort()) return UploadResult::Cancelled;
    const uint32_t elapsed = millis() - started;
    if (elapsed >= budgetMs) return UploadResult::Cancelled;
    http.setTimeout(std::min(REQUEST_TIMEOUT_MS, budgetMs - elapsed));
    snprintf(transfer->authorization, sizeof(transfer->authorization), "Bearer %s", enrollment.token);
    enrollment.clearToken();
    auto disposition = RemoteDisposition::Unknown;
    const auto result = sendVisit(http, *transfer, row, shouldAbort, disposition);
    if (disposition != RemoteDisposition::Unknown && !retire(row, disposition, trustedtime::observedNow())) {
      return UploadResult::StorageError;
    }
    if (result != UploadResult::Uploaded) return result;
  }
  return UploadResult::Uploaded;
}
}  // namespace

PairingResult pairUpload(const Status& expected, const std::function<bool()>& cancel) {
  if (WiFi.status() != WL_CONNECTED) return PairingResult::Retry;
  std::unique_lock<std::mutex> delivery(deliveryLock, std::try_to_lock);
  if (!delivery.owns_lock()) return PairingResult::Retry;
  if (readerTunnel::classifyUrl(PAIR_ENDPOINT) != readerTunnel::Transport::READER_TUNNEL) {
    return PairingResult::Retry;
  }
  const uint32_t started = millis();
  const auto remainingBudget = [&]() -> uint32_t {
    const uint32_t elapsed = millis() - started;
    return elapsed < MANUAL_BUDGET_MS ? MANUAL_BUDGET_MS - elapsed : 0;
  };
  const auto shouldAbort = [&] {
    return remainingBudget() == 0 || WiFi.status() != WL_CONNECTED || (cancel && cancel());
  };
  if (shouldAbort()) return PairingResult::Cancelled;

  PairingRequest request;
  const bool prepared = preparePairing(expected, request, shouldAbort);
  if (shouldAbort()) return PairingResult::Cancelled;
  if (!prepared) return PairingResult::Unavailable;

  // The three identity fields at the front of the request are the exact expected ACK body.
  char body[224];
  const int ackLength =
      snprintf(body, sizeof(body), "origin=%s\ncard=%s\nconsent=%s\n", request.origin, request.card, request.consent);
  if (ackLength <= 0 || static_cast<size_t>(ackLength) >= sizeof(body)) return PairingResult::StorageError;
  const int extra = snprintf(body + ackLength, sizeof(body) - ackLength, "token_sha256=%s\n", request.tokenHash);
  if (extra <= 0 || static_cast<size_t>(extra) >= sizeof(body) - ackLength) return PairingResult::StorageError;

  WifiPowerSaveGuard powerSave;
  freeink::SecureHttpClient http;
  http.setUserAgent("CrossPoint");
  if (!http.begin(PAIR_ENDPOINT)) return PairingResult::Retry;
  const auto connectBudget = remainingBudget();
  if (!connectBudget || shouldAbort()) return PairingResult::Cancelled;
  http.setTimeout(std::min(REQUEST_TIMEOUT_MS, connectBudget));
  if (!http.connect(shouldAbort)) return shouldAbort() ? PairingResult::Cancelled : PairingResult::Retry;
  http.addHeader("Content-Type", "text/plain");
  addAccessHeaders(http);
  const auto sendBudget = remainingBudget();
  if (!sendBudget || shouldAbort()) return PairingResult::Cancelled;
  http.setTimeout(std::min(REQUEST_TIMEOUT_MS, sendBudget));

  size_t received = 0;
  const int code = http.sendRequest(
      "POST", reinterpret_cast<const uint8_t*>(body), ackLength + extra,
      [&](const uint8_t* data, const size_t size) {
        const int status = http.getStatus();
        if (status != 200 && status != 201 && status != 422) return false;
        if (size > static_cast<size_t>(ackLength) - received || memcmp(data, body + received, size)) return false;
        received += size;
        return true;
      },
      shouldAbort);

  if (http.aborted()) return PairingResult::Cancelled;
  if (code == 403) return PairingResult::NeedsApproval;
  if (code == 409) return PairingResult::Conflict;
  if ((code != 200 && code != 201 && code != 422) || !http.responseComplete() ||
      received != static_cast<size_t>(ackLength)) {
    return PairingResult::Retry;
  }
  http.end();
  return finishPairing(request, code == 422 ? PairingReply::Retired : PairingReply::Accepted);
}

UploadResult uploadPending(const std::function<bool()>& shouldAbort) {
  return upload(shouldAbort, MAX_UPLOAD_RECORDS, MANUAL_BUDGET_MS);
}

void uploadOnlineOpportunity(const std::function<bool()>& shouldAbort) {
  upload(shouldAbort, 1, OPPORTUNITY_BUDGET_MS);
}

void uploadBeforeSleep() { upload({}, MAX_UPLOAD_RECORDS, OPPORTUNITY_BUDGET_MS); }

}  // namespace readingStats
