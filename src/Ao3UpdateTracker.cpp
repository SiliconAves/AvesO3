#include "Ao3UpdateTracker.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Serialization.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>

namespace {

constexpr char kPendingPath[] = "/.crosspoint/ao3_refresh_pending.tsv";
constexpr char kCandidatePath[] = "/.crosspoint/ao3_duplicate_candidates.tsv";
constexpr uint8_t kSnapshotVersion = 2;

#pragma pack(push, 1)
struct SnapshotFile {
  char magic[4];
  uint8_t version;
  uint64_t fileSize;
  uint32_t modificationTime;
  uint64_t workIdHash;
  uint32_t contentSample;  // v2; v1 records end before this field
};
#pragma pack(pop)

std::string cachePathFor(const std::string& path) {
  const uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(path));
  return "/.crosspoint/epub_" + std::to_string(hash);
}

uint32_t pathHash(const std::string& path) {
  return static_cast<uint32_t>(std::hash<std::string>{}(path));
}

// Sample three small, separated regions. This catches same-size, same-timestamp
// replacements without decompressing the EPUB (SD/FAT mtimes can be coarse).
// Zero is reserved for legacy snapshots; return false on incomplete reads.
bool sampleFile(HalFile& file, uint64_t size, uint32_t& hash) {
  uint32_t h = 2166136261u;
  uint8_t bytes[256];
  const uint64_t offsets[] = {0, size > sizeof(bytes) ? (size - sizeof(bytes)) / 2 : 0,
                               size > sizeof(bytes) ? size - sizeof(bytes) : 0};
  const size_t count = static_cast<size_t>(std::min<uint64_t>(size, sizeof(bytes)));
  for (uint64_t offset : offsets) {
    if (!file.seek(offset) || file.read(bytes, count) != static_cast<int>(count)) return false;
    for (size_t i = 0; i < count; ++i) {
      h ^= bytes[i];
      h *= 16777619u;
    }
  }
  hash = h ? h : 1;
  return true;
}

bool readCurrent(const std::string& path, Ao3UpdateTracker::Snapshot& snapshot,
                 bool withSample = true) {
  HalFile file;
  if (!Storage.openFileForRead("AO3R", path, file)) return false;
  snapshot.fileSize = file.fileSize64();
  snapshot.modificationTime = file.modificationTime();
  const bool ok = !withSample || sampleFile(file, snapshot.fileSize, snapshot.contentSample);
  file.close();
  return ok;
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
  const size_t read = file.read(&stored, sizeof(stored));
  const bool ok = memcmp(stored.magic, "A3RF", 4) == 0 &&
                  ((stored.version == 1 && read == offsetof(SnapshotFile, contentSample)) ||
                   (stored.version == kSnapshotVersion && read == sizeof(stored)));
  file.close();
  if (!ok) return false;
  snapshot.fileSize = stored.fileSize;
  snapshot.modificationTime = stored.modificationTime;
  snapshot.workIdHash = stored.workIdHash;
  snapshot.contentSample = stored.version == kSnapshotVersion ? stored.contentSample : 0;
  return true;
}

bool capture(const std::string& bookPath, const std::string& workId) {
  Snapshot current;
  if (!readCurrent(bookPath, current)) return false;
  current.workIdHash = hashWorkId(workId);
  const std::string cache = cachePathFor(bookPath);
  Storage.mkdir(cache.c_str(), true);
  HalFile file;
  const std::string temporary = cache + "/ao3_refresh.tmp";
  if (!Storage.openFileForWrite("AO3R", temporary, file)) return false;
  SnapshotFile stored{{'A', '3', 'R', 'F'}, kSnapshotVersion, current.fileSize,
                      current.modificationTime, current.workIdHash, current.contentSample};
  const bool ok = file.write(&stored, sizeof(stored)) == sizeof(stored);
  file.close();
  if (ok && Storage.replaceFile(temporary.c_str(), (cache + "/ao3_refresh.bin").c_str()))
    return true;
  Storage.remove(temporary.c_str());
  return false;
}

