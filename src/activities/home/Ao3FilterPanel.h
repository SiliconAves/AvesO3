#pragma once

#include <string>
#include <vector>

#include "../Activity.h"
#include "../../Ao3Paths.h"
#include "../../Ao3SortFilterState.h"
#include "../../Ao3ViewEntry.h"
#include "../../components/UiAppHost.h"
#include "../../util/ButtonNavigator.h"
#include "Ao3LibrarySettingsActivity.h"

struct FilterHashes {
  bool fandomActive;
  uint32_t fandomHash;
  bool relationshipActive;
  uint32_t relationshipHash;
  bool relationshipNoneOnly;
};

inline FilterHashes computeFilterHashes(const SortFilterState& state) {
  FilterHashes h;
  h.fandomActive = state.fandom[0] != '\0';
  h.fandomHash = h.fandomActive ? fnv1a(state.fandom) : 0;
  h.relationshipActive = state.relationship[0] != '\0';
  h.relationshipHash = h.relationshipActive ? fnv1a(state.relationship) : 0;
  h.relationshipNoneOnly = state.relationshipNoneOnly;
  return h;
}

class Ao3FilterPanel {
 public:
  enum class LoopOutcome {
    NONE,            // Panel is closed; input not consumed
    HANDLED,         // Input consumed by panel or picker
    FILTER_CHANGED,  // User confirmed a new fandom/relationship filter
    SORT_CHANGED     // User confirmed a new sort mode or direction
  };

  Ao3FilterPanel(Activity& hostActivity, GfxRenderer& renderer, MappedInputManager& mappedInput,
                 Ao3LibraryMode mode)
      : hostActivity_(hostActivity),
        renderer_(renderer),
        mappedInput_(mappedInput),
        uiHost_(renderer),
        mode_(mode),
        indexPath_(mode == Ao3LibraryMode::BOOKMARKS ? Ao3Paths::BOOKMARKS_INDEX
                                                     : Ao3Paths::MAIN_INDEX),
        statePath_(mode == Ao3LibraryMode::BOOKMARKS ? Ao3Paths::BOOKMARKS_SORT_STATE
                                                     : Ao3Paths::MAIN_SORT_STATE) {}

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
    return state_ == State::FANDOM_PICKER || state_ == State::RELATIONSHIP_PICKER;
  }

  // Active filter inspection (used by library header & empty-state text)
  const char* activeFandom() const { return activeState_.fandom; }
  bool hasActiveFilter() const { return activeState_.fandom[0] != '\0'; }

  // Filtering & sorting helpers for Ao3LibraryActivity::viewEntries
  FilterHashes prepareForRebuild();
  bool passesFilter(const ViewEntry& v, const FilterHashes& h) const;
  void sortEntries(std::vector<ViewEntry>& entries) const;

  // Input & rendering
  LoopOutcome loop();
  void renderOverlay();
  void renderPicker();

 private:
  enum class State {
    CLOSED,
    OVERLAY,
    FANDOM_PICKER,
    RELATIONSHIP_PICKER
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

  std::vector<uint32_t> allowedHashes_;
  int overlayRowIndex_ = 0;  // 0=Fandom, 1=Relationship, 2=Sort By, 3=Order, 4=Confirm

  // Pickers support
  std::vector<std::string> pickerItems_;
  bool pickerHasNone_ = false;
  freeink::ui::ListNav pickerNav_;
  std::vector<freeink::ui::ListItem> pickerRowItems_;
  static constexpr freeink::ui::ActionId ACTION_PICKER_ROW = 1;

  void buildAllowedHashes(const std::string& scanPath, int maxDepth);
  void buildFandomList(std::vector<std::string>& out) const;
  void buildRelationshipList(const char* fandom, std::vector<std::string>& out,
                             bool& hasNoneEntries) const;

  void launchPicker(State newState, int targetSelectedIndex);
  void buildPickerScreen(UiAppHost::UiScreen& screen);
  void confirmPickerSelection(int selectedIndex);
  static void pickerScreenTrampoline(UiAppHost::UiScreen& screen, void* user);
  static void onPickerRowActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
};