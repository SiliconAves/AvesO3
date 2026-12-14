#include "Ao3RefreshActivity.h"

#include <Epub.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>
#include <cstdio>

#include "../../Ao3CompactIndexRecord.h"
#include "../../Ao3Librarian.h"
#include "../../Ao3Paths.h"
#include "../../Ao3UpdateTracker.h"
#include "../../components/UITheme.h"
#include "../../fontIds.h"

namespace {
constexpr const char* kIndexes[] = {Ao3Paths::MAIN_INDEX, Ao3Paths::BOOKMARKS_INDEX,
                                     Ao3Paths::REPOSITORY_INDEX};
constexpr uint8_t kIndexCount = sizeof(kIndexes) / sizeof(kIndexes[0]);
}  // namespace

void Ao3RefreshActivity::onEnter() {
  Activity::onEnter();
  resetUi();
  state = State::SCANNING;
  indexNumber = 0;
  recordNumber = 0;
  openNextIndex();
  requestUpdate(true);
}

bool Ao3RefreshActivity::openNextIndex() {
  if (indexFile) indexFile.close();
  while (indexNumber < kIndexCount) {
    const char* path = kIndexes[indexNumber++];
    Ao3Librarian::IndexInfo info;
    if (!Ao3Librarian::inspectIndex(path, info) ||
        info.health == Ao3Librarian::IndexHealth::CORRUPT) {
      failureCount++;
      continue;
    }
    if (info.health == Ao3Librarian::IndexHealth::MISSING) continue;
    if (info.health == Ao3Librarian::IndexHealth::OVER_CAPACITY) {
      skippedReadOnlyIndexes++;
      continue;
    }
    indexFile = Storage.open(path);
    if (!indexFile || !indexFile.seek(INDEX_HEADER_SIZE)) {
      failureCount++;
      continue;
    }
    recordCount = info.recordCount;
    recordNumber = 0;
    return true;
  }
  state = State::COMPLETE;
  requestUpdate(true);
  return false;
}

bool Ao3RefreshActivity::refreshBook(uint32_t cacheHash) {
  std::string path;
  if (!Ao3Librarian::readPathForHash(cacheHash, path) || !Storage.exists(path.c_str())) return false;
  currentBook = path;

  Ao3UpdateTracker::Snapshot snapshot;
  bool baselineMissing = false;
  if (!Ao3UpdateTracker::needsRefresh(path, snapshot, baselineMissing)) {
    if (baselineMissing) {
      Epub known(path, "/.crosspoint");
      if (Ao3UpdateTracker::capture(path, known.getAo3WorkId())) initializedCount++;
    }
    return true;
  }

  Ao3UpdateTracker::invalidateContentCache(path);
  Epub epub(path, "/.crosspoint");
  if (!epub.load(true, true, true)) return false;
  const std::string workId = epub.getAo3WorkId();
  const uint64_t newWorkIdHash = Ao3UpdateTracker::hashWorkId(workId);
  if (snapshot.workIdHash && newWorkIdHash && snapshot.workIdHash != newWorkIdHash) {
    Ao3UpdateTracker::recordDuplicateCandidate(path, workId, "work-id-mismatch");
    return false;
  }
  if (!Ao3Librarian::scrape(epub, true)) return false;
  Ao3UpdateTracker::clearChanged(path);
  refreshedCount++;
  return true;
}

void Ao3RefreshActivity::processNextRecord() {
  if (!indexFile || recordNumber >= recordCount) {
    openNextIndex();
    return;
  }
  CompactIndexRecord rec;
  if (indexFile.read(&rec, sizeof(rec)) != sizeof(rec)) {
    failureCount++;
    openNextIndex();
    return;
  }
  recordNumber++;
  if (rec.flags & AO3_FLAG_TOMBSTONE) return;
  inspectedCount++;
  if (!refreshBook(rec.cacheHash)) failureCount++;
  if ((inspectedCount & 0x07) == 0) requestUpdate();
}

void Ao3RefreshActivity::loop() {
  if (state == State::COMPLETE) {
    int x = 0;
    int y = 0;
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm) ||
        mappedInput.wasScreenTapped(x, y)) {
      finish();
    }
    return;
  }
  processNextRecord();
}

void Ao3RefreshActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 "Refresh Updated EPUBs");
  char line[96];
  if (state == State::SCANNING) {
    snprintf(line, sizeof(line), "%lu books checked", static_cast<unsigned long>(inspectedCount));
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 35, line);
    snprintf(line, sizeof(line), "%lu refreshed, %lu baselines added",
             static_cast<unsigned long>(refreshedCount), static_cast<unsigned long>(initializedCount));
    renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2, line);
    if (!currentBook.empty()) {
      const size_t slash = currentBook.find_last_of('/');
      const char* name = slash == std::string::npos ? currentBook.c_str() : currentBook.c_str() + slash + 1;
      renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2 + 28,
                                renderer.truncatedText(SMALL_FONT_ID, name,
                                                       renderer.getScreenWidth() - 40).c_str());
    }
  } else {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 45, "Refresh complete");
    snprintf(line, sizeof(line), "%lu updated; %lu failed",
             static_cast<unsigned long>(refreshedCount), static_cast<unsigned long>(failureCount));
    renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2 - 10, line);
    snprintf(line, sizeof(line), "%lu unchanged baselines recorded",
             static_cast<unsigned long>(initializedCount));
    renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2 + 18, line);
    if (skippedReadOnlyIndexes) {
      renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2 + 46,
                                "Over-capacity indexes were left read-only.");
    }
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "Done", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
  renderer.displayBuffer();
}
