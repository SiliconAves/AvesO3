#include "Ao3LibraryActivity.h"

#include <ArduinoJson.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Serialization.h>
#include <algorithm>
#include <cstring>
#include <new>

#include "../../Ao3Librarian.h"
#include "../../Ao3SavedSearchStore.h"
#include "../../Ao3Search.h"
#include "../../Ao3TagMergeStore.h"
#include "../../CrossPointState.h"
#include "../../MappedInputManager.h"
#include "../../RecentBooksStore.h"
#include "../../components/HeaderBackTapTarget.h"
#include "../../components/UITheme.h"
#include "../../components/icons/headerIcons.h"
#include "../../fontIds.h"
#include "../util/KeyboardEntryActivity.h"
#include "Ao3IndexActivity.h"
#include "Ao3LibrarySettingsActivity.h"
#include "Ao3MarkedForLaterStore.h"
#include "BookActionActivity.h"
// Silent restart to Dashboard or AO3 Library, depending on the hint set by the activity that
// called silentRestartToHint()
#include "SilentRestart.h"

namespace {
// Distance above the screen bottom for the bottom-right arrow when there is no
// button-hint bar (touch builds report buttonHintsHeight == 0).
constexpr int kBottomArrowRaise = 28;

// Baseline the bottom arrow is positioned from: the hint-bar top when a bar
// exists, otherwise raised so the arrow stays on screen.
inline int bottomArrowBaseY(const int screenHeight, const int hintsHeight) {
  return screenHeight - hintsHeight - (hintsHeight > 0 ? 0 : kBottomArrowRaise);
}
}  // namespace

// ---------------------------------------------------------------------------
//  onEnter
// ---------------------------------------------------------------------------

// Initialize static member to false on startup
bool Ao3LibraryActivity::pendingTransferScan = false;

void Ao3LibraryActivity::onEnter() {
  buttonNavigator.setMappedInputManager(mappedInput);
  indexState = IndexState::UNKNOWN;
  screenState = ScreenState::LIBRARY;
  selectorIndex = initialSelectorIndex_;  // restore position when returning from reader

  // If the user arrived here by holding BACK in the reader,
  // the button is still physically pressed. We must ignore the subsequent release.
  skipNextBackRelease = mappedInput.isPressed(MappedInputManager::Button::Back);
  autoIndexLaunched_ = false;

  // The pending-scan flag belongs to the main library; bookmark mode must not consume it.
  if (mode_ == Ao3LibraryMode::REGULAR && Storage.exists("/.crosspoint/pending_ao3_scan")) {
    Storage.remove("/.crosspoint/pending_ao3_scan");
    pendingTransferScan = true;
  }

  loadFilterMode();
  Ao3TagMergeStore::load();
  Ao3SavedSearchStore::load();
  filterPanel.loadState();
  MARKED_FOR_LATER_STORE.loadFromFile();
  requestUpdate();
}

void Ao3LibraryActivity::loadFilterMode() {
  filterMode = FilterMode::AUTOMATIC;
  ao3Folder = "";
  swapNavButtons = false;
  autoIndexOnOpen_ = false;

  const char* path = "/.crosspoint/ao3_settings.json";
  if (Storage.exists(path)) {
    String json = Storage.readFile(path);
    if (!json.isEmpty()) {
      JsonDocument doc;
      if (!deserializeJson(doc, json)) {
        ao3Folder = doc["ao3Folder"] | "";
        uint8_t fm = doc["filterMode"] | 0;
        filterMode = (fm == 1) ? FilterMode::FOLDER_TREE : FilterMode::AUTOMATIC;
        swapNavButtons = doc["swapNavButtons"] | false;
        autoIndexOnOpen_ = doc["autoIndexOnOpen"] | false;
      }
    }
  }

  // Bookmark mode: Folder-Tree filtering is rooted at the bookmarks folder, and the
  // main-library auto-index is off.
  if (mode_ == Ao3LibraryMode::BOOKMARKS) {
    ao3Folder = Ao3Paths::BOOKMARKS_FOLDER;
    autoIndexOnOpen_ = false;
  }

  filterPanel.configure(filterMode, ao3Folder);
}

void Ao3LibraryActivity::onExit() {
  Activity::onExit();
  Ao3TagMergeStore::unload();
  Ao3SavedSearchStore::unload();
  MARKED_FOR_LATER_STORE.clearEntries();
  g_silentReturnHint = {};
}

// ---------------------------------------------------------------------------
//  loadViewEntries — delegates to rebuildViewEntries
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::loadViewEntries() {
  if (indexState != IndexState::UNKNOWN) return;
  rebuildViewEntries();
}

// ---------------------------------------------------------------------------
//  getBookStatus — reads the 7 or 11 byte progress.bin for the given cache hash
// ---------------------------------------------------------------------------

BookStatus Ao3LibraryActivity::getBookStatus(uint32_t cacheHash) {
  std::string cachePath = "/.crosspoint/epub_" + std::to_string(cacheHash) + "/progress.bin";
  HalFile f;
  if (Storage.openFileForRead("AO3L", cachePath, f)) {
    uint8_t data[11];
    int dataSize = f.read(data, sizeof(data));
    f.close();
    if (dataSize == 7) return static_cast<BookStatus>(data[6]);
    if (dataSize == 11) return static_cast<BookStatus>(data[10]);
  }
  return BookStatus::START;
}

// ---------------------------------------------------------------------------
//  loadPageCache — pulls full Ao3LibraryMetadata for the visible 3 entries
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::loadPageCache(int page) {
  const int startIdx = page * 3;
  const int endIdx = std::min(startIdx + 3, static_cast<int>(viewEntries.size()));

  // Zero all slots first
  for (int i = 0; i < 3; i++) {
    new (&pageCache[i]) Ao3LibraryMetadata();
    pageCacheStatus[i] = BookStatus::START;
    pageCacheMarkedPosition[i] = -1;
  }

  for (int i = startIdx; i < endIdx; i++) {
    const int slot = i - startIdx;
    std::string infoPath =
        "/.crosspoint/epub_" + std::to_string(viewEntries[i].cacheHash) + "/ao3_library_info";
    HalFile f;
    if (Storage.openFileForRead("AO3L", infoPath, f)) {
      f.read((uint8_t*)&pageCache[slot], sizeof(Ao3LibraryMetadata));
      f.close();
    }
    pageCacheStatus[slot] = getBookStatus(viewEntries[i].cacheHash);
    pageCacheMarkedPosition[slot] = MARKED_FOR_LATER_STORE.getQueuePosition(pageCache[slot].filepath);
  }

  cachedPage = page;

  // Pre-compute wrapped summary lines — zero CPU work in render()
  const int textWidth = renderer.getScreenWidth() - 40;
  for (int i = 0; i < 3; i++) {
    wrappedSummary[i].clear();
    if (pageCache[i].summary[0] != 0) {
      for (int j = 0; pageCache[i].summary[j] != '\0'; j++) {
        if (pageCache[i].summary[j] == '\n' || pageCache[i].summary[j] == '\r') {
          pageCache[i].summary[j] = ' ';
        }
      }
      wrappedSummary[i] = renderer.wrappedText(SMALL_FONT_ID, pageCache[i].summary, textWidth, 3);
    }
  }
}

