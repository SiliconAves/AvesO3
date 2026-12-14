#include "Ao3UpdateTracker.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <Logging.h>

#include <cstdio>
#include <cstring>
#include <functional>

namespace {

constexpr char kPendingPath[] = "/.crosspoint/ao3_refresh_pending.tsv";
constexpr char kCandidatePath[] = "/.crosspoint/ao3_duplicate_candidates.tsv";
constexpr uint8_t kSnapshotVersion = 1;

#pragma pack(push, 1)
struct SnapshotFile {
  char magic[4];
  uint8_t version;
  uint64_t fileSize;
  uint32_t modificationTime;
  uint64_t workIdHash;
};
#pragma pack(pop)

std::string cachePathFor(const std::string& path) {
  const uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(path));
  return "/.crosspoint/epub_" + std::to_string(hash);
}

uint32_t pathHash(const std::string& path) {
  return static_cast<uint32_t>(std::hash<std::string>{}(path));
}

bool readCurrent(const std::string& path, Ao3UpdateTracker::Snapshot& snapshot) {
  HalFile file;
  if (!Storage.openFileForRead("AO3R", path, file)) return false;
  snapshot.fileSize = file.fileSize64();
  snapshot.modificationTime = file.modificationTime();
  file.close();
  return true;
}

bool lineMatches(const char* line, uint32_t wanted) {
  unsigned long value = 0;
  return sscanf(line, "%8lx", &value) == 1 && static_cast<uint32_t>(value) == wanted;
}

}  // namespace

namespace Ao3UpdateTracker {

uint64_t hashWorkId(const std::string& workId) {
  uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char c : workId) {
    hash ^= c;
    hash *= 1099511628211ULL;
  }
  return workId.empty() ? 0 : hash;
}

bool readSnapshot(const std::string& bookPath, Snapshot& snapshot) {
  HalFile file;
  if (!Storage.openFileForRead("AO3R", cachePathFor(bookPath) + "/ao3_refresh.bin", file)) return false;
  SnapshotFile stored{};
  const bool ok = file.read(&stored, sizeof(stored)) == sizeof(stored) &&
                  memcmp(stored.magic, "A3RF", 4) == 0 && stored.version == kSnapshotVersion;
  file.close();
  if (!ok) return false;
  snapshot.fileSize = stored.fileSize;
  snapshot.modificationTime = stored.modificationTime;
  snapshot.workIdHash = stored.workIdHash;
  return true;
}

bool capture(const std::string& bookPath, const std::string& workId) {
  Snapshot current;
  if (!readCurrent(bookPath, current)) return false;
  current.workIdHash = hashWorkId(workId);
  const std::string cache = cachePathFor(bookPath);
  Storage.mkdir(cache.c_str(), true);
  HalFile file;
  if (!Storage.openFileForWrite("AO3R", cache + "/ao3_refresh.bin", file)) return false;
  SnapshotFile stored{{'A', '3', 'R', 'F'}, kSnapshotVersion, current.fileSize,
                      current.modificationTime, current.workIdHash};
  const bool ok = file.write(&stored, sizeof(stored)) == sizeof(stored);
  file.close();
  return ok;
}

bool needsRefresh(const std::string& bookPath, Snapshot& snapshot, bool& baselineMissing) {
  baselineMissing = !readSnapshot(bookPath, snapshot);
  if (isMarkedChanged(bookPath)) return true;
  Snapshot current;
  if (!readCurrent(bookPath, current)) return false;
  if (baselineMissing) {
    HalFile sidecar;
    const std::string metadataPath = cachePathFor(bookPath) + "/ao3_library_info";
    if (Storage.openFileForRead("AO3R", metadataPath, sidecar)) {
      const uint32_t metadataTime = sidecar.modificationTime();
      sidecar.close();
      if (current.modificationTime != 0 && metadataTime != 0 &&
          current.modificationTime > metadataTime) {
        return true;
      }
    }
    return false;
  }
  return current.fileSize != snapshot.fileSize ||
         (current.modificationTime != 0 && snapshot.modificationTime != 0 &&
          current.modificationTime != snapshot.modificationTime);
}

void markChanged(const std::string& bookPath) {
  if (isMarkedChanged(bookPath)) return;
  if (!Storage.exists(kPendingPath)) {
    HalFile created;
    if (!Storage.openFileForWrite("AO3R", kPendingPath, created)) return;
    created.close();
  }
  HalFile file = Storage.open(kPendingPath, O_RDWR);
  if (!file) return;
  file.seek(file.size());
  char line[10];
  const int len = snprintf(line, sizeof(line), "%08lx\n", static_cast<unsigned long>(pathHash(bookPath)));
  if (len > 0) file.write(line, static_cast<size_t>(len));
  file.close();
}

