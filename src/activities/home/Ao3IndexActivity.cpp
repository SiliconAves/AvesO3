#include "Ao3IndexActivity.h"
#include "SilentRestart.h"
#include <FontCacheManager.h>
#include <HalStorage.h>
#include <ArduinoJson.h>
#include <Epub.h>
#include <Logging.h>
#include <I18n.h>
#include "../../components/UITheme.h"
#include "../../fontIds.h"

namespace {

  constexpr uint32_t MIN_BLOCK_DIR    = 48 * 1024;
  constexpr uint32_t MIN_BLOCK_SINGLE = 48 * 1024;
  constexpr uint32_t MIN_FREE_HEAP    = 64 * 1024;
  constexpr size_t   DIR_ARENA_BYTES  = 24 * 1024;

  bool pushArenaDir(std::string& arena, const char* relPath, size_t len) {
    if (arena.size() + len + 1 > arena.capacity()) {
      return false;
    }
    arena.append(relPath, len);
    arena.push_back('\0');
    return true;
  }

  bool popArenaDir(std::string& arena, std::string& outRel) {
    if (arena.empty()) return false;
    const size_t endPos = arena.size() - 1;
    size_t startPos = endPos;
    while (startPos > 0 && arena[startPos - 1] != '\0') {
      startPos--;
    }
    outRel.assign(arena.data() + startPos, endPos - startPos);
    arena.resize(startPos);
    return true;
  }

bool isLibraryFull(const char* indexPath = Ao3Paths::MAIN_INDEX) {
  if (!Storage.exists(indexPath)) return false;
  HalFile f;
  if (Storage.openFileForRead("AO3L", indexPath, f)) {
    char magic[4];
    uint8_t version;
    uint16_t recordCount;
    if (f.read(magic, 4) == 4 && f.read(&version, 1) == 1 && f.read((uint8_t*)&recordCount, 2) == 2) {
      // Skip remaining header bytes to reach records
      f.seek(12);
      uint16_t liveCount = 0;
      CompactIndexRecord rec;
      for (uint16_t i = 0; i < recordCount; i++) {
        if (f.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)) break;
        if (!(rec.flags & 0x01)) liveCount++;
      }
      f.close();
      return liveCount >= MAX_LIBRARY_BOOKS;
    }
    f.close();
  }
  return false;
}
} // namespace

void Ao3IndexActivity::onEnter() {
  Activity::onEnter();
  LOG_INF("AO3I", "enter     maxAlloc=%u free=%u", (unsigned)ESP.getMaxAllocHeap(), (unsigned)ESP.getFreeHeap());

  // Initialize FreeInkUI
  resetUi();
  app.on(ACTION_BACK, onActionTrampoline, this);
  app.on(ACTION_CONFIRM, onActionTrampoline, this);
  app.setScreen(buildScreenTrampoline, this);

  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseSdFontCaches();
  state = State::HEAP_CHECK;
  initialized = false;
  requestUpdate(true);
}

// ---------------------------------------------------------------------------
//  Action Handlers (Centralized logic for Touch & Buttons)
// ---------------------------------------------------------------------------

bool Ao3IndexActivity::handleBack() {
  if (state == State::ERROR || state == State::DIR_DISCOVERY_CONFIRM || state == State::DIR_BATCH_COMPLETE) {
    app.clearTapFlash();
    finish();
    return true;
  }
  if (state == State::SINGLE_COMPLETE) {
    app.clearTapFlash();
    Ao3IndexResult res;
    res.indexingCompleted = true;
    res.successfullyIndexed = true;
    setResult(ActivityResult(std::move(res)));
    finish();
    return true;
  }
  return false; // Not a state that processes a Back action
}