// ---------------------------------------------------------------------------
//  loop
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::loop() {
  // Still loading — loadViewEntries() will flip indexState on first call
  if (indexState == IndexState::UNKNOWN) {
    if (autoIndexOnOpen_ && !autoIndexLaunched_ && !ao3Folder.empty()) {
      bool full = false;
      {
        HalFile f;
        if (Storage.openFileForRead("AO3L", "/.crosspoint/ao3_library_index.bin", f)) {
          char magic[4];
          uint8_t version;
          uint16_t recordCount;
          if (f.read(magic, 4) == 4 && f.read(&version, 1) == 1 &&
              f.read((uint8_t*)&recordCount, 2) == 2 && memcmp(magic, "AO3X", 4) == 0) {
            f.seek(12);  // skip rest of header
            uint16_t liveCount = 0;
            CompactIndexRecord rec;
            for (uint16_t i = 0; i < recordCount; i++) {
              if (f.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)) break;
              if (!(rec.flags & 0x01)) liveCount++;
            }
            full = (liveCount >= MAX_LIBRARY_BOOKS);
          }
          f.close();
        }
      }
      if (pendingTransferScan && !full) {
        pendingTransferScan = false;  // Reset the flag so it won't scan again until a new book is added
        autoIndexLaunched_ = true;
        LOG_INF("AO3L", "pre-free  maxAlloc=%u free=%u n=%u", (unsigned)ESP.getMaxAllocHeap(),
                (unsigned)ESP.getFreeHeap(), (unsigned)viewEntries.size());
        Ao3TagMergeStore::unload();
        MARKED_FOR_LATER_STORE.clearEntries();
        filterPanel.freeMemory();
        viewEntries.clear();
        viewEntries.shrink_to_fit();
        LOG_INF("AO3L", "post-free maxAlloc=%u free=%u", (unsigned)ESP.getMaxAllocHeap(),
                (unsigned)ESP.getFreeHeap());
        auto handler = [this](const ActivityResult&) {
          g_silentReturnHint = {};
          Ao3TagMergeStore::load();
          MARKED_FOR_LATER_STORE.loadFromFile();
          indexState = IndexState::UNKNOWN;
          rebuildViewEntries();
          requestUpdate();
        };

        // Pass autoFinishIfEmpty = true, headless = true
        if (mode_ == Ao3LibraryMode::REGULAR) {
          g_silentReturnHint = {SILENT_TARGET_AO3_LIBRARY, static_cast<uint8_t>(mode_),
                                static_cast<int16_t>(selectorIndex)};
        }
        startActivityForResult(std::make_unique<Ao3IndexActivity>(
                                   renderer, mappedInput, Ao3IndexMode::DIRECTORY, "", true, true),
                               handler);
        return;
      }
    }
    loadViewEntries();
    requestUpdate();
    return;
  }

  // --- STATE: FILTER PANEL / PICKERS ---
  if (filterPanel.isOpen()) {
    const auto outcome = filterPanel.loop();
    if (outcome == Ao3FilterPanel::LoopOutcome::OPEN_KEYBOARD) {
      static constexpr const char* kSearchTitles[4] = {
          "Search All", "Search Title", "Search Author", "Search Series"};
      const int scope = filterPanel.pendingSearchScope();
      const char* kbTitle =
          (scope >= 0 && scope < 4) ? kSearchTitles[scope] : "Search";
      auto kb = std::make_unique<KeyboardEntryActivity>(
          renderer, mappedInput, kbTitle, filterPanel.pendingQuery(),
          sizeof(SortFilterState::query) - 1);
      startActivityForResult(std::move(kb), [this, scope](const ActivityResult& res) {
        if (!res.isCancelled) {
          if (const auto* kbRes = std::get_if<KeyboardResult>(&res.data)) {
            filterPanel.applySearchInput(kbRes->text, scope);
          }
        }
        filterPanel.focusBar();
        requestUpdate(true);
      });
    } else if (outcome == Ao3FilterPanel::LoopOutcome::FILTER_CHANGED) {
      indexState = IndexState::UNKNOWN;
      rebuildViewEntries();
      selectorIndex = 0;
      cachedPage = -1;
      requestUpdate(true);
    } else if (outcome == Ao3FilterPanel::LoopOutcome::SORT_CHANGED) {
      filterPanel.sortEntries(viewEntries);
      selectorIndex = 0;
      cachedPage = -1;
      requestUpdate(true);
    }
    return;
  }

  // --- STATE: LIBRARY ---
  if (screenState == ScreenState::LIBRARY) {
    if (!swapNavButtons) {
      // Default: side buttons open panels, front left/right scroll
      if (mappedInput.wasReleased(MappedInputManager::Button::Up) &&
          mappedInput.getHeldTime() < 500) {
        screenState = ScreenState::MANAGE_PANEL;
        managePanelRowIndex = 0;
        requestUpdate(true);
        return;
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::Down) &&
          mappedInput.getHeldTime() < 500) {
        filterPanel.open();
        requestUpdate(true);
        return;
      }
      const int total = static_cast<int>(viewEntries.size());
      if (total > 0) {
        buttonNavigator.onPress({MappedInputManager::Button::Right}, [this, total] {
          selectorIndex = (selectorIndex + 1) % total;
          requestUpdate();
        });
        buttonNavigator.onPress({MappedInputManager::Button::Left}, [this, total] {
          selectorIndex = (selectorIndex + total - 1) % total;
          requestUpdate();
        });
        buttonNavigator.onContinuous({MappedInputManager::Button::Right}, [this, total] {
          selectorIndex = ButtonNavigator::nextPageIndex(selectorIndex, total, 3);
          requestUpdate();
        });
        buttonNavigator.onContinuous({MappedInputManager::Button::Left}, [this, total] {
          selectorIndex = ButtonNavigator::previousPageIndex(selectorIndex, total, 3);
          requestUpdate();
        });
        // Page skip on hold for panel buttons
        buttonNavigator.onContinuous({MappedInputManager::Button::Down}, [this, total] {
          selectorIndex = ButtonNavigator::nextPageIndex(selectorIndex, total, 3);
          requestUpdate();
        });
        buttonNavigator.onContinuous({MappedInputManager::Button::Up}, [this, total] {
          selectorIndex = ButtonNavigator::previousPageIndex(selectorIndex, total, 3);
          requestUpdate();
        });
      }
    } else {
      // Swapped: front left/right open panels, side buttons scroll
      if (mappedInput.wasReleased(MappedInputManager::Button::Right) &&
          mappedInput.getHeldTime() < 500) {
        filterPanel.open();
        requestUpdate(true);
        return;
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::Left) &&
          mappedInput.getHeldTime() < 500) {
        screenState = ScreenState::MANAGE_PANEL;
        managePanelRowIndex = 0;
        requestUpdate(true);
        return;
      }
      const int total = static_cast<int>(viewEntries.size());
      if (total > 0) {
        buttonNavigator.onPress({MappedInputManager::Button::Down}, [this, total] {
          selectorIndex = (selectorIndex + 1) % total;
          requestUpdate();
        });
        buttonNavigator.onPress({MappedInputManager::Button::Up}, [this, total] {
          selectorIndex = (selectorIndex + total - 1) % total;
          requestUpdate();
        });
        buttonNavigator.onSideNextContinuous([this, total] {
          selectorIndex = ButtonNavigator::nextPageIndex(selectorIndex, total, 3);
          requestUpdate();
        });
        buttonNavigator.onSidePreviousContinuous([this, total] {
          selectorIndex = ButtonNavigator::previousPageIndex(selectorIndex, total, 3);
          requestUpdate();
        });
        // Page skip on hold for panel buttons
        buttonNavigator.onContinuous({MappedInputManager::Button::Right}, [this, total] {
          selectorIndex = ButtonNavigator::nextPageIndex(selectorIndex, total, 3);
          requestUpdate();
        });
        buttonNavigator.onContinuous({MappedInputManager::Button::Left}, [this, total] {
          selectorIndex = ButtonNavigator::previousPageIndex(selectorIndex, total, 3);
          requestUpdate();
        });
      }
    }

    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      if (skipNextBackRelease) {
        skipNextBackRelease = false;
      } else {
        activityManager.popActivity();
      }
      return;
    }

    // --- Touch (additive; the button handling around it is untouched) ---
    bool touchOpen = false;
    bool touchHold = false;
    if (mappedInput.hasTouch()) {
      const int sw = renderer.getScreenWidth();
      int tx = 0;
      int ty = 0;

      // Page flip: swipe up = next page, swipe down = previous, wrapping at the ends.
      const auto swipe = mappedInput.wasSwipe();
      if ((swipe == MappedInputManager::SwipeDir::Up ||
           swipe == MappedInputManager::SwipeDir::Down) &&
          viewEntries.size() > 3) {
        const int pages = (static_cast<int>(viewEntries.size()) + 2) / 3;
        const int cur = static_cast<int>(selectorIndex) / 3;
        const int next = (swipe == MappedInputManager::SwipeDir::Up) ? (cur + 1) % pages
                                                                     : (cur + pages - 1) % pages;
        selectorIndex = static_cast<size_t>(next) * 3;
        requestUpdate();
        return;
      }

      // Header row of each visible entry (AO3 square + dithered selection band), or -1.
      // Horizontal span: margin (20) .. screenWidth - 15; band height = 56 + 6.
      auto entryAt = [&](const int x, const int y) -> int {
        if (entrySlotPx_ <= 0 || x < 20 || x >= sw - 15) return -1;
        for (int row = 0; row < 3; ++row) {
          const int bandTop = entryTopPx_[row] - 3;
          if (y >= bandTop && y < bandTop + 56 + 6) {
            const int idx = (static_cast<int>(selectorIndex) / 3) * 3 + row;
            return idx < static_cast<int>(viewEntries.size()) ? idx : -1;
          }
        }
        return -1;
      };

      if (mappedInput.wasScreenTapped(tx, ty)) {
        // Tapping in the 48px Top Header band (outside back arrow) opens the filter panel
        if (ty < 48) {
          if (!HeaderBackTapTarget::contains(tx, ty)) {
            filterPanel.open();
            requestUpdate(true);
          }
          return;
        }

        // Tapping anywhere in the 48px Bottom Manage bar opens the manage panel
        if (ty >= renderer.getScreenHeight() - 48) {
          screenState = ScreenState::MANAGE_PANEL;
          managePanelRowIndex = 0;
          requestUpdate(true);
          return;
        }

        const int hit = entryAt(tx, ty);
        if (hit >= 0) {
          selectorIndex = static_cast<size_t>(hit);
          touchOpen = true;
        }
      } else if (mappedInput.isScreenTouchHeld(tx, ty) && entryAt(tx, ty) >= 0 &&
                 mappedInput.wasScreenLongPress(tx, ty)) {
        // Checked against the live position first: wasScreenLongPress() suppresses
        // the whole contact as soon as it is consumed, wherever the finger is.
        selectorIndex = static_cast<size_t>(entryAt(tx, ty));
        touchHold = true;
      }
    }

    if (!viewEntries.empty() &&
        (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || touchOpen || touchHold)) {
      const int selPage = static_cast<int>(selectorIndex) / 3;
      if (selPage != cachedPage) loadPageCache(selPage);

      const int slot = static_cast<int>(selectorIndex) % 3;
      // Full epub path and title live in the ao3_library_info sidecar (page cache)
      const std::string epubPath(pageCache[slot].filepath);
      const std::string epubTitle(
          pageCache[slot].title[0] ? pageCache[slot].title : viewEntries[selectorIndex].title);
      const uint32_t hash = viewEntries[selectorIndex].cacheHash;

      if ((touchHold || (!touchOpen && mappedInput.getHeldTime() >= 1000)) && !epubPath.empty()) {
        // Long-press → BookAction menu
        auto handler = [this, epubPath, hash](const ActivityResult& res) {
          g_silentReturnHint = {};
          if (const auto* actionRes = std::get_if<BookActionResult>(&res.data)) {
            if (actionRes->modified) {
              if (actionRes->deleted || actionRes->archived) {
                if (actionRes->deleted) {
                  Ao3Librarian::tombstoneRecord(epubPath);
                  if (Storage.remove(epubPath.c_str())) {
                    Epub(epubPath, "/.crosspoint").clearCache();
                  }
                }
                // archived: tombstone + move + cache re-key already done inside archiveFic()
                // just remove from in-RAM view

                auto it = std::find_if(viewEntries.begin(), viewEntries.end(),
                                       [hash](const ViewEntry& v) { return v.cacheHash == hash; });
                if (it != viewEntries.end()) viewEntries.erase(it);

                if (!viewEntries.empty()) {
                  if (selectorIndex >= viewEntries.size()) selectorIndex = viewEntries.size() - 1;
                } else {
                  selectorIndex = 0;
                }
                cachedPage = -1;
              } else if (actionRes->indexingCompleted) {
                rebuildViewEntries();
              } else {
                // status change or mark for later — reload page cache
                loadPageCache(cachedPage);
              }
              requestUpdate(true);
            }
          }
        };
        g_silentReturnHint = {SILENT_TARGET_AO3_LIBRARY, static_cast<uint8_t>(mode_),
                              static_cast<int16_t>(selectorIndex)};
        startActivityForResult(
            std::make_unique<BookActionActivity>(renderer, mappedInput, epubPath, epubTitle),
            handler);
      } else if (!epubPath.empty()) {
        APP_STATE.ao3LibraryReturnIndex = static_cast<int>(selectorIndex);
        APP_STATE.dashboardReturnTab = -1;
        APP_STATE.dashboardReturnIndex = -1;
        activityManager.goToReader(epubPath);
      }
      return;
    }
  }

  // --- STATE: MANAGE_PANEL ---
  else if (screenState == ScreenState::MANAGE_PANEL) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      screenState = ScreenState::LIBRARY;
      requestUpdate(true);
      return;
    }

    // Up/Down/Left/Right all cycle between the 2 entries
    auto cycleNext = [this] {
      managePanelRowIndex = (managePanelRowIndex + 1) % 2;
      requestUpdate(true);
    };
    auto cyclePrev = [this] {
      managePanelRowIndex = (managePanelRowIndex + 1) % 2;
      requestUpdate(true);
    };

    if (mappedInput.wasReleased(MappedInputManager::Button::Down) ||
        mappedInput.wasReleased(MappedInputManager::Button::Right)) {
      cycleNext();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Up) ||
        mappedInput.wasReleased(MappedInputManager::Button::Left)) {
      cyclePrev();
      return;
    }

    bool executeManagePanel = mappedInput.wasReleased(MappedInputManager::Button::Confirm);

    int tx = 0, ty = 0;
    if (mappedInput.wasScreenTapped(tx, ty)) {
      const auto& metrics = UITheme::getInstance().getMetrics();
      const int panelH = 216;
      const int panelY = renderer.getScreenHeight() - panelH - metrics.buttonHintsHeight;

      if (ty < panelY) {
        // Tap outside: close panel
        screenState = ScreenState::LIBRARY;
        requestUpdate(true);
        return;
      } else {
        const int firstRowY = panelY + 62;
        if (ty >= firstRowY && ty <= firstRowY + 52) {
          managePanelRowIndex = 0;
          executeManagePanel = true;
        } else if (ty >= firstRowY + 60 && ty <= firstRowY + 60 + 52) {
          managePanelRowIndex = 1;
          executeManagePanel = true;
        }
      }
    }

    if (executeManagePanel) {
      if (managePanelRowIndex == 0) {
        // "Index New Books" / "Reindex Bookmarks"
        bool hasFolder = (mode_ == Ao3LibraryMode::BOOKMARKS);
        if (!hasFolder) {
          const char* settingsPath = "/.crosspoint/ao3_settings.json";
          if (Storage.exists(settingsPath)) {
            String json = Storage.readFile(settingsPath);
            if (!json.isEmpty()) {
              JsonDocument doc;
              if (!deserializeJson(doc, json)) {
                std::string folder = doc["ao3Folder"] | "";
                hasFolder = !folder.empty();
              }
            }
          }
        }
        if (!hasFolder) {
          // Redirect to settings
          screenState = ScreenState::MANAGE_PANEL;  // close panel first
          FilterMode oldMode = filterMode;
          std::string oldFolder = ao3Folder;
          auto handler = [this, oldMode, oldFolder](const ActivityResult&) {
            loadFilterMode();
            bool modeChanged = (oldMode != filterMode);
            bool folderChangedInTreeMode =
                (filterMode == FilterMode::FOLDER_TREE && oldFolder != ao3Folder);
            if (modeChanged || folderChangedInTreeMode) {
              filterPanel.resetFilter();
            }
            rebuildViewEntries();
            requestUpdate(true);
          };
          startActivityForResult(
              std::make_unique<Ao3LibrarySettingsActivity>(renderer, mappedInput), handler);
        } else {
          // Unload stores and vectors to free RAM, then launch Ao3IndexActivity
          Ao3TagMergeStore::unload();
          MARKED_FOR_LATER_STORE.clearEntries();
          for (auto& v : wrappedSummary) {
            v.clear();
            v.shrink_to_fit();
          }
          filterPanel.freeMemory();
          viewEntries.clear();
          viewEntries.shrink_to_fit();
          cachedPage = -1;
          indexState = IndexState::UNKNOWN;  // mark for rebuild on return
          screenState = ScreenState::LIBRARY;
          auto handler = [this](const ActivityResult&) {
            g_silentReturnHint = {};
            Ao3TagMergeStore::load();
            MARKED_FOR_LATER_STORE.loadFromFile();
            rebuildViewEntries();
            requestUpdate(true);
          };
          g_silentReturnHint = {SILENT_TARGET_AO3_LIBRARY, static_cast<uint8_t>(mode_),
                                static_cast<int16_t>(selectorIndex)};
          startActivityForResult(
              std::make_unique<Ao3IndexActivity>(renderer, mappedInput, Ao3IndexMode::DIRECTORY, "",
                                                 false, false, mode_),
              handler);
        }
      } else {
        // "AO3 Library Settings"
        screenState = ScreenState::LIBRARY;
        FilterMode oldMode = filterMode;
        std::string oldFolder = ao3Folder;
        auto handler = [this, oldMode, oldFolder](const ActivityResult&) {
          loadFilterMode();
          bool modeChanged = (oldMode != filterMode);
          bool folderChangedInTreeMode =
              (filterMode == FilterMode::FOLDER_TREE && oldFolder != ao3Folder);
          if (modeChanged || folderChangedInTreeMode) {
            filterPanel.resetFilter();
          }
          rebuildViewEntries();
          requestUpdate(true);
        };
        startActivityForResult(std::make_unique<Ao3LibrarySettingsActivity>(renderer, mappedInput),
                               handler);
      }
      return;
    }
  }
}

