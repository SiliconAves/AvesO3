#include "Ao3FilterPanel.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <I18n.h>
#include <algorithm>
#include <cstring>
#include <functional>

#include <LibraryText.h>

#include "../../Ao3SavedSearchStore.h"
#include "../../Ao3TagMergeStore.h"
#include "../../components/UITheme.h"
#include "../../components/icons/Ao3searchBarIcons.h"
#include "../../components/icons/search24.h"
#include "../../fontIds.h"

constexpr Ao3FilterPanel::PanelRow Ao3FilterPanel::kRows[Ao3FilterPanel::kRowCount];

void Ao3FilterPanel::configure(FilterMode mode, const std::string& ao3Folder) {
  filterMode_ = mode;
  ao3Folder_ = ao3Folder;
  allowedHashes_.clear();
  if (filterMode_ != FilterMode::FOLDER_TREE) {
    folderTreeFandom_.clear();
    folderTreeRelationship_.clear();
  }
}

void Ao3FilterPanel::open() {
  state_ = State::OVERLAY;
  pendingState_ = activeState_;
  pendingSavedSearches_ = activeSavedSearches_;
  overlayRowIndex_ = kRowFandom;
  barFocus_ = BarFocus::None;
  chipIndex_ = pendingState_.searchIn % kChipCount;
  skipNextConfirmRelease_ = false;
  isSearchSaved_ = (pendingState_.query[0] != '\0') &&
                   Ao3SavedSearchStore::contains(pendingState_.query, pendingState_.searchIn);
}

void Ao3FilterPanel::onBar() {
  overlayRowIndex_ = kRowSearch;
  chipIndex_ = pendingState_.searchIn % kChipCount;
  if (isMultiSearchPending()) {
    barFocus_ = BarFocus::Clear;
  } else {
    barFocus_ = (pendingState_.query[0] != '\0') ? BarFocus::Clear : BarFocus::Chips;
  }
}

void Ao3FilterPanel::onChip(int scope) {
  chipIndex_ = static_cast<uint8_t>(scope % kChipCount);
}

void Ao3FilterPanel::onSave() {
  if (isMultiSearchPending() || pendingState_.query[0] == '\0') return;
  isSearchSaved_ = Ao3SavedSearchStore::toggle(pendingState_.query, pendingState_.searchIn);
  pendingSavedSearches_.clear();
  if (isSearchSaved_) {
    SavedSearchEntry cur;
    strncpy(cur.query, pendingState_.query, sizeof(cur.query) - 1);
    cur.query[sizeof(cur.query) - 1] = '\0';
    cur.scope = pendingState_.searchIn % kChipCount;
    pendingSavedSearches_.push_back(cur);
  }
}

void Ao3FilterPanel::onClear() {
  pendingState_.query[0] = '\0';
  pendingState_.searchIn = 0;
  pendingSavedSearches_.clear();
  chipIndex_ = 0;
  isSearchSaved_ = false;
  overlayRowIndex_ = kRowSearch;
  barFocus_ = BarFocus::None;
}

void Ao3FilterPanel::applySearchInput(const std::string& text, int scope) {
  pendingSavedSearches_.clear();
  if (library::fold(text).empty()) {
    pendingState_.query[0] = '\0';
    pendingState_.searchIn = 0;
    isSearchSaved_ = false;
    return;
  }
  strncpy(pendingState_.query, text.c_str(), sizeof(pendingState_.query) - 1);
  pendingState_.query[sizeof(pendingState_.query) - 1] = '\0';
  pendingState_.searchIn = static_cast<uint8_t>(scope % kChipCount);
  isSearchSaved_ = Ao3SavedSearchStore::contains(pendingState_.query, pendingState_.searchIn);
  if (isSearchSaved_) {
    SavedSearchEntry cur;
    strncpy(cur.query, pendingState_.query, sizeof(cur.query) - 1);
    cur.query[sizeof(cur.query) - 1] = '\0';
    cur.scope = pendingState_.searchIn;
    pendingSavedSearches_.push_back(cur);
  }
}

void Ao3FilterPanel::focusBar() {
  overlayRowIndex_ = kRowSearch;
  barFocus_ = BarFocus::None;
  chipIndex_ = pendingState_.searchIn % kChipCount;
  skipNextConfirmRelease_ = mappedInput_.isPressed(MappedInputManager::Button::Confirm);
}

bool Ao3FilterPanel::isRowDisabled(int row) const {
  if (row == kRowRelationship) return pendingState_.fandom[0] == '\0';
  if (row == kRowSavedSearches) return Ao3SavedSearchStore::entries().empty();
  return false;
}

int Ao3FilterPanel::nextSelectableRow(int current, int delta) const {
  int next = current;
  for (int i = 0; i < kRowCount; ++i) {
    next = (next + kRowCount + delta) % kRowCount;
    if (!isRowDisabled(next)) return next;
  }
  return current;
}

void Ao3FilterPanel::resetFilter() {
  memset(activeState_.fandom, 0, sizeof(activeState_.fandom));
  memset(activeState_.relationship, 0, sizeof(activeState_.relationship));
  activeState_.relationshipNoneOnly = false;
  memset(activeState_.query, 0, sizeof(activeState_.query));
  activeState_.searchIn = 0;
  activeState_.explicitFilter = 0;
  activeState_.statusMask = 0x07;
  activeState_.showFinished = true;
  activeSavedSearches_.clear();
  pendingSavedSearches_.clear();
  folderTreeFandom_.clear();
  folderTreeRelationship_.clear();
  allowedHashes_.clear();
  saveState();
}

void Ao3FilterPanel::freeMemory() {
  allowedHashes_.clear();
  allowedHashes_.shrink_to_fit();
  pickerItems_.clear();
  pickerItems_.shrink_to_fit();
  pendingSavedSearches_.clear();
  pendingSavedSearches_.shrink_to_fit();
  activeSavedSearches_.clear();
  activeSavedSearches_.shrink_to_fit();
}

// ---------------------------------------------------------------------------
//  Sort & Filter State Persistence
// ---------------------------------------------------------------------------

void Ao3FilterPanel::loadState() {
  memset(activeState_.fandom, 0, 32);
  memset(activeState_.relationship, 0, 32);
  activeState_.relationshipNoneOnly = false;
  memset(activeState_.query, 0, sizeof(activeState_.query));
  activeState_.searchIn = 0;
  activeState_.explicitFilter = 0;
  activeState_.statusMask = 0x07;
  activeState_.showFinished = true;
  // Bookmarks default to newest-bookmarked first; the regular library stays alphabetical.
  const bool bookmarks = (mode_ == Ao3LibraryMode::BOOKMARKS);
  activeState_.sortMode = bookmarks ? SortMode::DATE_ADDED : SortMode::ALPHABETIC;
  activeState_.ascending = !bookmarks;

  const char* path = statePath_;
  if (!Storage.exists(path)) return;

  String json = Storage.readFile(path);
  if (json.isEmpty()) return;

  JsonDocument doc;
  if (deserializeJson(doc, json)) return;

  strncpy(activeState_.fandom, doc["fandom"] | "", 31);
  strncpy(activeState_.relationship, doc["relationship"] | "", 31);
  activeState_.relationshipNoneOnly = doc["relationshipNoneOnly"] | false;
  activeState_.explicitFilter = doc["explicitFilter"] | 0;
  if (activeState_.explicitFilter > 2) activeState_.explicitFilter = 0;
  const uint8_t savedStatus = doc["statusMask"] | 0x07;
  activeState_.statusMask = (savedStatus & 0x07) ? (savedStatus & 0x07) : 0x07;
  activeState_.showFinished = doc["showFinished"] | true;
  activeState_.sortMode = static_cast<SortMode>(doc["sortMode"] | 0);
  activeState_.ascending = doc["ascending"] | true;

  if (activeState_.sortMode > SortMode::AUTHOR) {
    activeState_.sortMode = SortMode::ALPHABETIC;
  }

  if (activeState_.fandom[0] == '\0') {
    memset(activeState_.relationship, 0, 32);
    activeState_.relationshipNoneOnly = false;
  }

  uint8_t persistedFm = doc["filterMode"] | 0;
  if (activeState_.fandom[0] != '\0' && persistedFm != static_cast<uint8_t>(filterMode_)) {
    memset(activeState_.fandom, 0, 32);
    memset(activeState_.relationship, 0, 32);
    activeState_.relationshipNoneOnly = false;
  }

  if (filterMode_ == FilterMode::FOLDER_TREE && ao3Folder_.empty()) {
    memset(activeState_.fandom, 0, 32);
    memset(activeState_.relationship, 0, 32);
    activeState_.relationshipNoneOnly = false;
  }
  if (filterMode_ == FilterMode::FOLDER_TREE) {
    folderTreeFandom_ = doc["folderTreeFandom"] | std::string(activeState_.fandom);
    folderTreeRelationship_ = doc["folderTreeRelationship"] | std::string(activeState_.relationship);
  }
}

