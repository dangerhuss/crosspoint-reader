#include <HalStorage.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <ctime>

#include "ReadingStats.h"
#include "ReadingStatsInternal.h"

bool deviceSecret(uint8_t (&secret)[32]) {
  std::fill(std::begin(secret), std::end(secret), 42);
  return true;
}
constexpr uint64_t TEST_DAY = 1796124000;  // 2026-12-01 14:00 UTC
static uint64_t today = TEST_DAY;
namespace trustedtime {
uint64_t observedNow() { return today; }
}  // namespace trustedtime

using namespace readingStats;

constexpr char BOOK[] = "/A.epub";
constexpr char ENROLLMENT[] = "/.crosspoint/reading-upload.conf";
constexpr char JOURNAL[] = "/.crosspoint/reading-visits.v2";
constexpr char A[] = "0123456789abcdef0123456789abcdef";
constexpr char B[] = "0123456789abcdef0123456789abcdee";

void enroll(const Status& state, const char* generation, const char* card = nullptr, const char* bookLinkage = "0",
            const char* token = "abcdefghijklmnopqrstuvwxyz123456") {
  Storage.writeText(ENROLLMENT, "origin=" + std::string(state.origin) + "\ncard=" + (card ? card : state.cardId) +
                                    "\nconsent=" + generation + "\nbook_linkage=" + bookLinkage + "\ntoken=" + token +
                                    "\n");
}

Totals summarize(Period period, const std::string& path = {}) {
  SummaryQuery summary;
  if (!summary.begin(period, path)) {
    ADD_FAILURE() << "could not start the reading summary";
    return {};
  }
  for (unsigned i = 0; i < 100; ++i) {
    auto result = summary.readSummaryPage();
    if (result == SummaryProgress::Unavailable) {
      ADD_FAILURE() << "summary became unavailable";
      return {};
    }
    if (result == SummaryProgress::Done) return summary.totals();
  }
  ADD_FAILURE() << "summary did not finish within its page budget";
  return {};
}

ReadingVisit visit(uint32_t duration) {
  ReadingVisit result;
  result.startUnixSeconds = today;
  result.endUnixSeconds = today + duration / 1000;
  result.startClock = ReadingVisitClock::Trusted;
  result.endClock = ReadingVisitClock::Trusted;
  result.openTimeMs = duration;
  result.foregroundTimeMs = duration;
  return result;
}

void setTestTimeZone(const char* rule) {
#ifdef _WIN32
  _putenv_s("TZ", rule);
  _tzset();
#else
  setenv("TZ", rule, 1);
  tzset();
#endif
}

