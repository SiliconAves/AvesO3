#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include "../Activity.h"
#include "../../components/UiAppHost.h"
#include "../../Ao3CompactIndexRecord.h"
#include "../../Ao3Librarian.h"
#include "../../util/ButtonNavigator.h"
#include "../../Ao3Paths.h"

enum class Ao3IndexMode {
  SINGLE,
  DIRECTORY
};

class Ao3IndexActivity final : public Activity, private UiAppHost {
 public:
  enum class State {
    HEAP_CHECK,

    // Single mode states
    SINGLE_SNIFFING,
    SINGLE_SCRAPING,
    SINGLE_COMPLETE,

    // Directory mode states
    DIR_LOAD_SETTINGS,
    DIR_DISCOVERY,
    DIR_DISCOVERY_CONFIRM,
    DIR_INDEXING,
    DIR_REPAIR,
    DIR_BATCH_COMPLETE,
    DIR_COMPLETE,
    DIR_FAILED_LIST,

    ERROR
  };

 private:
  Ao3IndexMode mode;
  std::string targetPath; // file path for SINGLE mode
  State state = State::HEAP_CHECK;
  std::string errorMessage;
  ButtonNavigator buttonNavigator;

  // Settings
  std::string ao3Folder;
  std::vector<std::string> excludedFolders;

  // Discovery / Scan state variables
  std::string dirArena;
  std::vector<uint32_t> indexedHashes;
  std::vector<uint64_t> secondaryWorkIds;
  std::vector<std::string> pendingBooks;
  Ao3Librarian::BatchIndexState batchIndexState;

  // Progress variables
  size_t currentBookIndex = 0;
  size_t batchStartIndex = 0;
  size_t batchCount = 0;
  size_t successCount = 0;
  size_t failureCount = 0;
  size_t targetLiveCount_ = 0;
  size_t secondarySkipCount = 0;
  size_t workIdSkipCount = 0;
  size_t movedSkipCount = 0;
  size_t downloadMoveCount = 0;
  size_t unindexedCount = 0;
  std::vector<std::string> failedBooks;
  std::vector<std::string> damagedBooks;
  bool repairThenComplete = false;
  bool downloadExcluded = false;
  std::vector<uint32_t> failedHashes;  // exclusion only, uncapped
  uint32_t gateBlockKb_ = 0;           // largest block (KB) when the gate tripped
  std::string currentBookTitle;

  int batchSize = 10;
  bool initialized = false;
  bool autoFinishIfEmpty_ = false;
  bool headless_{false};
  Ao3LibraryMode libraryMode_{Ao3LibraryMode::REGULAR};

  const char* targetIndexPath() const {
    if (mode == Ao3IndexMode::SINGLE) {
      return Ao3Paths::indexPathFor(targetPath);
    }
    if (libraryMode_ == Ao3LibraryMode::BOOKMARKS) return Ao3Paths::BOOKMARKS_INDEX;
    if (libraryMode_ == Ao3LibraryMode::REPOSITORY) return Ao3Paths::REPOSITORY_INDEX;
    return Ao3Paths::MAIN_INDEX;
  }

  void runHeapCheck();
  void startSingleSniffing();
  void tickSingleSniffing();
  void tickSingleScraping();

  void startDirLoadSettings();
  void tickDirDiscovery();
  void startDirIndexing();
  void tickDirIndexing();
  void tickDirRepair();
  void finishIndexing(bool lastBatch);
  bool salvageDamaged(const std::string& path);
  std::string moveToDownloadAgain(const std::string& src);
  void excludeDownloadAgain();

  void loadSettings();
  void buildIndexedHashes();
  bool isExcluded(const std::string& path) const;

  // --- FreeInkUI & Actions ---
  static constexpr freeink::ui::ActionId ACTION_BACK = 1;
  static constexpr freeink::ui::ActionId ACTION_CONFIRM = 2;

  static void buildScreenTrampoline(UiScreen& screen, void* user);
  void buildScreen(UiScreen& screen);

  static void onActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  void onAction(const freeink::ui::ActionEvent& event);

  bool handleBack();
  bool handleConfirm();

 public:
  Ao3IndexActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, Ao3IndexMode mode,
                   std::string targetPath = "", bool autoFinishIfEmpty = false, bool headless = false,
                   Ao3LibraryMode libraryMode = Ao3LibraryMode::REGULAR)
      : Activity("Ao3Index", renderer, mappedInput),
        UiAppHost(renderer),
        mode(mode),
        targetPath(std::move(targetPath)),
        autoFinishIfEmpty_(autoFinishIfEmpty),
        headless_(headless),
        libraryMode_(libraryMode) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&& lock) override;
  bool preventAutoSleep() override { return true; }
};