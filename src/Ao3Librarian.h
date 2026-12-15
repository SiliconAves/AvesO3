#pragma once

#include <string>
#include <vector>
#include "Ao3LibraryMetadata.h"

#include "Ao3CompactIndexRecord.h"
#include "Ao3Paths.h"

class Epub;

/**
 * @brief Utility class to scrape AO3 metadata from an EPUB file.
 * Handles FanFicFare-exported AO3 EPUBs and AO3-download (Calibre-style) EPUBs.
 */
class Ao3Librarian {
 public:
  /**
   * @brief True if spine 0 looks like an AO3-download preface (no ao3WorkId in OPF).
   */
  static bool sniffNativeAo3Preface(const Epub& epub);

  struct BatchIndexState {
    uint16_t recordCount = 0;
    uint32_t nextSequence = 0;
    std::vector<uint16_t> freeSlots;
    size_t freeSlotCursor = 0;

    void reset() {
      recordCount = 0;
      nextSequence = 0;
      freeSlots.clear();
      freeSlotCursor = 0;
    }
  };

  /**
   * @brief Scrapes metadata from the given EPUB and saves it to the sidecar.
   * @param epub The EPUB object (must be loaded).
   * @param force If true, overwrites existing library info.
   * @param batchState Optional pre-scanned index state for O(1) batch inserts.
   * @return true if successful or if info already exists.
   */
  static bool scrape(const Epub& epub, bool force = false, BatchIndexState* batchState = nullptr,
                     const std::vector<uint64_t>* excludedWorkIds = nullptr,
                     bool* skippedByWorkId = nullptr,
                     uint64_t expectedWorkIdHash = 0,
                     std::string* actualWorkId = nullptr,
                     bool updateBaseline = true);

  /**
   * @brief Reads the library info sidecar if it exists.
   * @param epub The EPUB object.
   * @param meta Out parameter for metadata.
   * @return true if metadata was found and is valid.
   */
  static bool getLibraryInfo(const Epub& epub, Ao3LibraryMetadata& meta);

  /**
   * @brief Scans the device cache for all identified AO3 fics.
   * @param out Vector to populate with metadata.
   */
  static void scanGlobalLibrary(std::vector<Ao3LibraryMetadata>& out);

  /**
   * @brief Quick check to see if any AO3 library info exists.
   */
  static bool hasAnyAo3Fics();

  /**
   * @brief Helper to map AO3 string ratings to our char codes.
   */
  static char mapRating(const char* ratingStr);

  /**
   * @brief Helper to map AO3 warning strings to our codes.
   */
  static char mapWarning(const char* warningStr);

  /**
   * @brief Writes a compact record into the unified index file.
   */
  static bool writeIndexRecord(const CompactIndexRecord& rec,
                               const char* indexPath = Ao3Paths::MAIN_INDEX,
                               BatchIndexState* batchState = nullptr);

  /**
   * @brief Marks a record as tombstoned (deleted) in the index.
   */
  static bool tombstoneRecord(const std::string& epubPath);
  static bool setRecordFinished(const std::string& epubPath, bool finished);
  static bool setRecordStatus(const std::string& epubPath, uint8_t status);

  enum class IndexHealth : uint8_t { MISSING, VALID, OVER_CAPACITY, CORRUPT };
  struct IndexInfo {
    IndexHealth health = IndexHealth::MISSING;
    uint16_t recordCount = 0;
    uint16_t liveCount = 0;
    uint32_t nextSequence = 0;
  };

  static bool inspectIndex(const char* indexPath, IndexInfo& info);
  static bool isIndexWritable(const char* indexPath);
  static bool hasLiveHash(const char* indexPath, uint32_t cacheHash);
  static bool readLiveHash(const char* indexPath, uint32_t cacheHash, CompactIndexRecord& out);
  static bool tombstoneHash(const char* indexPath, uint32_t cacheHash);
  static const char* owningIndex(uint32_t cacheHash);
  static bool transferRecord(uint32_t cacheHash, const char* destinationIndex);
  static bool readPathForHash(uint32_t cacheHash, std::string& path);
  static void collectWorkIdHashes(const char* indexPath, std::vector<uint64_t>& out);
  static bool findWorkId(uint64_t workIdHash, std::string& existingPath, uint64_t& existingSize);

  /**
   * @brief Number of live (non-tombstoned) records in an index.
   * @return 0 if the index file does not exist, -1 if it is unreadable or corrupt.
   */
  static int liveCount(const char* indexPath = Ao3Paths::MAIN_INDEX);

  /**
   * @brief True if the index can take another record. An unreadable or corrupt
   *        index counts as having room, since writeIndexRecord recreates it.
   */
  static bool hasRoom(const char* indexPath = Ao3Paths::MAIN_INDEX) {
    const int count = liveCount(indexPath);
    return count >= 0 && count < MAX_LIBRARY_BOOKS && isIndexWritable(indexPath);
  }

  /**
   * @brief Copies the live record for epubPath out of the index that owns that path.
   * @return false if the index is missing/corrupt or no live record matches.
   */
  static bool readRecord(const std::string& epubPath, CompactIndexRecord& out);

  /**
   * @brief Tombstones any index record whose epub file or ao3_library_info
   *        sidecar no longer exists on disk (e.g. book was moved/renamed).
   * @return Number of records tombstoned, or -1 on index open failure.
   */
   static int sanitizeIndex(const char* indexPath = Ao3Paths::MAIN_INDEX,
                            int* statusesResolved = nullptr);

 private:
  /**
   * @brief Internal parser that handles the HTML streaming and anchor searching.
   */
  static bool parseTitlePage(const Epub& epub,
                             Ao3LibraryMetadata& meta,
                             std::string& scrapedWorkId,
                             std::string& scrapedDate,
                             char* scrapedFandom,
                             char* scrapedRel1,
                             char* scrapedRel2);
};