TEST(ReadingStatsJournal, BoundsRetentionAndKeepsConsentAndAcknowledgmentsIndependentOfLocalSummaries) {
  setTestTimeZone("UTC0");
  today = TEST_DAY;
  Storage.files.clear();
  ASSERT_TRUE(setCaptureEnabled(false));
  ASSERT_TRUE(!captureEnabled());
  ASSERT_TRUE(!appendVisit(visit(6000), BOOK));
  ASSERT_TRUE(setCaptureEnabled(true));
  const auto firstCard = status();
  ASSERT_TRUE(firstCard.captureEnabled && firstCard.storageAvailable && !firstCard.uploadEnrolled &&
              firstCard.cardId[0]);
  SleepSnapshot card;
  EXPECT_FALSE(readSleepSnapshot(card));
  ASSERT_TRUE(appendVisit(visit(6000), BOOK));  // Local-only before enrollment.
  ASSERT_TRUE(appendVisit(visit(10000), BOOK));
  auto local = summarize(Period::Today);
  ASSERT_TRUE(local.visits == 2 && local.shortVisits == 1 && local.lowCreditVisits == 2 && local.zeroTurnVisits == 2);
  ASSERT_TRUE(local.foregroundMs == 16000 && local.creditedMs == 0 && local.clockAvailable);
  ASSERT_TRUE(readSleepSnapshot(card));
  EXPECT_EQ(card.visits, 2U);
  EXPECT_EQ(card.shortVisits, 1U);
  EXPECT_STREQ(card.date, "2026-12-01");

  enroll(firstCard, A, B);
  ASSERT_TRUE(!status().uploadEnrolled);
  enroll(firstCard, A, nullptr, "0", "wrong~alphabet-but-sufficiently-long");
  ASSERT_TRUE(!status().uploadEnrolled);
  enroll(firstCard, A, nullptr, "1");
  Storage.writeText("/A.epub.reading-id", "42\r\n");
  ASSERT_TRUE(appendVisit(visit(9999), BOOK));
  internal::Record row;
  internal::Enrollment enrollment;
  ASSERT_TRUE(internal::nextPending(row, enrollment) == UploadResult::Uploaded);
  ASSERT_TRUE(row.sequence == 3 && row.bookId == 42);
  const auto firstId = row.id;
  Storage.writeText("/A.epub.reading-id", "99");
  ASSERT_TRUE(internal::nextPending(row, enrollment) == UploadResult::Uploaded);
  ASSERT_TRUE(row.id == firstId && row.bookId == 42);  // Replay retains capture-time metadata.
  ASSERT_TRUE(internal::retire(row, internal::RemoteDisposition::Accepted, today));
  ASSERT_TRUE(status().pending == 0 && status().lastAckUnixSeconds == today);
  ASSERT_TRUE(summarize(Period::ThisBook, BOOK).visits == 3);  // The ACK has no effect on local totals.

  // Lose the state checkpoint between record close and pointer advancement.
  noWritePrefix = "/.crosspoint/reading-state";
  ASSERT_TRUE(appendVisit(visit(8000), BOOK));
  noWritePrefix.clear();
  ASSERT_TRUE(status().pending == 1);
  ASSERT_TRUE(readSleepSnapshot(card));
  EXPECT_EQ(card.visits, 4U);  // The compact daily count replays the spare slot.
  ASSERT_TRUE(appendVisit(visit(10001), BOOK));
  ASSERT_TRUE(status().pending == 2);
  ASSERT_TRUE(internal::nextPending(row, enrollment) == UploadResult::Uploaded && row.sequence == 4);
  enroll(firstCard, B);
  ASSERT_TRUE(status().quarantined == 2 && status().pending == 0);
  ASSERT_TRUE(appendVisit(visit(7000), BOOK));
  ASSERT_TRUE(internal::nextPending(row, enrollment) == UploadResult::Uploaded && row.sequence == 6 && row.bookId == 0);

  // Short local append: preserve the prior committed range and count the loss once.
  const auto loss = status().lostRecords;
  shortWritePath = JOURNAL;
  shortWriteSize = 80;
  ASSERT_TRUE(!appendVisit(visit(6000), BOOK));
  shortWritePath.clear();
  ASSERT_TRUE(status().lostRecords == loss + 1);
  ASSERT_TRUE(summarize(Period::ThisWeek).visits == 6);
  ASSERT_TRUE(appendVisit(visit(1000), "/B.epub"));
  ASSERT_TRUE(status().lostRecords == loss + 1);
  ASSERT_TRUE(summarize(Period::ThisBook, BOOK).visits == 6);

  for (unsigned i = 0; i < 1024; ++i) ASSERT_TRUE(appendVisit(visit(6000), BOOK));
  const auto full = status();
  ASSERT_TRUE(full.pending == 1024 && full.expiredLocalRecords == 7 && full.lostRecords > loss + 1);
  ASSERT_TRUE(summarize(Period::Today).visits == 1024);
  ASSERT_TRUE(internal::nextPending(row, enrollment) == UploadResult::Uploaded && row.sequence == 8);

  ASSERT_TRUE(readSleepSnapshot(card));
  EXPECT_EQ(card.visits, 1031U);  // The daily rollup survives eviction.
  setTestTimeZone("UTC+1");
  EXPECT_FALSE(readSleepSnapshot(card));  // An old-zone card would misstate coverage.
  ASSERT_TRUE(appendVisit(visit(7000), BOOK));
  EXPECT_FALSE(readSleepSnapshot(card));  // This local day spans two reporting zones.
  today += 86400;
  EXPECT_FALSE(readSleepSnapshot(card));
  ASSERT_TRUE(appendVisit(visit(8000), BOOK));
  ASSERT_TRUE(readSleepSnapshot(card));
  EXPECT_STREQ(card.date, "2026-12-02");
  EXPECT_EQ(card.visits, 1U);
  EXPECT_EQ(card.shortVisits, 1U);

  // A new same-size card gets new identities and cannot reuse the old enrollment.
  const auto oldFiles = Storage.files;
  Storage.files.clear();
  Storage.files[ENROLLMENT] = oldFiles.at(ENROLLMENT);
  ASSERT_TRUE(setCaptureEnabled(true));
  ASSERT_TRUE(std::string(status().cardId) != firstCard.cardId && !status().uploadEnrolled);
  auto unknown = visit(500);
  today = 0;
  unknown.startClock = ReadingVisitClock::Unknown;
  ASSERT_TRUE(appendVisit(unknown, BOOK));
  const auto noClock = summarize(Period::Today);
  ASSERT_TRUE(!noClock.clockAvailable && noClock.visits == 0 && noClock.unknownTimeVisits == 1);
  ASSERT_TRUE(summarize(Period::ThisBook, BOOK).visits == 1);
  EXPECT_FALSE(readSleepSnapshot(card));
}

