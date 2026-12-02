#include "ReadingStatsActivity.h"

#include <HalGPIO.h>
#include <I18n.h>
#include <Memory.h>
#include <WiFi.h>

#include <cstdio>
#include <ctime>

#include "RecentBooksStore.h"
#include "activities/network/WifiSelectionActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;
using readingStats::PairingResult;
using readingStats::UploadResult;

namespace {
const char* uploadResultText(const UploadResult result) {
  switch (result) {
    case UploadResult::Uploaded:
      return tr(STR_STATS_UPLOAD_DONE);
    case UploadResult::NothingPending:
      return tr(STR_STATS_UPLOAD_EMPTY);
    case UploadResult::NotEnrolled:
      return tr(STR_STATS_UPLOAD_UNPAIRED);
    case UploadResult::Offline:
      return tr(STR_CLOCK_SYNC_NO_WIFI);
    case UploadResult::Retry:
      return tr(STR_STATS_UPLOAD_RETRY);
    case UploadResult::Rejected:
      return tr(STR_STATS_UPLOAD_REJECTED);
    case UploadResult::StorageError:
      return tr(STR_STATS_STORAGE_UNAVAILABLE);
    case UploadResult::Cancelled:
      return tr(STR_STATS_UPLOAD_CANCELLED);
  }
  return nullptr;
}
const char* pairingResultText(const PairingResult result) {
  switch (result) {
    case PairingResult::Paired:
      return tr(STR_STATS_PAIR_DONE);
    case PairingResult::Retired:
      return tr(STR_STATS_PAIR_RETIRED);
    case PairingResult::Unavailable:
      return tr(STR_STATS_PAIR_UNAVAILABLE);
    case PairingResult::Retry:
      return tr(STR_STATS_PAIR_RETRY);
    case PairingResult::NeedsApproval:
      return tr(STR_STATS_PAIR_APPROVAL);
    case PairingResult::Conflict:
      return tr(STR_STATS_PAIR_CONFLICT);
    case PairingResult::StorageError:
      return tr(STR_STATS_STORAGE_UNAVAILABLE);
    case PairingResult::Cancelled:
      return tr(STR_STATS_PAIR_CANCELLED);
  }
  return nullptr;
}
}  // namespace

void ReadingStatsActivity::onEnter() {
  previousOrientation = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);
  // The recent-books store is unchanged by this screen and its Wi-Fi child.
  for (const auto& book : RECENT_BOOKS.getBooks()) {
    if (RecentBooksStore::isMissing(book)) continue;
    recent = &book;
    break;
  }
  status = readingStats::status();
  summaryState = beginSummary(Tab::Today) ? SummaryState::Loading : SummaryState::Unavailable;
  UiTabListActivity::onEnter();
}

void ReadingStatsActivity::onExit() {
  restoreWifi();
  renderer.setOrientation(previousOrientation);
  UiTabListActivity::onExit();
}

void ReadingStatsActivity::prepareForSleep() {
  queuedAction = NetworkAction::None;
  restoreWifi();
}

ReadingStatsActivity::Tab ReadingStatsActivity::tabFor(const int index) const {
  if (!recent && index == 2) return Tab::Setup;
  return static_cast<Tab>(index);
}

int ReadingStatsActivity::tabCount() const { return recent ? 4 : 3; }

const char* ReadingStatsActivity::tabLabel(const int index) const {
  switch (tabFor(index)) {
    case Tab::Today:
      return tr(STR_STATS_TODAY);
    case Tab::ThisWeek:
      return tr(STR_STATS_WEEK);
    case Tab::ThisBook:
      return tr(STR_STATS_BOOK);
    case Tab::Setup:
      return tr(STR_STATS_SETUP);
  }
  return "";
}

void ReadingStatsActivity::onTabAction(const int index) {
  if (index == tabIndex) return;
  closeRouting();
  app.clearTapFlash();
  const auto tab = tabFor(index);
  const bool available = beginSummary(tab);
  const auto currentStatus = tab == Tab::Setup ? readingStats::status() : status;
  {
    RenderLock lock(*this);
    tabIndex = index;
    summaryState = available ? SummaryState::Loading : SummaryState::Unavailable;
    status = currentStatus;
  }
  requestUpdate();
}

void ReadingStatsActivity::stepTab(const int direction) {
  onTabAction((tabIndex + tabCount() + direction) % tabCount());
}

