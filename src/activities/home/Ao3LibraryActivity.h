#pragma once

#include <string>
#include <vector>

#include "../Activity.h"
#include "../../Ao3LibraryMetadata.h"
#include "../../Ao3Paths.h"
#include "../../Ao3ViewEntry.h"
#include "../../BookStatus.h"
#include "../../util/ButtonNavigator.h"
#include "Ao3FilterPanel.h"
#include "Ao3LibrarySettingsActivity.h"

class Ao3LibraryActivity final : public Activity {
 public:
  explicit Ao3LibraryActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                              size_t initialSelectorIndex = 0,
                              Ao3LibraryMode mode = Ao3LibraryMode::REGULAR)
      : Activity("Ao3Library", renderer, mappedInput),
        filterPanel(*this, renderer, mappedInput, mode),
        initialSelectorIndex_(initialSelectorIndex),
        mode_(mode),
        indexPath_(mode == Ao3LibraryMode::BOOKMARKS ? Ao3Paths::BOOKMARKS_INDEX
                                                     : Ao3Paths::MAIN_INDEX) {}

  void onEnter() override;
  void loop() override;
  void onExit() override;
  void render(RenderLock&&) override;
  static bool pendingTransferScan;

 private:
  enum class IndexState {
    UNKNOWN,  // not yet loaded
    OK,       // index file valid
    MISSING,  // ao3_library_index.bin does not exist
    CORRUPT   // file exists but failed magic/version/OOM sanity check
  };

  enum class ScreenState {
    LIBRARY,
    MANAGE_PANEL
  };

  std::vector<ViewEntry> viewEntries;
  size_t selectorIndex = 0;
  IndexState indexState = IndexState::UNKNOWN;
  ScreenState screenState = ScreenState::LIBRARY;
  ButtonNavigator buttonNavigator;
  Ao3FilterPanel filterPanel;
  bool swapNavButtons = false;

  // Page cache
  Ao3LibraryMetadata pageCache[3];
  BookStatus pageCacheStatus[3] = {BookStatus::START, BookStatus::START, BookStatus::START};
  int pageCacheMarkedPosition[3] = {-1, -1, -1};
  std::vector<std::string> wrappedSummary[3];
  int cachedPage = -1;
  bool buttonsSetup = false;

  // Geometry of the visible entries, recorded by renderLibrary() so the touch
  // hit-test in loop() always matches what was drawn.
  int entrySlotPx_ = 0;
  int entryTopPx_[3] = {0, 0, 0};

  // Library settings / filter mode config
  FilterMode filterMode = FilterMode::AUTOMATIC;
  std::string ao3Folder;
  int managePanelRowIndex = 0;  // 0=Index New Books, 1=AO3 Library Settings

  // Restored tracking variables
  size_t initialSelectorIndex_ = 0;
  Ao3LibraryMode mode_ = Ao3LibraryMode::REGULAR;
  const char* indexPath_ = Ao3Paths::MAIN_INDEX;
  bool skipNextBackRelease = false;
  bool autoIndexOnOpen_ = false;
  bool autoIndexLaunched_ = false;

  // Helper Methods
  void loadViewEntries();
  void loadPageCache(int page);
  BookStatus getBookStatus(uint32_t cacheHash);

  void renderEntry(RenderLock& lock, int y, const ViewEntry& ve, int cacheSlot, bool selected);
  void drawAo3Square(RenderLock& lock, int x, int y, int s, char rating, char warning,
                     bool completed, BookStatus status, int markedPosition = -1);

  void renderSymbol(int x, int y, int s, char c, bool tl, bool tr, bool bl, bool br,
                    int yOffset = 0);
  void renderStatusSymbol(int x, int y, int s, BookStatus status, bool tl, bool tr, bool bl,
                          bool br, int yOffset = 0, int markedPosition = -1);
  void renderWarningSymbol(int x, int y, int s, char warning, bool tl, bool tr, bool bl, bool br,
                           int yOffset = 0);
  void renderCompletionSymbol(int x, int y, int s, bool completed, bool tl, bool tr, bool bl,
                              bool br, int yOffset = 0);

  void loadFilterMode();
  void rebuildViewEntries();

  // Rendering subsets
  void renderLibrary(RenderLock& lock);
  void renderManagePanel();
};