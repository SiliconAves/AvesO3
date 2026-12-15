#include "Ao3IndexActivity.h"
#include "SilentRestart.h"
#include <FontCacheManager.h>
#include <HalStorage.h>
#include <ArduinoJson.h>
#include <Epub.h>
#include <Logging.h>
#include <I18n.h>
#include <cstdio>
#include <cstring>
#include "../../RecentBooksStore.h"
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

  bool isAo3Publisher(const std::string& pub) {
    std::string lower = pub;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    return lower == "archive of our own" || lower.find("archiveofourown") != std::string::npos;
  }

  // /AO3/Author/Book.epub -> /Skipped AO3/Author/Book.epub. Empty if src is not inside the AO3 folder.
  std::string moveToSkippedAo3(const std::string& src, const std::string& ao3Folder) {
    std::string root = ao3Folder;
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    if (root.empty() || root == "/" || src.size() <= root.size() + 1 ||
        src.compare(0, root.size(), root) != 0 || src[root.size()] != '/') {
      return "";
    }
    const std::string rel = src.substr(root.size() + 1);
    const std::string archiveRoot = "/Skipped AO3";
    const size_t slash = rel.rfind('/');
    const std::string dstDir = (slash == std::string::npos) ? archiveRoot : archiveRoot + "/" + rel.substr(0, slash);
    Storage.mkdir(dstDir.c_str(), true);

    std::string dst = archiveRoot + "/" + rel;
    if (Storage.exists(dst.c_str())) {
      const std::string filename = (slash == std::string::npos) ? rel : rel.substr(slash + 1);
      const size_t dot = filename.rfind('.');
      const std::string base = (dot == std::string::npos) ? filename : filename.substr(0, dot);
      const std::string ext = (dot == std::string::npos) ? "" : filename.substr(dot);
      const std::string dirPrefix = dstDir + "/";
      int suffix = 2;
      do {
        dst = dirPrefix + base + " (" + std::to_string(suffix) + ")" + ext;
        suffix++;
      } while (Storage.exists(dst.c_str()) && suffix < 100);
    }
    if (!Storage.rename(src.c_str(), dst.c_str())) return "";

    const std::string oldCache =
        "/.crosspoint/epub_" + std::to_string(static_cast<uint32_t>(std::hash<std::string>{}(src)));
    const std::string newCache =
        "/.crosspoint/epub_" + std::to_string(static_cast<uint32_t>(std::hash<std::string>{}(dst)));
    if (Storage.exists(oldCache.c_str())) Storage.rename(oldCache.c_str(), newCache.c_str());
    RECENT_BOOKS.updatePath(src, dst, oldCache, newCache);
    return dst;
  }

  bool readExact(HalFile& f, uint32_t off, uint8_t* buf, size_t n) {
    f.seek(off);
    return f.read(buf, n) == n;
  }

  // Patch a bad zip signature or a local filename that still matches the central
  // directory. The compressed chapters are not rebuilt. Returns true if a byte changed.
  bool patchZipHeaders(const std::string& path) {
    HalFile f = Storage.open(path.c_str(), O_RDWR);
    if (!f) return false;
    const uint32_t size = static_cast<uint32_t>(f.fileSize());
    if (size < 22) { f.close(); return false; }

    const uint32_t span = size > 65557u ? 65557u : size;
    const uint32_t start = size - span;
    uint8_t window[22];
    memset(window, 0, sizeof(window));
    uint8_t chunk[64];
    uint32_t eocd = 0xFFFFFFFFu;
    uint32_t pos = start;
    while (pos < size) {
      const size_t n = (size - pos) < sizeof(chunk) ? (size - pos) : sizeof(chunk);
      if (!readExact(f, pos, chunk, n)) { f.close(); return false; }
      for (size_t i = 0; i < n; i++) {
        memmove(window, window + 1, 21);
        window[21] = chunk[i];
        const uint32_t at = pos + static_cast<uint32_t>(i);
        if (at < start + 21) continue;
        if (window[0] == 'P' && window[1] == 'K' && window[2] == 5 && window[3] == 6) {
          const uint16_t comment = static_cast<uint16_t>(window[20] | (window[21] << 8));
          const uint32_t sig = at - 21;
          if (sig + 22u + comment == size) eocd = sig;
        }
      }
      pos += static_cast<uint32_t>(n);
    }
    if (eocd == 0xFFFFFFFFu) { f.close(); return false; }

    uint8_t eocdBuf[22];
    if (!readExact(f, eocd, eocdBuf, 22)) { f.close(); return false; }
    const uint16_t count = static_cast<uint16_t>(eocdBuf[10] | (eocdBuf[11] << 8));
    const uint32_t cdOff = static_cast<uint32_t>(eocdBuf[16] | (eocdBuf[17] << 8) |
                                                 (eocdBuf[18] << 16) | (eocdBuf[19] << 24));
    if (count == 0 || count > 4000 || cdOff + 46 > size) { f.close(); return false; }

    bool changed = false;
    uint8_t sig[4];
    if (!readExact(f, cdOff, sig, 4)) { f.close(); return false; }
    if (!(sig[0] == 'P' && sig[1] == 'K' && sig[2] == 1 && sig[3] == 2)) {
      uint8_t pk[4] = {'P', 'K', 1, 2};
      f.seek(cdOff);
      f.write(pk, 4);
      changed = true;
    }

    uint32_t cursor = cdOff;
    for (uint16_t i = 0; i < count; i++) {
      uint8_t hdr[46];
      if (cursor + 46 > size || !readExact(f, cursor, hdr, 46)) break;
      if (!(hdr[0] == 'P' && hdr[1] == 'K' && hdr[2] == 1 && hdr[3] == 2)) break;
      const uint16_t nameLen = static_cast<uint16_t>(hdr[28] | (hdr[29] << 8));
      const uint16_t extraLen = static_cast<uint16_t>(hdr[30] | (hdr[31] << 8));
      const uint16_t commentLen = static_cast<uint16_t>(hdr[32] | (hdr[33] << 8));
      const uint32_t local = static_cast<uint32_t>(hdr[42] | (hdr[43] << 8) | (hdr[44] << 16) | (hdr[45] << 24));
      if (nameLen == 0 || nameLen > 240 || cursor + 46u + nameLen > size) break;
      uint8_t cdName[240];
      if (!readExact(f, cursor + 46, cdName, nameLen)) break;
      if (local + 30u + nameLen <= size) {
        uint8_t localHdr[30];
        if (readExact(f, local, localHdr, 30)) {
          const uint16_t localNameLen = static_cast<uint16_t>(localHdr[26] | (localHdr[27] << 8));
          if (localNameLen == nameLen) {
            uint8_t localName[240];
            if (readExact(f, local + 30, localName, nameLen)) {
              int diff = 0;
              for (uint16_t c = 0; c < nameLen; c++) if (localName[c] != cdName[c]) diff++;
              const int limit = nameLen / 4 > 4 ? nameLen / 4 : 4;
              if (diff <= limit) {
                const bool badSig = !(localHdr[0] == 'P' && localHdr[1] == 'K' && localHdr[2] == 3 && localHdr[3] == 4);
                if (badSig) {
                  uint8_t pk[4] = {'P', 'K', 3, 4};
                  f.seek(local);
                  f.write(pk, 4);
                  changed = true;
                }
                if (diff > 0) {
                  f.seek(local + 30);
                  f.write(cdName, nameLen);
                  changed = true;
                }
              }
            }
          }
        }
      }
      const uint32_t step = 46u + nameLen + extraLen + commentLen;
      if (cursor + step < cursor) break;
      cursor += step;
    }
    f.close();
    return changed;
  }