bool ReadingStatsActivity::handleButtons() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    onBackButton();
    return true;
  }
  if (!mappedInput.wasReleased(MappedInputManager::Button::Confirm)) return false;
  if (ringPos() == 0) {
    stepTab(1);
  } else {
    activateIndex(ringPos() - 1);
  }
  return true;
}

bool ReadingStatsActivity::handleCustomInput() {
  if (queuedAction != NetworkAction::None && !mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    runNetworkAction();
    return true;
  }
  if (tabFor(tabIndex) != Tab::Setup && summaryState == SummaryState::Loading) advanceSummary();
  return false;
}

void ReadingStatsActivity::onBackButton() {
  queuedAction = NetworkAction::None;
  restoreWifi();
  activityManager.goHome(HomeMenuItem::READING_STATS);
}

bool ReadingStatsActivity::handleHomeGesture() {
  onBackButton();
  return true;
}

int ReadingStatsActivity::listCount() const {
  if (tabFor(tabIndex) == Tab::Setup) return static_cast<int>(SetupRow::Count);
  if (summaryState != SummaryState::Ready) return 1;
  return static_cast<int>(SummaryRow::Count);
}

const char* ReadingStatsActivity::headerTitle() const { return tr(STR_READING_STATS); }

void ReadingStatsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true);
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight),
      static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
      static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height)), static_cast<int16_t>(safe.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));
  buildTabBar(screen);

  fui::ListProps props;
  props.count = static_cast<uint16_t>(listCount());
  props.action = tabFor(tabIndex) == Tab::Setup ? ACTION_ROW : fui::NO_ACTION;
  props.inputMask = fui::InputTouch;
  props.subtitleText = screen.theme().smallText;
  props.subtitleText.maxLines = 3;
  props.rowProviderCtx = this;
  props.rowProvider = [](void* context, uint16_t index, fui::ListItem& item) {
    auto& self = *static_cast<ReadingStatsActivity*>(context);
    item.actionValue = static_cast<int16_t>(index);
    if (self.tabFor(self.tabIndex) == Tab::Setup) {
      self.provideSetupRow(static_cast<SetupRow>(index), item);
    } else if (self.summaryState == SummaryState::Ready) {
      self.provideSummaryRow(static_cast<SummaryRow>(index), item);
    } else {
      item.label = self.summaryState == SummaryState::Loading ? tr(STR_LOADING) : tr(STR_STATS_STORAGE_UNAVAILABLE);
    }
  };
  syncTabListViewport(screen, props);
  screen.list(props);
}

void ReadingStatsActivity::activateIndex(const int index) {
  if (tabFor(tabIndex) != Tab::Setup) return;
  if (index == static_cast<int>(SetupRow::Capture)) {
    app.clearTapFlash();
    toggleCapture();
  } else if (index == static_cast<int>(SetupRow::Upload)) {
    app.clearTapFlash();
    startNetworkAction();
  }
}

void ReadingStatsActivity::provideSummaryRow(const SummaryRow row, fui::ListItem& item) {
  const bool thisBook = tabFor(tabIndex) == Tab::ThisBook;
  const bool dated = totals.clockAvailable || thisBook;
  switch (row) {
    case SummaryRow::Visits:
      item.label = tr(STR_STATS_VISITS);
      if (!dated) {
        item.subtitle = tr(STR_STATS_CLOCK_REQUIRED);
        return;
      }
      item.subtitle = thisBook ? recent->title.c_str() : tr(STR_STATS_LOCAL_START);
      writeCount(item, totals.visits);
      return;
    case SummaryRow::Credited:
      item.label = tr(STR_STATS_CREDITED);
      item.subtitle = tr(STR_STATS_CREDITED_EXPLAINED);
      if (dated) writeDuration(item, totals.creditedMs);
      return;
    case SummaryRow::Foreground:
      item.label = tr(STR_STATS_FOREGROUND);
      item.subtitle = tr(STR_STATS_FOREGROUND_EXPLAINED);
      if (dated) writeDuration(item, totals.foregroundMs);
      return;
    case SummaryRow::Short:
      item.label = tr(STR_STATS_SHORT);
      item.subtitle = tr(STR_STATS_SHORT_EXPLAINED);
      if (dated) writeCount(item, totals.shortVisits);
      return;
    case SummaryRow::LowCredit:
      item.label = tr(STR_STATS_LOW_CREDIT);
      item.subtitle = tr(STR_STATS_LOW_CREDIT_EXPLAINED);
      if (dated) writeCount(item, totals.lowCreditVisits);
      return;
    case SummaryRow::ZeroTurns:
      item.label = tr(STR_STATS_ZERO_TURNS);
      item.subtitle = tr(STR_STATS_ZERO_TURNS_EXPLAINED);
      if (dated) writeCount(item, totals.zeroTurnVisits);
      return;
    case SummaryRow::UnknownTime:
      item.label = tr(STR_STATS_TIME_UNKNOWN);
      item.subtitle = tr(STR_STATS_TIME_UNKNOWN_EXPLAINED);
      writeCount(item, totals.unknownTimeVisits);
      return;
    case SummaryRow::Coverage:
      item.label = tr(STR_STATS_COVERAGE);
      item.subtitle = tr(STR_STATS_COVERAGE_EXPLAINED);
      if (totals.unavailableRecords != 0) writeCount(item, totals.unavailableRecords);
      return;
    case SummaryRow::Count:
      return;
  }
}