// ---------------------------------------------------------------------------
//  render
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::render(RenderLock&& lock) {
  if (filterPanel.isFullScreen()) {
    filterPanel.renderPicker();
    return;
  }

  // Composited full-screen: library background + optional filter or manage overlay
  renderLibrary(lock);

  if (filterPanel.isOverlayOpen()) {
    filterPanel.renderOverlay();
  } else if (screenState == ScreenState::MANAGE_PANEL) {
    renderManagePanel();
  }

  renderer.displayBuffer();
}

// ---------------------------------------------------------------------------
//  renderLibrary — renders standard book list (or empty messages)
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::renderLibrary(RenderLock& lock) {
  renderer.clearScreen();

  int titleX = 15;
  if (mappedInput.hasTouch()) {
    const int size = 32;
    const int rowBytes = (size + 7) / 8;
    for (int row = 0; row < size; row++) {
      for (int col = 0; col < size; col++) {
        const uint8_t byte = icon_header_back_32.bits[row * rowBytes + (col >> 3)];
        if (((byte >> (7 - (col & 7))) & 1) == 0) {
          renderer.drawPixel(8 + col, 8 + row, true);
        }
      }
    }
    HeaderBackTapTarget::set(0, 0, 48, 48);
    titleX = 48;
  } else {
    HeaderBackTapTarget::clear();
  }

  // Draw page counter first (when > 1 page) so we know the exact space left for the title
  int rightLimit = renderer.getScreenWidth() - 36;  // 10px before the filter triangle at width - 26
  if (indexState == IndexState::OK && static_cast<int>(viewEntries.size()) > 3) {
    const int startIdx = (selectorIndex / 3) * 3;
    char pageBuf[32];
    snprintf(pageBuf, sizeof(pageBuf), "%d / %d", (startIdx / 3) + 1,
             (static_cast<int>(viewEntries.size()) + 2) / 3);
    const int counterX =
        renderer.getScreenWidth() - 36 - renderer.getTextWidth(SMALL_FONT_ID, pageBuf);
    renderer.drawText(SMALL_FONT_ID, counterX, 15, pageBuf);
    rightLimit = counterX - 10;
  }

  const char* rawTitle =
      filterPanel.hasActiveFilter()
          ? filterPanel.activeFandom()
          : (mode_ == Ao3LibraryMode::BOOKMARKS ? "Bookmarked Fics" : "AO3 Library");

  const int maxTitleWidth = std::max(0, rightLimit - titleX);
  const std::string headerTitle =
      renderer.truncatedText(UI_12_FONT_ID, rawTitle, maxTitleWidth, EpdFontFamily::BOLD);

  renderer.drawText(UI_12_FONT_ID, titleX, 12, headerTitle.c_str(), true, EpdFontFamily::BOLD);
  renderer.drawLine(0, 48, renderer.getScreenWidth() - 1, 48);

  // States handling
  if (indexState == IndexState::UNKNOWN) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2, "Loading...");
    return;
  }

  // Triangle indicator in header — pointing down when filter closed, up when open
  {
    const int tx = renderer.getScreenWidth() - 26;
    const int ty = 26;
    if (filterPanel.isOverlayOpen()) {
      // Triangle pointing up (filter is open)
      const int xPts[] = {tx, tx + 12, tx + 6};
      const int yPts[] = {ty + 5, ty + 5, ty - 5};
      renderer.fillPolygon(xPts, yPts, 3, Black);
    } else {
      // Solid black triangle pointing down (filter accessible via Down button)
      const int xPts[] = {tx, tx + 12, tx + 6};
      const int yPts[] = {ty - 5, ty - 5, ty + 5};
      renderer.fillPolygon(xPts, yPts, 3, Black);
    }
  }

  if (indexState == IndexState::MISSING || (indexState == IndexState::OK && viewEntries.empty())) {
    if (filterPanel.hasActiveFilter() || filterPanel.hasActiveRatingStatusFilter() ||
        filterPanel.hasActiveSearch()) {
      renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 12,
                                "No matches for current filter.");
    } else if (mode_ == Ao3LibraryMode::BOOKMARKS) {
      renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 12,
                                "No bookmarked fics yet.");
      renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2 + 12,
                                "Bookmark a fic from the hold CONFIRM menu.");
    } else {
      renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 12,
                                "No AO3 books indexed yet.");
      renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2 + 12,
                                "Press SIDE UP to index new books.");
    }
  } else if (indexState == IndexState::CORRUPT) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2 - 12,
                              "Library index missing or corrupt.");
    renderer.drawCenteredText(SMALL_FONT_ID, renderer.getScreenHeight() / 2 + 12,
                              mode_ == Ao3LibraryMode::REGULAR
                                  ? "Open a book to recreate it."
                                  : "Press SIDE UP to reindex bookmarks.");
  } else {
    const int startIdx = (selectorIndex / 3) * 3;
    const int endIdx = std::min(startIdx + 3, static_cast<int>(viewEntries.size()));

    const auto& metrics = UITheme::getInstance().getMetrics();

    const int contentTop = 48;
    const int bottomReserve = (metrics.buttonHintsHeight > 0)
                                  ? metrics.buttonHintsHeight
                                  : (mappedInput.hasTouch() ? 48 : kBottomArrowRaise);
    const int contentEnd = renderer.getScreenHeight() - bottomReserve;
    const int entrySlot = (contentEnd - contentTop) / 3;

    const int currentPage = static_cast<int>(selectorIndex) / 3;
    if (currentPage != cachedPage) {
      loadPageCache(currentPage);
    }

    const int smallLineH = renderer.getLineHeight(SMALL_FONT_ID);
    const int pillH = renderer.getTextHeight(SMALL_FONT_ID) + 3;
    // Full card height: 56px header + 12px gap + (pillH + 8) tags + 3*20px summary + 10px gap + metadata line
    const int fullCardH = 56 + 12 + (pillH + 8) + 60 + 10 + smallLineH;
    const int slotPadY = std::max(6, (entrySlot - fullCardH) / 2);

    entrySlotPx_ = entrySlot;  // recorded for touch hit-testing in loop()

    for (int i = startIdx; i < endIdx; i++) {
      const int slot = i - startIdx;
      const int slotTop = contentTop + slot * entrySlot;
      const int y = slotTop + slotPadY;
      entryTopPx_[slot] = y;
      const bool selected = (i == static_cast<int>(selectorIndex)) &&
                            (screenState == ScreenState::LIBRARY) && !filterPanel.isOpen();
      renderEntry(lock, y, viewEntries[i], slot, selected);
      if (i < endIdx - 1) {
        const int divY = slotTop + entrySlot;
        renderer.drawLine(15, divY, renderer.getScreenWidth() - 15, divY);
      }
    }
  }

  // Draw Button hints
  const char* manageLabel = "Manage";
  const auto labels = (swapNavButtons && screenState == ScreenState::LIBRARY && !filterPanel.isOpen())
                          ? mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), manageLabel, "Filter")
                          : mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP),
                                                  tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  // Bottom Manage bar (touch) or 'Up' triangle indicator (buttons) when Manage Panel is closed
  if (screenState != ScreenState::MANAGE_PANEL) {
    const auto& metrics = UITheme::getInstance().getMetrics();
    if (mappedInput.hasTouch()) {
      const int barH = 48;
      const int barTop = renderer.getScreenHeight() - barH;
      renderer.drawLine(0, barTop, renderer.getScreenWidth() - 1, barTop);

      const char* touchManageLabel = "Manage";
      const int textW = renderer.getTextWidth(SMALL_FONT_ID, touchManageLabel);
      const int triW = 12;
      const int gap = 10;
      const int totalW = textW + gap + triW;
      const int startX = (renderer.getScreenWidth() - totalW) / 2;
      const int centerY = barTop + barH / 2;

      const int labelY = centerY - renderer.getLineHeight(SMALL_FONT_ID) / 2;
      renderer.drawText(SMALL_FONT_ID, startX, labelY, touchManageLabel);

      const int tx = startX + textW + gap;
      const int xPts[] = {tx + 6, tx, tx + 12};
      const int yPts[] = {centerY - 5, centerY + 5, centerY + 5};
      renderer.fillPolygon(xPts, yPts, 3, Black);
    } else {
      const int tx = renderer.getScreenWidth() - 26;
      const int hintsY = bottomArrowBaseY(renderer.getScreenHeight(), metrics.buttonHintsHeight);
      const int ty = hintsY + metrics.buttonHintsHeight / 2;

      // ▲ pointing up
      const int xPts[] = {tx + 6, tx, tx + 12};
      const int yPts[] = {ty - 5, ty + 5, ty + 5};
      renderer.fillPolygon(xPts, yPts, 3, Black);
    }
  }
}

