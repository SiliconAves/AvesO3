#pragma once

#include <string>
#include <vector>

#include "../Activity.h"
#include "../../Ao3Paths.h"
#include "../../Ao3SavedSearchStore.h"
#include "../../Ao3Search.h"
#include "../../Ao3SortFilterState.h"
#include "../../Ao3ViewEntry.h"
#include "../../components/UiAppHost.h"
#include "../../util/ButtonNavigator.h"
#include "../../util/PsramAllocator.h"
#include "Ao3LibrarySettingsActivity.h"

struct FilterHashes {
  bool fandomActive;
  uint32_t fandomHash;
  bool relationshipActive;
  uint32_t relationshipHash;
  bool relationshipNoneOnly;
  uint8_t explicitFilter;
  uint8_t statusMask;
  uint8_t readingStatusMask;
};

inline FilterHashes computeFilterHashes(const SortFilterState& state) {
  FilterHashes h;
  h.fandomActive = state.fandom[0] != '\0';
  h.fandomHash = h.fandomActive ? fnv1a(state.fandom) : 0;
  h.relationshipActive = state.relationship[0] != '\0';
  h.relationshipHash = h.relationshipActive ? fnv1a(state.relationship) : 0;
  h.relationshipNoneOnly = state.relationshipNoneOnly;
  h.explicitFilter = state.explicitFilter;
  h.statusMask = (state.statusMask & 0x07) ? (state.statusMask & 0x07) : 0x07;
  h.readingStatusMask = (state.readingStatusMask & 0x07) ?
                            (state.readingStatusMask & 0x07) : 0x07;
  return h;
}

class Ao3FilterPanel {
 public:
  enum class LoopOutcome {
    NONE,            // Panel is closed; input not consumed
    HANDLED,         // Input consumed by panel or picker
    FILTER_CHANGED,  // User confirmed a new fandom/relationship filter
    SORT_CHANGED,    // User confirmed a new sort mode or direction
    OPEN_KEYBOARD    // User selected a search scope chip; host should launch keyboard
  };

  Ao3FilterPanel(Activity& hostActivity, GfxRenderer& renderer, MappedInputManager& mappedInput,
                 Ao3LibraryMode mode)
      : hostActivity_(hostActivity),
        renderer_(renderer),
        mappedInput_(mappedInput),
        uiHost_(renderer),
        mode_(mode),
        indexPath_(mode == Ao3LibraryMode::BOOKMARKS
                       ? Ao3Paths::BOOKMARKS_INDEX
                       : (mode == Ao3LibraryMode::REPOSITORY ? Ao3Paths::REPOSITORY_INDEX
                                                             : Ao3Paths::MAIN_INDEX)),
        statePath_(mode == Ao3LibraryMode::BOOKMARKS
                       ? Ao3Paths::BOOKMARKS_SORT_STATE
                       : (mode == Ao3LibraryMode::REPOSITORY ? Ao3Paths::REPOSITORY_SORT_STATE
                                                             : Ao3Paths::MAIN_SORT_STATE)) {}

  // Lifecycle & persistence
  void configure(FilterMode mode, const std::string& ao3Folder);
  void loadState();
  void saveState() const;
  void resetFilter();
  void freeMemory();

  // Panel open / state queries
  void open();
  bool isOpen() const { return state_ != State::CLOSED; }
  bool isOverlayOpen() const { return state_ == State::OVERLAY; }
  bool isFullScreen() const {
    return state_ == State::FANDOM_PICKER || state_ == State::RELATIONSHIP_PICKER ||
           state_ == State::RATING_STATUS_PICKER || state_ == State::SAVED_SEARCH_PICKER;
  }

  // Search bar helpers & active search accessors
  const char* pendingQuery() const { return pendingState_.query; }
  int pendingSearchScope() const { return chipIndex_; }
  const char* activeQuery() const { return activeState_.query; }
  uint8_t activeSearchScope() const { return activeState_.searchIn; }
  bool hasActiveSearch() const { return activeState_.query[0] != '\0' || !activeSavedSearches_.empty(); }
  bool hasPendingSearch() const { return pendingState_.query[0] != '\0' || !pendingSavedSearches_.empty(); }
  const std::vector<SavedSearchEntry>& pendingSavedSearches() const { return pendingSavedSearches_; }
  const std::vector<SavedSearchEntry>& activeSavedSearches() const { return activeSavedSearches_; }
  bool isMultiSearchActive() const { return activeSavedSearches_.size() > 1; }
  bool isMultiSearchPending() const { return pendingSavedSearches_.size() > 1; }
  void buildSearchFilters(std::vector<SearchFilter>& out) const;
  void applySearchInput(const std::string& text, int scope);
  void focusBar();

