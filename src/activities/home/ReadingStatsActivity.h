#pragma once

#include <esp_wifi_types.h>

#include "activities/UiTabListActivity.h"
#include "stats/ReadingStats.h"

struct RecentBook;

class ReadingStatsActivity final : public UiTabListActivity {
 public:
  explicit ReadingStatsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiTabListActivity("ReadingStats", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void prepareForSleep() override;

 private:
  enum class Tab { Today, ThisWeek, ThisBook, Setup };
  enum class SummaryState { Loading, Ready, Unavailable };
  enum class SummaryRow { Visits, Credited, Foreground, Short, LowCredit, ZeroTurns, UnknownTime, Coverage, Count };
  enum class NetworkAction { None, Pair, Upload };
  enum class SetupRow {
    Capture,
    Upload,
    Pending,
    OldestPending,
    LastAck,
    Quarantined,
    Lost,
    Expired,
    Origin,
    Card,
    Count
  };

  GfxRenderer::Orientation previousOrientation = GfxRenderer::Orientation::Portrait;
  const RecentBook* recent = nullptr;
  int tabIndex = 0;
  readingStats::SummaryQuery query;
  readingStats::Totals totals;
  readingStats::Status status;
  SummaryState summaryState = SummaryState::Loading;
  const char* captureFeedback = nullptr;
  const char* uploadFeedback = nullptr;
  wifi_mode_t priorWifiMode = WIFI_MODE_NULL;
  bool ownsWifi = false;
  NetworkAction queuedAction = NetworkAction::None;
  char rowValue[28]{};

  Tab tabFor(int index) const;
  int tabCount() const override;
  int activeTab() const override { return tabIndex; }
  const char* tabLabel(int index) const override;
  void onTabAction(int index) override;
  void stepTab(int direction) override;
  bool handleButtons() override;
  bool handleCustomInput() override;
  void onBackButton() override;
  bool handleHomeGesture() override;
  int listCount() const override;
  const char* headerTitle() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void provideSummaryRow(SummaryRow row, freeink::ui::ListItem& item);
  void provideSetupRow(SetupRow row, freeink::ui::ListItem& item);
  void writeCount(freeink::ui::ListItem& item, uint32_t count);
  void writeDuration(freeink::ui::ListItem& item, uint64_t milliseconds);
  void writeTimestamp(freeink::ui::ListItem& item, uint64_t seconds);
  bool beginSummary(Tab tab);
  void advanceSummary();
  void toggleCapture();
  void startNetworkAction();
  void runNetworkAction();
  void restoreWifi();
  void publishUploadFeedback(const char* feedback);
};
