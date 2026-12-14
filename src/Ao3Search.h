#pragma once

#include <LibraryText.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "Ao3ViewEntry.h"

enum : uint8_t {
  SEARCH_TITLE = 1,
  SEARCH_AUTHOR = 2,
  SEARCH_SERIES = 4,
  SEARCH_ALL = 7,
  SEARCH_TAG = 8
};

constexpr uint8_t kSearchScopeCount = 5;

// Index matches chip order in Ao3FilterPanel: All, Title, Author, Series, Tags
constexpr uint8_t kSearchFields[kSearchScopeCount] = {
    SEARCH_ALL, SEARCH_TITLE, SEARCH_AUTHOR, SEARCH_SERIES, SEARCH_TAG};

// Fold src into out (NUL-terminated), returning length.
// ASCII fast path matches library::fold(); non-ASCII falls back to library::fold().
inline size_t foldInto(char* out, size_t cap, const char* src) {
  if (cap == 0) return 0;
  for (const char* p = src; *p; ++p) {
    if (static_cast<uint8_t>(*p) >= 0x80) {
      const std::string f = library::fold(src);
      const size_t n = std::min(f.size(), cap - 1);
      memcpy(out, f.data(), n);
      out[n] = '\0';
      return n;
    }
  }
  size_t o = 0;
  bool gap = false;
  for (; *src && o + 2 < cap; ++src) {
    const uint8_t c = static_cast<uint8_t>(*src);
    if (isalnum(c) || c == '\'') {
      if (gap && o) out[o++] = ' ';
      gap = false;
      out[o++] = static_cast<char>(tolower(c));
    } else if (o) {
      gap = true;
    }
  }
  out[o] = '\0';
  return o;
}

struct SearchFilter {
  std::string needle;  // folded query; empty = no search
  uint8_t fields = SEARCH_ALL;
  std::vector<uint32_t> tagMatches;  // sorted cacheHashes when fields == SEARCH_TAG

  static SearchFilter from(const char* query, uint8_t scope) {
    SearchFilter s;
    s.needle = library::fold(query);
    s.fields = kSearchFields[scope % kSearchScopeCount];
    return s;
  }

  bool active() const { return !needle.empty(); }

  bool matches(const CompactIndexRecord& r) const {
    if (fields == SEARCH_TAG) {
      return std::binary_search(tagMatches.begin(), tagMatches.end(), r.cacheHash);
    }
    char hay[128];  // title (63) + author (31) + seriesName (31) + 2 separators
    size_t n = 0;
    auto add = [&](const char* s) {
      if (n && n + 1 < sizeof(hay)) hay[n++] = ' ';
      n += foldInto(hay + n, sizeof(hay) - n, s);
    };
    if (fields & SEARCH_TITLE) add(r.title);
    if (fields & SEARCH_AUTHOR) add(r.author);
    if (fields & SEARCH_SERIES) add(r.seriesName);
    return library::matchesQuery(std::string_view(hay, n), needle);
  }
};

// OR within Author / Title / Series / All buckets; AND across buckets (and any future Tag filters).
inline bool matchesSearchFilters(const std::vector<SearchFilter>& filters,
                                 const CompactIndexRecord& r) {
  bool hasAll = false, matchedAll = false;
  bool hasTitle = false, matchedTitle = false;
  bool hasAuthor = false, matchedAuthor = false;
  bool hasSeries = false, matchedSeries = false;

  for (const auto& sf : filters) {
    if (!sf.active()) continue;
    switch (sf.fields) {
      case SEARCH_ALL:
        hasAll = true;
        if (!matchedAll && sf.matches(r)) matchedAll = true;
        break;
      case SEARCH_TITLE:
        hasTitle = true;
        if (!matchedTitle && sf.matches(r)) matchedTitle = true;
        break;
      case SEARCH_AUTHOR:
        hasAuthor = true;
        if (!matchedAuthor && sf.matches(r)) matchedAuthor = true;
        break;
      case SEARCH_SERIES:
        hasSeries = true;
        if (!matchedSeries && sf.matches(r)) matchedSeries = true;
        break;
      default:
        // Future multi-value scopes (e.g. tags) require every filter to match (AND)
        if (!sf.matches(r)) return false;
        break;
    }
  }

  if (hasAll && !matchedAll) return false;
  if (hasTitle && !matchedTitle) return false;
  if (hasAuthor && !matchedAuthor) return false;
  if (hasSeries && !matchedSeries) return false;
  return true;
}