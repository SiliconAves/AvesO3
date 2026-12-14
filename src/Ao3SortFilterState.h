#pragma once
#include <stdint.h>

enum class SortMode : uint8_t {
    ALPHABETIC  = 0,
    WORD_COUNT  = 1,
    DATE_ADDED  = 2,
    SERIES      = 3,
    AUTHOR      = 4
};

struct SortFilterState {
    char     fandom[32] = {};
    char     relationship[32] = {};
    bool     relationshipNoneOnly = false;
    SortMode sortMode = SortMode::ALPHABETIC;
    bool     ascending = true;
    char     query[32] = {};
    uint8_t  searchIn = 0;        // 0 = All, 1 = Title, 2 = Author, 3 = Series
    uint8_t  explicitFilter = 0;  // 0 = Any, 1 = Explicit Only, 2 = Exclude Explicit
    uint8_t  statusMask = 0x07;   // bit 0 = Completed, bit 1 = WIPs, bit 2 = One-Shots
    uint8_t  readingStatusMask = 0x07;  // bit 0 = Unread, bit 1 = Reading, bit 2 = Finished
};