std::string libraryFullMessage(Ao3LibraryMode mode) {
  const char* name = mode == Ao3LibraryMode::BOOKMARKS
                         ? "Bookmarks"
                         : (mode == Ao3LibraryMode::REPOSITORY ? "AO3 Repository" : "AO3 library");
  char message[64];
  snprintf(message, sizeof(message), "%s full (%u books).", name,
           static_cast<unsigned>(MAX_LIBRARY_BOOKS));
  return message;
}

bool isLibraryFull(const char* indexPath = Ao3Paths::MAIN_INDEX) {
  Ao3Librarian::IndexInfo info;
  if (!Ao3Librarian::inspectIndex(indexPath, info)) return true;
  return info.health == Ao3Librarian::IndexHealth::OVER_CAPACITY ||
         info.liveCount >= MAX_LIBRARY_BOOKS;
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
         errorMessage = libraryFullMessage(libraryMode_);
        return;
      }
    }
    state = State::SINGLE_SNIFFING;
  } else {
    // Directory mode: Block immediately if full (no need to waste time scanning folders)
    if (isLibraryFull(targetIndexPath())) {
      state = State::ERROR;
      errorMessage = libraryFullMessage(libraryMode_);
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
  if (batchSize != 10 && batchSize != 25 && batchSize != 50) batchSize = 10;
}

void Ao3IndexActivity::buildIndexedHashes() {
  indexedHashes.clear();
  secondaryWorkIds.clear();
  batchIndexState.reset();
  targetLiveCount_ = 0;

  const char* target = targetIndexPath();
  Ao3Librarian::IndexInfo targetInfo;
  if (Ao3Librarian::inspectIndex(target, targetInfo) &&
      targetInfo.health != Ao3Librarian::IndexHealth::MISSING &&
      targetInfo.health != Ao3Librarian::IndexHealth::CORRUPT) {
    HalFile f;
    if (Storage.openFileForRead("AO3L", target, f) && f.seek(INDEX_HEADER_SIZE)) {
      indexedHashes.reserve(targetInfo.liveCount + failedHashes.size() + 16);
      CompactIndexRecord rec;
      uint16_t recordsRead = 0;
      for (uint16_t i = 0; i < targetInfo.recordCount; ++i) {
        if (f.read(&rec, sizeof(rec)) != sizeof(rec)) break;
        recordsRead++;
        if (rec.flags & AO3_FLAG_TOMBSTONE) batchIndexState.freeSlots.push_back(i);
        else {
          indexedHashes.push_back(rec.cacheHash);
          targetLiveCount_++;
        }
      }
      f.close();
      batchIndexState.recordCount = recordsRead;
      batchIndexState.nextSequence = targetInfo.nextSequence;
    }
  }

  {
    const char* indexes[] = {Ao3Paths::MAIN_INDEX, Ao3Paths::BOOKMARKS_INDEX,
                             Ao3Paths::REPOSITORY_INDEX};
    for (const char* index : indexes) {
      if (strcmp(index, target) == 0) continue;
      Ao3Librarian::IndexInfo info;
      if (!Ao3Librarian::inspectIndex(index, info) ||
          info.health == Ao3Librarian::IndexHealth::MISSING ||
          info.health == Ao3Librarian::IndexHealth::CORRUPT) continue;
      HalFile f;
      if (!Storage.openFileForRead("AO3L", index, f) || !f.seek(INDEX_HEADER_SIZE)) continue;
      CompactIndexRecord rec;
      for (uint16_t i = 0; i < info.recordCount; ++i) {
        if (f.read(&rec, sizeof(rec)) != sizeof(rec)) break;
        if (!(rec.flags & AO3_FLAG_TOMBSTONE)) indexedHashes.push_back(rec.cacheHash);
      }
      f.close();
      Ao3Librarian::collectWorkIdHashes(index, secondaryWorkIds);
    }
  }
  std::sort(indexedHashes.begin(), indexedHashes.end());
  indexedHashes.erase(std::unique(indexedHashes.begin(), indexedHashes.end()), indexedHashes.end());
  std::sort(secondaryWorkIds.begin(), secondaryWorkIds.end());
  secondaryWorkIds.erase(std::unique(secondaryWorkIds.begin(), secondaryWorkIds.end()),
                         secondaryWorkIds.end());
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

    case State::DIR_REPAIR:
      tickDirRepair();
      break;

    default:
      break;
  }
}

