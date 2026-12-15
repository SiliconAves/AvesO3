#include "Ao3TagText.h"

#include <Arduino.h>
#include <Epub.h>
#include <HalStorage.h>
#include <Logging.h>

#include "Ao3Search.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "Ao3CompactIndexRecord.h"
#include "Ao3LibraryMetadata.h"
#include "Ao3Paths.h"

namespace {

constexpr const char* kTempTsvPath = "/.crosspoint/ao3_tag_text.tsv.tmp";
constexpr size_t kCompactStaleThreshold = 50;

constexpr uint32_t kInitialDelayMs = 800;
constexpr uint32_t kOpfCooldownMs = 250;
constexpr uint32_t kUserIdlePauseMs = 1000;
constexpr size_t kFallbackBatchPerTick = 8;

std::vector<uint32_t> pendingFallback_;
std::vector<uint32_t> pendingOpfUpgrade_;

uint32_t maintenanceStartMs_ = 0;
uint32_t lastOpfMs_ = 0;
uint32_t lastUserActivityMs_ = 0;

bool equalsIgnoreCase(const std::string& a, const char* b) {
  size_t i = 0;
  for (; i < a.size() && b[i] != '\0'; ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return i == a.size() && b[i] == '\0';
}

bool shouldKeepTag(const std::string& trimmed) {
  if (trimmed.empty()) return false;
  if (equalsIgnoreCase(trimmed, "Completed")) return false;
  if (equalsIgnoreCase(trimmed, "In-Progress")) return false;
  if (equalsIgnoreCase(trimmed, "Other")) return false;
  if (equalsIgnoreCase(trimmed, "Fanworks")) return false;
  return true;
}

std::string sanitizeTag(const std::string& raw) {
  std::string decoded;
  decoded.reserve(raw.size());

  for (size_t i = 0; i < raw.size();) {
    if (raw[i] == '&') {
      if (raw.compare(i, 5, "&amp;") == 0) {
        decoded.push_back('&');
        i += 5;
        continue;
      }
      if (raw.compare(i, 6, "&quot;") == 0) {
        decoded.push_back('"');
        i += 6;
        continue;
      }
      if (raw.compare(i, 5, "&#39;") == 0 || raw.compare(i, 6, "&apos;") == 0) {
        decoded.push_back('\'');
        i += (raw[i + 1] == '#') ? 5 : 6;
        continue;
      }
      if (raw.compare(i, 4, "&lt;") == 0) {
        decoded.push_back('<');
        i += 4;
        continue;
      }
      if (raw.compare(i, 4, "&gt;") == 0) {
        decoded.push_back('>');
        i += 4;
        continue;
      }
    }
    char c = raw[i++];
    if (c == '\t' || c == '\r' || c == '\n') c = ' ';
    decoded.push_back(c);
  }

  std::string clean;
  clean.reserve(decoded.size());
  bool prevSpace = true;
  for (char c : decoded) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!prevSpace) {
        clean.push_back(' ');
        prevSpace = true;
      }
    } else {
      clean.push_back(c);
      prevSpace = false;
    }
  }
  if (!clean.empty() && clean.back() == ' ') {
    clean.pop_back();
  }
  return clean;
}

void appendRow(uint32_t cacheHash, bool isFull, const std::vector<std::string>& rawTags) {
  std::vector<std::string> uniqueTags;
  uniqueTags.reserve(rawTags.size());

  for (const auto& raw : rawTags) {
    std::string clean = sanitizeTag(raw);
    if (!shouldKeepTag(clean)) continue;

    bool dup = false;
    for (const auto& existing : uniqueTags) {
      if (equalsIgnoreCase(existing, clean.c_str())) {
        dup = true;
        break;
      }
    }
    if (!dup) {
      uniqueTags.push_back(std::move(clean));
    }
  }

  char prefix[16];
  snprintf(prefix, sizeof(prefix), "%08x\t%s\t", static_cast<unsigned>(cacheHash),
           isFull ? "F" : "");

  std::string line(prefix);
  for (size_t i = 0; i < uniqueTags.size(); ++i) {
    if (i > 0) line += "; ";
    line += uniqueTags[i];
  }
  line.push_back('\n');

  HalFile f = Storage.open(Ao3TagText::TSV_PATH, O_WRONLY | O_CREAT | O_APPEND);
  if (!f) {
    LOG_ERR("AO3T", "Failed to open %s for append", Ao3TagText::TSV_PATH);
    return;
  }
  f.write(reinterpret_cast<const uint8_t*>(line.data()), line.size());
  f.close();
}

