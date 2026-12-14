#pragma once

#include <cstdint>
#include <string>

namespace Ao3UpdateTracker {

struct Snapshot {
  uint64_t fileSize = 0;
  uint32_t modificationTime = 0;
  uint64_t workIdHash = 0;
};

uint64_t hashWorkId(const std::string& workId);
bool readSnapshot(const std::string& bookPath, Snapshot& snapshot);
bool capture(const std::string& bookPath, const std::string& workId);
bool needsRefresh(const std::string& bookPath, Snapshot& snapshot, bool& baselineMissing);
void markChanged(const std::string& bookPath);
bool isMarkedChanged(const std::string& bookPath);
void clearChanged(const std::string& bookPath);
void invalidateContentCache(const std::string& bookPath);
void recordDuplicateCandidate(const std::string& bookPath, const std::string& workId,
                              const char* classification);

}  // namespace Ao3UpdateTracker