void Ao3FilterPanel::saveState() const {
  JsonDocument doc;
  doc["fandom"] = activeState_.fandom;
  doc["relationship"] = activeState_.relationship;
  doc["relationshipNoneOnly"] = activeState_.relationshipNoneOnly;
  doc["explicitFilter"] = activeState_.explicitFilter;
  doc["statusMask"] = activeState_.statusMask;
  doc["showFinished"] = activeState_.showFinished;
  doc["sortMode"] = static_cast<uint8_t>(activeState_.sortMode);
  doc["ascending"] = activeState_.ascending;
  doc["filterMode"] = static_cast<uint8_t>(filterMode_);
  if (filterMode_ == FilterMode::FOLDER_TREE) {
    doc["folderTreeFandom"] = folderTreeFandom_;
    doc["folderTreeRelationship"] = folderTreeRelationship_;
  }

  String json;
  serializeJson(doc, json);
  Storage.writeFile(statePath_, json);
}

// ---------------------------------------------------------------------------
//  Filtering & Sorting
// ---------------------------------------------------------------------------

void Ao3FilterPanel::buildAllowedHashes(const std::string& scanPath, int maxDepth) {
  allowedHashes_.clear();

  std::function<void(const std::string&, int)> scanRecursive = [&](const std::string& dirPath,
                                                                   int currentDepth) {
    HalFile dir = Storage.open(dirPath.c_str());
    if (!dir || !dir.isDirectory()) {
      if (dir) dir.close();
      return;
    }

    char name[256];
    HalFile file;
    while (file = dir.openNextFile()) {
      file.getName(name, sizeof(name));
      std::string nameStr(name);
      if (file.isDirectory() && name[0] != '.' && nameStr != "System Volume Information") {
        std::string subPath = dirPath;
        if (subPath.back() != '/') subPath += "/";
        subPath += nameStr;
        scanRecursive(subPath, currentDepth + 1);
      } else if (!file.isDirectory() && currentDepth >= maxDepth) {
        size_t dotPos = nameStr.find_last_of('.');
        if (dotPos != std::string::npos) {
          std::string ext = nameStr.substr(dotPos + 1);
          std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
          if (ext == "epub") {
            std::string fullPath = dirPath;
            if (fullPath.back() != '/') fullPath += "/";
            fullPath += nameStr;
            uint32_t h = static_cast<uint32_t>(std::hash<std::string>{}(fullPath));
            allowedHashes_.push_back(h);
          }
        }
      }
      file.close();
      yield();
    }
    dir.close();
  };

  scanRecursive(scanPath, 0);
  std::sort(allowedHashes_.begin(), allowedHashes_.end());
}

void Ao3FilterPanel::buildSearchFilters(std::vector<SearchFilter>& out) const {
  out.clear();
  if (!activeSavedSearches_.empty()) {
    out.reserve(activeSavedSearches_.size());
    for (const auto& entry : activeSavedSearches_) {
      SearchFilter sf = SearchFilter::from(entry.query, entry.scope);
      if (sf.active()) {
        out.push_back(std::move(sf));
      }
    }
  } else if (activeState_.query[0] != '\0') {
    SearchFilter sf = SearchFilter::from(activeState_.query, activeState_.searchIn);
    if (sf.active()) {
      out.push_back(std::move(sf));
    }
  }
}

FilterHashes Ao3FilterPanel::prepareForRebuild() {
  if (filterMode_ == FilterMode::FOLDER_TREE && allowedHashes_.empty() && !ao3Folder_.empty()) {
    if (activeState_.fandom[0] != '\0') {
      std::string scanPath = ao3Folder_;
      if (scanPath.back() != '/') scanPath += "/";
      scanPath += folderTreeFandom_;
      if (activeState_.relationship[0] != '\0') {
        scanPath += "/";
        scanPath += folderTreeRelationship_;
        buildAllowedHashes(scanPath, 0);
      } else {
        buildAllowedHashes(scanPath, 1);
      }
    } else {
      buildAllowedHashes(ao3Folder_, 2);
    }
  }
  return computeFilterHashes(activeState_);
}

bool Ao3FilterPanel::passesFilter(const ViewEntry& v, const FilterHashes& h) const {
  if (filterMode_ == FilterMode::FOLDER_TREE) {
    if (!std::binary_search(allowedHashes_.begin(), allowedHashes_.end(), v.cacheHash)) {
      return false;
    }
  } else if (h.fandomActive) {
    if (Ao3TagMergeStore::resolveFandom(v.fandomHash) != h.fandomHash) return false;
    if (h.relationshipNoneOnly) {
      if (v.rel1Hash != 0 || v.rel2Hash != 0) return false;
    } else if (h.relationshipActive) {
      if (Ao3TagMergeStore::resolveRelationship(v.rel1Hash) != h.relationshipHash &&
          Ao3TagMergeStore::resolveRelationship(v.rel2Hash) != h.relationshipHash) {
        return false;
      }
    }
  }

  if (h.explicitFilter == 1) {
    if (!(v.flags & AO3_FLAG_EXPLICIT)) return false;
  } else if (h.explicitFilter == 2) {
    if (v.flags & AO3_FLAG_EXPLICIT) return false;
  }

  if (h.statusMask != 0x07 && (v.flags & AO3_FLAG_HAS_META)) {
    const uint8_t entryBit = (v.flags & AO3_FLAG_ONESHOT)
                                 ? 0x04
                                 : ((v.flags & AO3_FLAG_COMPLETED) ? 0x01 : 0x02);
    if (!(h.statusMask & entryBit)) return false;
  }

  if (!h.showFinished && (v.flags & 0x02)) {
    return false;
  }

  return true;
}

void Ao3FilterPanel::sortEntries(std::vector<ViewEntry>& entries) const {
  switch (activeState_.sortMode) {
    case SortMode::ALPHABETIC:
      std::sort(entries.begin(), entries.end(), [&](const ViewEntry& a, const ViewEntry& b) {
        int cmp = strncasecmp(a.title, b.title, 12);
        return activeState_.ascending ? cmp < 0 : cmp > 0;
      });
      break;

    case SortMode::WORD_COUNT:
      std::sort(entries.begin(), entries.end(), [&](const ViewEntry& a, const ViewEntry& b) {
        if (a.wordCount != b.wordCount) {
          return activeState_.ascending ? a.wordCount < b.wordCount : a.wordCount > b.wordCount;
        }
        return strncmp(a.title, b.title, 12) < 0;
      });
      break;

    case SortMode::DATE_ADDED:
      std::sort(entries.begin(), entries.end(), [&](const ViewEntry& a, const ViewEntry& b) {
        if (a.addedSequence != b.addedSequence) {
          return activeState_.ascending ? a.addedSequence < b.addedSequence
                                        : a.addedSequence > b.addedSequence;
        }
        return strncmp(a.title, b.title, 12) < 0;
      });
      break;

    case SortMode::SERIES:
      std::sort(entries.begin(), entries.end(), [&](const ViewEntry& a, const ViewEntry& b) {
        bool aHas = a.seriesHash != 0;
        bool bHas = b.seriesHash != 0;
        if (aHas != bHas) return aHas > bHas;  // no-series goes last

        if (a.seriesHash != b.seriesHash) {
          return activeState_.ascending ? a.seriesHash < b.seriesHash : a.seriesHash > b.seriesHash;
        }

        if (a.seriesPart != b.seriesPart) {
          return a.seriesPart < b.seriesPart;  // always ascending seriesPart
        }

        return strncmp(a.title, b.title, 12) < 0;
      });
      break;

    case SortMode::AUTHOR:
      std::sort(entries.begin(), entries.end(), [&](const ViewEntry& a, const ViewEntry& b) {
        int cmp = strncmp(a.authorKey, b.authorKey, 8);
        if (cmp != 0) {
          return activeState_.ascending ? cmp < 0 : cmp > 0;
        }
        return strncmp(a.title, b.title, 12) < 0;
      });
      break;
  }
}