// ---------------------------------------------------------------------------
//  renderManagePanel — "Manage AO3 Library" slide-up panel from bottom
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::renderManagePanel() {
  const int screenWidth = renderer.getScreenWidth();
  const int screenHeight = renderer.getScreenHeight();
  const auto& metrics = UITheme::getInstance().getMetrics();

  // Panel dimensions: 216px tall, anchored to bottom above the hints bar
  const int panelH = 216;
  const int panelY = screenHeight - panelH - metrics.buttonHintsHeight;
  const int margin = 20;
  const int rowHeight = 52;
  const int rowGap = 8;

  // White filled background
  renderer.fillRoundedRect(0, panelY, screenWidth, panelH + metrics.buttonHintsHeight, 0, White);
  // Top 6px shadow line
  for (int i = 0; i < 6; i++) {
    renderer.drawLine(0, panelY + i, screenWidth, panelY + i);
  }

  // Panel header
  const char* panelTitle =
      (mode_ == Ao3LibraryMode::BOOKMARKS) ? "Manage Bookmarks" : "Manage AO3 Library";
  renderer.drawText(UI_12_FONT_ID, margin + 12, panelY + 22, panelTitle, true, EpdFontFamily::BOLD);

  // Row definitions
  const char* rowLabels[2] = {
      (mode_ == Ao3LibraryMode::BOOKMARKS) ? "Index Bookmarks" : "Index New Books", "Settings"};
  const char* rowDescs[2] = {(mode_ == Ao3LibraryMode::BOOKMARKS)
                                 ? "Scan bookmarks folder for unindexed epubs"
                                 : "Scan AO3 folder & find unindexed epubs",
                             "Set AO3 folder & Filter mode"};

  const int firstRowY = panelY + 62;
  for (int i = 0; i < 2; i++) {
    const int rowY = firstRowY + i * (rowHeight + rowGap);
    const bool sel = (managePanelRowIndex == i);

    if (sel) {
      renderer.fillRoundedRect(margin, rowY, screenWidth - 2 * margin, rowHeight, 6, true, true,
                               true, true, LightGray);
    }

    renderer.drawText(UI_10_FONT_ID, margin + 12, rowY + 4, rowLabels[i], true);
    renderer.drawText(SMALL_FONT_ID, margin + 12, rowY + 26, rowDescs[i]);
  }

  // Button hints override for the panel
  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), "Select", tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  // Manage panel triangle indicator — in button hints bar on button devices, same X as header triangle
  if (!mappedInput.hasTouch()) {
    const int tx = renderer.getScreenWidth() - 26;
    const int hintsY = bottomArrowBaseY(renderer.getScreenHeight(), metrics.buttonHintsHeight);
    const int ty = hintsY + metrics.buttonHintsHeight / 2;
    if (screenState == ScreenState::MANAGE_PANEL) {
      // ▼ pointing down when panel is open
      const int xPts[] = {tx, tx + 12, tx + 6};
      const int yPts[] = {ty - 5, ty - 5, ty + 5};
      renderer.fillPolygon(xPts, yPts, 3, Black);
    }
  }
}