TEST(ReadingStatsJournal, SleepUploadFindsOnlyPendingVisitsFromTheActiveEnrollment) {
  today = TEST_DAY;
  Storage.files.clear();
  ASSERT_TRUE(setCaptureEnabled(true));
  const auto reader = status();
  ASSERT_TRUE(appendVisit(visit(1000), BOOK));
  EXPECT_FALSE(hasPendingUpload());  // Local history alone cannot start Wi-Fi.

  enroll(reader, A);
  EXPECT_FALSE(hasPendingUpload());
  ASSERT_TRUE(appendVisit(visit(250), BOOK));  // A short visit with no turns.
  ASSERT_TRUE(hasPendingUpload());

  internal::Record first;
  internal::Record retry;
  internal::Enrollment enrollment;
  ASSERT_EQ(internal::nextPending(first, enrollment), UploadResult::Uploaded);
  EXPECT_EQ(first.openMs, 250U);
  EXPECT_EQ(first.manualForward, 0U);
  EXPECT_EQ(first.creditedMs, 0U);

  // No response arrived. A later sleep can find the same visit even with capture paused.
  ASSERT_TRUE(setCaptureEnabled(false));
  EXPECT_TRUE(hasPendingUpload());
  ASSERT_EQ(internal::nextPending(retry, enrollment), UploadResult::Uploaded);
  EXPECT_EQ(retry.id, first.id);
  EXPECT_EQ(status().pending, 1U);

  enroll(reader, A, B);
  EXPECT_FALSE(hasPendingUpload());
  enroll(reader, B);
  EXPECT_FALSE(hasPendingUpload());
  enroll(reader, A);
  EXPECT_TRUE(hasPendingUpload());
  ASSERT_TRUE(internal::retire(retry, internal::RemoteDisposition::Accepted, today));
  EXPECT_FALSE(hasPendingUpload());
}

TEST(ReadingStatsJournal, RepairsOneDamagedHeadAndPreservesCursorOnTransientFailures) {
  today = TEST_DAY;
  Storage.files.clear();
  ASSERT_TRUE(setCaptureEnabled(true));
  enroll(status(), A);
  for (unsigned i = 0; i < 3; ++i) ASSERT_TRUE(appendVisit(visit(6000), BOOK));
  internal::Record row;
  internal::Enrollment enrollment;
  ASSERT_EQ(internal::nextPending(row, enrollment), UploadResult::Uploaded);
  EXPECT_EQ(row.sequence, 1u);
  ASSERT_NE(enrollment.token[0], '\0');

  noReadPath = JOURNAL;
  EXPECT_EQ(internal::nextPending(row, enrollment), UploadResult::StorageError);
  noReadPath.clear();
  EXPECT_EQ(enrollment.token[0], '\0');
  EXPECT_EQ(status().pending, 3u);
  noOpenPath = JOURNAL;
  EXPECT_EQ(internal::nextPending(row, enrollment), UploadResult::StorageError);
  noOpenPath.clear();
  EXPECT_EQ(status().lostRecords, 0u);
  EXPECT_EQ(status().pending, 3u);

  Storage.files.at(JOURNAL)[0] ^= 1;
  noWritePrefix = "/.crosspoint/reading-state";
  EXPECT_EQ(internal::nextPending(row, enrollment), UploadResult::StorageError);
  noWritePrefix.clear();
  EXPECT_EQ(status().pending, 3u);
  EXPECT_EQ(status().lostRecords, 0u);
  ASSERT_EQ(internal::nextPending(row, enrollment), UploadResult::StorageError);
  EXPECT_EQ(enrollment.token[0], '\0');
  EXPECT_EQ(status().pending, 2u);
  EXPECT_EQ(status().lostRecords, 1u);

  // A valid sector for the wrong sequence also proves a missing pending row.
  constexpr size_t SECTOR = 512;
  auto& journal = Storage.files.at(JOURNAL);
  std::copy(journal.begin() + SECTOR * 2, journal.begin() + SECTOR * 3, journal.begin() + SECTOR);
  ASSERT_EQ(internal::nextPending(row, enrollment), UploadResult::StorageError);
  EXPECT_EQ(status().pending, 1u);
  EXPECT_EQ(status().lostRecords, 2u);
  ASSERT_EQ(internal::nextPending(row, enrollment), UploadResult::Uploaded);
  EXPECT_EQ(row.sequence, 3u);
  ASSERT_TRUE(internal::retire(row, internal::RemoteDisposition::Accepted, today));
  EXPECT_EQ(internal::nextPending(row, enrollment), UploadResult::NothingPending);
  EXPECT_EQ(enrollment.token[0], '\0');
  EXPECT_EQ(status().lostRecords, 2u);
}

