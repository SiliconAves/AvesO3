#ifndef AO3_LIBRARY_METADATA_H
#define AO3_LIBRARY_METADATA_H

#include <stdint.h>
#include <cstring>

/**
 * @brief Binary structure for AO3 sidecar metadata (v4).
 * Expanded to include core metadata for fast global library scanning.
 * Total size: ~1232 bytes.
 * Magic: 'AO3L'
 */
struct Ao3LibraryMetadata {
  char magic[4];          // 'AO3L'
  uint8_t version;        // 10
  char rating;            // G, T, M, E, -
  char warning;           // !, ?, -, B
  uint8_t isCompleted;    // 0 or 1
  uint32_t wordCount;
  uint16_t chapterCount;
  uint16_t seriesPart;
  char seriesName[128];
  char summary[512];
  char _legacyTags[4][16]; // Kept at offset 656 so filepath and later fields never shift

  // Expanded for fast scanning
  char filepath[256];     // Absolute path to the .epub file
  char title[128];        // Book title
  char author[128];       // Book author
  char updatedDate[12];   // Last updated date YYYY-MM-DD
  char fandom[32];        // Fandom string (v9)
  uint16_t totalChapters; // Total planned chapters (0 = unknown '?') (v10)
  char tags[4][48];       // Full tags (with AU- / I/R shortening) for dynamic card truncation

  Ao3LibraryMetadata() {
    magic[0] = 'A'; magic[1] = 'O'; magic[2] = '3'; magic[3] = 'L';
    version = 10;
    rating = '-';
    warning = 0;
    isCompleted = 0;
    wordCount = 0;
    chapterCount = 0;
    seriesPart = 0;
    memset(seriesName, 0, sizeof(seriesName));
    memset(summary, 0, sizeof(summary));
    memset(_legacyTags, 0, sizeof(_legacyTags));
    memset(filepath, 0, sizeof(filepath));
    memset(title, 0, sizeof(title));
    memset(author, 0, sizeof(author));
    memset(updatedDate, 0, sizeof(updatedDate));
    memset(fandom, 0, sizeof(fandom));
    totalChapters = 0;
    memset(tags, 0, sizeof(tags));
  }

  bool isValid() const {
    return magic[0] == 'A' && magic[1] == 'O' && magic[2] == '3' && magic[3] == 'L' &&
           (version == 9 || version == 10);
  }

  void normalizeAfterRead(int bytesRead) {
    if (bytesRead < static_cast<int>(sizeof(Ao3LibraryMetadata))) {
      memset(tags, 0, sizeof(tags));
      for (int i = 0; i < 4; i++) {
        memcpy(tags[i], _legacyTags[i], sizeof(_legacyTags[i]));
        tags[i][sizeof(_legacyTags[i]) - 1] = '\0';
      }
    }
  }
};

#endif