// ---------------------------------------------------------------------------
//  renderEntry
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::renderEntry(RenderLock& lock, int y, const ViewEntry& ve, int cacheSlot,
                                     bool selected) {
  const int margin = 20;
  const int selectionHeight = 56;
  const int squareSize = selectionHeight;
  const int textX = margin + squareSize + 15;

  if (selected) {
    renderer.fillRoundedRect(textX - 8, y - 3, renderer.getScreenWidth() - textX - 15,
                             selectionHeight + 6, 8, LightGray);
  }

  const Ao3LibraryMetadata& meta = pageCache[cacheSlot];
  const bool metaLoaded = meta.isValid();

  const char rating = metaLoaded ? meta.rating : '-';
  const char warning = metaLoaded ? meta.warning : 0;
  const bool completed = metaLoaded ? (bool)meta.isCompleted : false;

  drawAo3Square(lock, margin, y, squareSize, rating, warning, completed,
                pageCacheStatus[cacheSlot], pageCacheMarkedPosition[cacheSlot]);

  std::string title =
      metaLoaded && meta.title[0] ? std::string(meta.title) : std::string(ve.title);
  std::string authorText =
      metaLoaded && meta.author[0] ? std::string(meta.author) : std::string(ve.authorKey);

  if (metaLoaded && meta.seriesName[0] != 0) {
    if (authorText.length() > 11) {
      authorText = authorText.substr(0, 11) + ".";
    }
    char seriesBuf[256];
    if (meta.seriesPart > 0) {
      sprintf(seriesBuf, " \xE2\x80\xA2 %d of %s", meta.seriesPart, meta.seriesName);
    } else {
      sprintf(seriesBuf, " \xE2\x80\xA2 %s", meta.seriesName);
    }
    authorText += seriesBuf;
  }

  const int maxTextWidth = renderer.getScreenWidth() - textX - 25;

  auto truncateToFit = [&](std::string& text, int fontId, EpdFontFamily::Style style) {
    if (renderer.getTextWidth(fontId, text.c_str(), style) > maxTextWidth) {
      while (!text.empty() &&
             renderer.getTextWidth(fontId, (text + "..").c_str(), style) > maxTextWidth) {
        while (!text.empty()) {
          const char c = text.back();
          text.pop_back();
          if ((c & 0xC0) != 0x80) break;
        }
      }
      text += "..";
    }
  };

  truncateToFit(title, UI_12_FONT_ID, EpdFontFamily::BOLD);
  truncateToFit(authorText, UI_10_FONT_ID, EpdFontFamily::REGULAR);

  const int titleH = renderer.getTextHeight(UI_12_FONT_ID);
  const int authorH = renderer.getTextHeight(UI_10_FONT_ID);
  const int headerGap = 4;
  const int headerTop = y + std::max(0, (selectionHeight - (titleH + headerGap + authorH)) / 2);

  renderer.drawText(UI_12_FONT_ID, textX, headerTop, title.c_str(), true, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, textX, headerTop + titleH + headerGap, authorText.c_str());

  if (metaLoaded) {
    const int pillH = renderer.getTextHeight(SMALL_FONT_ID) + 3;
    const int pillTextOffsetY = (pillH - renderer.getLineHeight(SMALL_FONT_ID)) / 2 - 1;
    const int pillRadius = std::min(6, pillH / 2);
    int blockY = y + selectionHeight + 12;

    // Tags
    int tagX = margin;
    for (int j = 0; j < 4; j++) {
      if (meta.tags[j][0] == 0) break;
      const int tagW = renderer.getTextWidth(SMALL_FONT_ID, meta.tags[j]) + 16;
      if (tagX + tagW > renderer.getScreenWidth() - margin) break;
      renderer.drawRoundedRect(tagX, blockY, tagW, pillH, 1, pillRadius, true);
      renderer.drawText(SMALL_FONT_ID, tagX + 8, blockY + pillTextOffsetY, meta.tags[j]);
      tagX += tagW + 8;
    }
    blockY += pillH + 8;

    for (const auto& line : wrappedSummary[cacheSlot]) {
      renderer.drawText(SMALL_FONT_ID, margin, blockY, line.c_str());
      blockY += 20;
    }
    blockY += 10;

    char chapBuf[16];
    const uint16_t tot =
        meta.totalChapters ? meta.totalChapters : (meta.isCompleted ? meta.chapterCount : 0);
    if (tot > 0) {
      snprintf(chapBuf, sizeof(chapBuf), "%u/%u", meta.chapterCount, tot);
    } else {
      snprintf(chapBuf, sizeof(chapBuf), "%u/?", meta.chapterCount);
    }

    char metaBuf[128];
    if (meta.updatedDate[0] != '\0') {
      sprintf(metaBuf, "Chapters: %s   Words: %lu   Updated: %s", chapBuf,
              (unsigned long)meta.wordCount, meta.updatedDate);
    } else {
      sprintf(metaBuf, "Chapters: %s   Words: %lu", chapBuf,
              (unsigned long)meta.wordCount);
    }
    renderer.drawText(SMALL_FONT_ID, margin, blockY, metaBuf);
  }
}