bool Ao3IndexActivity::handleConfirm() {
  if (state == State::ERROR) {
    app.clearTapFlash();
    if (errorMessage == "Not enough memory. Please restart the device.") silentRestartToHint();
    else finish();
    return true;
  }
  if (state == State::DIR_COMPLETE) {
    app.clearTapFlash();
    if (!failedBooks.empty()) {
      state = State::DIR_FAILED_LIST;
      requestUpdate(true);
    } else {
      finish();
    }
    return true;
  }
  if (state == State::DIR_FAILED_LIST) {
    app.clearTapFlash();
    finish();
    return true;
  }
  if (state == State::SINGLE_COMPLETE) {
    app.clearTapFlash();
    Ao3IndexResult res;
    res.indexingCompleted = true;
    res.successfullyIndexed = true;
    setResult(ActivityResult(std::move(res)));
    finish();
    return true;
  }
  if (state == State::DIR_DISCOVERY_CONFIRM || state == State::DIR_BATCH_COMPLETE) {
    app.clearTapFlash();
    if (state == State::DIR_DISCOVERY_CONFIRM) {
      successCount = 0;
      failureCount = 0;
      failedBooks.clear();
      failedHashes.clear();
    }
    startDirIndexing();
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
//  FreeInkUI Screen Builder & Callbacks
// ---------------------------------------------------------------------------

void Ao3IndexActivity::buildScreenTrampoline(UiScreen& screen, void* user) {
  static_cast<Ao3IndexActivity*>(user)->buildScreen(screen);
}

void Ao3IndexActivity::buildScreen(UiScreen& screen) {
  if (!mappedInput.hasTouch()) return; // Hardware buttons use GUI.drawButtonHints below

  freeink::ui::FooterAction footerActions[2];
  int count = 0;

  if (state == State::ERROR) {
    if (errorMessage == "Not enough memory. Please restart the device.") {
      footerActions[count++] = {"Reboot", ACTION_CONFIRM};  // handleConfirm() -> silentRestartToHint()
    } else {
      footerActions[count++] = {"Back", ACTION_BACK};
    }
  } else if (state == State::SINGLE_COMPLETE || state == State::DIR_FAILED_LIST || state == State::DIR_COMPLETE) {
    footerActions[count++] = {"Done", ACTION_CONFIRM};
  } else if (state == State::DIR_DISCOVERY_CONFIRM) {
    footerActions[count++] = {"Cancel", ACTION_BACK};
    footerActions[count++] = {"Index", ACTION_CONFIRM};
  } else if (state == State::DIR_BATCH_COMPLETE) {
    footerActions[count++] = {"Cancel", ACTION_BACK};
    footerActions[count++] = {"Continue", ACTION_CONFIRM};
  }

  if (count > 0) {
    screen.footer(footerActions, count);
  }
}

void Ao3IndexActivity::onActionTrampoline(const freeink::ui::ActionEvent& event, void* user) {
  static_cast<Ao3IndexActivity*>(user)->onAction(event);
}

void Ao3IndexActivity::onAction(const freeink::ui::ActionEvent& event) {
  if (event.action == ACTION_BACK) handleBack();
  if (event.action == ACTION_CONFIRM) handleConfirm();
}

// ---------------------------------------------------------------------------
//  Tick Logic & Loop
// ---------------------------------------------------------------------------

void Ao3IndexActivity::runHeapCheck() {
  const uint32_t minBlock = (mode == Ao3IndexMode::DIRECTORY) ? MIN_BLOCK_DIR : MIN_BLOCK_SINGLE;
  const uint32_t blk = ESP.getMaxAllocHeap();
  const uint32_t freeHeap = ESP.getFreeHeap();
  LOG_INF("AO3I", "gate      maxAlloc=%u free=%u min=%u", (unsigned)blk, (unsigned)freeHeap, (unsigned)minBlock);
  if (blk < minBlock || freeHeap < MIN_FREE_HEAP) {
    gateBlockKb_ = blk / 1024;
    state = State::ERROR;
    errorMessage = "Not enough memory. Please restart the device.";
    return;
  }

  if (mode == Ao3IndexMode::SINGLE) {
    if (isLibraryFull(targetIndexPath())) {
      // Build index hashes to check if this specific file is already indexed
      buildIndexedHashes();
      uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(targetPath));
      bool isExistingBook = std::binary_search(indexedHashes.begin(), indexedHashes.end(), hash);

      if (!isExistingBook) {
        state = State::ERROR;
        errorMessage = (libraryMode_ == Ao3LibraryMode::BOOKMARKS) ? "Bookmarks full (1000 books)." : "AO3 library full (1000 books).";
        return;
      }
    }
    state = State::SINGLE_SNIFFING;
  } else {
    // Directory mode: Block immediately if full (no need to waste time scanning folders)
    if (isLibraryFull(targetIndexPath())) {
      state = State::ERROR;
      errorMessage = (libraryMode_ == Ao3LibraryMode::BOOKMARKS) ? "Bookmarks full (1000 books)." : "AO3 library full (1000 books).";
      return;
    }
    state = State::DIR_LOAD_SETTINGS;
  }
}

void Ao3IndexActivity::loadSettings() {
  ao3Folder = "";
  excludedFolders.clear();

  if (libraryMode_ == Ao3LibraryMode::BOOKMARKS) {
    ao3Folder = Ao3Paths::BOOKMARKS_FOLDER;
  }

  const char* path = "/.crosspoint/ao3_settings.json";
  if (!Storage.exists(path)) return;
  String json = Storage.readFile(path);
  if (json.isEmpty()) return;
  JsonDocument doc;
  if (deserializeJson(doc, json)) return;

  if (libraryMode_ != Ao3LibraryMode::BOOKMARKS) {
    ao3Folder = doc["ao3Folder"] | "";
    JsonArray arr = doc["excludedFolders"];
    if (!arr.isNull()) {
      for (JsonVariant val : arr) {
        excludedFolders.push_back(val.as<std::string>());
      }
    }
  }
  batchSize = doc["batchSize"] | 10;
}

void Ao3IndexActivity::buildIndexedHashes() {
  indexedHashes.clear();
  batchIndexState.reset();
  const char* indexPath = targetIndexPath();
  if (!Storage.exists(indexPath)) return;

  HalFile f;
  if (!Storage.openFileForRead("AO3L", indexPath, f)) return;

  char magic[4];
  uint8_t version;
  uint16_t recordCount;
  uint32_t nextSequence;
  if (f.read(magic, 4) == 4 &&
      f.read(&version, 1) == 1 &&
      f.read((uint8_t*)&recordCount, 2) == 2 &&
      f.read((uint8_t*)&nextSequence, 4) == 4 &&
      memcmp(magic, "AO3X", 4) == 0 &&
      version == 1 &&
      recordCount <= MAX_LIBRARY_BOOKS) {
    f.seek(INDEX_HEADER_SIZE); // Seek past header
    indexedHashes.reserve(recordCount + failedHashes.size() + 16);
    CompactIndexRecord rec;
    uint16_t validRecordsRead = 0;
    for (uint16_t i = 0; i < recordCount; i++) {
      if (f.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)) break;
      validRecordsRead++;
      if (rec.flags & AO3_FLAG_TOMBSTONE) {
        batchIndexState.freeSlots.push_back(i);
      } else {
        indexedHashes.push_back(rec.cacheHash);
      }
    }
    batchIndexState.recordCount = validRecordsRead;
    batchIndexState.nextSequence = nextSequence;
  }
  f.close();
  std::sort(indexedHashes.begin(), indexedHashes.end());
}