void appendFixedTags(uint32_t cacheHash, bool isFull, const char tags[4][48]) {
  if (cacheHash == 0) return;
  std::vector<std::string> list;
  list.reserve(4);
  for (int i = 0; i < 4; ++i) {
    if (tags[i][0] != '\0') {
      list.emplace_back(tags[i]);
    }
  }
  appendRow(cacheHash, isFull, list);
}

bool parseHexHash8(const char* s, uint32_t& outHash) {
  uint32_t val = 0;
  for (int i = 0; i < 8; ++i) {
    char c = s[i];
    uint32_t nibble = 0;
    if (c >= '0' && c <= '9') {
      nibble = static_cast<uint32_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      nibble = static_cast<uint32_t>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      nibble = static_cast<uint32_t>(c - 'A' + 10);
    } else {
      return false;
    }
    val = (val << 4) | nibble;
  }
  outHash = val;
  return true;
}

bool collectIndexHashes(const char* indexPath, std::vector<uint32_t>& outHashes) {
  if (!Storage.exists(indexPath)) return true;

  HalFile f;
  if (!Storage.openFileForRead("AO3T", indexPath, f)) return false;

  char magic[4];
  uint8_t version = 0;
  uint16_t recordCount = 0;
  uint32_t nextSeq = 0;
  uint8_t reserved = 0;

  const bool headerOk = f.read(magic, 4) == 4 && f.read(&version, 1) == 1 &&
                        f.read(reinterpret_cast<uint8_t*>(&recordCount), 2) == 2 &&
                        f.read(reinterpret_cast<uint8_t*>(&nextSeq), 4) == 4 &&
                        f.read(&reserved, 1) == 1;

  if (!headerOk || memcmp(magic, "AO3X", 4) != 0 || version != 1 ||
      recordCount > MAX_LIBRARY_BOOKS) {
    f.close();
    return false;
  }

  CompactIndexRecord rec;
  for (uint16_t i = 0; i < recordCount; ++i) {
    if (f.read(reinterpret_cast<uint8_t*>(&rec), sizeof(rec)) != sizeof(rec)) break;
    if (!(rec.flags & 0x01) && rec.cacheHash != 0) {
      outHashes.push_back(rec.cacheHash);
    }
  }
  f.close();
  return true;
}

void compactTsvFile(const std::vector<uint32_t>& allHashes,
                    const std::vector<uint32_t>& lastLineIndex) {
  HalFile inFile;
  if (!Storage.openFileForRead("AO3T", Ao3TagText::TSV_PATH, inFile)) return;

  HalFile outFile;
  if (!Storage.openFileForWrite("AO3T", kTempTsvPath, outFile)) {
    inFile.close();
    return;
  }

  uint32_t lineNum = 0;
  char prefix[12] = {};
  size_t prefixLen = 0;
  bool decided = false;
  bool keepCurrentLine = false;
  bool writeOk = true;
  uint8_t buf[512];

  auto decideLine = [&]() {
    keepCurrentLine = false;
    if (prefixLen >= 10 && prefix[8] == '\t') {
      uint32_t h = 0;
      if (parseHexHash8(prefix, h)) {
        auto it = std::lower_bound(allHashes.begin(), allHashes.end(), h);
        if (it != allHashes.end() && *it == h) {
          const size_t idx = static_cast<size_t>(it - allHashes.begin());
          if (lastLineIndex[idx] == lineNum) {
            keepCurrentLine = true;
          }
        }
      }
    }
    decided = true;
    if (keepCurrentLine && prefixLen > 0) {
      if (outFile.write(reinterpret_cast<const uint8_t*>(prefix), prefixLen) != prefixLen) {
        writeOk = false;
      }
    }
  };

  while (writeOk) {
    const int n = inFile.read(buf, sizeof(buf));
    if (n <= 0) break;

    int i = 0;
    while (i < n && writeOk) {
      if (!decided) {
        const char c = static_cast<char>(buf[i++]);
        prefix[prefixLen++] = c;
        if (c == '\n' || prefixLen >= 10) {
          decideLine();
        }
        if (c == '\n') {
          lineNum++;
          prefixLen = 0;
          decided = false;
          keepCurrentLine = false;
        }
      } else {
        int start = i;
        bool hitNewline = false;
        while (i < n) {
          if (buf[i++] == '\n') {
            hitNewline = true;
            break;
          }
        }
        if (keepCurrentLine) {
          const size_t span = static_cast<size_t>(i - start);
          if (outFile.write(buf + start, span) != span) {
            writeOk = false;
          }
        }
        if (hitNewline) {
          lineNum++;
          prefixLen = 0;
          decided = false;
          keepCurrentLine = false;
        }
      }
    }
    yield();
  }

  if (writeOk && !decided && prefixLen > 0) {
    decideLine();
    if (writeOk && keepCurrentLine) {
      const uint8_t nl = '\n';
      if (outFile.write(&nl, 1) != 1) writeOk = false;
    }
  } else if (writeOk && decided && keepCurrentLine) {
    const uint8_t nl = '\n';
    if (outFile.write(&nl, 1) != 1) writeOk = false;
  }

  inFile.close();
  outFile.close();

  if (!writeOk) {
    Storage.remove(kTempTsvPath);
    LOG_ERR("AO3T", "Failed while compacting %s", Ao3TagText::TSV_PATH);
    return;
  }

  Storage.remove(Ao3TagText::TSV_PATH);
  if (!Storage.rename(kTempTsvPath, Ao3TagText::TSV_PATH)) {
    LOG_ERR("AO3T", "Failed to rename compacted TSV into place");
  } else {
    LOG_INF("AO3T", "Compacted %s", Ao3TagText::TSV_PATH);
  }
}

