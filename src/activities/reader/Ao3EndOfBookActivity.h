#pragma once

#include "activities/UiListActivity.h"
#include <string>
#include <vector>
#include "../../BookStatus.h"

class Ao3EndOfBookActivity final : public UiListActivity {
 public:
  Ao3EndOfBookActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                       std::string bookPath, bool isCompleted,
                       std::string seriesName, int seriesPart,
                       std::string ao3WorkId, std::string ao3UpdateDate,
                       int spineCountBeforeDownload, bool hadAfterword,
                       int ao3LibraryReturnIndex,
                       std::string bookTitle = "", std::string bookAuthor = "",
                       int dashboardReturnTab = -1, int dashboardReturnIndex = -1);

  void onEnter() override;

 protected:
  // --- UiListActivity Overrides ---
  int listCount() const override;
  void buildScreen(UiScreen& uiScreen) override;
  void activateIndex(int index) override;
  bool handleButtons() override;
  void navigateButtons() override;

  // --- Chrome & Footer Overrides ---
  const char* headerTitle() const override { return nullptr; }  // nullptr = no header band
  void drawFooter() override;

 private:
  std::string bookPath;
  std::string bookTitle;
  std::string bookAuthor;
  bool isCompleted;
  std::string seriesName;
  int seriesPart;
  std::string ao3WorkId;
  std::string ao3UpdateDate;
  int spineCountBeforeDownload;
  bool hadAfterword;
  int ao3LibraryReturnIndex;
  int dashboardReturnTab;
  int dashboardReturnIndex;
  bool backHoldHandled = false;  // Back-hold already fired; ignore its release
  unsigned long enterMs = 0;   // input is ignored briefly after entry (leftover page-turn input)

  enum ActionRow {
    ROW_GO_HOME = 0,
    ROW_AO3_PAGE,
    ROW_SERIES,
    ROW_UPDATE,
    ROW_FINISHED,
    ROW_BOOKMARK,
    ROW_ARCHIVE,
    ROW_MOVE_READ
  };
  std::vector<ActionRow> activeRows;
  bool isBookmarked = false;  // fic lives in /read/AO3 Bookmarks
  bool inRepository = false;
  BookStatus currentStatus = BookStatus::START;
  Ao3LibraryMode libraryMode = Ao3LibraryMode::REGULAR;  // the library the user came from
  bool fileMoved = false;  // bookmark toggled: any reader below still points at the old path

  void loadBookInfo();
  void stepSelection(int delta);
  void buildActiveRows();
  bool isRowEnabled(int index) const;
  void launchSeriesActivity();
  void returnToLibraryOrBrowser();
};