bool Ao3IndexActivity::isExcluded(const std::string& path) const {
  if (libraryMode_ != Ao3LibraryMode::BOOKMARKS &&
      (strcasecmp(path.c_str(), "/read") == 0 || strncasecmp(path.c_str(), "/read/", 6) == 0)) {
    return true;
  }
  for (const auto& excl : excludedFolders) {
    if (path == excl) return true;
  }
  return false;
}

void Ao3IndexActivity::loop() {
  // 1. Let FUI handle touch routing
  if (routeTouch(mappedInput)) {
    return;
  }

  // 2. Handle background error completion early out
  if (state == State::ERROR && headless_) {
    finish(); // Exit silently on background discovery error
    return;
  }

  // 3. Physical button triggers
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) && handleBack()) {
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && handleConfirm()) {
    return;
  }

  // 4. Tick state machines
  switch (state) {
    case State::HEAP_CHECK:
      runHeapCheck();
      requestUpdate(true);
      break;

    case State::SINGLE_SNIFFING:
      tickSingleSniffing();
      break;

    case State::SINGLE_SCRAPING:
      tickSingleScraping();
      break;

    case State::DIR_LOAD_SETTINGS:
      loadSettings();
      if (ao3Folder.empty()) {
        state = State::ERROR;
        errorMessage = "No AO3 folder configured. Please configure your AO3 folder in Settings first.";
        requestUpdate(true);
      } else {
        state = State::DIR_DISCOVERY;
        initialized = false;
        requestUpdate(true);
      }
      break;

    case State::DIR_DISCOVERY:
      tickDirDiscovery();
      break;

    case State::DIR_INDEXING:
      tickDirIndexing();
      break;

    default:
      break;
  }
}

