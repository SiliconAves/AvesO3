#pragma once

#include <functional>
#include <initializer_list>

#include "MappedInputManager.h"

class ButtonNavigator final {
  using Callback = std::function<void()>;
  // Borrowed lists are consumed synchronously and never retained.
  using Buttons = std::initializer_list<MappedInputManager::Button>;

  const uint16_t continuousStartMs;
  const uint16_t continuousIntervalMs;
  uint32_t lastContinuousNavTime = 0;
  static const MappedInputManager* mappedInput;

  [[nodiscard]] bool shouldNavigateContinuously() const;

 public:
  explicit ButtonNavigator(const uint16_t continuousIntervalMs = 500, const uint16_t continuousStartMs = 500)
      : continuousStartMs(continuousStartMs), continuousIntervalMs(continuousIntervalMs) {}

  static void setMappedInputManager(const MappedInputManager& mappedInputManager) { mappedInput = &mappedInputManager; }

  void onNext(const Callback& callback);
  void onPrevious(const Callback& callback);
  void onFrontNext(const Callback& callback);
  void onFrontPrevious(const Callback& callback);
  void onSideNext(const Callback& callback);
  void onSidePrevious(const Callback& callback);

  void onFrontNextPress(const Callback& callback);
  void onFrontPreviousPress(const Callback& callback);
  void onSideNextPress(const Callback& callback);
  void onSidePreviousPress(const Callback& callback);

  void onPressAndContinuous(const Buttons& buttons, const Callback& callback);

  static void onNextPress(const Callback& callback);
  static void onPreviousPress(const Callback& callback);
  static void onPress(const Buttons& buttons, const Callback& callback);

  void onNextRelease(const Callback& callback);
  void onPreviousRelease(const Callback& callback);
  void onRelease(const Buttons& buttons, const Callback& callback);

  void onNextContinuous(const Callback& callback);
  void onPreviousContinuous(const Callback& callback);
  void onContinuous(const Buttons& buttons, const Callback& callback);

  void onFrontNextContinuous(const Callback& callback);
  void onFrontPreviousContinuous(const Callback& callback);
  void onSideNextContinuous(const Callback& callback);
  void onSidePreviousContinuous(const Callback& callback);

  [[nodiscard]] static int nextIndex(int currentIndex, int totalItems);
  [[nodiscard]] static int previousIndex(int currentIndex, int totalItems);

  [[nodiscard]] static int nextPageIndex(int currentIndex, int totalItems, int itemsPerPage);
  [[nodiscard]] static int previousPageIndex(int currentIndex, int totalItems, int itemsPerPage);

[[nodiscard]] static int nextFourIndex(int currentIndex, int totalItems);
  [[nodiscard]] static int previousFourIndex(int currentIndex, int totalItems);

  [[nodiscard]] static int nextThreeIndex(int currentIndex, int totalItems);
  [[nodiscard]] static int previousThreeIndex(int currentIndex, int totalItems);

  // Navigation uses the logical NavNext / NavPrevious buttons; MappedInputManager::mapButton resolves
  // them to physical buttons and applies any orientation-based direction swap, so this stays settings-free.
  [[nodiscard]] static Buttons getNextButtons() {
    static constexpr Buttons buttons = {MappedInputManager::Button::NavNext};
    return buttons;
  }
  [[nodiscard]] static Buttons getPreviousButtons() {
    static constexpr Buttons buttons = {MappedInputManager::Button::NavPrevious};
    return buttons;
  }

  [[nodiscard]] static Buttons getFrontNextButtons() {
    static constexpr Buttons buttons = {MappedInputManager::Button::Right};
    return buttons;
  }
  [[nodiscard]] static Buttons getFrontPreviousButtons() {
    static constexpr Buttons buttons = {MappedInputManager::Button::Left};
    return buttons;
  }
  [[nodiscard]] static Buttons getSideNextButtons() {
    static constexpr Buttons buttons = {MappedInputManager::Button::Down};
    return buttons;
  }
  [[nodiscard]] static Buttons getSidePreviousButtons() {
    static constexpr Buttons buttons = {MappedInputManager::Button::Up};
    return buttons;
  }
};