void ReadingStatsActivity::provideSetupRow(const SetupRow row, fui::ListItem& item) {
  switch (row) {
    case SetupRow::Capture:
      item.label = tr(STR_STATS_LOCAL_CAPTURE);
      item.subtitle = captureFeedback ? captureFeedback : tr(STR_STATS_LOCAL_CAPTURE_EXPLAINED);
      item.toggle = true;
      item.toggleChecked = status.captureEnabled;
      return;
    case SetupRow::Upload:
      item.label = status.uploadEnrolled ? tr(STR_STATS_UPLOAD) : tr(STR_STATS_PAIR);
      item.subtitle = uploadFeedback          ? uploadFeedback
                      : status.uploadEnrolled ? tr(STR_STATS_UPLOAD_ENROLLED)
                                              : tr(STR_STATS_UPLOAD_UNPAIRED);
      return;
    case SetupRow::Pending:
      item.label = tr(STR_STATS_PENDING);
      writeCount(item, status.pending);
      break;
    case SetupRow::OldestPending:
      item.label = tr(STR_STATS_OLDEST_PENDING);
      writeTimestamp(item, status.oldestPendingUnixSeconds);
      break;
    case SetupRow::LastAck:
      item.label = tr(STR_STATS_LAST_ACK);
      writeTimestamp(item, status.lastAckUnixSeconds);
      break;
    case SetupRow::Quarantined:
      item.label = tr(STR_STATS_QUARANTINED);
      item.subtitle = tr(STR_STATS_QUARANTINED_EXPLAINED);
      writeCount(item, status.quarantined);
      break;
    case SetupRow::Lost:
      item.label = tr(STR_STATS_LOST);
      writeCount(item, status.lostRecords);
      break;
    case SetupRow::Expired:
      item.label = tr(STR_STATS_EXPIRED);
      writeCount(item, status.expiredLocalRecords);
      break;
    case SetupRow::Origin:
      item.label = tr(STR_STATS_ORIGIN);
      item.subtitle = status.origin;
      break;
    case SetupRow::Card:
      item.label = tr(STR_STATS_CARD);
      item.subtitle = status.cardId;
      break;
    case SetupRow::Count:
      return;
  }
  item.enabled = false;
}

void ReadingStatsActivity::writeCount(fui::ListItem& item, const uint32_t count) {
  snprintf(rowValue, sizeof(rowValue), "%lu", static_cast<unsigned long>(count));
  item.value = rowValue;
}

void ReadingStatsActivity::writeDuration(fui::ListItem& item, const uint64_t milliseconds) {
  const auto seconds = milliseconds / 1000;
  if (milliseconds && !seconds) {
    item.value = tr(STR_STATS_SUBSECOND);
    return;
  }
  snprintf(rowValue, sizeof(rowValue), "%llu:%02llu:%02llu", static_cast<unsigned long long>(seconds / 3600),
           static_cast<unsigned long long>(seconds / 60 % 60), static_cast<unsigned long long>(seconds % 60));
  item.value = rowValue;
}

void ReadingStatsActivity::writeTimestamp(fui::ListItem& item, const uint64_t seconds) {
  const time_t timestamp = static_cast<time_t>(seconds);
  tm local{};
  if (timestamp > 0 && localtime_r(&timestamp, &local) &&
      strftime(rowValue, sizeof(rowValue), "%Y-%m-%d %H:%M", &local)) {
    item.value = rowValue;
  }
}