void Ao3IndexActivity::tickSingleSniffing() {
  std::string pub;
  {
    RenderLock lock;
    GfxRenderer::FrameBufferLoan loan(renderer);
    Epub epub(targetPath, "/.crosspoint");
    pub = epub.sniffPublisher();
  }

  // Transform to lowercase for case-insensitive comparison
  std::string pubLower = pub;
  std::transform(pubLower.begin(), pubLower.end(), pubLower.begin(), ::tolower);

  if (pubLower == "archive of our own" || pubLower.find("archiveofourown") != std::string::npos) {
    state = State::SINGLE_SCRAPING;
  } else {
    state = State::ERROR;
    errorMessage = "Not an AO3 book (publisher: " + (pub.empty() ? "Unknown" : pub) + ")";
  }
  requestUpdate(true);
}

void Ao3IndexActivity::tickSingleScraping() {
  LOG_INF("AO3I", "single pre  maxAlloc=%u free=%u", (unsigned)ESP.getMaxAllocHeap(),
          (unsigned)ESP.getFreeHeap());
  bool loaded = false;
  bool success = false;
  {
    RenderLock lock;
    GfxRenderer::FrameBufferLoan loan(renderer);
    Epub epub(targetPath, "/.crosspoint");
    loaded = epub.load(true, true, true);
    if (loaded) {
      success = Ao3Librarian::scrape(epub, /*force=*/true);
    }
  }
  LOG_INF("AO3I", "single post minFree=%u ok=%d", (unsigned)ESP.getMinFreeHeap(), success);
  if (!loaded) {
    state = State::ERROR;
    errorMessage = "Failed to load epub file structure.";
    requestUpdate(true);
    return;
  }
  if (success) {
    state = State::SINGLE_COMPLETE;
  } else {
    state = State::ERROR;
    errorMessage = "Scraping/Indexing failed.";
  }
  requestUpdate(true);
}