bool readSidecarFilepath(uint32_t cacheHash, std::string& outFilepath) {
  outFilepath.clear();
  std::string infoPath = "/.crosspoint/epub_" + std::to_string(cacheHash) + "/ao3_library_info";
  HalFile f;
  if (!Storage.openFileForRead("AO3T", infoPath, f)) return false;

  static constexpr size_t kFilepathOffset = offsetof(Ao3LibraryMetadata, filepath);
  static constexpr size_t kFilepathLen = sizeof(Ao3LibraryMetadata::filepath);
  char buf[kFilepathLen] = {};

  if (f.seek(kFilepathOffset) && f.read(reinterpret_cast<uint8_t*>(buf), kFilepathLen - 1) > 0) {
    outFilepath = buf;
  }
  f.close();
  return !outFilepath.empty();
}

void writeFallbackFromSidecar(uint32_t cacheHash, bool markChecked) {
  std::string infoPath = "/.crosspoint/epub_" + std::to_string(cacheHash) + "/ao3_library_info";
  HalFile f;
  if (!Storage.openFileForRead("AO3T", infoPath, f)) {
    if (markChecked) appendRow(cacheHash, true, {});
    return;
  }

  auto meta = std::unique_ptr<Ao3LibraryMetadata>(new (std::nothrow) Ao3LibraryMetadata());
  if (!meta) {
    f.close();
    return;
  }

  const int bytesRead = f.read(reinterpret_cast<uint8_t*>(meta.get()), sizeof(Ao3LibraryMetadata));
  f.close();

  if (bytesRead <= 0) {
    if (markChecked) appendRow(cacheHash, true, {});
    return;
  }
  meta->normalizeAfterRead(bytesRead);
  if (!meta->isValid()) {
    if (markChecked) appendRow(cacheHash, true, {});
    return;
  }

  appendFixedTags(cacheHash, markChecked, meta->tags);
}

}  // namespace

void Ao3TagText::appendFull(uint32_t cacheHash, const std::vector<std::string>& subjects) {
  if (cacheHash == 0) return;
  appendRow(cacheHash, true, subjects);
}

void Ao3TagText::appendFallback(uint32_t cacheHash, const char tags[4][48]) {
  appendFixedTags(cacheHash, false, tags);
}

void Ao3TagText::appendCheckedWithFallback(uint32_t cacheHash, const char tags[4][48]) {
  appendFixedTags(cacheHash, true, tags);
}

void Ao3TagText::tombstoneHash(uint32_t cacheHash) {
  if (cacheHash == 0 || !Storage.exists(TSV_PATH)) return;

  HalFile f = Storage.open(TSV_PATH, O_RDWR);
  if (!f) return;

  char targetHex[9];
  snprintf(targetHex, sizeof(targetHex), "%08x", static_cast<unsigned>(cacheHash));

  std::vector<size_t> patchOffsets;
  size_t filePos = 0;
  size_t lineStart = 0;
  char prefix[10] = {};
  size_t prefixLen = 0;
  bool atLineStart = true;
  uint8_t buf[512];

  while (true) {
    const int n = f.read(buf, sizeof(buf));
    if (n <= 0) break;
    for (int i = 0; i < n; ++i) {
      const size_t byteOffset = filePos + static_cast<size_t>(i);
      if (atLineStart) {
        lineStart = byteOffset;
        prefixLen = 0;
        atLineStart = false;
      }
      if (prefixLen < 9) {
        prefix[prefixLen++] = static_cast<char>(buf[i]);
        if (prefixLen == 9 && prefix[8] == '\t' && memcmp(prefix, targetHex, 8) == 0) {
          patchOffsets.push_back(lineStart);
        }
      }
      if (buf[i] == '\n') {
        atLineStart = true;
      }
    }
    filePos += static_cast<size_t>(n);
    yield();
  }

  for (size_t off : patchOffsets) {
    if (f.seek(off)) {
      const uint8_t hashMark = '#';
      f.write(&hashMark, 1);
    }
  }
  f.close();
}

