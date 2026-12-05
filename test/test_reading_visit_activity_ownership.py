"""Exercise the firmware's reading-visit transitions with reader-context overlays."""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
ACTIVITIES = ROOT / "src/activities"


def definition(path, signature):
    source = (ACTIVITIES / path).read_text()
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def inline_definition(path, signature):
    return next(line for line in (ACTIVITIES / path).read_text().splitlines() if signature in line)


HARNESS = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <memory>
#include <string>
#include <vector>

#include "ReadingVisit.h"
using readingStats::ReadingVisitEnd;
using readingStats::ReadingVisitPageEnd;

struct ReaderActivity;

struct Activity {
  virtual ~Activity() = default;
  virtual bool isReaderActivity() const { return false; }
BOOK_READER_DEFAULT
};

struct ClipSelectionActivity : Activity {
CLIP_CONTEXT
};

struct IntervalSelectionActivity : Activity {
  bool readerActivity = true;
INTERVAL_CONTEXT
};

struct ReaderActivity : Activity {
  using End = ReadingVisitEnd;
  explicit ReaderActivity(const char* path) : bookPath(path) {}
  bool isReaderActivity() const final { return true; }
BOOK_READER_OVERRIDE

  std::string bookPath;
  int pauses = 0;
  int closes = 0;
  End reason = End::Exit;
  uint64_t closedUs = 0;
  uint64_t closedUtc = 0;
  void pauseReadingVisit(ReadingVisitPageEnd reason) {
    assert(reason == ReadingVisitPageEnd::Overlay);
    ++pauses;
  }
  void closeReadingVisit(End value, uint64_t timeUs = 0, uint64_t utc = 0) {
    ++closes;
    reason = value;
    closedUs = timeUs;
    closedUtc = utc;
  }
};

namespace HalSystem {
uint64_t monotonicTimeUs() { return 1234000; }
}
namespace trustedtime {
uint64_t observedNow() { return 1796000000; }
}

int xTaskGetCurrentTaskHandle() { return 1; }
int xSemaphoreGetMutexHolder(int mutex) { return mutex; }
struct RenderLock {
  static inline unsigned acquisitions = 0;
  RenderLock() { ++acquisitions; }
};

struct ActivityManager {
  enum class PendingAction { None, Push, Pop, Replace, ReplaceForSleep };
  PendingAction pendingAction = PendingAction::None;
  std::unique_ptr<Activity> currentActivity;
  std::unique_ptr<Activity> pendingActivity;
  std::vector<std::unique_ptr<Activity>> stackActivities;
  std::atomic<bool> endingReadingVisits{false};
  int renderingMutex = 0;

  bool isReaderActivity() const;
  void applyReadingVisitTransition();
  void closeReadingVisits(ReadingVisitEnd reason);
};

READER_CONTEXT
APPLY_VISIT_TRANSITION
CLOSE_VISITS

ReaderActivity& openBook(ActivityManager& manager) {
  auto reader = std::make_unique<ReaderActivity>("/open.epub");
  auto& book = *reader;
  manager.currentActivity = std::move(reader);
  return book;
}

void push(ActivityManager& manager, std::unique_ptr<Activity> activity) {
  manager.pendingAction = ActivityManager::PendingAction::Push;
  manager.pendingActivity = std::move(activity);
  {
    RenderLock lock;
    manager.applyReadingVisitTransition();
  }
  manager.stackActivities.push_back(std::move(manager.currentActivity));
  manager.currentActivity = std::move(manager.pendingActivity);
  manager.pendingAction = ActivityManager::PendingAction::None;
}