bool isMarkedChanged(const std::string& bookPath) {
  HalFile file;
  if (!Storage.openFileForRead("AO3R", kPendingPath, file)) return false;
  const uint32_t wanted = pathHash(bookPath);
  char line[16] = {};
  size_t len = 0;
  bool found = false;
  while (file.available() && !found) {
    const int value = file.read();
    if (value < 0) break;
    if (value == '\n' || value == '\r') {
      if (len) {
        line[len] = '\0';
        found = lineMatches(line, wanted);
        len = 0;
      }
    } else if (len + 1 < sizeof(line)) {
      line[len++] = static_cast<char>(value);
    }
  }
  if (!found && len) {
    line[len] = '\0';
    found = lineMatches(line, wanted);
  }
  file.close();
  return found;
}

void clearChanged(const std::string& bookPath) {
  if (!Storage.exists(kPendingPath)) return;
  constexpr char kTempPath[] = "/.crosspoint/ao3_refresh_pending.tmp";
  const uint32_t wanted = pathHash(bookPath);
  HalFile in;
  HalFile out;
  if (!Storage.openFileForRead("AO3R", kPendingPath, in) ||
      !Storage.openFileForWrite("AO3R", kTempPath, out)) {
    if (in) in.close();
    if (out) out.close();
    Storage.remove(kTempPath);
    return;
  }
  char line[16] = {};
  size_t len = 0;
  const auto flushLine = [&]() {
    if (!len) return;
    line[len] = '\0';
    if (!lineMatches(line, wanted)) {
      out.write(line, len);
      out.write("\n", 1);
    }
    len = 0;
  };
  while (in.available()) {
    const int value = in.read();
    if (value < 0) break;
    if (value == '\n' || value == '\r') flushLine();
    else if (len + 1 < sizeof(line)) line[len++] = static_cast<char>(value);
  }
  flushLine();
  in.close();
  out.close();
  Storage.remove(kPendingPath);
  if (!Storage.rename(kTempPath, kPendingPath)) {
    LOG_ERR("AO3R", "Could not replace refresh-pending file");
  }
}

void invalidateContentCache(const std::string& bookPath) {
  const std::string cache = cachePathFor(bookPath);
  Storage.remove((cache + "/book.bin").c_str());
  Storage.removeDir((cache + "/sections").c_str());
  Storage.removeDir((cache + "/html").c_str());
  Storage.remove((cache + "/cover.bmp").c_str());
}

void recordDuplicateCandidate(const std::string& bookPath, const std::string& workId,
                              const char* classification) {
  const uint32_t candidateHash = pathHash(bookPath);
  if (Storage.exists(kCandidatePath)) {
    HalFile existing;
    if (Storage.openFileForRead("AO3R", kCandidatePath, existing)) {
      char line[10] = {};
      size_t len = 0;
      while (existing.available()) {
        const int raw = existing.read();
        if (raw < 0) break;
        if (raw == '\n' || raw == '\r') {
          if (len) {
            line[len] = '\0';
            if (lineMatches(line, candidateHash)) {
              existing.close();
              return;
            }
          }
          len = 0;
        } else if (len < 8) {
          line[len++] = static_cast<char>(raw);
        }
      }
      existing.close();
    }
  }
  if (!Storage.exists(kCandidatePath)) {
    HalFile created;
    if (!Storage.openFileForWrite("AO3R", kCandidatePath, created)) return;
    created.close();
  }
  HalFile file = Storage.open(kCandidatePath, O_RDWR);
  if (!file) return;
  file.seek(file.size());
  const auto writeClean = [&file](const char* text) {
    for (const char* p = text; p && *p; ++p) {
      const char value = (*p == '\t' || *p == '\r' || *p == '\n') ? ' ' : *p;
      file.write(&value, 1);
    }
  };
  char hashText[10];
  const int hashLen = snprintf(hashText, sizeof(hashText), "%08lx\t",
                               static_cast<unsigned long>(candidateHash));
  if (hashLen > 0) file.write(hashText, static_cast<size_t>(hashLen));
  writeClean(classification ? classification : "same-work");
  file.write("\t", 1);
  writeClean(workId.c_str());
  file.write("\t", 1);
  writeClean(bookPath.c_str());
  file.write("\n", 1);
  file.close();
}

}  // namespace Ao3UpdateTracker