void Ao3IndexActivity::tickSingleSniffing() {
  if (ao3Folder.empty()) loadSettings();
  {
    const uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(targetPath));
    const char* target = targetIndexPath();
    const char* indexes[] = {Ao3Paths::MAIN_INDEX, Ao3Paths::BOOKMARKS_INDEX,
                             Ao3Paths::REPOSITORY_INDEX};
    for (const char* index : indexes) {
      if (strcmp(index, target) != 0 && Ao3Librarian::hasLiveHash(index, hash)) {
        state = State::ERROR;
        errorMessage = "Book already belongs to another AO3 index";
        requestUpdate(true);
        return;
      }
    }
  }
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

  if (pub.empty() || pubLower == "archive of our own" ||
      pubLower.find("archiveofourown") != std::string::npos) {
    state = State::SINGLE_SCRAPING;
  } else if (!pub.empty() && libraryMode_ == Ao3LibraryMode::REGULAR &&
             !moveToSkippedAo3(targetPath, ao3Folder).empty()) {
    state = State::ERROR;
    errorMessage = "Not an AO3 book. Moved to Skipped AO3.";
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
  bool skippedByWorkId = false;
  bool looksLikeAo3 = false;
  {
    secondaryWorkIds.clear();
    const char* target = targetIndexPath();
    const char* indexes[] = {Ao3Paths::MAIN_INDEX, Ao3Paths::BOOKMARKS_INDEX,
                             Ao3Paths::REPOSITORY_INDEX};
    for (const char* index : indexes) {
      if (strcmp(index, target) != 0) Ao3Librarian::collectWorkIdHashes(index, secondaryWorkIds);
    }
    std::sort(secondaryWorkIds.begin(), secondaryWorkIds.end());
    secondaryWorkIds.erase(std::unique(secondaryWorkIds.begin(), secondaryWorkIds.end()),
                           secondaryWorkIds.end());
  }
  {
    RenderLock lock;
    GfxRenderer::FrameBufferLoan loan(renderer);
    Epub epub(targetPath, "/.crosspoint");
    loaded = epub.load(true, true, true);
    if (loaded) {
      looksLikeAo3 = isAo3Publisher(epub.sniffPublisher()) || !epub.getAo3WorkId().empty() ||
                     Ao3Librarian::sniffNativeAo3Preface(epub);
      success = Ao3Librarian::scrape(
          epub, /*force=*/true, nullptr,
          &secondaryWorkIds,
          &skippedByWorkId);
    }
  }
  LOG_INF("AO3I", "single post minFree=%u ok=%d", (unsigned)ESP.getMinFreeHeap(), success);
  if (success && skippedByWorkId) {
    state = State::ERROR;
    errorMessage = "Same AO3 work is already in Bookmarks or Repository. Candidate recorded.";
    requestUpdate(true);
    return;
  }
  if (!loaded || !success) {
    if (loaded && !looksLikeAo3 && libraryMode_ == Ao3LibraryMode::REGULAR &&
        !moveToSkippedAo3(targetPath, ao3Folder).empty()) {
      state = State::ERROR;
      errorMessage = "Not an AO3 book. Moved to Skipped AO3.";
      requestUpdate(true);
      return;
    }
    if (libraryMode_ == Ao3LibraryMode::REGULAR && salvageDamaged(targetPath)) {
      state = State::SINGLE_COMPLETE;
      requestUpdate(true);
      return;
    }
    if (libraryMode_ == Ao3LibraryMode::REGULAR &&
        !moveToDownloadAgain(targetPath).empty()) {
      excludeDownloadAgain();
      state = State::ERROR;
      errorMessage = "Could not repair. Moved to Download again.";
      requestUpdate(true);
      return;
    }
  }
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
          if (targetLiveCount_ + unindexedCount >= MAX_LIBRARY_BOOKS) {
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
  const size_t remainingSlots = (targetLiveCount_ < MAX_LIBRARY_BOOKS)
                                    ? (MAX_LIBRARY_BOOKS - targetLiveCount_)
                                    : 0;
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
    finishIndexing((int)pendingBooks.size() < batchSize);
    return;
  }

  // Move the path out and immediately free its heap buffer.
  std::string filePath = std::move(pendingBooks[currentBookIndex]);
  pendingBooks[currentBookIndex].shrink_to_fit();

  if (libraryMode_ == Ao3LibraryMode::REGULAR) {
    std::string publisher;
    {
      RenderLock lock;
      GfxRenderer::FrameBufferLoan loan(renderer);
      Epub candidate(filePath, "/.crosspoint");
      publisher = candidate.sniffPublisher();
    }
    if (!publisher.empty() && !isAo3Publisher(publisher) &&
        !moveToSkippedAo3(filePath, ao3Folder).empty()) {
      movedSkipCount++;
      currentBookIndex++;
      requestUpdate(true);
      return;
    }
  }
  LOG_INF("AO3I", "pre  #%u maxAlloc=%u free=%u", (unsigned)currentBookIndex,
          (unsigned)ESP.getMaxAllocHeap(), (unsigned)ESP.getFreeHeap());

  bool indexedOk = false;
  bool skippedByWorkId = false;
  bool loadedOk = false;
  bool looksLikeAo3 = false;
  {
    RenderLock lock;
    GfxRenderer::FrameBufferLoan loan(renderer);
    Epub epub(filePath, "/.crosspoint");
    loadedOk = epub.load(true, true, true);
    if (loadedOk) {
      looksLikeAo3 = isAo3Publisher(epub.sniffPublisher()) || !epub.getAo3WorkId().empty() ||
                     Ao3Librarian::sniffNativeAo3Preface(epub);
      currentBookTitle = epub.getTitle();
      indexedOk = Ao3Librarian::scrape(
          epub, /*force=*/true, &batchIndexState,
          &secondaryWorkIds,
          &skippedByWorkId);
    }
  }  // loan restores framebuffer white before lock releases; epub destroyed here

  LOG_INF("AO3I", "post #%u maxAlloc=%u minFree=%u ok=%d", (unsigned)currentBookIndex,
          (unsigned)ESP.getMaxAllocHeap(), (unsigned)ESP.getMinFreeHeap(), indexedOk);

  if (!indexedOk && loadedOk && !looksLikeAo3 && libraryMode_ == Ao3LibraryMode::REGULAR &&
      !moveToSkippedAo3(filePath, ao3Folder).empty()) {
    movedSkipCount++;
  } else if (indexedOk && skippedByWorkId) {
    workIdSkipCount++;
    failedHashes.push_back(static_cast<uint32_t>(std::hash<std::string>{}(filePath)));
  } else if (indexedOk) {
    successCount++;
  } else {
    failureCount++;
    failedHashes.push_back(static_cast<uint32_t>(std::hash<std::string>{}(filePath)));
    if (failedBooks.size() < 10) failedBooks.push_back(filePath);
    if (libraryMode_ == Ao3LibraryMode::REGULAR) damagedBooks.push_back(filePath);
  }

  currentBookIndex++;
  requestUpdate(true);
}