void Ao3TagText::beginMaintenance() {
  freeMemory();

  std::vector<uint32_t> allHashes;
  const bool mainOk = collectIndexHashes(Ao3Paths::MAIN_INDEX, allHashes);
  const bool bmOk = collectIndexHashes(Ao3Paths::BOOKMARKS_INDEX, allHashes);
  if (!mainOk || !bmOk) return;

  std::sort(allHashes.begin(), allHashes.end());
  allHashes.erase(std::unique(allHashes.begin(), allHashes.end()), allHashes.end());
  if (allHashes.empty()) return;

  // bit 0 (0x01): has any live row; bit 1 (0x02): has 'F' row
  std::vector<uint8_t> coverage(allHashes.size(), 0);
  std::vector<uint32_t> lastLineIndex(allHashes.size(), UINT32_MAX);
  size_t staleLines = 0;

  if (Storage.exists(TSV_PATH)) {
    HalFile f;
    if (Storage.openFileForRead("AO3T", TSV_PATH, f)) {
      uint32_t lineNum = 0;
      char linePrefix[16] = {};
      size_t prefixLen = 0;
      bool atLineStart = true;
      uint8_t buf[512];

      auto processLinePrefix = [&]() {
        if (prefixLen == 0) return;
        if (linePrefix[0] == '#') {
          staleLines++;
          return;
        }
        uint32_t h = 0;
        if (prefixLen < 10 || linePrefix[8] != '\t' || !parseHexHash8(linePrefix, h)) {
          staleLines++;
          return;
        }
        auto it = std::lower_bound(allHashes.begin(), allHashes.end(), h);
        if (it == allHashes.end() || *it != h) {
          staleLines++;
          return;
        }
        const size_t idx = static_cast<size_t>(it - allHashes.begin());
        if (coverage[idx] & 0x01) {
          staleLines++;
        }
        coverage[idx] |= 0x01;
        if (prefixLen >= 11 && linePrefix[9] == 'F' && linePrefix[10] == '\t') {
          coverage[idx] |= 0x02;
        }
        lastLineIndex[idx] = lineNum;
      };

      while (true) {
        const int n = f.read(buf, sizeof(buf));
        if (n <= 0) break;
        for (int i = 0; i < n; ++i) {
          const char c = static_cast<char>(buf[i]);
          if (c == '\n') {
            processLinePrefix();
            lineNum++;
            memset(linePrefix, 0, sizeof(linePrefix));
            prefixLen = 0;
            atLineStart = true;
          } else if (atLineStart) {
            if (prefixLen < sizeof(linePrefix) - 1) {
              linePrefix[prefixLen++] = c;
            }
          }
        }
        yield();
      }
      if (prefixLen > 0) {
        processLinePrefix();
      }
      f.close();

      if (staleLines >= kCompactStaleThreshold) {
        compactTsvFile(allHashes, lastLineIndex);
      }
    }
  }

  std::vector<uint32_t>().swap(lastLineIndex);

  for (size_t i = 0; i < allHashes.size(); ++i) {
    if (!(coverage[i] & 0x01)) {
      pendingFallback_.push_back(allHashes[i]);
    }
    if (!(coverage[i] & 0x02)) {
      pendingOpfUpgrade_.push_back(allHashes[i]);
    }
  }

  maintenanceStartMs_ = millis();
  lastOpfMs_ = 0;
  lastUserActivityMs_ = 0;
}

bool Ao3TagText::hasPendingMaintenance() {
  return !pendingFallback_.empty() || !pendingOpfUpgrade_.empty();
}

void Ao3TagText::notifyUserActivity() {
  lastUserActivityMs_ = millis();
}