void Ao3IndexActivity::tickDirDiscovery() {
  if (!initialized) {
    buildIndexedHashes();
    std::string().swap(dirArena);
    dirArena.reserve(DIR_ARENA_BYTES);
    pushArenaDir(dirArena, "", 0);
    unindexedCount = 0;
    initialized = true;
    requestUpdate(true);
    return;
  }

  std::string relDir;
  if (!popArenaDir(dirArena, relDir)) {
    std::string().swap(dirArena);
    std::vector<uint32_t>().swap(indexedHashes);
    if (unindexedCount == 0) {
      if (autoFinishIfEmpty_) {
        // Stay on current screen without requesting a render update,
        // so no blank frame appears before the handler loads the library.
        finish();
        return;
      }
      state = State::DIR_COMPLETE;
    } else {
      LOG_INF("AO3I", "batch      maxAlloc=%u free=%u", (unsigned)ESP.getMaxAllocHeap(), (unsigned)ESP.getFreeHeap());
      state = State::DIR_DISCOVERY_CONFIRM;
      if (headless_) {
        headless_ = false; // Disable headless mode so "X books found" screen renders!
      }
    }
    requestUpdate(true);
    return;
  }

  std::string baseFolder = ao3Folder;
  while (baseFolder.size() > 1 && baseFolder.back() == '/') baseFolder.pop_back();
  const std::string basePrefix = (baseFolder == "/") ? "" : baseFolder;

  std::string entryPath = relDir.empty() ? baseFolder : (basePrefix + "/" + relDir);
  const int depth = relDir.empty() ? 0 : (1 + static_cast<int>(std::count(relDir.begin(), relDir.end(), '/')));

  // Skip exclusions, hidden folders, crosspoint dirs
  if (isExcluded(entryPath) || entryPath.find("/.") != std::string::npos || entryPath.find(".crosspoint") != std::string::npos) {
    yield();
    return;
  }

  auto root = Storage.open(entryPath.c_str());
  if (!root || !root.isDirectory()) {
    if (root) root.close();
    yield();
    return;
  }

  std::string childScratch;
  childScratch.reserve(192);

  root.rewindDirectory();
  char name[256];
  HalFile file;
  while (file = root.openNextFile()) {
    file.getName(name, sizeof(name));

    if (file.isDirectory()) {
      if (name[0] != '.' && depth < 5 && strcmp(name, "System Volume Information") != 0 && strcmp(name, ".crosspoint") != 0) {
        childScratch.clear();
        if (!relDir.empty()) {
          childScratch.append(relDir);
          childScratch.push_back('/');
        }
        childScratch.append(name);
        pushArenaDir(dirArena, childScratch.data(), childScratch.size());
      }
    } else {
      const char* dot = strrchr(name, '.');
      if (dot != nullptr && strcasecmp(dot + 1, "epub") == 0) {
        childScratch.assign(basePrefix);
        childScratch.push_back('/');
        if (!relDir.empty()) {
          childScratch.append(relDir);
          childScratch.push_back('/');
        }
        childScratch.append(name);
        uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(childScratch));
        if (!std::binary_search(indexedHashes.begin(), indexedHashes.end(), hash)) {
          unindexedCount++;
          if (indexedHashes.size() + unindexedCount >= MAX_LIBRARY_BOOKS) {
            file.close();
            std::string().swap(dirArena);
            break;
          }
        }
      }
    }
    file.close();
  }
  root.close();
}