bool captureCached(const std::string& bookPath) {
  std::string workId;
  HalFile cached;
  if (Storage.openFileForRead("AO3R", cachePathFor(bookPath) + "/ao3-info.bin", cached)) {
    if (cached.size() >= 9) {
      bool completed = false;
      if (serialization::tryReadPod(cached, completed)) {
        // Bound the serialized Work ID length on corrupt sidecars.
        serialization::tryReadString(cached, workId, 64);
      }
    }
    cached.close();
  }
  return capture(bookPath, workId);
}

bool needsRefresh(const std::string& bookPath, Snapshot& snapshot, bool& baselineMissing,
                  bool explicitlyMarked) {
  baselineMissing = !readSnapshot(bookPath, snapshot);
  if (explicitlyMarked) return true;
  Snapshot current;
  // Failed stats must never be mistaken for an unchanged book.
  if (!readCurrent(bookPath, current, false)) return true;
  if (baselineMissing) {
    // An indexed book already has a metadata sidecar. Its modification time
    // cannot be compared to the source file: extracted/migrated EPUBs commonly
    // have newer mtimes than metadata. Establish the first baseline cheaply.
    // A replacement made before the first baseline cannot be inferred without
    // prior file evidence; explicit transfer marks still take priority above.
    return !Storage.exists((cachePathFor(bookPath) + "/ao3_library_info").c_str());
  }
  if (current.fileSize != snapshot.fileSize ||
      (current.modificationTime != 0 && snapshot.modificationTime != 0 &&
       current.modificationTime != snapshot.modificationTime)) return true;
  if (!snapshot.contentSample) return false;  // v1 baseline: upgrade on scan
  // Read only short fixed-size samples when the cheap attributes are equal.
  if (!readCurrent(bookPath, current)) return true;
  return current.contentSample != snapshot.contentSample;
}

void loadMarkedHashes(std::vector<uint32_t>& hashes) {
  hashes.clear();
  HalFile f;
  if (!Storage.openFileForRead("AO3R", kPendingPath, f)) return;
  char line[16] = {};
  size_t len = 0;
  auto consume = [&]() {
    if (!len) return;
    line[len] = '\0';
    unsigned long value = 0;
    if (sscanf(line, "%8lx", &value) == 1) hashes.push_back(static_cast<uint32_t>(value));
    len = 0;
  };
  uint8_t buffer[256];
  while (f.available()) {
    const int count = f.read(buffer, sizeof(buffer));
    if (count <= 0) break;
    for (int i = 0; i < count; ++i) {
      const char value = static_cast<char>(buffer[i]);
      if (value == '\n' || value == '\r') consume();
      else if (len + 1 < sizeof(line)) line[len++] = value;
    }
  }
  consume();
  f.close();
  std::sort(hashes.begin(), hashes.end());
  hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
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
  bool writeOk = true;
  const auto flushLine = [&]() {
    if (!len) return;
    line[len] = '\0';
    if (!lineMatches(line, wanted)) {
      writeOk = (out.write(line, len) == len && out.write("\n", 1) == 1) && writeOk;
    }
    len = 0;
  };
  uint8_t buffer[256];
  while (in.available()) {
    const int count = in.read(buffer, sizeof(buffer));
    if (count <= 0) {
      writeOk = false;
      break;
    }
    for (int i = 0; i < count; ++i) {
      const char value = static_cast<char>(buffer[i]);
      if (value == '\n' || value == '\r') flushLine();
      else if (len + 1 < sizeof(line)) line[len++] = value;
    }
  }
  flushLine();
  in.close();
  out.close();
  if (!writeOk || !Storage.replaceFile(kTempPath, kPendingPath)) {
    LOG_ERR("AO3R", "Could not replace refresh-pending file");
    Storage.remove(kTempPath);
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