bool ReadingStatsActivity::beginSummary(const Tab tab) {
  using readingStats::Period;
  switch (tab) {
    case Tab::Today:
      return query.begin(Period::Today);
    case Tab::ThisWeek:
      return query.begin(Period::ThisWeek);
    case Tab::ThisBook:
      return query.begin(Period::ThisBook, recent->path);
    case Tab::Setup:
      return false;
  }
  return false;
}

void ReadingStatsActivity::advanceSummary() {
  const auto progress = query.readSummaryPage();
  if (progress == readingStats::SummaryProgress::More) return;
  {
    RenderLock lock(*this);
    totals = query.totals();
    summaryState = progress == readingStats::SummaryProgress::Done ? SummaryState::Ready : SummaryState::Unavailable;
  }
  requestUpdate();
}

void ReadingStatsActivity::toggleCapture() {
  const bool saved = readingStats::setCaptureEnabled(!status.captureEnabled);
  const auto currentStatus = readingStats::status();
  {
    RenderLock lock(*this);
    status = currentStatus;
    captureFeedback = saved ? nullptr : tr(STR_STATS_CAPTURE_FAILED);
    uploadFeedback = nullptr;
  }
  requestUpdate();
}

void ReadingStatsActivity::startNetworkAction() {
  const auto currentStatus = readingStats::status();
  if (!currentStatus.storageAvailable) return publishUploadFeedback(tr(STR_STATS_STORAGE_UNAVAILABLE));
  if (!currentStatus.uploadEnrolled && !currentStatus.captureEnabled) {
    return publishUploadFeedback(tr(STR_STATS_PAIR_CAPTURE));
  }
  if (currentStatus.uploadEnrolled && !currentStatus.pending) {
    return publishUploadFeedback(tr(STR_STATS_UPLOAD_EMPTY));
  }
  const auto action = currentStatus.uploadEnrolled ? NetworkAction::Upload : NetworkAction::Pair;
  {
    RenderLock lock(*this);
    status = currentStatus;
  }

  if (WiFi.status() == WL_CONNECTED) {
    queuedAction = action;
    return;
  }

  priorWifiMode = WiFi.getMode();
  if (priorWifiMode != WIFI_MODE_NULL && priorWifiMode != WIFI_MODE_STA) {
    return publishUploadFeedback(tr(STR_CLOCK_SYNC_NO_WIFI));
  }
  auto selection = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!selection) {
    LOG_ERR("STAT", "OOM: Wi-Fi selection (%u bytes)", static_cast<unsigned>(sizeof(WifiSelectionActivity)));
    return publishUploadFeedback(action == NetworkAction::Pair ? tr(STR_STATS_PAIR_RETRY) : tr(STR_STATS_UPLOAD_RETRY));
  }

  ownsWifi = true;
  startActivityForResult(std::move(selection), [this, action](const ActivityResult& result) {
    if (result.isCancelled) {
      restoreWifi();
      publishUploadFeedback(action == NetworkAction::Pair ? tr(STR_STATS_PAIR_CANCELLED)
                                                          : tr(STR_STATS_UPLOAD_CANCELLED));
      return;
    }
    queuedAction = action;
  });
}

void ReadingStatsActivity::runNetworkAction() {
  const auto action = queuedAction;
  queuedAction = NetworkAction::None;
  const auto expected = status;
  const auto cancel = [] { return gpio.rawInputActive(); };
  const char* feedback;
  if (action == NetworkAction::Pair) {
    publishUploadFeedback(tr(STR_STATS_PAIRING));
    requestUpdateAndWait();
    feedback = pairingResultText(readingStats::pairUpload(expected, cancel));
  } else {
    publishUploadFeedback(tr(STR_STATS_UPLOADING));
    requestUpdateAndWait();
    feedback = uploadResultText(readingStats::uploadPending(cancel));
  }
  restoreWifi();
  publishUploadFeedback(feedback);
}

void ReadingStatsActivity::restoreWifi() {
  if (!ownsWifi) return;
  ownsWifi = false;
  WiFi.disconnect(false);
  WiFi.mode(priorWifiMode);
}

void ReadingStatsActivity::publishUploadFeedback(const char* feedback) {
  const auto currentStatus = readingStats::status();
  {
    RenderLock lock(*this);
    status = currentStatus;
    uploadFeedback = feedback;
  }
  requestUpdate();
}