void Ao3IndexActivity::finishIndexing(bool lastBatch) {
  repairThenComplete = lastBatch;
  if (libraryMode_ == Ao3LibraryMode::REGULAR && !damagedBooks.empty()) {
    state = State::DIR_REPAIR;
  } else {
    state = lastBatch ? State::DIR_COMPLETE : State::DIR_BATCH_COMPLETE;
  }
  requestUpdate(true);
}

void Ao3IndexActivity::tickDirRepair() {
  if (damagedBooks.empty()) {
    state = repairThenComplete ? State::DIR_COMPLETE : State::DIR_BATCH_COMPLETE;
    requestUpdate(true);
    return;
  }
  std::string path = std::move(damagedBooks.back());
  damagedBooks.pop_back();
  currentBookTitle = path;
  if (salvageDamaged(path)) {
    if (failureCount > 0) failureCount--;
    successCount++;
    for (auto it = failedBooks.begin(); it != failedBooks.end(); ++it) {
      if (*it == path) { failedBooks.erase(it); break; }
    }
  } else if (!moveToDownloadAgain(path).empty()) {
    if (failureCount > 0) failureCount--;
    downloadMoveCount++;
    excludeDownloadAgain();
    for (auto it = failedBooks.begin(); it != failedBooks.end(); ++it) {
      if (*it == path) { failedBooks.erase(it); break; }
    }
  }
  requestUpdate(true);
}

