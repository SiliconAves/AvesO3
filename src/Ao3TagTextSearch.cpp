#include "Ao3TagTextSearch.h"

#include <Arduino.h>
#include <HalStorage.h>

#include <algorithm>
#include <cctype>

namespace {

int hexDigit(char value) {
  if (value >= '0' && value <= '9') return value - '0';
  if (value >= 'a' && value <= 'f') return value - 'a' + 10;
  if (value >= 'A' && value <= 'F') return value - 'A' + 10;
  return -1;
}

char foldByte(char value) {
  const unsigned char byte = static_cast<unsigned char>(value);
  return byte < 0x80 ? static_cast<char>(std::tolower(byte)) : value;
}

}  // namespace

namespace Ao3TagTextSearch {

void collectMatches(const std::string& query, std::vector<uint32_t>& hashes) {
  if (query.empty() || !Storage.exists(PATH)) return;
  std::string needle;
  needle.reserve(query.size());
  for (const char value : query) needle.push_back(foldByte(value));
  if (needle.empty()) return;

  HalFile file;
  if (!Storage.openFileForRead("AO3T", PATH, file)) return;
  uint32_t hash = 0;
  int hexCount = 0;
  int tabCount = 0;
  size_t matched = 0;
  bool invalidHash = false;
  bool lineMatched = false;
  // SD per-byte reads are extremely costly on ESP32; match within a bounded
  // buffer, preserving state across block and TSV row boundaries.
  uint8_t buffer[512];
  while (file.available()) {
    const int n = file.read(buffer, sizeof(buffer));
    if (n <= 0) break;
    for (int pos = 0; pos < n; ++pos) {
      const char value = static_cast<char>(buffer[pos]);
      if (value == '\r') continue;
      if (value == '\n') {
        if (lineMatched && !invalidHash && hexCount == 8) hashes.push_back(hash);
        hash = 0;
        hexCount = 0;
        tabCount = 0;
        matched = 0;
        invalidHash = false;
        lineMatched = false;
        continue;
      }
      if (hexCount < 8) {
        const int digit = hexDigit(value);
        if (digit < 0) invalidHash = true;
        else hash = (hash << 4) | static_cast<uint32_t>(digit);
        hexCount++;
        continue;
      }
      if (value == '\t') {
        tabCount++;
        matched = 0;
        continue;
      }
      if (tabCount < 2 || lineMatched || invalidHash) continue;
      const char folded = foldByte(value);
      if (folded == needle[matched]) {
        matched++;
        if (matched == needle.size()) lineMatched = true;
      } else {
        matched = (folded == needle[0]) ? 1 : 0;
      }
    }
    yield();
  }
  if (lineMatched && !invalidHash && hexCount == 8) hashes.push_back(hash);
  file.close();
  std::sort(hashes.begin(), hashes.end());
  hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
}

}  // namespace Ao3TagTextSearch