// ---------------------------------------------------------------------------
//  Input Loop
// ---------------------------------------------------------------------------

Ao3FilterPanel::LoopOutcome Ao3FilterPanel::loop() {
  if (state_ == State::CLOSED) return LoopOutcome::NONE;

  // --- STATE: OVERLAY ---
  if (state_ == State::OVERLAY) {
    if (skipNextConfirmRelease_) {
      if (mappedInput_.wasReleased(MappedInputManager::Button::Confirm)) {
        skipNextConfirmRelease_ = false;
        return LoopOutcome::HANDLED;
      }
      if (!mappedInput_.isPressed(MappedInputManager::Button::Confirm)) {
        skipNextConfirmRelease_ = false;
      }
    }

    if (mappedInput_.wasReleased(MappedInputManager::Button::Back)) {
      if (overlayRowIndex_ == kRowSearch && barFocus_ != BarFocus::None) {
        barFocus_ = BarFocus::None;
      } else {
        state_ = State::CLOSED;
      }
      hostActivity_.requestUpdate(true);
      return LoopOutcome::HANDLED;
    }

    if (mappedInput_.wasReleased(MappedInputManager::Button::Down)) {
      barFocus_ = BarFocus::None;
      if (mappedInput_.getHeldTime() >= 500) {
        overlayRowIndex_ = kRowConfirm;
      } else {
        overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, +1);
      }
      hostActivity_.requestUpdate(true);
      return LoopOutcome::HANDLED;
    }

    if (mappedInput_.wasReleased(MappedInputManager::Button::Up)) {
      barFocus_ = BarFocus::None;
      if (mappedInput_.getHeldTime() >= 500) {
        overlayRowIndex_ = kRowConfirm;
      } else {
        overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, -1);
      }
      hostActivity_.requestUpdate(true);
      return LoopOutcome::HANDLED;
    }

    if (mappedInput_.wasReleased(MappedInputManager::Button::Right)) {
      if (overlayRowIndex_ == kRowSearch && barFocus_ == BarFocus::Chips) {
        chipIndex_ = static_cast<uint8_t>((chipIndex_ + 1) % kChipCount);
      } else if (overlayRowIndex_ == kRowSearch && barFocus_ != BarFocus::None) {
        if (isMultiSearchPending()) {
          barFocus_ = BarFocus::Clear;
        } else {
          if (barFocus_ == BarFocus::Query) barFocus_ = BarFocus::Save;
          else if (barFocus_ == BarFocus::Save) barFocus_ = BarFocus::Clear;
          else barFocus_ = BarFocus::Query;
        }
      } else if (mappedInput_.getHeldTime() >= 500) {
        overlayRowIndex_ = kRowConfirm;
      } else {
        overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, +1);
      }
      hostActivity_.requestUpdate(true);
      return LoopOutcome::HANDLED;
    }

    if (mappedInput_.wasReleased(MappedInputManager::Button::Left)) {
      if (overlayRowIndex_ == kRowSearch && barFocus_ == BarFocus::Chips) {
        chipIndex_ = static_cast<uint8_t>((chipIndex_ + kChipCount - 1) % kChipCount);
      } else if (overlayRowIndex_ == kRowSearch && barFocus_ != BarFocus::None) {
        if (isMultiSearchPending()) {
          barFocus_ = BarFocus::Clear;
        } else {
          if (barFocus_ == BarFocus::Query) barFocus_ = BarFocus::Clear;
          else if (barFocus_ == BarFocus::Clear) barFocus_ = BarFocus::Save;
          else barFocus_ = BarFocus::Query;
        }
      } else if (mappedInput_.getHeldTime() >= 500) {
        overlayRowIndex_ = kRowConfirm;
      } else {
        overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, -1);
      }
      hostActivity_.requestUpdate(true);
      return LoopOutcome::HANDLED;
    }

    bool executeFilterAction = mappedInput_.wasReleased(MappedInputManager::Button::Confirm);
    int tx = 0, ty = 0;

    if (mappedInput_.wasScreenTapped(tx, ty)) {
      if (ty < kOverlayTopY || ty > kOverlayTopY + overlayHeight()) {
        barFocus_ = BarFocus::None;
        state_ = State::CLOSED;
        hostActivity_.requestUpdate(true);
        return LoopOutcome::HANDLED;
      }
      const int hitRow = rowAt(ty);
      if (hitRow == kRowSearch) {
        if (hasPendingSearch()) {
          overlayRowIndex_ = kRowSearch;
          const BarFocus zone = barZoneAt(tx, renderer_.getScreenWidth());
          if (zone == BarFocus::Clear) {
            onClear();
          } else if (!isMultiSearchPending()) {
            if (zone == BarFocus::Save) {
              onSave();
            } else {
              chipIndex_ = pendingState_.searchIn % kChipCount;
              return LoopOutcome::OPEN_KEYBOARD;
            }
          }
        } else if (overlayRowIndex_ == kRowSearch && barFocus_ == BarFocus::Chips) {
          const int hitChip = chipAt(tx, renderer_.getScreenWidth());
          if (hitChip >= 0) {
            onChip(hitChip);
            return LoopOutcome::OPEN_KEYBOARD;
          }
        } else {
          onBar();
        }
        hostActivity_.requestUpdate(true);
        return LoopOutcome::HANDLED;
      }
      if (hitRow >= 0 && !isRowDisabled(hitRow)) {
        barFocus_ = BarFocus::None;
        overlayRowIndex_ = hitRow;
        if (hitRow == kRowConfirm) {
          // Force a synchronous render pass so the user sees the button invert
          hostActivity_.render(RenderLock(hostActivity_));
        }
        executeFilterAction = true;
      }
    }

    if (executeFilterAction) {
      if (overlayRowIndex_ == kRowSearch) {
        if (isMultiSearchPending()) {
          if (barFocus_ == BarFocus::Clear) {
            onClear();
          } else {
            onBar();
          }
        } else if (barFocus_ == BarFocus::Chips) {
          onChip(chipIndex_);
          return LoopOutcome::OPEN_KEYBOARD;
        } else if (barFocus_ == BarFocus::Query) {
          chipIndex_ = pendingState_.searchIn % kChipCount;
          return LoopOutcome::OPEN_KEYBOARD;
        } else if (barFocus_ == BarFocus::Save) {
          onSave();
        } else if (barFocus_ == BarFocus::Clear) {
          onClear();
        } else {
          onBar();
        }
      } else if (overlayRowIndex_ == kRowFandom) {
        // Fandom row: cycle if <= 4 fandoms, open full picker if > 4
        pickerItems_.clear();
        pickerItems_.push_back("Any");
        {
          std::vector<std::string> fandoms;
          buildFandomList(fandoms);
          pickerItems_.reserve(fandoms.size() + 1);
          for (auto& f : fandoms) pickerItems_.push_back(std::move(f));
        }
        if (pickerItems_.size() <= 5) {
          size_t currentIdx = 0;
          for (size_t i = 0; i < pickerItems_.size(); i++) {
            if (filterMode_ == FilterMode::FOLDER_TREE
                    ? folderTreeFandom_ == pickerItems_[i]
                    : strcmp(pendingState_.fandom, pickerItems_[i].c_str()) == 0) {
              currentIdx = i;
              break;
            }
          }
          currentIdx = (currentIdx + 1) % pickerItems_.size();
          if (currentIdx == 0) {
            pendingState_.fandom[0] = '\0';
            pendingState_.relationship[0] = '\0';
            pendingState_.relationshipNoneOnly = false;
            if (filterMode_ == FilterMode::FOLDER_TREE) {
              folderTreeFandom_.clear();
              folderTreeRelationship_.clear();
            }
          } else {
            strncpy(pendingState_.fandom, pickerItems_[currentIdx].c_str(), 31);
            pendingState_.fandom[31] = '\0';
            pendingState_.relationship[0] = '\0';
            pendingState_.relationshipNoneOnly = false;
            if (filterMode_ == FilterMode::FOLDER_TREE) {
              folderTreeFandom_ = pickerItems_[currentIdx];
              folderTreeRelationship_.clear();
            }
          }
        } else {
          int targetIdx = 0;
          for (size_t i = 0; i < pickerItems_.size(); i++) {
            if (filterMode_ == FilterMode::FOLDER_TREE
                    ? folderTreeFandom_ == pickerItems_[i]
                    : strcmp(pendingState_.fandom, pickerItems_[i].c_str()) == 0) {
              targetIdx = i;
              break;
            }
          }
          launchPicker(State::FANDOM_PICKER, targetIdx);
        }
      } else if (overlayRowIndex_ == kRowRelationship) {
        // Relationship row: always opens a list picker if fandom is active
        if (pendingState_.fandom[0] != '\0') {
          state_ = State::RELATIONSHIP_PICKER;
          pickerItems_.clear();
          pickerItems_.push_back("Any");
          {
            std::vector<std::string> rels;
            buildRelationshipList(
                (filterMode_ == FilterMode::FOLDER_TREE ? folderTreeFandom_.c_str()
                                                       : pendingState_.fandom),
                rels, pickerHasNone_);
            if (pickerHasNone_) pickerItems_.push_back("None");
            pickerItems_.reserve(pickerItems_.size() + rels.size());
            for (auto& r : rels) pickerItems_.push_back(std::move(r));
          }
          int targetIdx = 0;
          if (pendingState_.relationshipNoneOnly) {
            if (pickerHasNone_) targetIdx = 1;
          } else if (pendingState_.relationship[0] != '\0') {
            for (size_t i = 0; i < pickerItems_.size(); i++) {
              if (filterMode_ == FilterMode::FOLDER_TREE
                      ? folderTreeRelationship_ == pickerItems_[i]
                      : strcmp(pendingState_.relationship, pickerItems_[i].c_str()) == 0) {
                targetIdx = i;
                break;
              }
            }
          }
          launchPicker(State::RELATIONSHIP_PICKER, targetIdx);
        }
      } else if (overlayRowIndex_ == kRowRatingStatus) {
        launchRatingStatusPicker();
      } else if (overlayRowIndex_ == kRowSavedSearches) {
        launchSavedSearchPicker();
      } else if (overlayRowIndex_ == kRowSortBy) {
        // Sort by cycle: Title -> Author -> Word Count -> Date Added -> Series -> Title
        switch (pendingState_.sortMode) {
          case SortMode::ALPHABETIC: pendingState_.sortMode = SortMode::AUTHOR; break;
          case SortMode::AUTHOR: pendingState_.sortMode = SortMode::WORD_COUNT; break;
          case SortMode::WORD_COUNT: pendingState_.sortMode = SortMode::DATE_ADDED; break;
          case SortMode::DATE_ADDED: pendingState_.sortMode = SortMode::SERIES; break;
          case SortMode::SERIES: pendingState_.sortMode = SortMode::ALPHABETIC; break;
        }
      } else if (overlayRowIndex_ == kRowOrder) {
        // Order cycle
        pendingState_.ascending = !pendingState_.ascending;
      } else if (overlayRowIndex_ == kRowConfirm) {
        // Confirm Button pressed
        SortFilterState previous = activeState_;
        std::vector<SavedSearchEntry> previousSavedSearches = activeSavedSearches_;
        activeState_ = pendingState_;
        activeSavedSearches_ = pendingSavedSearches_;
        state_ = State::CLOSED;
        saveState();

        if ((activeState_.statusMask & 0x07) == 0) {
          activeState_.statusMask = 0x07;
        }
        const uint8_t prevStatus = (previous.statusMask & 0x07) ? (previous.statusMask & 0x07) : 0x07;
        const bool ratingStatusChanged =
            previous.explicitFilter != activeState_.explicitFilter ||
            prevStatus != activeState_.statusMask ||
            previous.showFinished != activeState_.showFinished;

        const bool fandomChanged =
            strcmp(previous.fandom, activeState_.fandom) != 0 ||
            strcmp(previous.relationship, activeState_.relationship) != 0 ||
            previous.relationshipNoneOnly != activeState_.relationshipNoneOnly;

        auto savedSearchesEqual = [](const std::vector<SavedSearchEntry>& a,
                                     const std::vector<SavedSearchEntry>& b) {
          if (a.size() != b.size()) return false;
          for (size_t i = 0; i < a.size(); ++i) {
            if (a[i].scope != b[i].scope || strcmp(a[i].query, b[i].query) != 0) return false;
          }
          return true;
        };

        const bool searchChanged =
            strcmp(previous.query, activeState_.query) != 0 ||
            (activeState_.query[0] != '\0' && previous.searchIn != activeState_.searchIn) ||
            !savedSearchesEqual(previousSavedSearches, activeSavedSearches_);

        const bool sortChanged =
            previous.sortMode != activeState_.sortMode ||
            previous.ascending != activeState_.ascending;

        if (filterMode_ == FilterMode::FOLDER_TREE && fandomChanged) {
          allowedHashes_.clear();
          if (activeState_.fandom[0] != '\0') {
            std::string scanPath = ao3Folder_;
            if (scanPath.back() != '/') scanPath += "/";
            scanPath += folderTreeFandom_;
            if (activeState_.relationship[0] != '\0') {
              scanPath += "/";
              scanPath += folderTreeRelationship_;
              buildAllowedHashes(scanPath, 0);
            } else {
              buildAllowedHashes(scanPath, 1);
            }
          } else {
            if (!ao3Folder_.empty()) buildAllowedHashes(ao3Folder_, 2);
          }
        }

        if (fandomChanged || ratingStatusChanged || searchChanged) return LoopOutcome::FILTER_CHANGED;
        if (sortChanged) return LoopOutcome::SORT_CHANGED;
        hostActivity_.requestUpdate(true);
        return LoopOutcome::HANDLED;
      }
      hostActivity_.requestUpdate(true);
      return LoopOutcome::HANDLED;
    }

    return LoopOutcome::HANDLED;
  }

  // --- STATE: PICKERS ---
  // 1. Route touch tap via FreeInkApp
  const auto route = uiHost_.routeTouch(mappedInput_);
  if (route.routed && uiHost_.app.invalidated()) {
    hostActivity_.requestUpdate(true);
  }
  if (route) {
    return LoopOutcome::HANDLED;  // Handled and dispatched to onPickerRowActionTrampoline
  }

  // 2. Touch swipe gestures scroll the list without changing selection
  const auto swipe = mappedInput_.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    bool moved = false;
    {
      RenderLock lock(hostActivity_);
      const int delta = (swipe == MappedInputManager::SwipeDir::Up) ? pickerNav_.pageRows()
                                                                    : -pickerNav_.pageRows();
      moved = pickerNav_.scrollBy(delta, pickerItems_.size());
    }
    if (moved) hostActivity_.requestUpdate(true);
    return LoopOutcome::HANDLED;
  }

  // 3. Back button (also triggered by touch left-to-right edge swipe gesture)
  if (mappedInput_.wasReleased(MappedInputManager::Button::Back)) {
    closePicker();
    return LoopOutcome::HANDLED;
  }

  // 4. Physical button navigation using ButtonNavigator and ListNav
  const int total = static_cast<int>(pickerItems_.size());
  if (total > 0) {
    buttonNavigator_.onNextPress([this, total] {
      pickerNav_.selected = ButtonNavigator::nextIndex(pickerNav_.selected, total);
      pickerNav_.follow(total);
      hostActivity_.requestUpdate(true);
    });
    buttonNavigator_.onPreviousPress([this, total] {
      pickerNav_.selected = ButtonNavigator::previousIndex(pickerNav_.selected, total);
      pickerNav_.follow(total);
      hostActivity_.requestUpdate(true);
    });
    buttonNavigator_.onFrontNextContinuous([this, total] {
      pickerNav_.selected = (pickerNav_.selected + 2) % total;
      pickerNav_.follow(total);
      hostActivity_.requestUpdate(true);
    });
    buttonNavigator_.onFrontPreviousContinuous([this, total] {
      pickerNav_.selected = (pickerNav_.selected + total - 2) % total;
      pickerNav_.follow(total);
      hostActivity_.requestUpdate(true);
    });
    buttonNavigator_.onSideNextContinuous([this, total] {
      pickerNav_.selected =
          ButtonNavigator::nextPageIndex(pickerNav_.selected, total, pickerNav_.pageRows());
      pickerNav_.follow(total);
      hostActivity_.requestUpdate(true);
    });
    buttonNavigator_.onSidePreviousContinuous([this, total] {
      pickerNav_.selected =
          ButtonNavigator::previousPageIndex(pickerNav_.selected, total, pickerNav_.pageRows());
      pickerNav_.follow(total);
      hostActivity_.requestUpdate(true);
    });
  }

  // 5. Hardware Confirm button
  if (mappedInput_.wasReleased(MappedInputManager::Button::Confirm)) {
    confirmPickerSelection(pickerNav_.selected);
    return LoopOutcome::HANDLED;
  }

  return LoopOutcome::HANDLED;
}

