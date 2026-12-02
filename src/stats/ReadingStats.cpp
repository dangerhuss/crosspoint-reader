#include "ReadingStats.h"

#include <DeviceSecret.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Preferences.h>
#include <TrustedTime.h>
#include <esp_random.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string_view>
#include <type_traits>

#include "ReadingStatsInternal.h"

namespace readingStats {
namespace {
using namespace internal;

constexpr char JOURNAL[] = "/.crosspoint/reading-visits.v2";
constexpr const char* STATE_FILES[] = {"/.crosspoint/reading-state0.v2", "/.crosspoint/reading-state1.v2"};
constexpr char ENROLLMENT[] = "/.crosspoint/reading-upload.conf";
// ProtectedPaths covers both siblings using the enrollment prefix.
constexpr char PAIRING[] = "/.crosspoint/reading-upload.conf.pair";
constexpr char PAIRING_TEMP[] = "/.crosspoint/reading-upload.conf.pair.tmp";
constexpr char PREFERENCES[] = "cpreadstats";
constexpr uint32_t CAPACITY = 1024;
constexpr uint32_t PHYSICAL_SLOTS = CAPACITY + 1;
constexpr size_t SECTOR_BYTES = 512;
constexpr uint32_t RECORD_MAGIC = 0x32565243;  // CRV2
constexpr uint32_t STATE_MAGIC = 0x32535243;   // CRS2
constexpr uint32_t QUERY_PAGE = 16;
constexpr uint32_t SHORT_MS = 10000;
constexpr size_t MAX_BOOK_PATH = 512;
constexpr uint32_t FIRST_SEQUENCE = 1;
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";

std::mutex lock;
bool captureLoaded = false;
bool capture = false;
uint32_t unpersistedLoss = 0;

struct State {
  uint64_t lastAckUnixSeconds = 0;
  uint64_t dayCreditedMs = 0;
  Id origin{};
  Id card{};
  Id consent{};
  uint32_t magic = STATE_MAGIC;
  uint32_t revision = 0;
  uint32_t nextSequence = FIRST_SEQUENCE;
  uint32_t nextUpload = FIRST_SEQUENCE;
  uint32_t quarantined = 0;
  uint32_t lostRecords = 0;
  uint32_t damagedSequence = 0;
  uint32_t localDay = 0;
  uint32_t timeZone = 0;
  uint32_t dayVisits = 0;
  uint32_t dayShortVisits = 0;
  uint32_t incompleteDay = 0;
  uint32_t checksum = 0;
  uint32_t reserved = 0;
};

enum class LedgerStatus { Ready, Missing, Unavailable };
enum class RecordStatus { Ready, Absent, Damaged, Unavailable };

static_assert(std::has_unique_object_representations_v<State>);
static_assert(std::has_unique_object_representations_v<Record>);
static_assert(sizeof(State) < SECTOR_BYTES && sizeof(Record) < SECTOR_BYTES);

uint32_t crc32(const void* bytes, const size_t length) {
  const auto* data = static_cast<const uint8_t*>(bytes);
  uint32_t crc = 0xFFFFFFFFU;
  for (size_t i = 0; i < length; ++i) {
    crc ^= data[i];
    for (unsigned bit = 0; bit < 8; ++bit) {
      const uint32_t mask = 0U - (crc & 1U);
      crc = (crc >> 1U) ^ (0xEDB88320U & mask);
    }
  }
  return ~crc;
}

uint32_t currentTimeZone() {
  const char* zone = getenv("TZ");
  return zone ? crc32(zone, strlen(zone)) : 0;
}

uint32_t civilDay(const tm& date) { return (date.tm_year + 1900) * 10000 + (date.tm_mon + 1) * 100 + date.tm_mday; }

void updateDay(State& state, const Record& record) {
  if (!record.localDay) return;
  const bool changedZone = state.localDay && state.timeZone != record.timeZone;
  if (!changedZone && record.localDay < state.localDay) return;
  if (changedZone || state.localDay != record.localDay) {
    state.localDay = record.localDay;
    state.timeZone = record.timeZone;
    state.dayCreditedMs = 0;
    state.dayVisits = 0;
    state.dayShortVisits = 0;
    // The prior zone may have classified some of this day's visits differently.
    state.incompleteDay = changedZone ? record.localDay : 0;
  }
  state.dayCreditedMs += record.creditedMs;
  ++state.dayVisits;
  if (record.openMs < SHORT_MS) ++state.dayShortVisits;
}

uint32_t addSaturating(const uint32_t a, const uint32_t b) { return a + std::min(b, UINT32_MAX - a); }

uint32_t firstSequence(const State& state) {
  return state.nextSequence > CAPACITY ? state.nextSequence - CAPACITY : FIRST_SEQUENCE;
}

bool isZero(const Id& id) { return id == Id{}; }

bool readCapture() {
  if (!captureLoaded) {
    Preferences prefs;
    if (prefs.begin(PREFERENCES, false)) {
      capture = prefs.getBool("capture", false);
      captureLoaded = true;
    }
  }
  return capture;
}

bool deviceDigest(const std::string_view value, Id& out) {
  uint8_t key[32];
  if (!deviceSecret(key)) return false;
  uint8_t digest[32];
  const auto* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  const bool ok = md && mbedtls_md_hmac(md, key, sizeof(key), reinterpret_cast<const uint8_t*>(value.data()),
                                        value.size(), digest) == 0;
  mbedtls_platform_zeroize(key, sizeof(key));
  if (ok) memcpy(out.data(), digest, out.size());
  mbedtls_platform_zeroize(digest, sizeof(digest));
  return ok;
}

bool deviceOrigin(Id& origin) {
  static Id id{};
  if (isZero(id) && !deviceDigest("crusty-reading-origin-v2", id)) return false;
  origin = id;
  return true;
}

bool bookDigest(const std::string& path, Id& out) {
  // SD paths start with '/', distinct from the installation-ID derivation.
  return !path.empty() && path.front() == '/' && deviceDigest(path, out);
}

bool writeSector(const char* path, const size_t offset, const void* data, const size_t length) {
  // Keep the aligned, single-sector write on both storage backends.
  const auto sector = makeUniqueNoThrow<uint8_t[]>(SECTOR_BYTES);
  if (!sector) {
    LOG_ERR("RVS", "Out of memory for a %u-byte journal sector", static_cast<unsigned>(SECTOR_BYTES));
    return false;
  }
  HalFile file = Storage.open(path, O_RDWR | O_CREAT);
  if (!file || !file.seek(offset)) return false;
  memcpy(sector.get(), data, length);
  const bool written = file.write(sector.get(), SECTOR_BYTES) == SECTOR_BYTES;
  return file.close() && written;
}

bool checkpoint(State& state) {
  if (state.revision == UINT32_MAX) return false;
  State candidate = state;
  ++candidate.revision;
  candidate.checksum = crc32(&candidate, offsetof(State, checksum));
  if (!writeSector(STATE_FILES[candidate.revision % 2], 0, &candidate, sizeof(candidate))) return false;
  state = candidate;
  return true;
}

RecordStatus readStateSlot(const char* path, State& out) {
  HalFile file = Storage.open(path);
  if (!file) return Storage.exists(path) ? RecordStatus::Unavailable : RecordStatus::Absent;
  if (file.size() != SECTOR_BYTES) return RecordStatus::Damaged;
  if (file.read(&out, sizeof(out)) != sizeof(out)) return RecordStatus::Unavailable;
  return out.magic == STATE_MAGIC && out.revision > 0 && out.nextSequence >= FIRST_SEQUENCE &&
                 out.nextUpload >= firstSequence(out) && out.nextUpload <= out.nextSequence && !isZero(out.card) &&
                 out.checksum == crc32(&out, offsetof(State, checksum))
             ? RecordStatus::Ready
             : RecordStatus::Damaged;
}

size_t recordOffset(const uint32_t sequence) { return ((sequence - FIRST_SEQUENCE) % PHYSICAL_SLOTS) * SECTOR_BYTES; }

RecordStatus readRecord(HalFile& file, const State& state, const uint32_t sequence, Record& out) {
  const size_t offset = recordOffset(sequence);
  if (offset >= file.size()) return RecordStatus::Absent;
  const size_t remaining = file.size() - offset;
  if (remaining < SECTOR_BYTES) return RecordStatus::Damaged;
  if (!file.seek(offset) || file.read(&out, sizeof(out)) != sizeof(out)) return RecordStatus::Unavailable;
  if (out.magic != RECORD_MAGIC || out.checksum != crc32(&out, offsetof(Record, checksum))) {
    return RecordStatus::Damaged;
  }
  if (out.card != state.card || out.origin != state.origin) return RecordStatus::Unavailable;
  return out.sequence == sequence ? RecordStatus::Ready : RecordStatus::Absent;
}

void applyRecord(State& state, const Record& record) {
  if (record.consent != state.consent) {
    if (!isZero(state.consent)) {
      state.quarantined = addSaturating(state.quarantined, state.nextSequence - state.nextUpload);
    }
    state.consent = record.consent;
    state.nextUpload = state.nextSequence;
    state.lastAckUnixSeconds = 0;
  }
  updateDay(state, record);
  ++state.nextSequence;
  state.damagedSequence = 0;
  state.lostRecords = record.lostRecords;
  state.nextUpload = isZero(state.consent) ? state.nextSequence : std::max(state.nextUpload, firstSequence(state));
}

LedgerStatus loadState(State& out, const bool create) {
  Id origin;
  if (!deviceOrigin(origin)) return LedgerStatus::Unavailable;
  State other;
  const RecordStatus slotA = readStateSlot(STATE_FILES[0], out);
  const RecordStatus slotB = readStateSlot(STATE_FILES[1], other);
  if (slotA == RecordStatus::Unavailable || slotB == RecordStatus::Unavailable) return LedgerStatus::Unavailable;
  const bool validA = slotA == RecordStatus::Ready;
  const bool validB = slotB == RecordStatus::Ready;
  if (!validA && !validB) {
    if (Storage.exists(JOURNAL) || Storage.exists(STATE_FILES[0]) || Storage.exists(STATE_FILES[1])) {
      return LedgerStatus::Unavailable;
    }
    if (!create) return LedgerStatus::Missing;
    out = State{};
    out.origin = origin;
    esp_fill_random(out.card.data(), out.card.size());
    if (isZero(out.card) || !Storage.ensureDirectoryExists("/.crosspoint") || !checkpoint(out)) {
      return LedgerStatus::Unavailable;
    }
    return LedgerStatus::Ready;
  }
  if (validA && validB && (out.card != other.card || out.origin != other.origin)) return LedgerStatus::Unavailable;
  if (validB && (!validA || other.revision > out.revision)) out = other;
  // Credential files, valid CRCs and identical capacities cannot authorize a foreign installation.
  if (out.origin != origin) return LedgerStatus::Unavailable;

  HalFile file = Storage.open(JOURNAL);
  if (!file) {
    return out.nextSequence == FIRST_SEQUENCE && !Storage.exists(JOURNAL) ? LedgerStatus::Ready
                                                                          : LedgerStatus::Unavailable;
  }
  Record candidate;
  const auto read = readRecord(file, out, out.nextSequence, candidate);
  if (read == RecordStatus::Unavailable) return LedgerStatus::Unavailable;
  if (read == RecordStatus::Ready) {
    // Record close is the commit point. A failed/torn checkpoint is rebuilt
    // from the one spare slot before any later record can overwrite a slot.
    if (out.nextSequence == UINT32_MAX) return LedgerStatus::Unavailable;
    applyRecord(out, candidate);
    if (create && !checkpoint(out)) return LedgerStatus::Unavailable;
  } else if (read == RecordStatus::Damaged && out.damagedSequence != out.nextSequence) {
    // A partial sector is a known interrupted visit, counted once on recovery.
    out.damagedSequence = out.nextSequence;
    out.lostRecords = addSaturating(out.lostRecords, 1);
    if (create && !checkpoint(out)) return LedgerStatus::Unavailable;
  }
  return LedgerStatus::Ready;
}

bool readSmallFile(const char* path, char* text, const size_t capacity) {
  HalFile file = Storage.open(path);
  if (!file || file.isDirectory()) return false;
  const size_t length = file.size();
  if (length == 0 || length >= capacity || file.read(text, length) != static_cast<int>(length) ||
      memchr(text, '\0', length)) {
    return false;
  }
  text[length] = '\0';
  return true;
}

std::string_view lineValue(std::string_view& remaining, const std::string_view prefix) {
  const size_t end = remaining.find('\n');
  auto line = remaining.substr(0, end);
  remaining = end == std::string_view::npos ? std::string_view{} : remaining.substr(end + 1);
  if (line.ends_with('\r')) line.remove_suffix(1);
  return line.starts_with(prefix) ? line.substr(prefix.size()) : std::string_view{};
}

bool parseId(const std::string_view text, Id& id) {
  if (text.size() != id.size() * 2) return false;
  for (size_t i = 0; i < id.size(); ++i) {
    const size_t high = HEX_DIGITS.find(text[2 * i]);
    const size_t low = HEX_DIGITS.find(text[2 * i + 1]);
    if (high == std::string_view::npos || low == std::string_view::npos) return false;
    id[i] = (high << 4) | low;
  }
  return !isZero(id);
}

bool loadEnrollment(const State& state, Enrollment& enrollment, const bool includeToken,
                    const char* path = ENROLLMENT) {
  // The first four lines fit in 138 bytes including CRLF. The token line fits in 136.
  // Reuse the buffer to keep the whole enrollment and its bearer off the stack.
  struct EnrollmentText {
    char bytes[144];
    ~EnrollmentText() { mbedtls_platform_zeroize(bytes, sizeof(bytes)); }
  } text;
  HalFile file = Storage.open(path);
  if (!file || file.isDirectory()) return false;
  const size_t fileLength = file.size();
  const size_t headerLength = std::min(fileLength, sizeof(text.bytes));
  if (file.read(text.bytes, headerLength) != static_cast<int>(headerLength)) return false;
  std::string_view remaining(text.bytes, headerLength);
  Id origin;
  Id card;
  const bool bound = parseId(lineValue(remaining, "origin="), origin) && origin == state.origin &&
                     parseId(lineValue(remaining, "card="), card) && card == state.card &&
                     parseId(lineValue(remaining, "consent="), enrollment.consent);
  const std::string_view bookLinkage = lineValue(remaining, "book_linkage=");
  if (!bound || (bookLinkage != "0" && bookLinkage != "1")) return false;
  enrollment.bookLinkage = bookLinkage == "1";
  const size_t tokenOffset = headerLength - remaining.size();
  const size_t tokenLength = fileLength - tokenOffset;
  if (!tokenLength || tokenLength > sizeof(text.bytes) || !file.seek(tokenOffset) ||
      file.read(text.bytes, tokenLength) != static_cast<int>(tokenLength)) {
    return false;
  }
  remaining = std::string_view(text.bytes, tokenLength);
  const auto token = lineValue(remaining, "token=");
  constexpr std::string_view TOKEN_ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
  if (token.size() < 32 || token.size() >= sizeof(enrollment.token) ||
      token.find_first_not_of(TOKEN_ALPHABET) != std::string_view::npos || !remaining.empty()) {
    return false;
  }
  if (includeToken) {
    memcpy(enrollment.token, token.data(), token.size());
    enrollment.token[token.size()] = '\0';
  }
  return true;
}

template <size_t Bytes>
void formatHex(const uint8_t* data, char* out) {
  for (size_t i = 0; i < Bytes; ++i) {
    out[2 * i] = HEX_DIGITS[data[i] >> 4];
    out[2 * i + 1] = HEX_DIGITS[data[i] & 15];
  }
  out[2 * Bytes] = '\0';
}

bool describePairing(const State& state, const Enrollment& candidate, PairingRequest& request) {
  const std::string_view token(candidate.token);
  if (token.size() != 64 || token.find_first_not_of(HEX_DIGITS) != std::string_view::npos || candidate.bookLinkage)
    return false;
  formatId(state.origin, request.origin);
  formatId(state.card, request.card);
  formatId(candidate.consent, request.consent);
  uint8_t digest[32];
  const auto* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  const bool ok = md && mbedtls_md(md, reinterpret_cast<const uint8_t*>(token.data()), token.size(), digest) == 0;
  if (ok) formatHex<32>(digest, request.tokenHash);
  mbedtls_platform_zeroize(digest, sizeof(digest));
  return ok;
}

bool stagePairing(const State& state, Enrollment& candidate, const std::function<bool()>& shouldAbort) {
  struct CandidateText {
    char bytes[224];
    ~CandidateText() { mbedtls_platform_zeroize(bytes, sizeof(bytes)); }
  };
  // Release this buffer before connecting. It keeps the configuration off the activity stack.
  const auto text = makeUniqueNoThrow<CandidateText>();
  if (!text || (shouldAbort && shouldAbort())) return false;

  // Pairing only reaches this point while the Wi-Fi radio is active for hardware entropy.
  uint8_t random[16 + 32];
  esp_fill_random(random, sizeof(random));
  memcpy(candidate.consent.data(), random, candidate.consent.size());
  char origin[33];
  char card[33];
  char consent[33];
  formatId(state.origin, origin);
  formatId(state.card, card);
  formatId(candidate.consent, consent);
  const int headerLength = snprintf(text->bytes, sizeof(text->bytes),
                                    "origin=%s\ncard=%s\nconsent=%s\nbook_linkage=0\ntoken=", origin, card, consent);
  constexpr size_t TOKEN_CHARS = 64;
  const bool fits = headerLength > 0 && static_cast<size_t>(headerLength) + TOKEN_CHARS < sizeof(text->bytes);
  if (fits) formatHex<32>(random + candidate.consent.size(), text->bytes + headerLength);
  mbedtls_platform_zeroize(random, sizeof(random));
  if (!fits || isZero(candidate.consent)) return false;
  const size_t end = static_cast<size_t>(headerLength) + TOKEN_CHARS;
  text->bytes[end] = '\n';

  if (Storage.exists(PAIRING_TEMP) && !Storage.remove(PAIRING_TEMP)) return false;
  HalFile file = Storage.open(PAIRING_TEMP, O_RDWR | O_CREAT);
  if (!file) return false;
  const bool written = file.write(text->bytes, end + 1) == end + 1;
  if (!file.close() || !written) return false;
  return loadEnrollment(state, candidate, false, PAIRING_TEMP) && Storage.rename(PAIRING_TEMP, PAIRING);
}

uint32_t remoteBookId(const std::string& bookPath) {
  constexpr char SUFFIX[] = ".reading-id";
  if (bookPath.empty() || bookPath.size() > MAX_BOOK_PATH) return 0;
  const size_t needed = bookPath.size() + sizeof(SUFFIX);
  const auto path = makeUniqueNoThrow<char[]>(needed);
  if (!path) {
    LOG_ERR("RVS", "Out of memory for a %u-byte book linkage path", static_cast<unsigned>(needed));
    return 0;
  }
  memcpy(path.get(), bookPath.data(), bookPath.size());
  memcpy(path.get() + bookPath.size(), SUFFIX, sizeof(SUFFIX));
  char raw[18];
  if (!readSmallFile(path.get(), raw, sizeof(raw))) return 0;
  std::string_view number(raw);
  if (number.ends_with('\n')) number.remove_suffix(1);
  if (number.ends_with('\r')) number.remove_suffix(1);
  uint32_t result = 0;
  for (const char digit : number) {
    if (digit < '0' || digit > '9' || result > (UINT32_MAX - (digit - '0')) / 10) return 0;
    result = result * 10 + (digit - '0');
  }
  return result;
}

Record makeRecord(const ReadingVisit& visit, const State& state, const Enrollment& enrollment,
                  const std::string& bookPath) {
  Record row{};
  row.magic = RECORD_MAGIC;
  row.sequence = state.nextSequence;
  row.origin = state.origin;
  row.card = state.card;
  row.consent = enrollment.consent;
  esp_fill_random(row.id.data(), row.id.size());
  bookDigest(bookPath, row.localBook);
  if (enrollment.bookLinkage) row.bookId = remoteBookId(bookPath);

  row.start = visit.startClock == ReadingVisitClock::Trusted ? visit.startUnixSeconds : 0;
  row.end = visit.endClock == ReadingVisitClock::Trusted ? visit.endUnixSeconds : 0;
  if (row.start) {
    const time_t epoch = row.start;
    tm at{};
    if (localtime_r(&epoch, &at)) {
      row.localDay = civilDay(at);
      row.timeZone = currentTimeZone();
    }
  }
  row.openMs = visit.openTimeMs;
  row.foregroundMs = visit.foregroundTimeMs;
  row.creditedMs = visit.creditedForwardMs;
  row.manualCreditedMs = visit.manualForwardCreditedMs;
  row.automaticCreditedMs = visit.automaticForwardCreditedMs;
  row.finalPageMs = visit.finalPageForegroundMs;
  row.manualForward = visit.manualForwardTurns;
  row.manualBackward = visit.manualBackwardTurns;
  row.automaticForward = visit.automaticForwardTurns;
  row.unresolvedForward = visit.unresolvedForwardTurns;
  row.unresolvedBackward = visit.unresolvedBackwardTurns;
  row.jumps = visit.jumps;
  row.startBp = visit.startProgressBp;
  row.endBp = visit.endProgressBp;
  row.furthestBp = visit.furthestProgressBp;
  row.endReason = static_cast<uint8_t>(visit.endReason);
  row.finalPageEnd = static_cast<uint8_t>(visit.finalPageEnd);

  // The spare slot is outside the committed range. Advancing the range may
  // retire one unsent record, which is reflected in this immutable observation.
  const bool evictsUnsent =
      state.nextSequence - firstSequence(state) == CAPACITY && state.nextUpload == firstSequence(state);
  row.lostRecords = addSaturating(state.lostRecords, addSaturating(unpersistedLoss, evictsUnsent));
  row.checksum = crc32(&row, offsetof(Record, checksum));
  return row;
}

void noteFailure(State* state) {
  unpersistedLoss = addSaturating(unpersistedLoss, 1);
  if (!state) return;
  state->lostRecords = addSaturating(state->lostRecords, unpersistedLoss);
  if (checkpoint(*state)) unpersistedLoss = 0;
}

bool dateRange(const Period period, uint64_t& from, uint64_t& until) {
  const time_t now = trustedtime::observedNow();
  tm local{};
  if (now <= 0 || !localtime_r(&now, &local)) return false;
  local.tm_hour = 0;
  local.tm_min = 0;
  local.tm_sec = 0;
  local.tm_isdst = -1;
  tm tomorrow = local;
  ++tomorrow.tm_mday;
  if (period == Period::ThisWeek) local.tm_mday -= (local.tm_wday + 6) % 7;
  const time_t start = mktime(&local);
  const time_t finish = mktime(&tomorrow);
  if (start <= 0 || finish <= start) return false;
  from = start;
  until = finish;
  return true;
}

void addVisit(Totals& totals, const Record& row) {
  ++totals.visits;
  totals.creditedMs += row.creditedMs;
  totals.foregroundMs += row.foregroundMs;
  if (row.openMs < SHORT_MS) ++totals.shortVisits;
  if (row.creditedMs < SHORT_MS) ++totals.lowCreditVisits;
  if (!(row.manualForward || row.manualBackward || row.automaticForward || row.unresolvedForward ||
        row.unresolvedBackward)) {
    ++totals.zeroTurnVisits;
  }
}
}  // namespace

bool captureEnabled() {
  std::lock_guard<std::mutex> guard(lock);
  return readCapture();
}

bool setCaptureEnabled(const bool enabled) {
  std::lock_guard<std::mutex> guard(lock);
  if (enabled) {
    State state;
    if (loadState(state, true) != LedgerStatus::Ready) return false;
  }
  Preferences prefs;
  if (!prefs.begin(PREFERENCES, false) || prefs.putBool("capture", enabled) != 1) return false;
  captureLoaded = true;
  capture = enabled;
  return true;
}

bool appendVisit(const ReadingVisit& visit, const std::string& bookPath) {
  std::lock_guard<std::mutex> guard(lock);
  if (!readCapture()) return false;
  State state;
  if (loadState(state, true) != LedgerStatus::Ready || state.nextSequence == UINT32_MAX) {
    noteFailure(nullptr);
    return false;
  }
  Enrollment enrollment;
  if (!loadEnrollment(state, enrollment, false)) {
    enrollment.consent = {};
    enrollment.bookLinkage = false;
  }
  const Record row = makeRecord(visit, state, enrollment, bookPath);
  if (!writeSector(JOURNAL, recordOffset(state.nextSequence), &row, sizeof(row))) {
    // A complete row remains recoverable even when close could not acknowledge it.
    HalFile check = Storage.open(JOURNAL);
    Record candidate;
    const bool recoverable = check && readRecord(check, state, state.nextSequence, candidate) == RecordStatus::Ready &&
                             row.id == candidate.id;
    if (!recoverable) {
      state.damagedSequence = state.nextSequence;
      noteFailure(&state);
      return false;
    }
  }
  unpersistedLoss = 0;
  applyRecord(state, row);
  checkpoint(state);  // A torn checkpoint leaves the already committed spare slot recoverable.
  return true;
}

bool SummaryQuery::begin(const Period requestedPeriod, const std::string& bookPath) {
  std::lock_guard<std::mutex> guard(lock);
  result = {};
  current = 0;
  end = 0;
  from = 0;
  until = 0;
  period = requestedPeriod;
  result.clockAvailable = dateRange(period, from, until);
  if (period == Period::ThisBook) {
    Id book;
    if (!bookDigest(bookPath, book)) return false;
    memcpy(localBook, book.data(), book.size());
  }
  State state;
  const auto stateStatus = loadState(state, false);
  if (stateStatus == LedgerStatus::Missing) return true;
  if (stateStatus != LedgerStatus::Ready) return false;
  memcpy(card, state.card.data(), state.card.size());
  current = firstSequence(state);
  end = state.nextSequence;
  return true;
}

SummaryProgress SummaryQuery::readSummaryPage() {
  if (current >= end) return SummaryProgress::Done;
  std::lock_guard<std::mutex> guard(lock);
  State state;
  if (loadState(state, false) != LedgerStatus::Ready || memcmp(card, state.card.data(), state.card.size()) != 0) {
    return SummaryProgress::Unavailable;
  }
  HalFile file = Storage.open(JOURNAL);
  if (!file) return SummaryProgress::Unavailable;
  for (uint32_t i = 0; i < QUERY_PAGE && current < end; ++i, ++current) {
    Record row;
    const auto read = readRecord(file, state, current, row);
    if (read == RecordStatus::Unavailable) return SummaryProgress::Unavailable;
    if (read != RecordStatus::Ready) {
      ++result.unavailableRecords;
      continue;
    }
    if (row.start == 0) ++result.unknownTimeVisits;
    if (period == Period::ThisBook ? memcmp(localBook, row.localBook.data(), row.localBook.size()) == 0
                                   : result.clockAvailable && row.start >= from && row.start < until) {
      addVisit(result, row);
    }
  }
  return current == end ? SummaryProgress::Done : SummaryProgress::More;
}

bool readSleepSnapshot(SleepSnapshot& out) {
  std::lock_guard<std::mutex> guard(lock);
  out = {};
  if (!readCapture()) return false;
  const time_t now = trustedtime::observedNow();
  tm local{};
  if (now <= 0 || !localtime_r(&now, &local)) return false;
  State state;
  const uint32_t today = civilDay(local);
  if (loadState(state, false) != LedgerStatus::Ready || state.localDay != today ||
      state.timeZone != currentTimeZone() || state.incompleteDay == today) {
    return false;
  }
  if (strftime(out.date, sizeof(out.date), "%Y-%m-%d", &local) != sizeof(out.date) - 1) return false;
  out.creditedMs = state.dayCreditedMs;
  out.visits = state.dayVisits;
  out.shortVisits = state.dayShortVisits;
  return true;
}

bool hasPendingUpload() {
  std::lock_guard<std::mutex> guard(lock);
  if (!Storage.exists(ENROLLMENT)) return false;
  State state;
  if (loadState(state, false) != LedgerStatus::Ready || state.nextUpload >= state.nextSequence) return false;
  Enrollment enrollment;
  return loadEnrollment(state, enrollment, false) && enrollment.consent == state.consent;
}

Status status() {
  std::lock_guard<std::mutex> guard(lock);
  Status result;
  result.captureEnabled = readCapture();
  Id origin;
  if (deviceOrigin(origin)) formatId(origin, result.origin);
  State state;
  const auto stateStatus = loadState(state, false);
  result.storageAvailable = stateStatus != LedgerStatus::Unavailable;
  result.lostRecords = unpersistedLoss;
  if (stateStatus != LedgerStatus::Ready) return result;
  formatId(state.card, result.cardId);
  Enrollment enrollment;
  result.uploadEnrolled = loadEnrollment(state, enrollment, false);
  result.quarantined = state.quarantined;
  result.lostRecords = addSaturating(state.lostRecords, unpersistedLoss);
  result.expiredLocalRecords = firstSequence(state) - FIRST_SEQUENCE;
  if (!result.uploadEnrolled || enrollment.consent != state.consent) {
    if (!isZero(state.consent)) {
      result.quarantined = addSaturating(result.quarantined, state.nextSequence - state.nextUpload);
    }
    return result;
  }
  result.pending = state.nextSequence - state.nextUpload;
  result.lastAckUnixSeconds = state.lastAckUnixSeconds;
  if (result.pending) {
    HalFile file = Storage.open(JOURNAL);
    Record row;
    if (file && readRecord(file, state, state.nextUpload, row) == RecordStatus::Ready) {
      result.oldestPendingUnixSeconds = row.start;
    }
  }
  return result;
}

namespace internal {

Enrollment::~Enrollment() { clearToken(); }

void Enrollment::clearToken() { mbedtls_platform_zeroize(token, sizeof(token)); }

RemoteDisposition classifyRemoteReply(const int status, const std::string_view expectedId,
                                      const std::string_view recordId, const std::string_view disposition) {
  if (expectedId.empty() || recordId != expectedId) return RemoteDisposition::Unknown;
  if (status == 200 || status == 201) return RemoteDisposition::Accepted;
  if ((status == 409 && disposition == "identity_conflict") ||
      (status == 422 && disposition == "observation_expired")) {
    return RemoteDisposition::Quarantined;
  }
  return RemoteDisposition::Unknown;
}

void formatId(const Id& id, char (&out)[33]) { formatHex<16>(id.data(), out); }

bool preparePairing(const Status& expected, PairingRequest& request, const std::function<bool()>& shouldAbort) {
  std::lock_guard<std::mutex> guard(lock);
  if (!readCapture() || Storage.exists(ENROLLMENT)) return false;

  State state;
  if (loadState(state, false) != LedgerStatus::Ready) return false;
  char origin[33];
  char card[33];
  formatId(state.origin, origin);
  formatId(state.card, card);
  if (strcmp(origin, expected.origin) || strcmp(card, expected.cardId)) return false;

  Enrollment candidate;
  if (!Storage.exists(PAIRING) && !stagePairing(state, candidate, shouldAbort)) return false;
  return loadEnrollment(state, candidate, true, PAIRING) && describePairing(state, candidate, request);
}

PairingResult finishPairing(const PairingRequest& request, const PairingReply reply) {
  std::lock_guard<std::mutex> guard(lock);
  if (!readCapture() || Storage.exists(ENROLLMENT)) return PairingResult::Unavailable;

  State state;
  Enrollment candidate;
  PairingRequest current;
  if (loadState(state, false) != LedgerStatus::Ready || !loadEnrollment(state, candidate, true, PAIRING) ||
      !describePairing(state, candidate, current))
    return PairingResult::StorageError;
  if (strcmp(request.origin, current.origin) || strcmp(request.card, current.card) ||
      strcmp(request.consent, current.consent) || strcmp(request.tokenHash, current.tokenHash))
    return PairingResult::Unavailable;
  switch (reply) {
    case PairingReply::Accepted:
      return Storage.rename(PAIRING, ENROLLMENT) ? PairingResult::Paired : PairingResult::StorageError;
    case PairingReply::Retired:
      return Storage.remove(PAIRING) ? PairingResult::Retired : PairingResult::StorageError;
  }
  return PairingResult::Unavailable;
}

UploadResult nextPending(Record& row, Enrollment& enrollment) {
  std::lock_guard<std::mutex> guard(lock);
  enrollment.clearToken();
  bool keepToken = false;
  const ScopedCleanup wipeBearer{[&] {
    if (!keepToken) enrollment.clearToken();
  }};
  State state;
  const auto stateStatus = loadState(state, false);
  if (stateStatus == LedgerStatus::Unavailable) return UploadResult::StorageError;
  if (stateStatus == LedgerStatus::Missing || !loadEnrollment(state, enrollment, true)) {
    return UploadResult::NotEnrolled;
  }
  if (state.consent != enrollment.consent || state.nextUpload >= state.nextSequence)
    return UploadResult::NothingPending;
  HalFile file = Storage.open(JOURNAL);
  if (!file) return UploadResult::StorageError;
  const RecordStatus read = readRecord(file, state, state.nextUpload, row);
  if (read == RecordStatus::Unavailable) return UploadResult::StorageError;
  if (read != RecordStatus::Ready) {
    // A matching retained slot proves this is the expected journal, even
    // when the pending slot is unreadable or absent. Check only nearby
    // and boundary slots to keep recovery work bounded.
    const uint32_t witnesses[] = {state.nextUpload + 1, state.nextSequence - 1, firstSequence(state)};
    for (const uint32_t witness : witnesses) {
      if (witness == state.nextUpload || witness >= state.nextSequence) continue;
      const auto probe = readRecord(file, state, witness, row);
      if (probe == RecordStatus::Unavailable) return UploadResult::StorageError;
      if (probe != RecordStatus::Ready) continue;
      ++state.nextUpload;
      state.lostRecords = addSaturating(state.lostRecords, 1);
      if (!checkpoint(state)) LOG_ERR("RVS", "Could not record loss of a damaged journal entry");
      break;
    }
    return UploadResult::StorageError;
  }
  if (row.consent != enrollment.consent) return UploadResult::StorageError;
  // Enrollment cannot loosen an earlier decision to omit linkage. A change to
  // the scope requires a new consent generation; do not alter any replay body.
  if (row.bookId && !enrollment.bookLinkage) return UploadResult::NotEnrolled;
  keepToken = true;
  return UploadResult::Uploaded;
}

bool retire(const Record& row, const RemoteDisposition disposition, const uint64_t when) {
  if (disposition == RemoteDisposition::Unknown) return false;
  std::lock_guard<std::mutex> guard(lock);
  State state;
  if (loadState(state, false) != LedgerStatus::Ready || state.card != row.card || state.consent != row.consent ||
      state.nextUpload != row.sequence || state.nextUpload >= state.nextSequence) {
    return false;
  }
  HalFile file = Storage.open(JOURNAL);
  Record current;
  if (!file || readRecord(file, state, state.nextUpload, current) != RecordStatus::Ready || current.id != row.id) {
    return false;
  }
  ++state.nextUpload;
  if (disposition == RemoteDisposition::Accepted) {
    state.lastAckUnixSeconds = when;
  } else {
    state.quarantined = addSaturating(state.quarantined, 1);
  }
  return checkpoint(state);
}
}  // namespace internal
}  // namespace readingStats
