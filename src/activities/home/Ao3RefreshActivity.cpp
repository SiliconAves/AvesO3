#include "Ao3RefreshActivity.h"

#include <Epub.h>
#include <ArduinoJson.h>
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
  app.on(ACTION_BACK, onActionTrampoline, this);
  app.on(ACTION_CONFIRM, onActionTrampoline, this);
  app.setScreen(buildScreenTrampoline, this);
  inspectedCount = refreshedCount = initializedCount = failureCount = 0;
  skippedReadOnlyIndexes = 0;
  checkedInBatch = 0;
  batchSize = 10;
  const String settings = Storage.readFile("/.crosspoint/ao3_settings.json");
  if (!settings.isEmpty()) {
    JsonDocument doc;
    if (!deserializeJson(doc, settings)) {
      const int size = doc["batchSize"] | 10;
      if (size == 10 || size == 25 || size == 50) batchSize = size;
    }
  }
  currentBook.clear();
  Ao3UpdateTracker::loadMarkedHashes(markedHashes);
  seenHashes.clear();
  state = State::SCANNING;
  indexNumber = 0;
  recordNumber = 0;
  // indexFile is default-constructed on first entry: close() asserts unless open.
  if (indexFile) indexFile.close();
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
  const bool marked = std::binary_search(markedHashes.begin(), markedHashes.end(), cacheHash);
  if (!Ao3UpdateTracker::needsRefresh(path, snapshot, baselineMissing, marked)) {
    if (baselineMissing || snapshot.contentSample == 0) {
      // Existing index sidecar is the proof that metadata is already present.
      // Upgrade v1 baselines (no sampled hash) without parsing the EPUB.
      if (Ao3UpdateTracker::captureCached(path)) {
        if (baselineMissing) initializedCount++;
      } else return false;
    }
    return true;
  }

  // Source changed: drop stale rendered content, never progress.bin.
  Ao3UpdateTracker::invalidateContentCache(path);
  Epub epub(path, "/.crosspoint");
  if (!epub.load(true, true, true)) return false;
  std::string scrapedWorkId;
  if (!Ao3Librarian::scrape(epub, true, nullptr, nullptr, nullptr,
                            snapshot.workIdHash, &scrapedWorkId, false)) return false;
  // Some older EPUBs have the work ID only in their cached AO3 sidecar.
  // Preserve that identity when refreshing metadata without a parsed ID.
  if (scrapedWorkId.empty()) scrapedWorkId = epub.getAo3WorkId();
  // A successful scrape updates the index and baseline; keep the explicit
  // pending mark if baseline storage failed so a later run retries.
  if (!Ao3UpdateTracker::capture(path, scrapedWorkId)) return false;
  if (marked) Ao3UpdateTracker::clearChanged(path);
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
  // Count a physical EPUB once even if older indexes contain duplicate entries.
  const auto where = std::lower_bound(seenHashes.begin(), seenHashes.end(), rec.cacheHash);
  if (where != seenHashes.end() && *where == rec.cacheHash) return;
  seenHashes.insert(where, rec.cacheHash);
  inspectedCount++;
  if (!refreshBook(rec.cacheHash)) failureCount++;
  ++checkedInBatch;
  if (checkedInBatch >= batchSize) {
    state = State::BATCH_COMPLETE;
    requestUpdate(true);
  } else if ((inspectedCount & 0x07) == 0) {
    requestUpdate();
  }
}

void Ao3RefreshActivity::buildScreenTrampoline(UiScreen& screen, void* user) {
  static_cast<Ao3RefreshActivity*>(user)->buildScreen(screen);
}

void Ao3RefreshActivity::buildScreen(UiScreen& screen) {
  if (!mappedInput.hasTouch() || state == State::SCANNING) return;
  if (state == State::BATCH_COMPLETE) {
    const freeink::ui::FooterAction actions[] = {{"Cancel", ACTION_BACK},
                                                 {"Continue", ACTION_CONFIRM}};
    screen.footer(actions, 2);
  } else {
    const freeink::ui::FooterAction actions[] = {{"Done", ACTION_CONFIRM}};
    screen.footer(actions, 1);
  }
}

void Ao3RefreshActivity::onActionTrampoline(const freeink::ui::ActionEvent& event, void* user) {
  static_cast<Ao3RefreshActivity*>(user)->onAction(event);
}

void Ao3RefreshActivity::onAction(const freeink::ui::ActionEvent& event) {
  if (event.action == ACTION_BACK) handleBack();
  if (event.action == ACTION_CONFIRM) handleConfirm();
}

bool Ao3RefreshActivity::handleBack() {
  if (state == State::SCANNING) return false;
  app.clearTapFlash();
  finish();
  return true;
}

bool Ao3RefreshActivity::handleConfirm() {
  if (state == State::BATCH_COMPLETE) {
    app.clearTapFlash();
    checkedInBatch = 0;
    state = State::SCANNING;
    requestUpdate(true);
    return true;
  }
  return handleBack();
}

void Ao3RefreshActivity::loop() {
  if (routeTouch(mappedInput)) return;
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) && handleBack()) return;
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && handleConfirm()) return;
  if (state == State::SCANNING) processNextRecord();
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
  } else if (state == State::BATCH_COMPLETE) {
    snprintf(line, sizeof(line), "%lu books checked. Check next %u?",
             static_cast<unsigned long>(inspectedCount), static_cast<unsigned>(batchSize));
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 35, line);
    snprintf(line, sizeof(line), "%lu refreshed, %lu baselines added; %lu failed",
             static_cast<unsigned long>(refreshedCount), static_cast<unsigned long>(initializedCount),
             static_cast<unsigned long>(failureCount));
    renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2, line);
    if (!mappedInput.hasTouch()) {
      const auto labels = mappedInput.mapLabels("Cancel", "Continue", "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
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
    if (!mappedInput.hasTouch()) {
      const auto labels = mappedInput.mapLabels(tr(STR_BACK), "Done", "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
  }
  renderUi();
  renderer.displayBuffer();
}
