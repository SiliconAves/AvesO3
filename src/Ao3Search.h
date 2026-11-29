#pragma once

#include <LibraryText.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>

#include "Ao3ViewEntry.h"

enum : uint8_t { SEARCH_TITLE = 1, SEARCH_AUTHOR = 2, SEARCH_SERIES = 4, SEARCH_ALL = 7 };

// Index matches chip order in Ao3FilterPanel: All, Title, Author, Series
constexpr uint8_t kSearchFields[] = {SEARCH_ALL, SEARCH_TITLE, SEARCH_AUTHOR, SEARCH_SERIES};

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

  static SearchFilter from(const char* query, uint8_t scope) {
    SearchFilter s;
    s.needle = library::fold(query);
    s.fields = kSearchFields[scope % 4];
    return s;
  }

  bool active() const { return !needle.empty(); }

  bool matches(const CompactIndexRecord& r) const {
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