bool Ao3IndexActivity::salvageDamaged(const std::string& path) {
  if (!patchZipHeaders(path)) return false;
  RenderLock lock;
  GfxRenderer::FrameBufferLoan loan(renderer);
  Epub epub(path, "/.crosspoint");
  if (!epub.load(true, true, true)) return false;
  currentBookTitle = epub.getTitle();
  return Ao3Librarian::scrape(epub, /*force=*/true);
}

std::string Ao3IndexActivity::moveToDownloadAgain(const std::string& src) {
  std::string root = ao3Folder;
  while (root.size() > 1 && root.back() == '/') root.pop_back();
  if (root.empty() || root == "/" || src.size() <= root.size() + 1 ||
      src.compare(0, root.size(), root) != 0 || src[root.size()] != '/') {
    return "";
  }
  const std::string rel = src.substr(root.size() + 1);
  if (rel.compare(0, 15, "Download again/") == 0) return "";
  const std::string archiveRoot = root + "/Download again";
  const size_t slash = rel.rfind('/');
  const std::string dstDir = (slash == std::string::npos) ? archiveRoot : archiveRoot + "/" + rel.substr(0, slash);
  Storage.mkdir(dstDir.c_str(), true);

  std::string dst = archiveRoot + "/" + rel;
  if (Storage.exists(dst.c_str())) {
    const std::string filename = (slash == std::string::npos) ? rel : rel.substr(slash + 1);
    const size_t dot = filename.rfind('.');
    const std::string base = (dot == std::string::npos) ? filename : filename.substr(0, dot);
    const std::string ext = (dot == std::string::npos) ? "" : filename.substr(dot);
    const std::string dirPrefix = dstDir + "/";
    int suffix = 2;
    do {
      dst = dirPrefix + base + " (" + std::to_string(suffix) + ")" + ext;
      suffix++;
    } while (Storage.exists(dst.c_str()) && suffix < 100);
  }
  if (!Storage.rename(src.c_str(), dst.c_str())) return "";
  const std::string oldCache =
      "/.crosspoint/epub_" + std::to_string(static_cast<uint32_t>(std::hash<std::string>{}(src)));
  const std::string newCache =
      "/.crosspoint/epub_" + std::to_string(static_cast<uint32_t>(std::hash<std::string>{}(dst)));
  if (Storage.exists(oldCache.c_str())) Storage.rename(oldCache.c_str(), newCache.c_str());
  RECENT_BOOKS.updatePath(src, dst, oldCache, newCache);
  return dst;
}