// ---------------------------------------------------------------------------
//  drawAo3Square
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::drawAo3Square(RenderLock& lock, int x, int y, int s, char rating,
                                       char warning, bool completed, BookStatus status,
                                       int markedPosition) {
  const int h = s / 2;

  renderSymbol(x + 1, y + 1, h - 1, rating, true, false, false, false, -1);
  renderStatusSymbol(x + h + 1, y + 1, h - 1, status, false, true, false, false, -1,
                     markedPosition);
  renderWarningSymbol(x + 1, y + h + 1, h - 1, warning, false, false, true, false, -2);
  renderCompletionSymbol(x + h + 1, y + h + 1, h - 1, completed, false, false, false, true, -2);

  renderer.drawRoundedRect(x, y, s, s, 1, 6, true);
  renderer.drawLine(x + 1, y + h, x + s - 1, y + h);
  renderer.drawLine(x + h, y + 1, x + h, y + s - 1);
}

// ---------------------------------------------------------------------------
//  Symbol Renderers
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::renderSymbol(int x, int y, int s, char c, bool tl, bool tr, bool bl,
                                      bool br, int yOffset) {
  Color bg = White;
  if (c == 'T') bg = LightGray;
  if (c == 'M') bg = DarkGray;
  if (c == 'E') bg = Black;
  if (bg != White) renderer.fillRoundedRect(x, y, s, s, 6, tl, tr, bl, br, bg);
  char buf[2] = {c, 0};
  if (c == '-' || c == 0) buf[0] = '-';
  const int tw = renderer.getTextWidth(UI_10_FONT_ID, buf);
  const int th = renderer.getTextHeight(UI_10_FONT_ID);
  renderer.drawText(UI_10_FONT_ID, x + (s - tw) / 2, y + (s - th) / 2 + yOffset, buf,
                    (bg == DarkGray || bg == Black) ? false : true);
}