// ---------------------------------------------------------------------------
//  Rendering
// ---------------------------------------------------------------------------

void Ao3FilterPanel::renderOverlay() {
  const int screenWidth = renderer_.getScreenWidth();
  const int overlayH = overlayHeight();
  const int startY = kOverlayTopY;

  // Background white filled rectangle
  renderer_.fillRoundedRect(0, startY, screenWidth, overlayH, 0, White);
  // Top black edge
  renderer_.fillRect(0, startY, screenWidth, 1, Black);
  // Bottom edge has a 6-pixel-thick black line
  for (int i = 0; i < 6; i++) {
    renderer_.drawLine(0, startY + overlayH - 6 + i, screenWidth - 1,
                       startY + overlayH - 6 + i);
  }

  // Margins
  const int margin = kBarMargin;

  // Search bar (40px tall: idle, highlighted, or chips mode)
  {
    const int barX = margin;
    const int barY = startY + kRows[kRowSearch].y;
    const int barW = screenWidth - (2 * margin);
    const int barH = kRows[kRowSearch].h;
    const bool searchSelected = (overlayRowIndex_ == kRowSearch);
    const bool barLocked = (searchSelected && barFocus_ != BarFocus::None);
    const bool inChipsMode = (searchSelected && barFocus_ == BarFocus::Chips);

    if (searchSelected) {
      renderer_.fillRoundedRect(barX, barY, barW, barH, 8, LightGray);
    }
    renderer_.drawRoundedRect(barX, barY, barW, barH, 1, 8, true);

    if (barLocked) {
      // Non-interactive chevrons in the left/right margins using SMALL_FONT_ID
      const char* leftChev = "\xC2\xAB";   // «
      const char* rightChev = "\xC2\xBB";  // »
      const int chevY = barY + (barH - renderer_.getLineHeight(SMALL_FONT_ID)) / 2;
      const int leftX = (barX - renderer_.getTextWidth(SMALL_FONT_ID, leftChev)) / 2;
      const int rightX =
          barX + barW + (margin - renderer_.getTextWidth(SMALL_FONT_ID, rightChev)) / 2;
      renderer_.drawText(SMALL_FONT_ID, leftX, chevY, leftChev, true);
      renderer_.drawText(SMALL_FONT_ID, rightX, chevY, rightChev, true);
    }

    if (inChipsMode) {
      // 4 scope chips: All, Title, Author, Series
      static constexpr const char* kChipLabels[kChipCount] = {"All", "Title", "Author", "Series"};
      const int pillY = barY + 4;
      const int pillH = barH - 8;
      const int textY = pillY + (pillH - renderer_.getLineHeight(UI_10_FONT_ID)) / 2;

      for (int i = 0; i < kChipCount; ++i) {
        int chipX = 0, chipW = 0;
        chipRect(i, screenWidth, chipX, chipW);
        const bool chipSelected = (chipIndex_ == i);
        if (chipSelected) {
          renderer_.fillRoundedRect(chipX, pillY, chipW, pillH, 8, Black);
        }
        const int labelW = renderer_.getTextWidth(UI_10_FONT_ID, kChipLabels[i]);
        const int labelX = chipX + (chipW - labelW) / 2;
        renderer_.drawText(UI_10_FONT_ID, labelX, textY, kChipLabels[i], !chipSelected);
      }
    } else {
      const bool hasQuery = hasPendingSearch();
      const bool multiSearch = isMultiSearchPending();
      const int iconX = barX + 12;
      const int iconY = barY + (barH - kBarIconSize) / 2;
      renderer_.drawIcon(Search24IconBits, iconX, iconY, kBarIconSize);

      const int textX = iconX + kBarIconSize + 8;
      const int textY = barY + (barH - renderer_.getLineHeight(UI_10_FONT_ID)) / 2;

      if (hasQuery) {
        const int saveX = saveIconX(screenWidth);
        const int clearX = clearIconX(screenWidth);
        const int pillY = barY + 4;
        const int pillH = barH - 8;

        const bool queryPill = (!multiSearch && searchSelected && barFocus_ == BarFocus::Query);
        const bool savePill = (!multiSearch && searchSelected && barFocus_ == BarFocus::Save);
        const bool clearPill = (searchSelected && barFocus_ == BarFocus::Clear);

        auto drawBarIcon = [&](const uint8_t* bits, int x, bool blackInk) {
          const int rowBytes = (kBarIconSize + 7) / 8;
          for (int row = 0; row < kBarIconSize; ++row) {
            for (int col = 0; col < kBarIconSize; ++col) {
              const uint8_t byte = bits[row * rowBytes + (col >> 3)];
              if (((byte >> (7 - (col & 7))) & 1) == 0) {
                renderer_.drawPixel(x + col, iconY + row, blackInk);
              }
            }
          }
        };

        if (savePill) {
          renderer_.fillRoundedRect(saveX - 6, pillY, kBarIconSize + 12, pillH, 8, Black);
        }
        if (clearPill) {
          renderer_.fillRoundedRect(clearX - 6, pillY, kBarIconSize + 12, pillH, 8, Black);
        }

        if (!multiSearch) {
          const uint8_t* bookmarkBits =
              isSearchSaved_ ? BookmarkOff24IconBits : Bookmark24IconBits;
          drawBarIcon(bookmarkBits, saveX, !savePill);
        }
        drawBarIcon(X24IconBits, clearX, !clearPill);

        static constexpr const char* kScopePrefixes[kChipCount] = {
            "", "[Title] ", "[Author] ", "[Series] "};
        char combined[160];
        size_t pos = 0;
        combined[0] = '\0';

        auto appendEntry = [&](const char* q, uint8_t scope) {
          if (pos + 1 >= sizeof(combined)) return;
          if (pos > 0 && pos + 2 < sizeof(combined)) {
            combined[pos++] = ',';
            combined[pos++] = ' ';
          }
          const char* prefix = kScopePrefixes[scope % kChipCount];
          const int written =
              snprintf(combined + pos, sizeof(combined) - pos, "%s%s", prefix, q);
          if (written > 0) {
            pos = std::min(sizeof(combined) - 1, pos + static_cast<size_t>(written));
          }
        };

        if (multiSearch) {
          for (const auto& entry : pendingSavedSearches_) {
            appendEntry(entry.query, entry.scope);
          }
        } else {
          appendEntry(pendingState_.query, pendingState_.searchIn);
        }

        const int rightIconX = multiSearch ? clearX : saveX;
        const int maxTextW = std::max(0, (rightIconX - 14) - textX);
        if (maxTextW > 0 && combined[0] != '\0') {
          const std::string displayQuery =
              renderer_.truncatedText(UI_10_FONT_ID, combined, maxTextW);
          if (queryPill) {
            const int queryW = renderer_.getTextWidth(UI_10_FONT_ID, displayQuery.c_str());
            renderer_.fillRoundedRect(textX - 6, pillY, queryW + 12, pillH, 8, Black);
          }
          renderer_.drawText(UI_10_FONT_ID, textX, textY, displayQuery.c_str(), !queryPill);
        }
      } else {
        renderer_.drawText(UI_10_FONT_ID, textX, textY, "Search Title, Author or Series", true);
      }

      if (!searchSelected && !hasQuery) {
        // Checkerboard dither over placeholder icon and text for dimmed grey look
        for (int py = barY + 4; py < barY + barH - 4; py++) {
          for (int px = barX + 10; px < barX + barW - 10; px++) {
            if ((px + py) % 2 == 0) renderer_.drawPixel(px, py, false);
          }
        }
      }
    }
  }

  // Ubuntu 12pt Bold Header "Sort & Filter"
  renderer_.drawText(UI_12_FONT_ID, margin + 12, startY + 74, "Sort & Filter", true,
                     EpdFontFamily::BOLD);

  // Helper to draw pill or label
  auto drawOverlayRow = [&](Row row, const char* label, const char* val,
                            bool disabled = false) {
    const int rowY = startY + kRows[row].y + 6;
    const bool isSelected = (overlayRowIndex_ == row);

    if (isSelected && !disabled) {
      renderer_.fillRoundedRect(margin, rowY - 6, screenWidth - (2 * margin), 34, 6, true, true,
                                true, true, LightGray);
    }

    // Label text — always draw in black; dimming is handled via checkerboard dither below
    renderer_.drawText(UI_10_FONT_ID, margin + 12, rowY, label, true);

    // Value text
    if (isSelected && !disabled) {
      // Draw black pill
      int valW = renderer_.getTextWidth(UI_10_FONT_ID, val);
      int pillW = valW + 24;
      int pillX = screenWidth - margin - pillW;
      renderer_.fillRoundedRect(pillX, rowY - 6, pillW, 34, 6, Black);
      renderer_.drawText(UI_10_FONT_ID, pillX + 12, rowY - 1, val, false);
    } else {
      // Plain right-aligned value text — always draw in black; dimming handled below
      int valW = renderer_.getTextWidth(UI_10_FONT_ID, val);
      renderer_.drawText(UI_10_FONT_ID, screenWidth - margin - valW - 12, rowY, val, true);
    }

    // Apply checkerboard dither over the entire row to create a dimmed/grayed-out effect
    if (disabled) {
      const int lineH = renderer_.getLineHeight(UI_10_FONT_ID);
      for (int py = rowY; py < rowY + lineH; py++) {
        for (int px = margin + 12; px < screenWidth - margin - 12; px++) {
          if ((px + py) % 2 == 0) renderer_.drawPixel(px, py, false);
        }
      }
    }
  };

  auto getTruncatedValue = [](const char* src) -> std::string {
    if (!src || src[0] == '\0') return "Any";
    std::string raw(src);
    if (raw.length() > 27) {
      return raw.substr(0, 25) + "..";
    }
    return raw;
  };

  // Fandom (highlighted by default on open)
  std::string fandomVal = getTruncatedValue(pendingState_.fandom);
  drawOverlayRow(kRowFandom, "Fandom", fandomVal.c_str());

  // Relationship (disabled if fandom is "Any")
  std::string relVal = "Any";
  if (pendingState_.relationshipNoneOnly) {
    relVal = "None";
  } else {
    relVal = getTruncatedValue(pendingState_.relationship);
  }
  drawOverlayRow(kRowRelationship, "Relationship", relVal.c_str(),
                 isRowDisabled(kRowRelationship));

  // Rating & Status
  std::string rsVal;
  const uint8_t statusBits = pendingState_.statusMask & 0x07;
  const bool statusFiltered = (statusBits != 0 && statusBits != 0x07);
  if (pendingState_.explicitFilter == 1) {
    rsVal = statusFiltered ? "Explicit" : "Explicit Only";
  } else if (pendingState_.explicitFilter == 2) {
    rsVal = "No Explicit";
  }
  if (statusFiltered) {
    auto appendPart = [&](const char* part) {
      if (!rsVal.empty()) rsVal += ", ";
      rsVal += part;
    };
    if (statusBits & 0x01) appendPart("Completed");
    if (statusBits & 0x02) appendPart("WIPs");
    if (statusBits & 0x04) appendPart("One-Shots");
  }
  if (!pendingState_.showFinished) {
    if (!rsVal.empty()) rsVal += ", ";
    rsVal += "Hide Finished";
  }
  std::string rsDisplay = getTruncatedValue(rsVal.c_str());
  drawOverlayRow(kRowRatingStatus, "Rating & Status", rsDisplay.c_str());

  // Saved Searches (disabled if none saved)
  const auto& savedSearches = Ao3SavedSearchStore::entries();
  std::string savedVal = "None";
  if (!savedSearches.empty()) {
    if (isMultiSearchPending()) {
      char countBuf[16];
      snprintf(countBuf, sizeof(countBuf), "%u active",
               static_cast<unsigned>(pendingSavedSearches_.size()));
      savedVal = countBuf;
    } else if (isSearchSaved_) {
      SavedSearchEntry cur;
      strncpy(cur.query, pendingState_.query, sizeof(cur.query) - 1);
      cur.scope = pendingState_.searchIn % kChipCount;
      savedVal = getTruncatedValue(Ao3SavedSearchStore::formatLabel(cur).c_str());
    } else {
      char countBuf[16];
      snprintf(countBuf, sizeof(countBuf), "%u saved", static_cast<unsigned>(savedSearches.size()));
      savedVal = countBuf;
    }
  }
  drawOverlayRow(kRowSavedSearches, "Saved Searches", savedVal.c_str(),
                 isRowDisabled(kRowSavedSearches));

  // Sort By
  const char* sortLabel = "Title";
  switch (pendingState_.sortMode) {
    case SortMode::ALPHABETIC: sortLabel = "Title"; break;
    case SortMode::AUTHOR: sortLabel = "Author"; break;
    case SortMode::WORD_COUNT: sortLabel = "Word Count"; break;
    case SortMode::DATE_ADDED: sortLabel = "Date Added"; break;
    case SortMode::SERIES: sortLabel = "Series"; break;
  }
  drawOverlayRow(kRowSortBy, "Sort by", sortLabel);

  // Order
  drawOverlayRow(kRowOrder, "Order", pendingState_.ascending ? "Ascending" : "Descending");

  // Confirm Button
  const int btnY = startY + kRows[kRowConfirm].y;
  const int btnW = screenWidth - margin * 2;
  const int btnH = kRows[kRowConfirm].h;
  const bool confirmSelected = (overlayRowIndex_ == kRowConfirm);

  if (confirmSelected) {
    renderer_.fillRoundedRect(margin, btnY, btnW, btnH, 8, Black);
    renderer_.drawRoundedRect(margin, btnY, btnW, btnH, 1, 8, true);
    renderer_.drawCenteredText(UI_12_FONT_ID, btnY + 2, "Confirm", false, EpdFontFamily::BOLD);
  } else {
    renderer_.drawRoundedRect(margin, btnY, btnW, btnH, 1, 8, true);
    renderer_.drawCenteredText(UI_12_FONT_ID, btnY + 2, "Confirm", true, EpdFontFamily::BOLD);
  }
}