TEST(ReadingStatsJournal, OnlyBoundRemoteDispositionsRetirePendingRecords) {
  using internal::classifyRemoteReply;
  using internal::RemoteDisposition;
  EXPECT_EQ(classifyRemoteReply(409, A, A, "identity_conflict"), RemoteDisposition::Quarantined);
  EXPECT_EQ(classifyRemoteReply(422, A, A, "observation_expired"), RemoteDisposition::Quarantined);
  EXPECT_EQ(classifyRemoteReply(409, A, B, "identity_conflict"), RemoteDisposition::Unknown);
  EXPECT_EQ(classifyRemoteReply(422, A, {}, "observation_expired"), RemoteDisposition::Unknown);
  EXPECT_EQ(classifyRemoteReply(422, A, A, "invalid_observation"), RemoteDisposition::Unknown);
  EXPECT_EQ(classifyRemoteReply(409, A, A, "observation_expired"), RemoteDisposition::Unknown);
  EXPECT_EQ(classifyRemoteReply(401, A, A, "identity_conflict"), RemoteDisposition::Unknown);
  EXPECT_EQ(classifyRemoteReply(503, A, A, "observation_expired"), RemoteDisposition::Unknown);
  EXPECT_EQ(classifyRemoteReply(200, A, A, {}), RemoteDisposition::Accepted);

  today = TEST_DAY;
  Storage.files.clear();
  ASSERT_TRUE(setCaptureEnabled(true));
  enroll(status(), A);
  for (unsigned i = 0; i < 3; ++i) ASSERT_TRUE(appendVisit(visit(6000), BOOK));
  internal::Record row;
  internal::Enrollment enrollment;
  ASSERT_EQ(internal::nextPending(row, enrollment), UploadResult::Uploaded);
  ASSERT_TRUE(internal::retire(row, RemoteDisposition::Accepted, today));
  ASSERT_EQ(internal::nextPending(row, enrollment), UploadResult::Uploaded);
  auto wrong = row;
  wrong.id[0] ^= 1;
  EXPECT_FALSE(internal::retire(wrong, RemoteDisposition::Quarantined, today + 1));
  EXPECT_FALSE(internal::retire(row, RemoteDisposition::Unknown, today + 1));
  const auto pendingId = row.id;
  noWritePrefix = "/.crosspoint/reading-state";
  EXPECT_FALSE(internal::retire(row, RemoteDisposition::Quarantined, today + 1));
  noWritePrefix.clear();
  ASSERT_EQ(internal::nextPending(row, enrollment), UploadResult::Uploaded);
  EXPECT_EQ(row.id, pendingId);
  EXPECT_EQ(status().pending, 2u);
  ASSERT_TRUE(internal::retire(row, RemoteDisposition::Quarantined, today + 1));
  EXPECT_FALSE(internal::retire(row, RemoteDisposition::Quarantined, today + 1));
  EXPECT_EQ(status().quarantined, 1u);
  EXPECT_EQ(status().pending, 1u);
  EXPECT_EQ(status().lastAckUnixSeconds, today);
  EXPECT_EQ(summarize(Period::ThisBook, BOOK).visits, 3u);
  ASSERT_EQ(internal::nextPending(row, enrollment), UploadResult::Uploaded);
  EXPECT_EQ(row.sequence, 3u);
}