void Ao3IndexActivity::excludeDownloadAgain() {
  if (downloadExcluded) return;
  std::string root = ao3Folder;
  while (root.size() > 1 && root.back() == '/') root.pop_back();
  if (root.empty() || root == "/") return;
  const std::string excl = root + "/Download again";
  downloadExcluded = true;
  bool known = false;
  for (const auto& folder : excludedFolders) {
    if (folder == excl) { known = true; break; }
  }
  if (!known) excludedFolders.push_back(excl);

  const char* path = "/.crosspoint/ao3_settings.json";
  if (!Storage.exists(path)) return;
  String json = Storage.readFile(path);
  if (json.isEmpty()) return;
  JsonDocument doc;
  if (deserializeJson(doc, json)) return;
  JsonArray arr = doc["excludedFolders"];
  if (arr.isNull()) arr = doc["excludedFolders"].to<JsonArray>();
  for (JsonVariant val : arr) {
    if (val.as<std::string>() == excl) {
      return;
    }
  }
  arr.add(excl);
  String out;
  serializeJson(doc, out);
  Storage.writeFile(path, out);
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
  else if (state == State::DIR_REPAIR) {
    renderer.drawCenteredText(UI_12_FONT_ID, pageHeight / 2 - 20, "Checking damaged books");
    std::string name = currentBookTitle;
    const size_t slash = name.find_last_of('/');
    if (slash != std::string::npos) name = name.substr(slash + 1);
    if (name.length() > 30) name = name.substr(0, 28) + "..";
    renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + 10, name.c_str(), true,
                              EpdFontFamily::ITALIC);
  }
  else if (state == State::DIR_BATCH_COMPLETE) {
    char buf[128];
    sprintf(buf, "%zu / %zu books indexed. Index next %d?", successCount + failureCount, unindexedCount, batchSize);
    renderer.drawCenteredText(UI_10_FONT_ID, pageHeight / 2 - 20, buf);

    sprintf(buf, "%zu succeeded, %zu failed", successCount, failureCount);
    renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + 10, buf);
    if (movedSkipCount || workIdSkipCount || downloadMoveCount) {
      snprintf(buf, sizeof(buf), "%zu skipped, %zu same-work, %zu download-again",
               movedSkipCount, workIdSkipCount, downloadMoveCount);
      renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + 34, buf);
    }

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
    if (movedSkipCount || workIdSkipCount || downloadMoveCount) {
      snprintf(buf, sizeof(buf), "%zu skipped, %zu same-work, %zu download-again",
               movedSkipCount, workIdSkipCount, downloadMoveCount);
      renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + 34, buf);
    }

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