  // Active filter inspection (used by library header & empty-state text)
  const char* activeFandom() const { return activeState_.fandom; }
  bool hasActiveFilter() const { return activeState_.fandom[0] != '\0'; }
  bool hasActiveRatingStatusFilter() const {
    return activeState_.explicitFilter != 0 || (activeState_.statusMask & 0x07) != 0x07 ||
           (activeState_.readingStatusMask & 0x07) != 0x07;
  }

  // Filtering & sorting helpers for Ao3LibraryActivity::viewEntries
  FilterHashes prepareForRebuild();
  bool passesFilter(const ViewEntry& v, const FilterHashes& h) const;
  bool matchesSearch(const CompactIndexRecord& rec,
                     const std::vector<SearchFilter>& filters) const;
  void sortEntries(std::vector<ViewEntry, PsramAllocator<ViewEntry>>& entries) const;

  // Input & rendering
  LoopOutcome loop();
  void renderOverlay();
  void renderPicker();

 private:
  enum class State {
    CLOSED,
    OVERLAY,
    FANDOM_PICKER,
    RELATIONSHIP_PICKER,
    RATING_STATUS_PICKER,
    SAVED_SEARCH_PICKER
  };

  Activity& hostActivity_;
  GfxRenderer& renderer_;
  MappedInputManager& mappedInput_;
  UiAppHost uiHost_;
  ButtonNavigator buttonNavigator_;

  Ao3LibraryMode mode_ = Ao3LibraryMode::REGULAR;
  const char* indexPath_ = Ao3Paths::MAIN_INDEX;
  const char* statePath_ = Ao3Paths::MAIN_SORT_STATE;

  State state_ = State::CLOSED;
  SortFilterState activeState_{};
  SortFilterState pendingState_{};
  FilterMode filterMode_ = FilterMode::AUTOMATIC;
  std::string ao3Folder_;
  std::string folderTreeFandom_;
  std::string folderTreeRelationship_;

  enum Row : uint8_t {
    kRowSearch = 0,
    kRowFandom,
    kRowRelationship,
    kRowRatingStatus,
    kRowSavedSearches,
    kRowSortBy,
    kRowOrder,
    kRowConfirm,
    kRowCount
  };

  struct PanelRow {
    int16_t y;
    int16_t h;
  };

  enum class BarFocus : uint8_t { None, Query, Save, Clear, Chips };

  static constexpr int kOverlayTopY = 48;
  static constexpr int kBarMargin = 20;
  static constexpr int kChipCount = 5;
  static constexpr PanelRow kRows[kRowCount] = {
      {16, 40},   // kRowSearch
      {109, 34},  // kRowFandom
      {149, 34},  // kRowRelationship
      {189, 34},  // kRowRatingStatus
      {229, 34},  // kRowSavedSearches
      {289, 34},  // kRowSortBy
      {329, 34},  // kRowOrder
      {384, 36},  // kRowConfirm
  };
  static constexpr PanelRow kTouchRows[kRowCount] = {
      {21, 52},   // kRowSearch
      {142, 44},  // kRowFandom
      {194, 44},  // kRowRelationship
      {246, 44},  // kRowRatingStatus
      {298, 44},  // kRowSavedSearches
      {376, 44},  // kRowSortBy
      {428, 44},  // kRowOrder
      {500, 47},  // kRowConfirm
  };

  const PanelRow& rowSpec(int row) const {
    return mappedInput_.hasTouch() ? kTouchRows[row] : kRows[row];
  }

  int overlayHeight() const {
    const auto& confirm = rowSpec(kRowConfirm);
    return confirm.y + confirm.h + (mappedInput_.hasTouch() ? 26 : 34);
  }

  static void chipRect(int index, int screenWidth, int& x, int& w) {
    const int barX = kBarMargin;
    const int barW = screenWidth - 2 * kBarMargin;
    const int innerX = barX + 6;
    const int innerW = barW - 12;
    const int slotW = innerW / kChipCount;
    x = innerX + index * slotW;
    w = (index == kChipCount - 1) ? (innerX + innerW - x) : slotW;
  }

