#include "Ao3SavedSearchStore.h"

#include <ArduinoJson.h>
#include <HalStorage.h>

#include <algorithm>
#include <cstring>

std::vector<SavedSearchEntry> Ao3SavedSearchStore::entries_;
bool Ao3SavedSearchStore::loaded_ = false;

namespace {

// Sort order: Tags (0) -> Author (1) -> Series (2) -> Title (3) -> All (4, legacy)
int scopeSortRank(uint8_t scope) {
  switch (scope) {
    case 4: return 0;  // Tags
    case 2: return 1;  // Author
    case 3: return 2;  // Series
    case 1: return 3;  // Title
    case 0: return 4;  // All (legacy)
    default: return 5;
  }
}

}  // namespace

void Ao3SavedSearchStore::ensureLoaded() {
  if (!loaded_) load();
}

void Ao3SavedSearchStore::load() {
  entries_.clear();
  loaded_ = true;

  if (!Storage.exists(kPath)) return;

  String json = Storage.readFile(kPath);
  if (json.isEmpty()) return;

  JsonDocument doc;
  if (deserializeJson(doc, json)) return;

  JsonArray arr = doc["searches"].as<JsonArray>();
  if (arr.isNull()) return;

  for (JsonObject obj : arr) {
    if (entries_.size() >= kMaxEntries) break;
    const char* q = obj["query"] | "";
    if (q[0] == '\0') continue;

    SavedSearchEntry entry;
    strncpy(entry.query, q, sizeof(entry.query) - 1);
    entry.query[sizeof(entry.query) - 1] = '\0';
    entry.scope = static_cast<uint8_t>((obj["scope"] | 0) % 5);
    entries_.push_back(entry);
  }
  sortEntries();
}

void Ao3SavedSearchStore::unload() {
  entries_.clear();
  entries_.shrink_to_fit();
  loaded_ = false;
}

void Ao3SavedSearchStore::save() {
  JsonDocument doc;
  JsonArray arr = doc["searches"].to<JsonArray>();
  for (const auto& entry : entries_) {
    JsonObject obj = arr.add<JsonObject>();
    obj["query"] = entry.query;
    obj["scope"] = entry.scope;
  }

  String json;
  serializeJson(doc, json);
  Storage.writeFile(kPath, json);
}

void Ao3SavedSearchStore::sortEntries() {
  std::sort(entries_.begin(), entries_.end(),
            [](const SavedSearchEntry& a, const SavedSearchEntry& b) {
              const int rankA = scopeSortRank(a.scope);
              const int rankB = scopeSortRank(b.scope);
              if (rankA != rankB) return rankA < rankB;
              return strcasecmp(a.query, b.query) < 0;
            });
}

const std::vector<SavedSearchEntry>& Ao3SavedSearchStore::entries() {
  ensureLoaded();
  return entries_;
}

bool Ao3SavedSearchStore::contains(const char* query, uint8_t scope) {
  if (!query || query[0] == '\0') return false;
  ensureLoaded();
  const uint8_t normScope = static_cast<uint8_t>(scope % 5);
  for (const auto& entry : entries_) {
    if (entry.scope == normScope && strcasecmp(entry.query, query) == 0) {
      return true;
    }
  }
  return false;
}

bool Ao3SavedSearchStore::toggle(const char* query, uint8_t scope) {
  if (!query || query[0] == '\0') return false;
  ensureLoaded();
  const uint8_t normScope = static_cast<uint8_t>(scope % 5);

  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    if (it->scope == normScope && strcasecmp(it->query, query) == 0) {
      entries_.erase(it);
      save();
      return false;
    }
  }

  if (entries_.size() >= kMaxEntries) return false;

  SavedSearchEntry entry;
  strncpy(entry.query, query, sizeof(entry.query) - 1);
  entry.query[sizeof(entry.query) - 1] = '\0';
  entry.scope = normScope;
  entries_.push_back(entry);
  sortEntries();
  save();
  return true;
}

void Ao3SavedSearchStore::removeAt(size_t index) {
  ensureLoaded();
  if (index >= entries_.size()) return;
  entries_.erase(entries_.begin() + index);
  save();
}

std::string Ao3SavedSearchStore::formatLabel(const SavedSearchEntry& entry) {
  const char* prefix = "";
  switch (entry.scope) {
    case 1: prefix = "[Title] "; break;
    case 2: prefix = "[Author] "; break;
    case 3: prefix = "[Series] "; break;
    case 4: prefix = "[Tag] "; break;
    default: break;  // All: no square bracket category
  }
  std::string label(prefix);
  label += entry.query;
  return label;
}