void Ao3FilterPanel::renderPicker() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const char* title = "Saved Searches";
  if (state_ == State::FANDOM_PICKER) title = "Select Fandom";
  else if (state_ == State::RELATIONSHIP_PICKER) title = "Select Relationship";
  else if (state_ == State::RATING_STATUS_PICKER) title = "Rating & Status";

  renderer_.clearScreen();
  GUI.drawHeader(renderer_, Rect{0, metrics.topPadding, renderer_.getScreenWidth(), metrics.headerHeight},
                 title);
  uiHost_.renderUi();

  // Multi-pass layout convergence for virtualized list feedback
  for (int pass = 0; pickerNav_.consumeRebuildNeeded() && pass < 8; ++pass) {
    renderer_.clearScreen();
    GUI.drawHeader(renderer_,
                   Rect{0, metrics.topPadding, renderer_.getScreenWidth(), metrics.headerHeight},
                   title);
    uiHost_.renderUi();
  }

  const char* backLabel =
      (state_ == State::RATING_STATUS_PICKER || state_ == State::SAVED_SEARCH_PICKER)
          ? "« Save"
          : tr(STR_BACK);
  const auto labels = 
      mappedInput_.mapLabels(backLabel, tr(STR_CONFIRM), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer_, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer_.displayBuffer();
}

