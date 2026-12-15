#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <string>
#include <vector>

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
  enum class State : uint8_t { SCANNING, BATCH_COMPLETE, COMPLETE };

  State state = State::SCANNING;
  HalFile indexFile;
  uint8_t indexNumber = 0;
  uint16_t recordCount = 0;
  uint16_t recordNumber = 0;
  uint32_t inspectedCount = 0;
  uint8_t batchSize = 10;
  uint8_t checkedInBatch = 0;
  static constexpr freeink::ui::ActionId ACTION_BACK = 1;
  static constexpr freeink::ui::ActionId ACTION_CONFIRM = 2;
  static void buildScreenTrampoline(UiScreen& screen, void* user);
  void buildScreen(UiScreen& screen);
  static void onActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  void onAction(const freeink::ui::ActionEvent& event);
  bool handleBack();
  bool handleConfirm();
  uint32_t refreshedCount = 0;
  uint32_t initializedCount = 0;
  uint32_t failureCount = 0;
  uint32_t skippedReadOnlyIndexes = 0;
  std::string currentBook;
  std::vector<uint32_t> markedHashes;
  std::vector<uint32_t> seenHashes;

  bool openNextIndex();
  void processNextRecord();
  bool refreshBook(uint32_t cacheHash);
};