void Ao3IndexActivity::startDirIndexing() {
  // Rebuild indexed hashes so books successfully indexed in previous batches are excluded.
  buildIndexedHashes();
  const size_t liveIndexedCount = indexedHashes.size();
  const size_t remainingSlots = (liveIndexedCount < MAX_LIBRARY_BOOKS) ? (MAX_LIBRARY_BOOKS - liveIndexedCount) : 0;
  const size_t targetBatch = std::min(static_cast<size_t>(std::max(batchSize, 0)), remainingSlots);

  // Merge in any books that failed this session so subsequent batch walks
  // don't retry them endlessly. failedBooks paths are preserved for the
  // failed list screen — only their hashes are inserted here, in memory only.
  for (uint32_t hash : failedHashes) {
    auto it = std::lower_bound(indexedHashes.begin(), indexedHashes.end(), hash);
    if (it == indexedHashes.end() || *it != hash) {
      indexedHashes.insert(it, hash);
    }
  }

  // Collect up to targetBatch unindexed paths using a single pre-reserved 24 KB
  // packed arena so scanning more than 512 folders never triggers vector doubling.
  pendingBooks.clear();
  pendingBooks.reserve(targetBatch);

  std::string baseFolder = ao3Folder;
  while (baseFolder.size() > 1 && baseFolder.back() == '/') baseFolder.pop_back();
  const std::string basePrefix = (baseFolder == "/") ? "" : baseFolder;

  std::string arena;
  arena.reserve(DIR_ARENA_BYTES);
  pushArenaDir(arena, "", 0);

  std::string relDir;
  std::string entryPath;
  std::string childScratch;
  relDir.reserve(96);
  entryPath.reserve(128);
  childScratch.reserve(192);

  while (pendingBooks.size() < targetBatch && popArenaDir(arena, relDir)) {
    if (relDir.empty()) {
      entryPath = baseFolder;
    } else {
      entryPath.assign(basePrefix);
      entryPath.push_back('/');
      entryPath.append(relDir);
    }
    const int depth = relDir.empty() ? 0 : (1 + static_cast<int>(std::count(relDir.begin(), relDir.end(), '/')));

    if (isExcluded(entryPath) || entryPath.find("/.") != std::string::npos || entryPath.find(".crosspoint") != std::string::npos) {
      continue;
    }

    auto root = Storage.open(entryPath.c_str());
    if (!root || !root.isDirectory()) {
      if (root) root.close();
      continue;
    }

    root.rewindDirectory();
    char name[256];
    HalFile file;
    while (file = root.openNextFile()) {
      file.getName(name, sizeof(name));

      if (file.isDirectory()) {
        if (name[0] != '.' && depth < 5 && strcmp(name, "System Volume Information") != 0 && strcmp(name, ".crosspoint") != 0) {
          childScratch.clear();
          if (!relDir.empty()) {
            childScratch.append(relDir);
            childScratch.push_back('/');
          }
          childScratch.append(name);
          pushArenaDir(arena, childScratch.data(), childScratch.size());
        }
      } else {
        const char* dot = strrchr(name, '.');
        if (dot != nullptr && strcasecmp(dot + 1, "epub") == 0) {
          childScratch.assign(basePrefix);
          childScratch.push_back('/');
          if (!relDir.empty()) {
            childScratch.append(relDir);
            childScratch.push_back('/');
          }
          childScratch.append(name);
          uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(childScratch));
          auto it = std::lower_bound(indexedHashes.begin(), indexedHashes.end(), hash);
          if (it == indexedHashes.end() || *it != hash) {
            indexedHashes.insert(it, hash);
            pendingBooks.push_back(childScratch);
          }
        }
      }
      file.close();
      if (pendingBooks.size() >= targetBatch) break;
    }
    root.close();
    yield();
  }

  std::string().swap(arena);
  std::vector<uint32_t>().swap(indexedHashes);

  if (pendingBooks.empty()) {
    // No more unindexed books remain — all done.
    state = State::DIR_COMPLETE;
    requestUpdate(true);
    return;
  }

  pendingBooks.shrink_to_fit();
  currentBookIndex = 0;
  batchStartIndex = 0;
  batchCount = pendingBooks.size();
  state = State::DIR_INDEXING;
  requestUpdate(true);
}