void Ao3LibraryActivity::renderStatusSymbol(int x, int y, int s, BookStatus status, bool tl,
                                            bool tr, bool bl, bool br, int yOffset,
                                            int markedPosition) {
  if (status == BookStatus::MARKED_FOR_LATER) {
    if (markedPosition > 0) {
      char buf[3];
      snprintf(buf, sizeof(buf), "%d", markedPosition);
      const int tw = renderer.getTextWidth(UI_10_FONT_ID, buf);
      const int th = renderer.getTextHeight(UI_10_FONT_ID);
      renderer.drawText(UI_10_FONT_ID, x + (s - tw) / 2, y + (s - th) / 2 + yOffset, buf, true);
    }
    return;
  }

  // Handle geometric custom renders for chapter status updates
  if (status == BookStatus::WAITING_FOR_CHAPTER || status == BookStatus::NEW_CHAPTER_AVAILABLE) {
    // 1. Calculate an upward-pointing triangle centered inside the quadrant
    int triW = s / 2;
    int triH = s / 2;
    int triX = x + (s - triW) / 2;
    int triY = y + (s - triH) / 2 + yOffset;

    int xPts[] = {triX + triW / 2, triX, triX + triW};
    int yPts[] = {triY, triY + triH, triY + triH};

    // Draw the black filled triangle (Both statuses get this on a white background)
    renderer.fillPolygon(xPts, yPts, 3, Black);

    // 2. If a new chapter is available, add the 9x9 circle notification badge
    if (status == BookStatus::NEW_CHAPTER_AVAILABLE) {
      int dotW = 11;
      int dotH = 10;
      // Positioned with a 1-pixel margin inside the top-right corner radius padding
      int dotX = x + s - 6;
      int dotY = y - 3;

      // A corner radius of 4 on a 9x9 square forces a perfect circle primitive
      renderer.fillRoundedRect(dotX, dotY, dotW, dotH, 4, true, true, true, true, Black);
    }
    return;
  }

  // --- Fallback text rendering for standard statuses (READING, FINISHED, etc.) ---
  const char* txt = "-";
  Color bg = White;
  if (status == BookStatus::READING) {
    bg = LightGray;
    txt = "R";
  }
  if (status == BookStatus::FINISHED) {
    bg = Black;
    txt = "F";
  }

  if (bg != White) renderer.fillRoundedRect(x, y, s, s, 6, tl, tr, bl, br, bg);
  const int tw = renderer.getTextWidth(UI_10_FONT_ID, txt);
  const int th = renderer.getTextHeight(UI_10_FONT_ID);
  renderer.drawText(UI_10_FONT_ID, x + (s - tw) / 2, y + (s - th) / 2 + yOffset, txt,
                    (bg == Black) ? false : true);
}