// ---------------------------------------------------------------------------
//  Picker List Builders
// ---------------------------------------------------------------------------

void Ao3FilterPanel::buildFandomList(std::vector<std::string>& out) const {
  if (filterMode_ == FilterMode::FOLDER_TREE) {
    if (ao3Folder_.empty()) return;
    HalFile root = Storage.open(ao3Folder_.c_str());
    if (!root || !root.isDirectory()) {
      if (root) root.close();
      return;
    }

    char name[256];
    HalFile entry;
    while (entry = root.openNextFile()) {
      entry.getName(name, sizeof(name));
      if (entry.isDirectory() && name[0] != '.' &&
          strcmp(name, "System Volume Information") != 0) {
        out.push_back(name);
      }
      entry.close();
    }
    root.close();
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
      return strcasecmp(a.c_str(), b.c_str()) < 0;
    });
    return;
  }

  const char* indexPath = indexPath_;
  HalFile f;
  if (!Storage.openFileForRead("AO3L", indexPath, f)) return;

  char magic[4];
  uint8_t version;
  uint16_t recordCount;
  f.read(magic, 4);
  f.read(&version, 1);
  f.read((uint8_t*)&recordCount, 2);

  if (memcmp(magic, "AO3X", 4) != 0 || recordCount > MAX_LIBRARY_BOOKS) {
    f.close();
    return;
  }

  // Skip remaining header bytes (nextSequence [4] + reserved [1] = 5 bytes)
  f.seek(12);

  CompactIndexRecord rec;
  for (uint16_t i = 0; i < recordCount; i++) {
    if (f.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)) break;
    if (rec.flags & 0x01 || rec.fandom[0] == '\0') continue;
    if (Ao3TagMergeStore::isSubFandom(fnv1a(rec.fandom))) continue;

    bool found = false;
    for (const auto& s : out) {
      if (s == rec.fandom) {
        found = true;
        break;
      }
    }
    if (!found) {
      out.push_back(rec.fandom);
    }
  }
  f.close();
  std::sort(out.begin(), out.end());
}

