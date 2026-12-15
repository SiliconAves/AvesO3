#pragma once

#include <cstdint>
#include <string>
#include <vector>

class Ao3TagText {
 public:
  static constexpr const char* TSV_PATH = "/.crosspoint/ao3_tag_text.tsv";

  // Appends a full ("F") tag line using <dc:subject> values from content.opf.
  static void appendFull(uint32_t cacheHash, const std::vector<std::string>& subjects);

  // Appends an unchecked fallback ("") tag line using the 4 tags from Ao3LibraryMetadata.
  static void appendFallback(uint32_t cacheHash, const char tags[4][48]);

  // Appends a checked ("F") tag line using the 4 fallback tags when content.opf has no
  // <dc:subject> entries, preventing repeated OPF retries on tagless fics.
  static void appendCheckedWithFallback(uint32_t cacheHash, const char tags[4][48]);

  // Marks all active TSV lines for cacheHash as tombstoned ('#') in place.
  static void tombstoneHash(uint32_t cacheHash);

  // Scans TSV coverage against live indexes, compacts stale rows if >= 50,
  // and queues any missing backfill/OPF upgrades.
  static void beginMaintenance();

  // Returns true while fallback backfill or silent OPF upgrades remain queued.
  static bool hasPendingMaintenance();

  // Resets the idle timer so background OPF ZIP reads pause during user input.
  static void notifyUserActivity();

  // Runs one non-blocking maintenance slice when idle.
  static void tickMaintenance(bool allowOpfUpgrade);

  // Returns sorted cacheHashes whose latest live TSV row matches every folded needle.
  static std::vector<uint32_t> findMatchingHashes(const std::vector<std::string>& foldedNeedles);

  // Releases maintenance queues (call before launching Ao3IndexActivity or on exit).
  static void freeMemory();
};