  static constexpr int kBarIconSize = 24;
  static constexpr int kBarIconPadRight = 12;
  static constexpr int kBarIconCenterSpacing = 44;
  static constexpr int kTouchBarIconCenterSpacing = 51;

  static int clearIconX(int screenWidth) {
    const int barRight = screenWidth - kBarMargin;
    return barRight - kBarIconPadRight - kBarIconSize;
  }

  static int saveIconX(int screenWidth, bool isTouch) {
    return clearIconX(screenWidth) -
           (isTouch ? kTouchBarIconCenterSpacing : kBarIconCenterSpacing);
  }

  bool hasPendingFiltersOrSearch() const {
    return pendingState_.fandom[0] != '\0' || pendingState_.relationship[0] != '\0' ||
           pendingState_.relationshipNoneOnly || pendingState_.explicitFilter != 0 ||
           (pendingState_.statusMask & 0x07) != 0x07 ||
           (pendingState_.readingStatusMask & 0x07) != 0x07 ||
           hasPendingSearch();
  }
  bool isRowDisabled(int row) const;
  int nextSelectableRow(int current, int delta) const;
  void onBar();
  void onChip(int scope);
  void onSave();
  void onClear();
  void onClearAll();

  std::vector<uint32_t> allowedHashes_;
  bool allowedHashesBuilt_ = false;
  std::string searchCacheKey_;
  uint64_t searchTsvSize_ = 0;
  uint32_t searchTsvTime_ = 0;
  std::vector<uint32_t> tagAllHashes_;
  std::vector<uint32_t> tagOnlyHashes_;
  int overlayRowIndex_ = kRowFandom;
  BarFocus barFocus_ = BarFocus::None;
  uint8_t chipIndex_ = 0;
  bool skipNextConfirmRelease_ = false;
  bool isSearchSaved_ = false;
  LoopOutcome pendingTouchOutcome_ = LoopOutcome::NONE;
  std::vector<SavedSearchEntry> pendingSavedSearches_;
  std::vector<SavedSearchEntry> activeSavedSearches_;

  // Overlay FreeInkUI support
  static constexpr freeink::ui::ActionId ACTION_OVERLAY_DISMISS = 1;
  static constexpr freeink::ui::ActionId ACTION_OVERLAY_ROW = 2;
  static constexpr freeink::ui::ActionId ACTION_OVERLAY_BAR_ZONE = 3;
  static constexpr freeink::ui::ActionId ACTION_OVERLAY_CHIP = 4;
  static constexpr freeink::ui::ActionId ACTION_OVERLAY_CLEAR_ALL = 5;

  void configureOverlayFonts();
  void restoreScaleFonts();
  void setupOverlayUi();
  LoopOutcome activateOverlayRow(int row);
  void buildOverlayScreen(UiAppHost::UiScreen& screen);
  static void overlayScreenTrampoline(UiAppHost::UiScreen& screen, void* user);
  static void onOverlayActionTrampoline(const freeink::ui::ActionEvent& event, void* user);

  // Pickers support
  std::vector<std::string> pickerItems_;
  bool pickerHasNone_ = false;
  freeink::ui::ListNav pickerNav_;
  std::vector<freeink::ui::ListItem> pickerRowItems_;
  static constexpr freeink::ui::ActionId ACTION_PICKER_ROW = 1;
  static constexpr freeink::ui::ActionId ACTION_PICKER_BACK = 2;

  void buildAllowedHashes(const std::string& scanPath, int maxDepth);
  void buildFandomList(std::vector<std::string>& out) const;
  void buildRelationshipList(const char* fandom, std::vector<std::string>& out,
                             bool& hasNoneEntries) const;

  void launchPicker(State newState, int targetSelectedIndex);
  void launchRatingStatusPicker();
  void syncRatingStatusItems();
  void launchSavedSearchPicker();
  void syncSavedSearchItems();
  void buildPickerScreen(UiAppHost::UiScreen& screen);
  void confirmPickerSelection(int selectedIndex);
  void closePicker();
  static void pickerScreenTrampoline(UiAppHost::UiScreen& screen, void* user);
  static void onPickerRowActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
};