void Ao3FilterPanel::buildRelationshipList(const char* fandom, std::vector<std::string>& out,
                                           bool& hasNoneEntries) const {
  hasNoneEntries = false;

  if (filterMode_ == FilterMode::FOLDER_TREE) {
    if (ao3Folder_.empty() || !fandom || fandom[0] == '\0') return;

    std::string fandomPath = ao3Folder_;
    if (fandomPath.back() != '/') fandomPath += "/";
    fandomPath += fandom;

    HalFile root = Storage.open(fandomPath.c_str());
    if (!root || !root.isDirectory()) {
      if (root) root.close();
      return;
    }

    char name[256];
    HalFile entry;
    while (entry = root.openNextFile()) {
      entry.getName(name, sizeof(name));
      if (entry.isDirectory() && name[0] != '.' &&
          strcmp(name, "System Volume Information") != 0) {
        out.push_back(name);
      }
      entry.close();
    }
    root.close();
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
      return strcasecmp(a.c_str(), b.c_str()) < 0;
    });
    return;
  }

  const char* indexPath = indexPath_;
  HalFile f;
  if (!Storage.openFileForRead("AO3L", indexPath, f)) return;

  char magic[4];
  uint8_t version;
  uint16_t recordCount;
  f.read(magic, 4);
  f.read(&version, 1);
  f.read((uint8_t*)&recordCount, 2);

  if (memcmp(magic, "AO3X", 4) != 0 || recordCount > MAX_LIBRARY_BOOKS) {
    f.close();
    return;
  }

  f.seek(12);

  CompactIndexRecord rec;
  for (uint16_t i = 0; i < recordCount; i++) {
    if (f.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)) break;
    if (rec.flags & 0x01) continue;
    if (strcmp(rec.fandom, fandom) != 0) continue;

    if (rec.relationship1[0] == '\0' && rec.relationship2[0] == '\0') {
      hasNoneEntries = true;
      continue;
    }

    for (const char* rel : {rec.relationship1, rec.relationship2}) {
      if (rel[0] == '\0') continue;
      if (Ao3TagMergeStore::isSubRelationship(fnv1a(rel))) continue;
      bool found = false;
      for (const auto& s : out) {
        if (s == rel) {
          found = true;
          break;
        }
      }
      if (!found) {
        out.push_back(rel);
      }
    }
  }
  f.close();
  std::sort(out.begin(), out.end());
}

// ---------------------------------------------------------------------------
//  FreeInkUI Picker Adaptations
// ---------------------------------------------------------------------------

void Ao3FilterPanel::pickerScreenTrampoline(UiAppHost::UiScreen& screen, void* user) {
  static_cast<Ao3FilterPanel*>(user)->buildPickerScreen(screen);
}

void Ao3FilterPanel::closePicker() {
  if (state_ == State::RATING_STATUS_PICKER) {
    if ((pendingState_.statusMask & 0x07) == 0) {
      pendingState_.statusMask = 0x07;
    }
    overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, +1);
  } else if (state_ == State::SAVED_SEARCH_PICKER) {
    overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, +1);
  }
  uiHost_.closeRouting();
  pickerRowItems_.clear();
  state_ = State::OVERLAY;
  hostActivity_.requestUpdate(true);
}

void Ao3FilterPanel::onPickerRowActionTrampoline(const freeink::ui::ActionEvent& event,
                                                 void* user) {
  if (event.action == ACTION_PICKER_ROW) {
    static_cast<Ao3FilterPanel*>(user)->confirmPickerSelection(event.value);
  } else if (event.action == ACTION_PICKER_BACK) {
    auto* self = static_cast<Ao3FilterPanel*>(user);
    self->uiHost_.app.clearTapFlash();
    self->closePicker();
  }
}

void Ao3FilterPanel::launchPicker(State newState, int targetSelectedIndex) {
  pickerRowItems_.clear();
  pickerRowItems_.resize(pickerItems_.size());
  for (size_t i = 0; i < pickerItems_.size(); ++i) {
    pickerRowItems_[i].label = pickerItems_[i].c_str();
    pickerRowItems_[i].actionValue = static_cast<int16_t>(i);
  }

  pickerNav_.reset();
  pickerNav_.selected = targetSelectedIndex;
  pickerNav_.follow(pickerItems_.size());

  uiHost_.resetUi();
  uiHost_.app.on(ACTION_PICKER_ROW, &Ao3FilterPanel::onPickerRowActionTrampoline, this);
  uiHost_.app.setScreen(&Ao3FilterPanel::pickerScreenTrampoline, this);

  state_ = newState;
}

void Ao3FilterPanel::syncRatingStatusItems() {
  if (pickerRowItems_.size() != 6) return;
  pickerRowItems_[0].toggleChecked = (pendingState_.explicitFilter == 1);
  pickerRowItems_[1].toggleChecked = (pendingState_.explicitFilter == 2);
  pickerRowItems_[2].toggleChecked = (pendingState_.statusMask & 0x01) != 0;
  pickerRowItems_[3].toggleChecked = (pendingState_.statusMask & 0x02) != 0;
  pickerRowItems_[4].toggleChecked = (pendingState_.statusMask & 0x04) != 0;
  pickerRowItems_[5].toggleChecked = pendingState_.showFinished;
}

void Ao3FilterPanel::launchRatingStatusPicker() {
  static constexpr const char* kLabels[6] = {
      "Explicit Only",
      "Exclude Explicit",
      "Completed",
      "WIPs",
      "One-Shots",
      "Show Finished Reading",
  };
  pickerItems_.assign(kLabels, kLabels + 6);
  pickerRowItems_.clear();
  pickerRowItems_.resize(6);
  for (int i = 0; i < 6; ++i) {
    pickerRowItems_[i].label = kLabels[i];
    pickerRowItems_[i].actionValue = static_cast<int16_t>(i);
    pickerRowItems_[i].toggle = true;
  }
  pickerRowItems_[0].sectionHeading = "Rating";
  pickerRowItems_[2].sectionHeading = "Status";
  pickerRowItems_[5].sectionHeading = "Reading Status";
  syncRatingStatusItems();

  pickerNav_.reset();
  pickerNav_.selected = 0;
  pickerNav_.follow(pickerItems_.size());

  uiHost_.resetUi();
  uiHost_.app.on(ACTION_PICKER_ROW, &Ao3FilterPanel::onPickerRowActionTrampoline, this);
  uiHost_.app.on(ACTION_PICKER_BACK, &Ao3FilterPanel::onPickerRowActionTrampoline, this);
  uiHost_.app.setScreen(&Ao3FilterPanel::pickerScreenTrampoline, this);

  state_ = State::RATING_STATUS_PICKER;
}

void Ao3FilterPanel::syncSavedSearchItems() {
  const auto& saved = Ao3SavedSearchStore::entries();
  if (pickerRowItems_.size() != saved.size()) return;

  for (size_t i = 0; i < saved.size(); ++i) {
    const uint8_t normScope = saved[i].scope % kChipCount;
    bool checked = false;
    for (const auto& active : pendingSavedSearches_) {
      if ((active.scope % kChipCount) == normScope &&
          strcasecmp(active.query, saved[i].query) == 0) {
        checked = true;
        break;
      }
    }
    pickerRowItems_[i].toggleChecked = checked;
  }
}

