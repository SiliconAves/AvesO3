#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct SavedSearchEntry {
  char query[32] = {};
  uint8_t scope = 0;  // 0 = All, 1 = Title, 2 = Author, 3 = Series, 4 = Additional Tags
};

class Ao3SavedSearchStore {
 public:
  static constexpr const char* kPath = "/.crosspoint/ao3_saved_searches.json";
  static constexpr size_t kMaxEntries = 32;

  static void load();
  static void unload();

  static const std::vector<SavedSearchEntry>& entries();
  static bool contains(const char* query, uint8_t scope);
  static bool toggle(const char* query, uint8_t scope);  // true = saved, false = removed
  static void removeAt(size_t index);
  static std::string formatLabel(const SavedSearchEntry& entry);

 private:
  static void ensureLoaded();
  static void save();
  static void sortEntries();

  static std::vector<SavedSearchEntry> entries_;
  static bool loaded_;
};