TEST(ReadingStatsJournal, PairingPreservesPendingCredentialsAndOnlyEnrollsNewVisits) {
  constexpr char STAGED[] = "/.crosspoint/reading-upload.conf.pair";
  constexpr char TEMP[] = "/.crosspoint/reading-upload.conf.pair.tmp";
  today = TEST_DAY;
  Storage.files.clear();
  ASSERT_TRUE(setCaptureEnabled(true));
  const auto reader = status();
  ASSERT_TRUE(appendVisit(visit(20000), BOOK));
  Storage.writeText("/A.epub.reading-id", "42\n");

  internal::PairingRequest first;
  internal::PairingRequest retry;
  shortWritePath = TEMP;
  shortWriteSize = 20;
  EXPECT_FALSE(internal::preparePairing(reader, first));
  shortWritePath.clear();
  EXPECT_FALSE(Storage.exists(STAGED));
  ASSERT_TRUE(internal::preparePairing(reader, first));
  ASSERT_TRUE(Storage.exists(STAGED));
  EXPECT_FALSE(status().uploadEnrolled);
  ASSERT_TRUE(internal::preparePairing(reader, retry));
  EXPECT_STREQ(first.origin, reader.origin);
  EXPECT_STREQ(first.card, reader.cardId);
  EXPECT_STREQ(first.consent, retry.consent);
  EXPECT_STREQ(first.tokenHash, retry.tokenHash);
  EXPECT_EQ(strlen(first.tokenHash), 64U);

  const auto originalFiles = Storage.files;
  Storage.files.clear();
  ASSERT_TRUE(setCaptureEnabled(true));
  EXPECT_NE(std::string(status().cardId), first.card);
  EXPECT_FALSE(internal::preparePairing(reader, retry));
  EXPECT_NE(internal::finishPairing(first, internal::PairingReply::Accepted), PairingResult::Paired);
  EXPECT_FALSE(Storage.exists(ENROLLMENT));

  Storage.files = originalFiles;
  enroll(reader, B);
  const auto manualEnrollment = Storage.files.at(ENROLLMENT);
  EXPECT_NE(internal::finishPairing(first, internal::PairingReply::Accepted), PairingResult::Paired);
  EXPECT_EQ(Storage.files.at(ENROLLMENT), manualEnrollment);
  EXPECT_TRUE(Storage.remove(ENROLLMENT));

  retry = first;
  retry.tokenHash[0] = first.tokenHash[0] == '0' ? '1' : '0';
  EXPECT_NE(internal::finishPairing(retry, internal::PairingReply::Accepted), PairingResult::Paired);
  EXPECT_TRUE(Storage.exists(STAGED));

  EXPECT_EQ(internal::finishPairing(first, internal::PairingReply::Accepted), PairingResult::Paired);
  EXPECT_FALSE(Storage.exists(STAGED));
  EXPECT_TRUE(status().uploadEnrolled);
  EXPECT_EQ(status().pending, 0U);
  ASSERT_TRUE(appendVisit(visit(20000), BOOK));
  internal::Record row;
  internal::Enrollment enrollment;
  EXPECT_EQ(internal::nextPending(row, enrollment), UploadResult::Uploaded);
  EXPECT_EQ(row.sequence, 2U);
  EXPECT_EQ(row.bookId, 0U);
}

TEST(ReadingStatsJournal, ClearsOnlyTheExactRetiredPairingCandidate) {
  constexpr char STAGED[] = "/.crosspoint/reading-upload.conf.pair";
  Storage.files.clear();
  ASSERT_TRUE(setCaptureEnabled(true));
  const auto reader = status();
  internal::PairingRequest first;
  EXPECT_FALSE(internal::preparePairing(reader, first, [] { return true; }));
  EXPECT_FALSE(Storage.exists(STAGED));
  ASSERT_TRUE(internal::preparePairing(reader, first));

  auto other = first;
  other.consent[0] = first.consent[0] == '0' ? '1' : '0';
  EXPECT_NE(internal::finishPairing(other, internal::PairingReply::Retired), PairingResult::Retired);
  EXPECT_TRUE(Storage.exists(STAGED));
  enroll(reader, B);
  EXPECT_NE(internal::finishPairing(first, internal::PairingReply::Retired), PairingResult::Retired);
  EXPECT_TRUE(Storage.exists(STAGED));
  ASSERT_TRUE(Storage.remove(ENROLLMENT));

  EXPECT_EQ(internal::finishPairing(first, internal::PairingReply::Retired), PairingResult::Retired);
  EXPECT_FALSE(Storage.exists(STAGED));
  EXPECT_FALSE(Storage.exists(ENROLLMENT));
  ASSERT_TRUE(internal::preparePairing(reader, other));
  EXPECT_NE(std::string(other.consent), first.consent);
  EXPECT_NE(std::string(other.tokenHash), first.tokenHash);
  EXPECT_NE(internal::finishPairing(first, internal::PairingReply::Retired), PairingResult::Retired);
  EXPECT_TRUE(Storage.exists(STAGED));
}