void Ao3FilterPanel::launchSavedSearchPicker() {
  const auto& saved = Ao3SavedSearchStore::entries();
  if (saved.empty()) return;

  pickerItems_.clear();
  pickerItems_.reserve(saved.size());
  pickerRowItems_.clear();
  pickerRowItems_.resize(saved.size());

  int targetIdx = -1;
  for (size_t i = 0; i < saved.size(); ++i) {
    pickerItems_.push_back(saved[i].query);
    pickerRowItems_[i].label = pickerItems_[i].c_str();
    pickerRowItems_[i].actionValue = static_cast<int16_t>(i);
    pickerRowItems_[i].toggle = true;

    if (i == 0 || saved[i].scope != saved[i - 1].scope) {
      switch (saved[i].scope) {
        case 2: pickerRowItems_[i].sectionHeading = "Author"; break;
        case 3: pickerRowItems_[i].sectionHeading = "Series"; break;
        case 1: pickerRowItems_[i].sectionHeading = "Title"; break;
        case 0: pickerRowItems_[i].sectionHeading = "All"; break;
        default: pickerRowItems_[i].sectionHeading = nullptr; break;
      }
    }

    if (targetIdx < 0) {
      for (const auto& active : pendingSavedSearches_) {
        if ((active.scope % kChipCount) == (saved[i].scope % kChipCount) &&
            strcasecmp(active.query, saved[i].query) == 0) {
          targetIdx = static_cast<int>(i);
          break;
        }
      }
    }
  }
  syncSavedSearchItems();

  pickerNav_.reset();
  pickerNav_.selected = (targetIdx >= 0) ? targetIdx : 0;
  pickerNav_.follow(pickerItems_.size());

  uiHost_.resetUi();
  uiHost_.app.on(ACTION_PICKER_ROW, &Ao3FilterPanel::onPickerRowActionTrampoline, this);
  uiHost_.app.on(ACTION_PICKER_BACK, &Ao3FilterPanel::onPickerRowActionTrampoline, this);
  uiHost_.app.setScreen(&Ao3FilterPanel::pickerScreenTrampoline, this);

  state_ = State::SAVED_SEARCH_PICKER;
}

void Ao3FilterPanel::confirmPickerSelection(int selectedIndex) {
  if (state_ == State::RATING_STATUS_PICKER) {
    if (selectedIndex == 0) {
      pendingState_.explicitFilter = (pendingState_.explicitFilter == 1) ? 0 : 1;
    } else if (selectedIndex == 1) {
      pendingState_.explicitFilter = (pendingState_.explicitFilter == 2) ? 0 : 2;
    } else if (selectedIndex == 2) {
      pendingState_.statusMask ^= 0x01;
    } else if (selectedIndex == 3) {
      pendingState_.statusMask ^= 0x02;
    } else if (selectedIndex == 4) {
      pendingState_.statusMask ^= 0x04;
    } else if (selectedIndex == 5) {
      pendingState_.showFinished = !pendingState_.showFinished;
    }
    if (selectedIndex >= 0 && selectedIndex < 6) {
      pickerNav_.selected = selectedIndex;
    }
    syncRatingStatusItems();
    hostActivity_.requestUpdate(true);
    return;
  }
  if (state_ == State::SAVED_SEARCH_PICKER) {
    const auto& saved = Ao3SavedSearchStore::entries();
    if (selectedIndex >= 0 && static_cast<size_t>(selectedIndex) < saved.size()) {
      const uint8_t normScope = saved[selectedIndex].scope % kChipCount;
      auto it = std::find_if(pendingSavedSearches_.begin(), pendingSavedSearches_.end(),
                             [&](const SavedSearchEntry& e) {
                               return (e.scope % kChipCount) == normScope &&
                                      strcasecmp(e.query, saved[selectedIndex].query) == 0;
                             });
      if (it != pendingSavedSearches_.end()) {
        pendingSavedSearches_.erase(it);
      } else {
        SavedSearchEntry entry;
        strncpy(entry.query, saved[selectedIndex].query, sizeof(entry.query) - 1);
        entry.query[sizeof(entry.query) - 1] = '\0';
        entry.scope = normScope;
        pendingSavedSearches_.push_back(entry);
      }

      if (pendingSavedSearches_.size() == 1) {
        strncpy(pendingState_.query, pendingSavedSearches_[0].query,
                sizeof(pendingState_.query) - 1);
        pendingState_.query[sizeof(pendingState_.query) - 1] = '\0';
        pendingState_.searchIn = pendingSavedSearches_[0].scope % kChipCount;
        chipIndex_ = pendingState_.searchIn;
        isSearchSaved_ = true;
      } else {
        pendingState_.query[0] = '\0';
        pendingState_.searchIn = 0;
        chipIndex_ = 0;
        isSearchSaved_ = false;
      }

      pickerNav_.selected = selectedIndex;
      syncSavedSearchItems();
    }
    hostActivity_.requestUpdate(true);
    return;
  }
  if (state_ == State::FANDOM_PICKER) {
    if (selectedIndex == 0) {
      pendingState_.fandom[0] = '\0';
      pendingState_.relationship[0] = '\0';
      pendingState_.relationshipNoneOnly = false;
      if (filterMode_ == FilterMode::FOLDER_TREE) {
        folderTreeFandom_.clear();
        folderTreeRelationship_.clear();
      }
    } else {
      strncpy(pendingState_.fandom, pickerItems_[selectedIndex].c_str(), 31);
      pendingState_.fandom[31] = '\0';
      pendingState_.relationship[0] = '\0';
      pendingState_.relationshipNoneOnly = false;
      if (filterMode_ == FilterMode::FOLDER_TREE) {
        folderTreeFandom_ = pickerItems_[selectedIndex];
        folderTreeRelationship_.clear();
      }
    }
  } else if (state_ == State::RELATIONSHIP_PICKER) {
    if (selectedIndex == 0) {
      pendingState_.relationship[0] = '\0';
      pendingState_.relationshipNoneOnly = false;
      if (filterMode_ == FilterMode::FOLDER_TREE) folderTreeRelationship_.clear();
    } else if (selectedIndex == 1 && pickerHasNone_) {
      pendingState_.relationship[0] = '\0';
      pendingState_.relationshipNoneOnly = true;
      if (filterMode_ == FilterMode::FOLDER_TREE) folderTreeRelationship_.clear();
    } else {
      strncpy(pendingState_.relationship, pickerItems_[selectedIndex].c_str(), 31);
      pendingState_.relationship[31] = '\0';
      pendingState_.relationshipNoneOnly = false;
      if (filterMode_ == FilterMode::FOLDER_TREE) {
        folderTreeRelationship_ = pickerItems_[selectedIndex];
      }
    }
  }
  overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, +1);
  uiHost_.closeRouting();
  pickerRowItems_.clear();
  state_ = State::OVERLAY;
  hostActivity_.requestUpdate(true);
}

void Ao3FilterPanel::buildPickerScreen(UiAppHost::UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(freeink::ui::Insets{
      static_cast<int16_t>(metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing),
      0,
      static_cast<int16_t>(metrics.buttonHintsHeight),
      0});

  if ((state_ == State::RATING_STATUS_PICKER || state_ == State::SAVED_SEARCH_PICKER) &&
      mappedInput_.hasTouch()) {
    static constexpr freeink::ui::FooterAction kActions[] = {{"« Save", ACTION_PICKER_BACK}};
    screen.footer(kActions, 1);
  }

  freeink::ui::ListProps props;
  int16_t rowHeight = screen.theme().rowHeight;
  if (!mappedInput_.hasTouch()) {
    rowHeight = static_cast<int16_t>(metrics.listRowHeight);
    props.rowHeight = rowHeight;
  }

  pickerNav_.syncToProps(screen.body(), rowHeight, screen.theme().listRowGap, pickerItems_.size(),
                         props);

  props.action = ACTION_PICKER_ROW;
  props.inputMask = freeink::ui::InputTouch;
  props.labelText = screen.theme().bodyText;
  props.items = pickerRowItems_.data();
  props.count = static_cast<uint16_t>(pickerRowItems_.size());

  freeink::ui::StyleSet rowStyles =
      freeink::ui::plainStyles(freeink::ui::Paint::solid(freeink::ui::Color::Black));
  rowStyles.selected.background = freeink::ui::Paint::dither(freeink::ui::Color::LightGray);
  rowStyles.selected.foreground = freeink::ui::Paint::solid(freeink::ui::Color::Black);
  rowStyles.active = rowStyles.selected;
  props.rowStyles = rowStyles;

  screen.list(props);
}