int main() {
  for (const auto reason : {ReadingVisitEnd::Sleep, ReadingVisitEnd::Restart}) {
    ActivityManager manager;
    auto& book = openBook(manager);
    push(manager, std::make_unique<ClipSelectionActivity>());
    push(manager, std::make_unique<IntervalSelectionActivity>());
    assert(manager.isReaderActivity());
    assert(book.pauses == 1);
    const auto locksBefore = RenderLock::acquisitions;
    if (reason == ReadingVisitEnd::Restart) manager.renderingMutex = xTaskGetCurrentTaskHandle();
    manager.closeReadingVisits(reason);
    manager.closeReadingVisits(reason);
    assert(book.closes == 1 && book.reason == reason);
    assert(book.closedUs == 1234000 && book.closedUtc == 1796000000);
    assert(RenderLock::acquisitions == locksBefore + (reason == ReadingVisitEnd::Sleep ? 1u : 0u));
  }

  for (bool sameBook : {false, true}) {
    ActivityManager manager;
    auto& book = openBook(manager);
    push(manager, std::make_unique<ClipSelectionActivity>());
    push(manager, std::make_unique<IntervalSelectionActivity>());
    manager.pendingAction = ActivityManager::PendingAction::Replace;
    manager.pendingActivity = std::make_unique<IntervalSelectionActivity>();
    manager.applyReadingVisitTransition();
    assert(book.closes == 0);
    manager.pendingActivity = std::make_unique<ReaderActivity>(sameBook ? "/open.epub" : "/other.epub");
    manager.applyReadingVisitTransition();
    assert(book.closes == 1);
    assert(book.reason == (sameBook ? ReadingVisitEnd::Restart : ReadingVisitEnd::BookSwitch));
  }

  ActivityManager manager;
  manager.currentActivity = std::make_unique<IntervalSelectionActivity>();
  assert(manager.isReaderActivity());
  const auto locksBefore = RenderLock::acquisitions;
  manager.closeReadingVisits(ReadingVisitEnd::Sleep);
  assert(RenderLock::acquisitions == locksBefore);
}
'''


def assert_in_order(source, *steps):
    offset = 0
    for step in steps:
        position = source.find(step, offset)
        assert position >= 0, f"Expected {step!r} after the previous sleep step"
        offset = position + len(step)


def check_sleep_upload_order():
    main_source = ROOT / "src/main.cpp"
    loop = definition(main_source, "void loop()")
    assert_in_order(
        loop,
        "mappedInputManager.powerSleepClick()) {\n    enterDeepSleep();",
        "millis() - lastActivityTime >= sleepTimeoutMs", "enterDeepSleep(true);",
        "millis() >= allowSleepAt && mappedInputManager.powerSleepRequested()", "enterDeepSleep();",
        "loopStartTime >= allowSleepAt && mappedInputManager.wasPowerSingleClick()) {\n    enterDeepSleep();",
    )
    assert_in_order(
        definition(main_source, "void enterDeepSleep(bool fromTimeout = false)"),
        "activityManager.closeReadingVisits(", "deliverSleepPluginEvents(bluetoothStopped);",
        "activityManager.goToSleep(fromTimeout, "
        "fromTimeout && bluetoothStopped ? uploadReadingStatsOnSleep : nullptr);",
        "saveSleepFrameBuffer();", "syncBookOnSleep(bluetoothStopped);",
    )
    assert_in_order(
        definition(main_source, "static void uploadReadingStatsOnSleep()"),
        "readingStats::hasPendingUpload()", "syncEngine::sleepSyncPending()",
        "joinWifiForSleep(false, joinTimeoutMs)", "readingStats::uploadBeforeSleep();",
    )
    manager = "ActivityManager.cpp"
    assert_in_order(
        definition(manager, "void ActivityManager::goToSleep("),
        "std::make_unique<SleepActivity>(renderer, mappedInput, fromTimeout, beforeSleepScreen)", "loop();",
    )
    replacement = definition(manager, "void ActivityManager::loop()").split("} else if (pendingActivity) {", 1)[1]
    assert_in_order(
        replacement, "exitActivity(lock);", "stackActivities.pop_back();",
        "lock.unlock();", "currentActivity->onEnter();",
    )
    assert_in_order(
        definition("boot_sleep/SleepActivity.cpp", "void SleepActivity::onEnter()"),
        "if (beforeSleepScreen) beforeSleepScreen();", "renderLastScreenSleepScreen();",
        "renderer.displayBuffer(kSleepClean);",
    )


def main():
    check_sleep_upload_order()
    manager = "ActivityManager.cpp"
    source = (ACTIVITIES / manager).read_text()
    assert "RenderLock lock;\n      applyReadingVisitTransition();" in source
    harness = HARNESS
    for token, source_text in {
        "BOOK_READER_DEFAULT": inline_definition("Activity.h", "readingVisitOwner()"),
        "BOOK_READER_OVERRIDE": inline_definition("reader/ReaderActivity.h", "readingVisitOwner()"),
        "CLIP_CONTEXT": inline_definition("reader/ClipSelectionActivity.h", "isReaderActivity()"),
        "INTERVAL_CONTEXT": inline_definition("util/IntervalSelectionActivity.h", "isReaderActivity()"),
        "READER_CONTEXT": definition(manager, "bool ActivityManager::isReaderActivity()"),
        "APPLY_VISIT_TRANSITION": definition(manager, "void ActivityManager::applyReadingVisitTransition()"),
        "CLOSE_VISITS": definition(manager, "void ActivityManager::closeReadingVisits("),
    }.items():
        harness = harness.replace(token, source_text)
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        (work / "activity_ownership.cpp").write_text(harness)
        executable = work / "activity_ownership"
        subprocess.run([
            os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
            "-I" + str(ROOT / "src/stats"), str(work / "activity_ownership.cpp"),
            "-o", str(executable),
        ], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