void Ao3TagText::tickMaintenance(bool allowOpfUpgrade) {
  const uint32_t now = millis();

  if (!pendingFallback_.empty()) {
    size_t count = std::min(kFallbackBatchPerTick, pendingFallback_.size());
    while (count-- > 0) {
      uint32_t h = pendingFallback_.back();
      pendingFallback_.pop_back();
      writeFallbackFromSidecar(h, /*markChecked=*/false);
    }
    yield();
    return;
  }

  if (allowOpfUpgrade && !pendingOpfUpgrade_.empty()) {
    if (now - maintenanceStartMs_ < kInitialDelayMs) return;
    if (lastUserActivityMs_ != 0 && (now - lastUserActivityMs_) < kUserIdlePauseMs) return;
    if (lastOpfMs_ != 0 && (now - lastOpfMs_) < kOpfCooldownMs) return;

    uint32_t h = pendingOpfUpgrade_.back();
    pendingOpfUpgrade_.pop_back();

    std::string epubPath;
    if (readSidecarFilepath(h, epubPath) && Storage.exists(epubPath.c_str())) {
      Epub epub(epubPath, "/.crosspoint");
      std::vector<std::string> subjects;
      if (epub.readOpfSubjects(subjects) && !subjects.empty()) {
        appendFull(h, subjects);
      } else {
        writeFallbackFromSidecar(h, /*markChecked=*/true);
      }
    } else {
      appendRow(h, true, {});
    }

    lastOpfMs_ = millis();
    yield();
  }
}

std::vector<uint32_t> Ao3TagText::findMatchingHashes(
    const std::vector<std::string>& foldedNeedles) {
  std::vector<uint32_t> matchedHashes;
  if (foldedNeedles.empty()) return matchedHashes;

  if (!Storage.exists(TSV_PATH)) {
    beginMaintenance();
  }

  // Ensure any queued fallback rows are written to disk before scanning
  while (!pendingFallback_.empty()) {
    uint32_t h = pendingFallback_.back();
    pendingFallback_.pop_back();
    writeFallbackFromSidecar(h, /*markChecked=*/false);
    yield();
  }

  HalFile f;
  if (!Storage.openFileForRead("AO3T", TSV_PATH, f)) return matchedHashes;

  std::vector<std::pair<uint32_t, bool>> results;
  std::string lineBuf;
  lineBuf.reserve(512);
  std::string foldedBuf;
  foldedBuf.reserve(512);
  uint8_t buf[512];

  auto processLine = [&]() {
    if (lineBuf.size() < 10 || lineBuf[0] == '#' || lineBuf[8] != '\t') return;
    uint32_t h = 0;
    if (!parseHexHash8(lineBuf.c_str(), h) || h == 0) return;

    const size_t secondTab = lineBuf.find('\t', 9);
    if (secondTab == std::string::npos) return;

    const char* rawTags = lineBuf.c_str() + secondTab + 1;
    const size_t rawLen = lineBuf.size() - (secondTab + 1);
    foldedBuf.resize(rawLen + 16);
    const size_t foldedLen = foldInto(foldedBuf.data(), foldedBuf.size(), rawTags);
    const std::string_view foldedView(foldedBuf.data(), foldedLen);

    bool allMatch = true;
    for (const auto& needle : foldedNeedles) {
      if (!library::matchesQuery(foldedView, needle)) {
        allMatch = false;
        break;
      }
    }
    results.emplace_back(h, allMatch);
  };

  while (true) {
    const int n = f.read(buf, sizeof(buf));
    if (n <= 0) break;
    for (int i = 0; i < n; ++i) {
      const char c = static_cast<char>(buf[i]);
      if (c == '\n') {
        processLine();
        lineBuf.clear();
      } else if (c != '\r') {
        lineBuf.push_back(c);
      }
    }
    yield();
  }
  if (!lineBuf.empty()) {
    processLine();
  }
  f.close();

  // Keep only the latest live row per cacheHash
  std::stable_sort(results.begin(), results.end(),
                   [](const std::pair<uint32_t, bool>& a, const std::pair<uint32_t, bool>& b) {
                     return a.first < b.first;
                   });

  for (size_t i = 0; i < results.size(); ++i) {
    const bool isLastForHash =
        (i + 1 == results.size()) || (results[i].first != results[i + 1].first);
    if (isLastForHash && results[i].second) {
      matchedHashes.push_back(results[i].first);
    }
  }

  return matchedHashes;
}

void Ao3TagText::freeMemory() {
  std::vector<uint32_t>().swap(pendingFallback_);
  std::vector<uint32_t>().swap(pendingOpfUpgrade_);
}