void Ao3IndexActivity::tickDirIndexing() {
  // Batch exhausted. If we got fewer books than requested, this was the last batch.
  // Otherwise there may be more unindexed books, so show the batch complete prompt.
  if (currentBookIndex >= pendingBooks.size()) {
    batchIndexState.reset();
    std::vector<uint16_t>().swap(batchIndexState.freeSlots);
    if ((int)pendingBooks.size() < batchSize) {
      state = State::DIR_COMPLETE;
    } else {
      state = State::DIR_BATCH_COMPLETE;
    }
    requestUpdate(true);
    return;
  }

  // Move the path out and immediately free its heap buffer.
  std::string filePath = std::move(pendingBooks[currentBookIndex]);
  pendingBooks[currentBookIndex].shrink_to_fit();
  LOG_INF("AO3I", "pre  #%u maxAlloc=%u free=%u", (unsigned)currentBookIndex,
          (unsigned)ESP.getMaxAllocHeap(), (unsigned)ESP.getFreeHeap());

  bool indexedOk = false;
  {
    RenderLock lock;
    GfxRenderer::FrameBufferLoan loan(renderer);
    Epub epub(filePath, "/.crosspoint");
    if (epub.load(true, true, true)) {
      currentBookTitle = epub.getTitle();
      indexedOk = Ao3Librarian::scrape(epub, /*force=*/true, &batchIndexState);
    }
  }  // loan restores framebuffer white before lock releases; epub destroyed here

  LOG_INF("AO3I", "post #%u maxAlloc=%u minFree=%u ok=%d", (unsigned)currentBookIndex,
          (unsigned)ESP.getMaxAllocHeap(), (unsigned)ESP.getMinFreeHeap(), indexedOk);

  if (indexedOk) {
    successCount++;
  } else {
    failureCount++;
    failedHashes.push_back(static_cast<uint32_t>(std::hash<std::string>{}(filePath)));
    if (failedBooks.size() < 10) failedBooks.push_back(filePath);
  }

  currentBookIndex++;
  requestUpdate(true);
}

// ---------------------------------------------------------------------------
//  Rendering
// ---------------------------------------------------------------------------

