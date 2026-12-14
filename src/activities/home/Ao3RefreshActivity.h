#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <string>

#include "../Activity.h"
#include "../../components/UiAppHost.h"

class Ao3RefreshActivity final : public Activity, private UiAppHost {
 public:
  Ao3RefreshActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Ao3Refresh", renderer, mappedInput), UiAppHost(renderer) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&& lock) override;
  bool preventAutoSleep() override { return true; }

 private:
  enum class State : uint8_t { SCANNING, COMPLETE };

  State state = State::SCANNING;
  HalFile indexFile;
  uint8_t indexNumber = 0;
  uint16_t recordCount = 0;
  uint16_t recordNumber = 0;
  uint32_t inspectedCount = 0;
  uint32_t refreshedCount = 0;
  uint32_t initializedCount = 0;
  uint32_t failureCount = 0;
  uint32_t skippedReadOnlyIndexes = 0;
  std::string currentBook;

  bool openNextIndex();
  void processNextRecord();
  bool refreshBook(uint32_t cacheHash);
};
