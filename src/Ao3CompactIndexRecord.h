#pragma once
#include <stdint.h>

#pragma pack(push, 1)
struct CompactIndexRecord {
    char     title[64];         // truncated title
    char     author[32];        // truncated author
    uint32_t wordCount;         // from scraping
    uint32_t addedSequence;     // monotonically increasing counter assigned at index write time
    char     seriesName[32];    // from scraping
    uint16_t seriesPart;        // position within series, 0 if none
    char     fandom[32];        // scraped from epub HTML
    char     relationship1[32]; // primary pairing — scraped from epub HTML
    char     relationship2[32]; // secondary pairing — scraped from epub HTML
    uint32_t cacheHash;         // uint32_t cast of std::hash<std::string>{}(epubPath)
    uint8_t  flags;             // bitmask: see AO3_FLAG_* constants below
};
#pragma pack(pop)

// Exactly 239 bytes on disk
static_assert(sizeof(CompactIndexRecord) == 239, "CompactIndexRecord must be exactly 239 bytes");

constexpr uint8_t AO3_FLAG_TOMBSTONE = 0x01;  // bit 0: deleted
constexpr uint8_t AO3_FLAG_FINISHED  = 0x02;  // bit 1: marked finished by user
constexpr uint8_t AO3_FLAG_EXPLICIT  = 0x04;  // bit 2: rating == 'E'
constexpr uint8_t AO3_FLAG_COMPLETED = 0x08;  // bit 3: work is complete
constexpr uint8_t AO3_FLAG_ONESHOT   = 0x10;  // bit 4: complete && chapterCount == 1
constexpr uint8_t AO3_FLAG_HAS_META  = 0x20;  // bit 5: bits 2..4 populated
// Bits 6-7 cache the broad reading category. Zero means an older record whose
// progress sidecar must be consulted; 1=Unread, 2=Reading, 3=Finished.
constexpr uint8_t AO3_FLAG_READING_CATEGORY_MASK = 0xC0;
constexpr uint8_t AO3_READING_CATEGORY_UNKNOWN   = 0x00;
constexpr uint8_t AO3_READING_CATEGORY_UNREAD    = 0x40;
constexpr uint8_t AO3_READING_CATEGORY_READING   = 0x80;
constexpr uint8_t AO3_READING_CATEGORY_FINISHED  = 0xC0;

#if defined(BOARD_HAS_PSRAM)
constexpr uint16_t MAX_LIBRARY_BOOKS = 2000;
#else
constexpr uint16_t MAX_LIBRARY_BOOKS = 1000;
#endif
constexpr uint32_t INDEX_HEADER_SIZE = 12;

inline uint32_t offsetOf(uint16_t i) {
    return INDEX_HEADER_SIZE + i * (uint32_t)sizeof(CompactIndexRecord);
}