void Ao3IndexActivity::render(RenderLock&& lock) {
  if (headless_) {
    return; // Keep the library's "Loading..." screen visible during background check
  }
  renderer.clearScreen();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const auto& metrics = UITheme::getInstance().getMetrics();

  std::string titleStr = (mode == Ao3IndexMode::SINGLE)
                             ? "Index Book"
                             : ((libraryMode_ == Ao3LibraryMode::BOOKMARKS) ? "Reindex Bookmarks" : "Index AO3 Library");
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, titleStr.c_str());

  if (state == State::HEAP_CHECK) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2,
                              (libraryMode_ == Ao3LibraryMode::BOOKMARKS) ? "Checking Bookmarks Folder..." : "Checking AO3 Folder...");
  }
  else if (state == State::ERROR) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20, "Action Required");
    renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + 10, errorMessage.c_str());
    if (gateBlockKb_ > 0) {
    char blkBuf[40];
    snprintf(blkBuf, sizeof(blkBuf), "Largest block: %uK", (unsigned)gateBlockKb_);
    renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + 34, blkBuf);
    }
    
    if (!mappedInput.hasTouch()) {
      if (errorMessage == "Not enough memory. Please restart the device.") {
        const auto labels = mappedInput.mapLabels("Back", "Reboot", "", "");
        GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
      } else {
        const auto labels = mappedInput.mapLabels("Back", "", "", "");
        GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
      }
    }
  }
  else if (state == State::SINGLE_SNIFFING) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2, "Checking publisher...");
  }
  else if (state == State::SINGLE_SCRAPING) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2, "Parsing AO3 metadata...");
  }
  else if (state == State::SINGLE_COMPLETE) {
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20, "Indexing complete!");
    if (!mappedInput.hasTouch()) {
      const auto labels = mappedInput.mapLabels("", "Done", "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
  }
  else if (state == State::DIR_DISCOVERY_CONFIRM) {
    char buf[128];
    sprintf(buf, "%zu unindexed book/s found. Index now?", unindexedCount);
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20, buf);
    if (!mappedInput.hasTouch()) {
      const auto labels = mappedInput.mapLabels("Cancel", "Index", "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
  }
  else if (state == State::DIR_INDEXING) {
    int usableAreaTop = metrics.topPadding + metrics.headerHeight;
    int usableAreaBottom = pageHeight - metrics.buttonHintsHeight;
    int centeredContentTop = usableAreaTop + ((usableAreaBottom - usableAreaTop) - 162) / 2;

    renderer.drawCenteredText(UI_12_FONT_ID, centeredContentTop,
                              (libraryMode_ == Ao3LibraryMode::BOOKMARKS) ? "Reindexing Bookmarks" : "Building AO3 Library", true);

    // Progress bar
    int progressBarWidth = pageWidth - 120;
    int progressBarX = (pageWidth - progressBarWidth) / 2;
    size_t processed = currentBookIndex - batchStartIndex;
    GUI.drawProgressBar(renderer, Rect{progressBarX, centeredContentTop + 47, progressBarWidth, 20}, processed, batchCount);

    char buf[128];
    sprintf(buf, "%zu / %zu books", processed, batchCount);
    renderer.drawCenteredText(UI_10_FONT_ID, centeredContentTop + 117, buf);

    // Current book title
    if (!currentBookTitle.empty()) {
      std::string truncatedTitle = currentBookTitle;
      if (truncatedTitle.length() > 30) truncatedTitle = truncatedTitle.substr(0, 28) + "..";
      renderer.drawCenteredText(SMALL_FONT_ID, centeredContentTop + 157, truncatedTitle.c_str(), true, EpdFontFamily::ITALIC);
    }
  }
  else if (state == State::DIR_BATCH_COMPLETE) {
    char buf[128];
    sprintf(buf, "%zu / %zu books indexed. Index next %d?", successCount + failureCount, unindexedCount, batchSize);
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20, buf);

    sprintf(buf, "%zu succeeded, %zu failed", successCount, failureCount);
    renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + 10, buf);

    if (!mappedInput.hasTouch()) {
      const auto labels = mappedInput.mapLabels("Cancel", "Continue", "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
  }
  else if (state == State::DIR_COMPLETE) {
    if (!errorMessage.empty()) {
      renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20, errorMessage.c_str());
    } else if (unindexedCount == 0) {
      renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20,
                                (libraryMode_ == Ao3LibraryMode::BOOKMARKS) ? "No new books found in your bookmarks directory."
                                                                            : "No new books found in your AO3 directory.");
    } else {
      renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20, "Indexing Complete!");
    }

    char buf[128];
    sprintf(buf, "%zu book/s processed (%zu succeeded, %zu failed).", successCount + failureCount, successCount, failureCount);
    renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + 10, buf);

    if (!mappedInput.hasTouch()) {
      const auto labels = mappedInput.mapLabels("", "Done", "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
  }
  else if (state == State::DIR_FAILED_LIST) {
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, "Failed Books");

    const int entryHeight = 40;
    const int startY = metrics.topPadding + metrics.headerHeight + 10;

    for (size_t i = 0; i < failedBooks.size(); i++) {
        const std::string& fullPath = failedBooks[i];

        // Extract filename and directory from path
        std::string filename = fullPath;
        std::string dirPath = fullPath;
        size_t lastSlash = fullPath.find_last_of('/');
        if (lastSlash != std::string::npos) {
            filename = fullPath.substr(lastSlash + 1);
            dirPath = fullPath.substr(0, lastSlash + 1); // Keep the trailing slash to indicate a directory
        }

        // Truncate if needed
        const int maxWidth = pageWidth - 30;
        std::string displayName = renderer.truncatedText(UI_10_FONT_ID, filename.c_str(), maxWidth);
        std::string displayPath = renderer.truncatedText(SMALL_FONT_ID, dirPath.c_str(), maxWidth);

        const int y = startY + static_cast<int>(i) * entryHeight;
        renderer.drawText(UI_10_FONT_ID, 15, y, displayName.c_str());
        renderer.drawText(SMALL_FONT_ID,  15, y + 18, displayPath.c_str());
    }

    if (!mappedInput.hasTouch()) {
      const auto labels = mappedInput.mapLabels("", "Done", "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
  }

  // Draw the touch footer if on a touch device
  renderUi();
  renderer.displayBuffer();
}