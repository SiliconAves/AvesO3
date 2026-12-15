#include "Ao3FilterPanel.h"
#include "../../Ao3TagTextSearch.h"

#include <ArduinoJson.h>
#include <FreeInkUIIcon.h>
#include <HalStorage.h>
#include <I18n.h>
#include <algorithm>
#include <cstring>
#include <functional>

#include <LibraryText.h>

#include "../../Ao3SavedSearchStore.h"
#include "../../Ao3TagMergeStore.h"
#include "../../components/UIScale.h"
#include "../../components/UITheme.h"
#include "../../components/icons/Ao3SearchBarIcons.h"
#include "../../components/icons/search24.h"
#include "../../fontIds.h"

constexpr Ao3FilterPanel::PanelRow Ao3FilterPanel::kRows[Ao3FilterPanel::kRowCount];
constexpr Ao3FilterPanel::PanelRow Ao3FilterPanel::kTouchRows[Ao3FilterPanel::kRowCount];

namespace {
constexpr freeink::Icon kSearch24Icon = {24, 24, 11, Search24IconBits};
}  // namespace

void Ao3FilterPanel::configure(FilterMode mode, const std::string& ao3Folder) {
  filterMode_ = mode;
  ao3Folder_ = ao3Folder;
  allowedHashes_.clear();
  allowedHashesBuilt_ = false;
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
  pendingTouchOutcome_ = LoopOutcome::NONE;
  isSearchSaved_ = (pendingState_.query[0] != '\0') &&
                   Ao3SavedSearchStore::contains(pendingState_.query, pendingState_.searchIn);
  setupOverlayUi();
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

void Ao3FilterPanel::onClearAll() {
  memset(pendingState_.fandom, 0, sizeof(pendingState_.fandom));
  memset(pendingState_.relationship, 0, sizeof(pendingState_.relationship));
  pendingState_.relationshipNoneOnly = false;
  pendingState_.explicitFilter = 0;
  pendingState_.statusMask = 0x07;
  pendingState_.readingStatusMask = 0x07;
  if (filterMode_ == FilterMode::FOLDER_TREE) {
    folderTreeFandom_.clear();
    folderTreeRelationship_.clear();
  }
  memset(pendingState_.query, 0, sizeof(pendingState_.query));
  pendingState_.searchIn = 0;
  pendingSavedSearches_.clear();
  chipIndex_ = 0;
  isSearchSaved_ = false;
  barFocus_ = BarFocus::None;
  if (isRowDisabled(overlayRowIndex_)) {
    overlayRowIndex_ = kRowFandom;
  }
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
  activeState_.readingStatusMask = 0x07;
  activeSavedSearches_.clear();
  pendingSavedSearches_.clear();
  folderTreeFandom_.clear();
  folderTreeRelationship_.clear();
  allowedHashes_.clear();
  allowedHashesBuilt_ = false;
  searchCacheKey_.clear();
  tagAllHashes_.clear();
  tagOnlyHashes_.clear();
  saveState();
}

void Ao3FilterPanel::freeMemory() {
  allowedHashesBuilt_ = false;
  searchCacheKey_.clear();
  searchTsvSize_ = 0;
  searchTsvTime_ = 0;
  allowedHashes_.clear();
  allowedHashes_.shrink_to_fit();
  tagAllHashes_.clear();
  tagAllHashes_.shrink_to_fit();
  tagOnlyHashes_.clear();
  tagOnlyHashes_.shrink_to_fit();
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
  activeState_.readingStatusMask = 0x07;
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
  if (doc["readingStatusMask"].is<uint8_t>()) {
    const uint8_t readingMask = doc["readingStatusMask"] | 0x07;
    activeState_.readingStatusMask = (readingMask & 0x07) ? (readingMask & 0x07) : 0x07;
  } else {
    activeState_.readingStatusMask = (doc["showFinished"] | true) ? 0x07 : 0x03;
  }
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
  doc["readingStatusMask"] = activeState_.readingStatusMask;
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
  allowedHashesBuilt_ = true;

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
  std::vector<SearchFilter> filters;
  buildSearchFilters(filters);
  // Reuse TSV hit lists across status/rating/sort changes. Invalidate if the
  // query/scope list or the underlying SD file's size/mtime has changed.
  std::string queryKey;
  for (const auto& filter : filters) {
    queryKey.push_back(static_cast<char>(filter.fields));
    queryKey += filter.needle;
    queryKey.push_back('\0');
  }
  uint64_t tsvSize = 0;
  uint32_t tsvTime = 0;
  if (!queryKey.empty()) {
    HalFile tsv;
    if (Storage.openFileForRead("AO3F", Ao3TagTextSearch::PATH, tsv)) {
      tsvSize = tsv.fileSize64();
      tsvTime = tsv.modificationTime();
      tsv.close();
    }
  }
  if (searchCacheKey_ != queryKey || searchTsvSize_ != tsvSize || searchTsvTime_ != tsvTime) {
    tagAllHashes_.clear();
    tagOnlyHashes_.clear();
    searchCacheKey_ = queryKey;
    searchTsvSize_ = tsvSize;
    searchTsvTime_ = tsvTime;
    for (const auto& filter : filters) {
      if (!filter.active()) continue;
      if (filter.fields == SEARCH_ALL) {
        Ao3TagTextSearch::collectMatches(filter.needle, tagAllHashes_);
      } else if (filter.fields == SEARCH_TAGS) {
        Ao3TagTextSearch::collectMatches(filter.needle, tagOnlyHashes_);
      }
    }
  }
  if (filterMode_ == FilterMode::FOLDER_TREE && !allowedHashesBuilt_ && !ao3Folder_.empty()) {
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

  if (h.readingStatusMask != 0x07) {
    // Use only the compact index: filtering must never open progress.bin or
    // rewrite records. Legacy records with unknown categories are excluded
    // from a restricted reading filter until explicit Library Cleanup resolves
    // their actual saved progress (not silently treated as Unread).
    const uint8_t category = v.flags & AO3_FLAG_READING_CATEGORY_MASK;
    if (category == AO3_READING_CATEGORY_UNKNOWN) return false;
    const uint8_t bit = category == AO3_READING_CATEGORY_FINISHED
                            ? 0x04
                            : (category == AO3_READING_CATEGORY_READING ? 0x02 : 0x01);
    if (!(h.readingStatusMask & bit)) return false;
  }

  return true;
}

bool Ao3FilterPanel::matchesSearch(const CompactIndexRecord& rec,
                                   const std::vector<SearchFilter>& filters) const {
  bool hasAll = false, matchedAll = false;
  bool hasTitle = false, matchedTitle = false;
  bool hasAuthor = false, matchedAuthor = false;
  bool hasSeries = false, matchedSeries = false;
  bool hasTags = false, matchedTags = false;
  const bool allTagMatch = std::binary_search(tagAllHashes_.begin(), tagAllHashes_.end(), rec.cacheHash);
  const bool tagOnlyMatch = std::binary_search(tagOnlyHashes_.begin(), tagOnlyHashes_.end(), rec.cacheHash);
  for (const auto& filter : filters) {
    if (!filter.active()) continue;
    switch (filter.fields) {
      case SEARCH_ALL:
        hasAll = true;
        if (filter.matches(rec) || allTagMatch) matchedAll = true;
        break;
      case SEARCH_TITLE:
        hasTitle = true;
        if (filter.matches(rec)) matchedTitle = true;
        break;
      case SEARCH_AUTHOR:
        hasAuthor = true;
        if (filter.matches(rec)) matchedAuthor = true;
        break;
      case SEARCH_SERIES:
        hasSeries = true;
        if (filter.matches(rec)) matchedSeries = true;
        break;
      case SEARCH_TAGS:
        hasTags = true;
        if (tagOnlyMatch) matchedTags = true;
        break;
    }
  }
  return (!hasAll || matchedAll) && (!hasTitle || matchedTitle) &&
         (!hasAuthor || matchedAuthor) && (!hasSeries || matchedSeries) &&
         (!hasTags || matchedTags);
}

void Ao3FilterPanel::sortEntries(
    std::vector<ViewEntry, PsramAllocator<ViewEntry>>& entries) const {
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
          barFocus_ = (barFocus_ == BarFocus::Query) ? BarFocus::Clear : BarFocus::Query;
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
          barFocus_ = (barFocus_ == BarFocus::Query) ? BarFocus::Clear : BarFocus::Query;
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

    pendingTouchOutcome_ = LoopOutcome::NONE;
    const auto overlayRoute = uiHost_.routeTouch(mappedInput_);
    if (overlayRoute) {
      return (pendingTouchOutcome_ != LoopOutcome::NONE) ? pendingTouchOutcome_
                                                         : LoopOutcome::HANDLED;
    }

    if (mappedInput_.wasReleased(MappedInputManager::Button::Confirm)) {
      return activateOverlayRow(overlayRowIndex_);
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

void Ao3FilterPanel::configureOverlayFonts() {
  namespace fui = freeink::ui;
  uiHost_.uiTarget.setFont(fui::GfxRendererTarget::FONT_SMALL, SMALL_FONT_ID);
  uiHost_.uiTarget.setFont(fui::GfxRendererTarget::FONT_BODY, UI_10_FONT_ID);
  uiHost_.uiTarget.setFont(fui::GfxRendererTarget::FONT_TITLE, UI_12_FONT_ID);
}

void Ao3FilterPanel::restoreScaleFonts() {
  namespace fui = freeink::ui;
  const auto spec = uiScaleSpec();
  uiHost_.uiTarget.setFont(fui::GfxRendererTarget::FONT_SMALL, spec.smallFontId);
  uiHost_.uiTarget.setFont(fui::GfxRendererTarget::FONT_BODY, spec.bodyFontId);
  uiHost_.uiTarget.setFont(fui::GfxRendererTarget::FONT_TITLE, spec.titleFontId);
  uiHost_.uiTarget.setFont(fui::GfxRendererTarget::FONT_LABEL, SMALL_FONT_ID);
}

void Ao3FilterPanel::setupOverlayUi() {
  configureOverlayFonts();
  uiHost_.resetUi();
  uiHost_.app.on(ACTION_OVERLAY_DISMISS, &Ao3FilterPanel::onOverlayActionTrampoline, this);
  uiHost_.app.on(ACTION_OVERLAY_ROW, &Ao3FilterPanel::onOverlayActionTrampoline, this);
  uiHost_.app.on(ACTION_OVERLAY_BAR_ZONE, &Ao3FilterPanel::onOverlayActionTrampoline, this);
  uiHost_.app.on(ACTION_OVERLAY_CHIP, &Ao3FilterPanel::onOverlayActionTrampoline, this);
  uiHost_.app.on(ACTION_OVERLAY_CLEAR_ALL, &Ao3FilterPanel::onOverlayActionTrampoline, this);
  uiHost_.app.setScreen(&Ao3FilterPanel::overlayScreenTrampoline, this);
}

void Ao3FilterPanel::overlayScreenTrampoline(UiAppHost::UiScreen& screen, void* user) {
  static_cast<Ao3FilterPanel*>(user)->buildOverlayScreen(screen);
}

void Ao3FilterPanel::onOverlayActionTrampoline(const freeink::ui::ActionEvent& event, void* user) {
  auto* self = static_cast<Ao3FilterPanel*>(user);
  const bool barFocused =
      (self->overlayRowIndex_ == kRowSearch && self->barFocus_ != BarFocus::None);

  if (event.action == ACTION_OVERLAY_DISMISS) {
    if (barFocused) {
      self->barFocus_ = BarFocus::None;
      self->hostActivity_.requestUpdate(true);
      return;
    }
    self->barFocus_ = BarFocus::None;
    self->state_ = State::CLOSED;
    self->hostActivity_.requestUpdate(true);
    return;
  }
  if (event.action == ACTION_OVERLAY_CLEAR_ALL) {
    if (!self->mappedInput_.hasTouch()) return;
    if (barFocused) {
      self->barFocus_ = BarFocus::None;
      self->hostActivity_.requestUpdate(true);
      return;
    }
    self->onClearAll();
    self->hostActivity_.requestUpdate(true);
    return;
  }
  if (event.action == ACTION_OVERLAY_CHIP) {
    self->onChip(event.value);
    self->pendingTouchOutcome_ = LoopOutcome::OPEN_KEYBOARD;
    return;
  }
  if (event.action == ACTION_OVERLAY_BAR_ZONE) {
    self->overlayRowIndex_ = kRowSearch;
    const auto zone = static_cast<BarFocus>(event.value);
    if (zone == BarFocus::Clear) {
      self->onClear();
      self->hostActivity_.requestUpdate(true);
    } else if (zone == BarFocus::Save) {
      self->onSave();
      self->hostActivity_.requestUpdate(true);
    } else if (zone == BarFocus::Query) {
      if (self->isMultiSearchPending()) {
        self->barFocus_ = BarFocus::None;
        self->launchSavedSearchPicker();
        self->hostActivity_.requestUpdate(true);
      } else {
        self->chipIndex_ = self->pendingState_.searchIn % kChipCount;
        self->pendingTouchOutcome_ = LoopOutcome::OPEN_KEYBOARD;
      }
    }
    return;
  }
  if (event.action == ACTION_OVERLAY_ROW) {
    const int hitRow = event.value;
    if (barFocused && hitRow != kRowSearch) {
      self->barFocus_ = BarFocus::None;
      self->hostActivity_.requestUpdate(true);
      return;
    }
    if (hitRow == kRowSearch) {
      self->onBar();
      self->hostActivity_.requestUpdate(true);
      return;
    }
    if (hitRow >= 0 && !self->isRowDisabled(hitRow)) {
      self->barFocus_ = BarFocus::None;
      self->overlayRowIndex_ = hitRow;
      if (hitRow == kRowConfirm) {
        self->uiHost_.app.clearTapFlash();
      }
      self->pendingTouchOutcome_ = self->activateOverlayRow(hitRow);
    }
  }
}

Ao3FilterPanel::LoopOutcome Ao3FilterPanel::activateOverlayRow(int row) {
  if (row == kRowSearch) {
    if (isMultiSearchPending()) {
      if (barFocus_ == BarFocus::Query) {
        barFocus_ = BarFocus::None;
        launchSavedSearchPicker();
      } else if (barFocus_ == BarFocus::Clear) {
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
  } else if (row == kRowFandom) {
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
  } else if (row == kRowRelationship) {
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
  } else if (row == kRowRatingStatus) {
    launchRatingStatusPicker();
  } else if (row == kRowSavedSearches) {
    launchSavedSearchPicker();
  } else if (row == kRowSortBy) {
    // Sort by cycle: Title -> Author -> Word Count -> Date Added -> Series -> Title
    switch (pendingState_.sortMode) {
      case SortMode::ALPHABETIC: pendingState_.sortMode = SortMode::AUTHOR; break;
      case SortMode::AUTHOR: pendingState_.sortMode = SortMode::WORD_COUNT; break;
      case SortMode::WORD_COUNT: pendingState_.sortMode = SortMode::DATE_ADDED; break;
      case SortMode::DATE_ADDED: pendingState_.sortMode = SortMode::SERIES; break;
      case SortMode::SERIES: pendingState_.sortMode = SortMode::ALPHABETIC; break;
    }
  } else if (row == kRowOrder) {
    // Order cycle
    pendingState_.ascending = !pendingState_.ascending;
  } else if (row == kRowConfirm) {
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
        previous.readingStatusMask != activeState_.readingStatusMask;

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
      allowedHashesBuilt_ = false;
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

void Ao3FilterPanel::buildOverlayScreen(UiAppHost::UiScreen& screen) {
  namespace fui = freeink::ui;
  auto& target = screen.target();
  auto& frame = screen.frame();

  const int screenWidth = renderer_.getScreenWidth();
  const int screenHeight = renderer_.getScreenHeight();
  const int overlayH = overlayHeight();
  const int startY = kOverlayTopY;
  const int margin = kBarMargin;
  const bool isTouch = mappedInput_.hasTouch();

  const auto makeRect = [](int x, int y, int w, int h) -> fui::Rect {
    return fui::Rect{static_cast<int16_t>(x), static_cast<int16_t>(y),
                     static_cast<int16_t>(std::max(0, w)), static_cast<int16_t>(std::max(0, h))};
  };

  const auto registerHit = [&](fui::Rect rect, fui::ActionId action, int16_t value = 0) {
    if (rect.empty()) return;
    fui::ButtonProps hit;
    hit.action = action;
    hit.value = value;
    hit.inputMask = fui::InputTouch;
    hit.styles = fui::plainStyles(fui::Paint::none());
    fui::button(frame, rect, hit);
  };

  // Outside-overlay dismiss regions (or anywhere outside the search bar while bar-focused)
  const bool barFocused = (overlayRowIndex_ == kRowSearch && barFocus_ != BarFocus::None);
  if (barFocused) {
    const auto& searchBarSpec = rowSpec(kRowSearch);
    const int barTop = startY + searchBarSpec.y;
    const int barBottom = barTop + searchBarSpec.h;
    registerHit(makeRect(0, 0, screenWidth, barTop), ACTION_OVERLAY_DISMISS);
    registerHit(makeRect(0, barBottom, screenWidth, screenHeight - barBottom),
                ACTION_OVERLAY_DISMISS);
  } else {
    registerHit(makeRect(0, 0, screenWidth, startY), ACTION_OVERLAY_DISMISS);
    registerHit(makeRect(0, startY + overlayH, screenWidth, screenHeight - (startY + overlayH)),
                ACTION_OVERLAY_DISMISS);
  }

  // Background white filled rectangle
  target.fill(makeRect(0, startY, screenWidth, overlayH), fui::Paint::solid(fui::Color::White));
  // Top black edge
  target.fill(makeRect(0, startY, screenWidth, 1), fui::Paint::solid(fui::Color::Black));
  // Bottom edge: 6-pixel-thick black line
  for (int i = 0; i < 6; i++) {
    const int16_t lineY = static_cast<int16_t>(startY + overlayH - 6 + i);
    target.line(fui::Point{0, lineY}, fui::Point{static_cast<int16_t>(screenWidth - 1), lineY}, 1,
                fui::Paint::solid(fui::Color::Black));
  }

  fui::TextStyle smallStyle{};
  smallStyle.font = fui::GfxRendererTarget::FONT_SMALL;
  smallStyle.align = fui::TextAlign::Left;

  fui::TextStyle bodyStyle{};
  bodyStyle.font = fui::GfxRendererTarget::FONT_BODY;
  bodyStyle.align = fui::TextAlign::Left;

  fui::TextStyle titleBoldStyle{};
  titleBoldStyle.font = fui::GfxRendererTarget::FONT_TITLE;
  titleBoldStyle.align = fui::TextAlign::Left;
  titleBoldStyle.bold = true;

  // Search bar
  {
    const auto& searchSpec = rowSpec(kRowSearch);
    const int barX = margin;
    const int barY = startY + searchSpec.y;
    const int barW = screenWidth - (2 * margin);
    const int barH = searchSpec.h;
    const bool searchSelected = (overlayRowIndex_ == kRowSearch);
    const bool barLocked = (searchSelected && barFocus_ != BarFocus::None);
    const bool inChipsMode = (searchSelected && barFocus_ == BarFocus::Chips);

    if (searchSelected) {
      target.fill(makeRect(barX, barY, barW, barH), fui::Paint::dither(fui::Color::LightGray), 8);
    }
    target.stroke(makeRect(barX, barY, barW, barH), fui::Paint::solid(fui::Color::Black), 1, 8);

    if (barLocked) {
      const char* leftChev = "\xC2\xAB";   // «
      const char* rightChev = "\xC2\xBB";  // »
      const int leftW = renderer_.getTextWidth(SMALL_FONT_ID, leftChev);
      const int rightW = renderer_.getTextWidth(SMALL_FONT_ID, rightChev);
      const int leftX = (barX - leftW) / 2;
      const int rightX = barX + barW + (margin - rightW) / 2;
      target.text(makeRect(leftX, barY, leftW, barH), leftChev, smallStyle);
      target.text(makeRect(rightX, barY, rightW, barH), rightChev, smallStyle);
    }

    if (inChipsMode) {
      static constexpr const char* kChipLabels[kChipCount] = {
          "All", "Title", "Author", "Series", "Tags"};
      const int pillY = barY + 4;
      const int pillH = barH - 8;

      for (int i = 0; i < kChipCount; ++i) {
        int chipX = 0, chipW = 0;
        chipRect(i, screenWidth, chipX, chipW);
        const bool chipSelected = (chipIndex_ == i);
        if (chipSelected) {
          target.fill(makeRect(chipX, pillY, chipW, pillH), fui::Paint::solid(fui::Color::Black), 8);
        }
        fui::TextStyle chipText = bodyStyle;
        chipText.align = fui::TextAlign::Center;
        chipText.color = chipSelected ? fui::Color::White : fui::Color::Black;
        target.text(makeRect(chipX, pillY, chipW, pillH), kChipLabels[i], chipText);
        registerHit(makeRect(chipX, barY, chipW, barH), ACTION_OVERLAY_CHIP,
                    static_cast<int16_t>(i));
      }
    } else {
      const bool hasQuery = hasPendingSearch();
      const bool multiSearch = isMultiSearchPending();
      const int iconX = barX + 12;
      const int iconY = barY + (barH - kBarIconSize) / 2;
      target.bitmap(makeRect(iconX, iconY, kBarIconSize, kBarIconSize),
                    fui::bitmapFromIcon(kSearch24Icon), fui::BitmapMode::Center,
                    fui::Paint::solid(fui::Color::Black));

      const int textX = iconX + kBarIconSize + 8;

      if (hasQuery) {
        const int saveX = saveIconX(screenWidth, isTouch);
        const int clearX = clearIconX(screenWidth);
        const int pillY = barY + 4;
        const int pillH = barH - 8;
        const int clearBoundary = clearX - 12;
        const int saveBoundary = saveX - 12;

        const bool queryPill = (searchSelected && barFocus_ == BarFocus::Query);
        const bool savePill = (!multiSearch && searchSelected && barFocus_ == BarFocus::Save);
        const bool clearPill = (searchSelected && barFocus_ == BarFocus::Clear);

        if (savePill) {
          target.fill(makeRect(saveX - 6, pillY, kBarIconSize + 12, pillH),
                      fui::Paint::solid(fui::Color::Black), 8);
        }
        if (clearPill) {
          target.fill(makeRect(clearX - 6, pillY, kBarIconSize + 12, pillH),
                      fui::Paint::solid(fui::Color::Black), 8);
        }

        if (!multiSearch) {
          const freeink::Icon& bookmarkIcon =
              isSearchSaved_ ? BookmarkOff24Icon : Bookmark24Icon;
          target.bitmap(makeRect(saveX, iconY, kBarIconSize, kBarIconSize),
                        fui::bitmapFromIcon(bookmarkIcon), fui::BitmapMode::Center,
                        fui::Paint::solid(savePill ? fui::Color::White : fui::Color::Black));
        }
        target.bitmap(makeRect(clearX, iconY, kBarIconSize, kBarIconSize),
                      fui::bitmapFromIcon(X24Icon), fui::BitmapMode::Center,
                      fui::Paint::solid(clearPill ? fui::Color::White : fui::Color::Black));

        static constexpr const char* kScopePrefixes[kChipCount] = {
            "", "[Title] ", "[Author] ", "[Series] ", "[Tags] "};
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
            target.fill(makeRect(textX - 6, pillY, queryW + 12, pillH),
                        fui::Paint::solid(fui::Color::Black), 8);
          }
          fui::TextStyle queryText = bodyStyle;
          queryText.color = queryPill ? fui::Color::White : fui::Color::Black;
          target.text(makeRect(textX, barY, maxTextW, barH), displayQuery.c_str(), queryText);
        }

        // Contiguous touch hit zones for Query, Save, and Clear
        if (multiSearch) {
          registerHit(makeRect(barX, barY, clearBoundary - barX, barH), ACTION_OVERLAY_BAR_ZONE,
                      static_cast<int16_t>(BarFocus::Query));
        } else {
          registerHit(makeRect(barX, barY, saveBoundary - barX, barH), ACTION_OVERLAY_BAR_ZONE,
                      static_cast<int16_t>(BarFocus::Query));
          registerHit(makeRect(saveBoundary, barY, clearBoundary - saveBoundary, barH),
                      ACTION_OVERLAY_BAR_ZONE, static_cast<int16_t>(BarFocus::Save));
        }
        registerHit(makeRect(clearBoundary, barY, (barX + barW) - clearBoundary, barH),
                    ACTION_OVERLAY_BAR_ZONE, static_cast<int16_t>(BarFocus::Clear));
      } else {
        target.text(makeRect(textX, barY, (barX + barW - 12) - textX, barH),
                    "Search Title, Author, Series or Tags", bodyStyle);
        registerHit(makeRect(barX, barY, barW, barH), ACTION_OVERLAY_ROW, kRowSearch);
      }
    }
  }

  // Ubuntu 12pt Bold Header "Sort & Filter" (+ right-aligned "Clear All X" on touch when filtered)
  const int headerY = startY + (isTouch ? 96 : 74);
  const int titleH = target.lineHeight(fui::GfxRendererTarget::FONT_TITLE);
  const int headerLeft = margin + 12;
  const int headerRight = screenWidth - margin - 12;
  int titleMaxW = headerRight - headerLeft;

  if (isTouch && hasPendingFiltersOrSearch()) {
    static constexpr const char* kClearAllLabel = "Clear All";
    static constexpr int kX24GlyphInset = 5;  // X24Icon has 5px transparent padding around its 14x14 X
    static constexpr int kClearIconGap = 10;
    const int bodyH = target.lineHeight(fui::GfxRendererTarget::FONT_BODY);
    const int estLabelW = renderer_.getTextWidth(UI_10_FONT_ID, kClearAllLabel) + 8;
    const int iconX = headerRight - kBarIconSize + kX24GlyphInset;
    const int iconY = headerY + (titleH - kBarIconSize) / 2;
    const int textRight = (iconX + kX24GlyphInset) - kClearIconGap;
    const int textLeft = std::max(headerLeft, textRight - estLabelW);
    const int textY = headerY + std::max(0, (titleH - bodyH) / 2);

    fui::TextStyle clearAllStyle = bodyStyle;
    clearAllStyle.align = fui::TextAlign::Right;
    clearAllStyle.bold = true;

    target.text(makeRect(textLeft, textY, textRight - textLeft, bodyH), kClearAllLabel,
                clearAllStyle);
    target.bitmap(makeRect(iconX, iconY, kBarIconSize, kBarIconSize),
                  fui::bitmapFromIcon(X24Icon), fui::BitmapMode::Center,
                  fui::Paint::solid(fui::Color::Black));

    if (!barFocused) {
      const int hitX = std::max(margin, textLeft - 12);
      const int hitY = headerY - 10;
      const int hitH = std::max(titleH + 20, 44);
      registerHit(makeRect(hitX, hitY, (screenWidth - margin) - hitX, hitH),
                  ACTION_OVERLAY_CLEAR_ALL);
    }

    titleMaxW = std::max(0, (textLeft - 12) - headerLeft);
  }

  target.text(makeRect(headerLeft, headerY, titleMaxW, titleH), "Sort & Filter", titleBoldStyle);

  // Helper to draw pill or label and register its touch target
  auto drawOverlayRow = [&](Row row, const char* label, const char* val,
                            bool disabled = false) {
    const auto& spec = rowSpec(row);
    const int boxY = startY + spec.y;
    const int boxH = spec.h;
    const int textPadY =
        isTouch ? std::max(0, (boxH - target.lineHeight(fui::GfxRendererTarget::FONT_BODY)) / 2)
                : 6;
    const int textY = boxY + textPadY;
    const int lineH = target.lineHeight(fui::GfxRendererTarget::FONT_BODY);
    const bool isSelected = (overlayRowIndex_ == row);

    if (isSelected && !disabled) {
      target.fill(makeRect(margin, boxY, screenWidth - (2 * margin), boxH),
                  fui::Paint::dither(fui::Color::LightGray), 6);
    }

    // Label text — always draw in black; dimming is handled via checkerboard dither in renderOverlay()
    const int valW = renderer_.getTextWidth(UI_10_FONT_ID, val);
    target.text(makeRect(margin + 12, textY, screenWidth - 2 * margin - 24, lineH), label,
                bodyStyle);

    // Value text
    if (isSelected && !disabled) {
      const int pillW = valW + 24;
      const int pillX = screenWidth - margin - pillW;
      target.fill(makeRect(pillX, boxY, pillW, boxH), fui::Paint::solid(fui::Color::Black), 6);
      fui::TextStyle pillText = bodyStyle;
      pillText.color = fui::Color::White;
      target.text(makeRect(pillX + 12, textY - 1, valW, lineH), val, pillText);
    } else {
      target.text(makeRect(screenWidth - margin - valW - 12, textY, valW, lineH), val, bodyStyle);
    }

    if (!disabled && !barFocused) {
      registerHit(makeRect(margin, boxY, screenWidth - 2 * margin, boxH), ACTION_OVERLAY_ROW,
                  static_cast<int16_t>(row));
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
  const uint8_t readingBits = pendingState_.readingStatusMask & 0x07;
  if (readingBits != 0 && readingBits != 0x07) {
    auto appendReading = [&](const char* part) {
      if (!rsVal.empty()) rsVal += ", ";
      rsVal += part;
    };
    if (readingBits & 0x01) appendReading("Unread");
    if (readingBits & 0x02) appendReading("Reading");
    if (readingBits & 0x04) appendReading("Finished");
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
  const auto& confirmSpec = rowSpec(kRowConfirm);
  const int btnY = startY + confirmSpec.y;
  const int btnW = screenWidth - margin * 2;
  const int btnH = confirmSpec.h;
  const bool confirmSelected = (overlayRowIndex_ == kRowConfirm);
  const int confirmPadY =
      isTouch ? std::max(0, (btnH - target.lineHeight(fui::GfxRendererTarget::FONT_TITLE)) / 2)
              : 2;

  fui::TextStyle confirmText = titleBoldStyle;
  confirmText.align = fui::TextAlign::Center;
  confirmText.color = confirmSelected ? fui::Color::White : fui::Color::Black;

  if (confirmSelected) {
    target.fill(makeRect(margin, btnY, btnW, btnH), fui::Paint::solid(fui::Color::Black), 8);
  }
  target.stroke(makeRect(margin, btnY, btnW, btnH), fui::Paint::solid(fui::Color::Black), 1, 8);
  target.text(makeRect(margin, btnY + confirmPadY, btnW,
                       target.lineHeight(fui::GfxRendererTarget::FONT_TITLE)),
              "Confirm", confirmText);
  if (!barFocused) {
    registerHit(makeRect(margin, btnY, btnW, btnH), ACTION_OVERLAY_ROW, kRowConfirm);
  }
}

void Ao3FilterPanel::renderOverlay() {
  uiHost_.renderUi();

  // Preserve exact checkerboard dimming over idle search placeholder and disabled rows
  const int screenWidth = renderer_.getScreenWidth();
  const int startY = kOverlayTopY;
  const int margin = kBarMargin;
  const bool isTouch = mappedInput_.hasTouch();

  const auto& searchSpec = rowSpec(kRowSearch);
  const bool searchSelected = (overlayRowIndex_ == kRowSearch);
  const bool inChipsMode = (searchSelected && barFocus_ == BarFocus::Chips);
  if (!inChipsMode && !searchSelected && !hasPendingSearch()) {
    const int barX = margin;
    const int barY = startY + searchSpec.y;
    const int barW = screenWidth - (2 * margin);
    const int barH = searchSpec.h;
    for (int py = barY + 4; py < barY + barH - 4; py++) {
      for (int px = barX + 10; px < barX + barW - 10; px++) {
        if ((px + py) % 2 == 0) renderer_.drawPixel(px, py, false);
      }
    }
  }

  const int lineH = renderer_.getLineHeight(UI_10_FONT_ID);
  for (int r = kRowFandom; r <= kRowOrder; ++r) {
    if (!isRowDisabled(r)) continue;
    const auto& spec = rowSpec(r);
    const int boxY = startY + spec.y;
    const int textPadY = isTouch ? std::max(0, (spec.h - lineH) / 2) : 6;
    const int rowY = boxY + textPadY;
    for (int py = rowY; py < rowY + lineH; py++) {
      for (int px = margin + 12; px < screenWidth - margin - 12; px++) {
        if ((px + py) % 2 == 0) renderer_.drawPixel(px, py, false);
      }
    }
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

  const uint64_t requiredSize = static_cast<uint64_t>(INDEX_HEADER_SIZE) +
                                static_cast<uint64_t>(recordCount) * sizeof(CompactIndexRecord);
  if (memcmp(magic, "AO3X", 4) != 0 || version != 1 || f.fileSize64() < requiredSize) {
    f.close();
    return;
  }

  // Over-capacity indexes remain browsable but only the device-safe prefix is loaded.
  f.seek(INDEX_HEADER_SIZE);

  CompactIndexRecord rec;
  const uint16_t recordsToRead = std::min<uint16_t>(recordCount, MAX_LIBRARY_BOOKS);
  for (uint16_t i = 0; i < recordsToRead; i++) {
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

  const uint64_t requiredSize = static_cast<uint64_t>(INDEX_HEADER_SIZE) +
                                static_cast<uint64_t>(recordCount) * sizeof(CompactIndexRecord);
  if (memcmp(magic, "AO3X", 4) != 0 || version != 1 || f.fileSize64() < requiredSize) {
    f.close();
    return;
  }

  f.seek(INDEX_HEADER_SIZE);

  CompactIndexRecord rec;
  const uint16_t recordsToRead = std::min<uint16_t>(recordCount, MAX_LIBRARY_BOOKS);
  for (uint16_t i = 0; i < recordsToRead; i++) {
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
    if ((pendingState_.readingStatusMask & 0x07) == 0) {
      pendingState_.readingStatusMask = 0x07;
    }
    overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, +1);
  } else if (state_ == State::SAVED_SEARCH_PICKER) {
    barFocus_ = BarFocus::None;
    if (overlayRowIndex_ == kRowSavedSearches) {
      overlayRowIndex_ = nextSelectableRow(overlayRowIndex_, +1);
    }
  }
  pickerRowItems_.clear();
  state_ = State::OVERLAY;
  setupOverlayUi();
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

  restoreScaleFonts();
  uiHost_.resetUi();
  uiHost_.app.on(ACTION_PICKER_ROW, &Ao3FilterPanel::onPickerRowActionTrampoline, this);
  uiHost_.app.setScreen(&Ao3FilterPanel::pickerScreenTrampoline, this);

  state_ = newState;
}

void Ao3FilterPanel::syncRatingStatusItems() {
  if (pickerRowItems_.size() != 8) return;
  pickerRowItems_[0].toggleChecked = (pendingState_.explicitFilter == 1);
  pickerRowItems_[1].toggleChecked = (pendingState_.explicitFilter == 2);
  pickerRowItems_[2].toggleChecked = (pendingState_.statusMask & 0x01) != 0;
  pickerRowItems_[3].toggleChecked = (pendingState_.statusMask & 0x02) != 0;
  pickerRowItems_[4].toggleChecked = (pendingState_.statusMask & 0x04) != 0;
  pickerRowItems_[5].toggleChecked = (pendingState_.readingStatusMask & 0x01) != 0;
  pickerRowItems_[6].toggleChecked = (pendingState_.readingStatusMask & 0x02) != 0;
  pickerRowItems_[7].toggleChecked = (pendingState_.readingStatusMask & 0x04) != 0;
}

void Ao3FilterPanel::launchRatingStatusPicker() {
  static constexpr const char* kLabels[8] = {
      "Explicit Only",
      "Exclude Explicit",
      "Completed",
      "WIPs",
      "One-Shots",
      "Unread",
      "Reading",
      "Finished",
  };
  pickerItems_.assign(kLabels, kLabels + 8);
  pickerRowItems_.clear();
  pickerRowItems_.resize(8);
  for (int i = 0; i < 8; ++i) {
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

  restoreScaleFonts();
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
        case 4: pickerRowItems_[i].sectionHeading = "Additional Tags"; break;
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

  restoreScaleFonts();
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
      pendingState_.readingStatusMask ^= 0x01;
    } else if (selectedIndex == 6) {
      pendingState_.readingStatusMask ^= 0x02;
    } else if (selectedIndex == 7) {
      pendingState_.readingStatusMask ^= 0x04;
    }
    if (selectedIndex >= 0 && selectedIndex < 8) {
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
  pickerRowItems_.clear();
  state_ = State::OVERLAY;
  setupOverlayUi();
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