void Ao3LibraryActivity::renderWarningSymbol(int x, int y, int s, char warning, bool tl, bool tr,
                                             bool bl, bool br, int yOffset) {
  Color bg = White;
  const char* txt = "-";
  if (warning == 'B') {
    bg = DarkGray;
    txt = "!?";
  }
  if (warning == '!') {
    bg = Black;
    txt = "!";
  }
  if (bg != White) renderer.fillRoundedRect(x, y, s, s, 6, tl, tr, bl, br, bg);
  const int tw = renderer.getTextWidth(UI_10_FONT_ID, txt);
  const int th = renderer.getTextHeight(UI_10_FONT_ID);
  renderer.drawText(UI_10_FONT_ID, x + (s - tw) / 2, y + (s - th) / 2 + yOffset, txt,
                    (bg == DarkGray || bg == Black) ? false : true);
}

void Ao3LibraryActivity::renderCompletionSymbol(int x, int y, int s, bool completed, bool tl,
                                                bool tr, bool bl, bool br, int yOffset) {
  const Color bg = completed ? LightGray : Black;
  renderer.fillRoundedRect(x, y, s, s, 6, tl, tr, bl, br, bg);

  if (completed) {
    // Draw a sharp 3px thick black checkmark using line primitives
    for (int dy = 0; dy < 4; dy++) {
      // Left short downward stroke
      renderer.drawLine(x + 8, y + 14 + yOffset + dy, x + 12, y + 18 + yOffset + dy);
      // Right long upward stroke
      renderer.drawLine(x + 12, y + 18 + yOffset + dy, x + 19, y + 11 + yOffset + dy);
    }
  } else {
    // Draw a 4px thick cross (X) using white line primitives
    // The 5th parameter (4) sets the thickness, and the 6th parameter (false) forces it to draw White

    // Line 1: Top-Left to Bottom-Right
    renderer.drawLine(x + 7, y + 8 + yOffset, x + 18, y + 18 + yOffset, 4, false);

    // Line 2: Bottom-Left to Top-Right
    renderer.drawLine(x + 7, y + 18 + yOffset, x + 18, y + 8 + yOffset, 4, false);
  }
}

// ---------------------------------------------------------------------------
//  rebuildViewEntries
// ---------------------------------------------------------------------------

void Ao3LibraryActivity::rebuildViewEntries() {
  viewEntries.clear();
  const char* indexPath = indexPath_;

  if (!Storage.exists(indexPath)) {
    indexState = IndexState::MISSING;
    return;
  }

  HalFile f;
  if (!Storage.openFileForRead("AO3L", indexPath, f)) {
    indexState = IndexState::CORRUPT;
    return;
  }

  char magic[4];
  uint8_t version;
  uint16_t recordCount;
  uint32_t nextSequence;
  uint8_t reserved;

  const bool readOk = f.read(magic, 4) == 4 && f.read(&version, 1) == 1 &&
                      f.read((uint8_t*)&recordCount, 2) == 2 &&
                      f.read((uint8_t*)&nextSequence, 4) == 4 && f.read(&reserved, 1) == 1;

  if (!readOk || memcmp(magic, "AO3X", 4) != 0 || version != 1) {
    f.close();
    indexState = IndexState::CORRUPT;
    return;
  }

  if (recordCount > MAX_LIBRARY_BOOKS) {
    f.close();
    indexState = IndexState::CORRUPT;
    return;
  }

  const FilterHashes filterHashes = filterPanel.prepareForRebuild();
  std::vector<SearchFilter> searchFilters;
  filterPanel.buildSearchFilters(searchFilters);
  viewEntries.reserve(recordCount);

  CompactIndexRecord rec;
  for (uint16_t i = 0; i < recordCount; i++) {
    if (f.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)) break;
    if (rec.flags & 0x01) continue;  // Skip tombstone
    ViewEntry v = buildViewEntry(rec);
    if (filterPanel.passesFilter(v, filterHashes) &&
        matchesSearchFilters(searchFilters, rec)) {
      viewEntries.push_back(v);
    }
    yield();
  }
  f.close();

  filterPanel.sortEntries(viewEntries);
  indexState = IndexState::OK;
  cachedPage = -1;
  buttonsSetup = false;

  // A restored index (silent-restart resume) may exceed the filtered list
  if (selectorIndex >= viewEntries.size()) {
    selectorIndex = viewEntries.empty() ? 0 : viewEntries.size() - 1;
  }
}