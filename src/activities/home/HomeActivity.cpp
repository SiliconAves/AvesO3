#include "HomeActivity.h"

#include <Bitmap.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryIndexFile.h>
#include <Memory.h>
#include <Txt.h>
#include <Utf8.h>
#include <Xtc.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "HapticFeedback.h"
#include "MappedInputManager.h"
#include "OpdsServerStore.h"
#include "RecentBooksStore.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BookProgress.h"
#include "../../Ao3Librarian.h"

namespace {
// Distance from the bottom of the content area (above the button-hint band)
// to the top of the touch-only page dots. Shared by render() and loop().
constexpr int kPageDotsFromBottom = 38;
}  // namespace


int HomeActivity::getMenuItemCount() const {
  if (coverGridUi) {
    return static_cast<int>(recentBooks.size()) +
           CoverGridHomeUi::tabCount(menuPage, false, hasPlugins);
  }

  const auto& metrics = UITheme::getInstance().getMetrics();
  int menuItems = 0;
  if (menuPage == 0) {
    menuItems = 5;
    if (metrics.homeContinueReadingInMenu && !recentBooks.empty()) {
      menuItems += 1;  // Continue Reading occupies slot 0; no separate book section
    }
  } else {
    menuItems = getPage1ItemCount();
    if (metrics.homeContinueReadingInMenu && !recentBooks.empty()) {
      menuItems += 1;  // Continue Reading is also prepended on page 1
    }
  }
  // When Continue Reading is embedded in the menu there is no separate book
  // section, so do not add recentBooks.size() again.
  if (metrics.homeContinueReadingInMenu) {
    return menuItems;
  }
  return menuItems + static_cast<int>(recentBooks.size());
}


int HomeActivity::getPage1ItemCount() const {
  int count = 2;  // Browse Files and Settings are always on page 1
  if (hasPlugins) count++;
  return count;
}

void HomeActivity::loadRecentBooks(int maxBooks) {
  recentBooks.clear();
  const auto& books = RECENT_BOOKS.getBooks();
  recentBooks.reserve(coverGridUi ? maxBooks : std::min(static_cast<int>(books.size()), maxBooks));

  // Pass 1: Add pinned books
  for (const RecentBook& book : books) {
    if (recentBooks.size() >= maxBooks) {
      break;
    }

if (book.pinned) {
      if (RecentBooksStore::isMissing(book)) {
        continue;
      }
      recentBooks.push_back(book);
    }
  }

  // Pass 2: Add unpinned books
  for (const RecentBook& book : books) {
    if (recentBooks.size() >= maxBooks) {
      break;
    }

    if (!book.pinned) {
      if (!Storage.exists(book.path.c_str())) {
        continue;
      }
      recentBooks.push_back(book);
    }
  }
}

void HomeActivity::fillCoverGridFromLibrary() {
  if (recentBooks.size() >= CoverGridHomeUi::MAX_BOOKS) return;
  // Keep the index and record together off the task stack; reuse for every row.
  struct LibraryReader {
    library::LibraryIndexFile index;
    library::ClixRecord record;
  };
  auto reader = makeUniqueNoThrow<LibraryReader>();
  if (!reader) {
    LOG_ERR("HOME", "OOM: library index");
    return;
  }
  auto& index = reader->index;
  auto& record = reader->record;
  if (!index.open(library::libraryIndexPath())) {
    index.close();
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
    library::BuildStats stats;
    if (!library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0) ||
        !index.open(library::libraryIndexPath())) {
      LOG_ERR("HOME", "Cannot populate cover grid from library");
      return;
    }
  }
  for (uint16_t row = 0; row < index.bookCount() && recentBooks.size() < CoverGridHomeUi::MAX_BOOKS; ++row) {
    RecentBook book;
    if (!index.readRecord(index.ordinalForRow(library::SortOrder::RecentDesc, row), record) ||
        !index.readPath(record, book.path))
      continue;
    if (std::any_of(recentBooks.begin(), recentBooks.end(),
                    [&](const RecentBook& existing) { return existing.path == book.path; }) ||
        RecentBooksStore::isMissing(book))
      continue;
    if (!index.readTitle(record, book.title) && !index.readName(record, book.title)) continue;
    index.readAuthor(record, book.author);
    if (index.ioFailed()) break;
    recentBooks.push_back(std::move(book));
  }
}

namespace {
bool isAo3CachedBook(const std::string& thumbBmpPath) {
  const size_t slash = thumbBmpPath.find_last_of('/');
  if (slash == std::string::npos) return false;
  return Storage.exists((thumbBmpPath.substr(0, slash + 1) + "ao3_library_info").c_str());
}
}  // namespace

// Books whose cover could not be made this boot; not tried again on every
// return to Home.
static std::vector<std::string> gridCoverFailures;

static bool gridCoverFailed(const std::string& path) {
  return std::find(gridCoverFailures.begin(), gridCoverFailures.end(), path) != gridCoverFailures.end();
}


void HomeActivity::resolveGridCoverPaths() {
  for (auto& book : recentBooks) {
    if (gridCoverFailed(book.path)) {
      book.coverBmpPath.clear();
      continue;
    }
    if (!book.coverBmpPath.empty()) continue;
    // Constructors only derive cache paths; no metadata parsing or image generation.
    // Keep these large objects off the task stack and release each before the next book.
    if (FsHelpers::hasReflowableBookExtension(book.path)) {
      auto epub = makeUniqueNoThrow<Epub>(book.path, "/.crosspoint");
      if (!epub) {
        LOG_ERR("HOME", "OOM: EPUB thumbnail path");
        continue;
      }
      const std::string thumbPath = epub->getThumbBmpPath();
      if (isAo3CachedBook(thumbPath)) continue;
      book.coverBmpPath = thumbPath;
    } else if (FsHelpers::hasXtcExtension(book.path)) {
      auto xtc = makeUniqueNoThrow<Xtc>(book.path, "/.crosspoint");
      if (!xtc) {
        LOG_ERR("HOME", "OOM: XTC thumbnail path");
        continue;
      }
      book.coverBmpPath = xtc->getThumbBmpPath();
    }
  }
}

void HomeActivity::loadGridCover(RecentBook& book, int height, bool& showingLoading, Rect& popupRect) {
  if (gridCoverFailed(book.path)) {
    book.coverBmpPath.clear();
    return;
  }
  if (!book.coverBmpPath.empty() && Storage.exists(UITheme::getCoverThumbPath(book.coverBmpPath, height).c_str()))
    return;

  const auto showLoadingOnce = [&] {
    if (showingLoading) return;
    showingLoading = true;
    popupRect = GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
    GUI.fillPopupProgress(renderer, popupRect, 0);
  };

  // Only one parser lives at a time; EPUB/XTC objects exceed the stack budget.
  if (FsHelpers::hasReflowableBookExtension(book.path)) {
    auto epub = makeUniqueNoThrow<Epub>(book.path, "/.crosspoint");
    if (!epub) {
      LOG_ERR("HOME", "OOM: cover EPUB");
      return;
    }
    const std::string thumbPathStr = epub->getThumbBmpPath();
    if (isAo3CachedBook(thumbPathStr)) {
      book.coverBmpPath.clear();
      return;
    }
    book.coverBmpPath = thumbPathStr;
    const auto thumbPath = epub->getThumbBmpPath(height);
    if (Storage.exists(thumbPath.c_str())) return;

    const bool isTextBook = Txt::isTxtOrMd(book.path);
    const auto companionCover = isTextBook ? Txt::findCompanionCoverImage(book.path) : std::string();
    if (isTextBook && companionCover.empty()) {
      gridCoverFailures.push_back(book.path);
      book.coverBmpPath.clear();
      return;
    }


    showLoadingOnce();
    if (isTextBook) {
      epub->setupCacheDir();
      if (Txt::convertCoverImageToBmp(companionCover, thumbPath, height)) return;
    } else if (epub->generateThumbBmpFromSource(height)) {
      return;
    }
  } else if (FsHelpers::hasXtcExtension(book.path)) {
    auto xtc = makeUniqueNoThrow<Xtc>(book.path, "/.crosspoint");
    if (!xtc) {
      LOG_ERR("HOME", "OOM: cover XTC");
      return;
    }
    book.coverBmpPath = xtc->getThumbBmpPath();
    if (Storage.exists(xtc->getThumbBmpPath(height).c_str())) return;
    if (xtc->load()) {
      showLoadingOnce();
      if (xtc->generateThumbBmp(height)) return;
    }
  }
  gridCoverFailures.push_back(book.path);
  book.coverBmpPath.clear();
}

bool HomeActivity::loadRecentCovers(int coverHeight) {
  recentsLoading = true;
  bool gridChanged = false;
  bool showingLoading = false;
  Rect popupRect;

  int progress = 0;
  for (RecentBook& book : recentBooks) {
    // The cover grid shares one slot size; generating at any other height
    // would rescale the dithered thumb at draw time and alias badly.
    const int thumbHeight = coverGridUi ? coverGridUi->thumbHeightFor() : coverHeight;
    if (coverGridUi) {
      const bool hadPath = !book.coverBmpPath.empty();
      loadGridCover(book, thumbHeight, showingLoading, popupRect);
      gridChanged = gridChanged || showingLoading || hadPath != !book.coverBmpPath.empty();
      ++progress;
      if (showingLoading) GUI.fillPopupProgress(renderer, popupRect, progress * 100 / recentBooks.size());
      continue;
    }
    if (!book.coverBmpPath.empty()) {
      std::string coverPath = UITheme::getCoverThumbPath(book.coverBmpPath, thumbHeight);
      if (!Storage.exists(coverPath.c_str())) {
        // If epub/txt/md, try to load the metadata for title/author and cover
        if (FsHelpers::hasReflowableBookExtension(book.path)) {
          // 1. Build the cache if missing in an isolated scope
          //    This runs any AO3 scraping and frees all heavy memory immediately upon exit
          {
            Epub tempEpub(book.path, "/.crosspoint");
            tempEpub.load(true, true, true);
          }

          // 2. Open a fresh instance to generate the thumbnail with a clean heap
          Epub epub(book.path, "/.crosspoint");
          // Skip loading css and scraping since we only need metadata here
          const bool cacheLoaded = epub.load(false, true, true);


          // Try to generate thumbnail image for Continue Reading card
          if (!showingLoading) {
            showingLoading = true;
            popupRect = GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
          }
          GUI.fillPopupProgress(renderer, popupRect, 10 + progress * (90 / recentBooks.size()));
          // Without a book cache (e.g. after "Delete Book Cache") there is no cached metadata,
          // so read the cover location straight from the EPUB.
          bool success =
              cacheLoaded ? epub.generateThumbBmp(thumbHeight) : epub.generateThumbBmpFromSource(thumbHeight);
          // Refresh stored path in case the book cache was cleared or regenerated.
          book.coverBmpPath = success ? epub.getThumbBmpPath() : "";
          RECENT_BOOKS.updateBook(book.path, book.title, book.author, book.coverBmpPath);
          coverRendered = false;
          requestUpdate();
        } else if (FsHelpers::hasXtcExtension(book.path)) {
          // Handle XTC file
          Xtc xtc(book.path, "/.crosspoint");
          if (xtc.load()) {
            // Try to generate thumbnail image for Continue Reading card
            if (!showingLoading) {
              showingLoading = true;
              popupRect = GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
            }
            GUI.fillPopupProgress(renderer, popupRect, 10 + progress * (90 / recentBooks.size()));
            bool success = xtc.generateThumbBmp(thumbHeight);
            if (!success) {
              RECENT_BOOKS.updateBook(book.path, book.title, book.author, "");
              book.coverBmpPath = "";
            }
            coverRendered = false;
            requestUpdate();
          }
        }
      }
    }
    progress++;
  }

  recentsLoaded = true;
  recentsLoading = false;
  return gridChanged;
}

void HomeActivity::onEnter() {
  Activity::onEnter();

  hasOpdsServers = OPDS_STORE.hasServers();
  // Plugin System is the global opt-in. Once enabled, expose the Plugins entry
  // even when no SD plugins are installed yet so Plugin Hub can be installed
  // from inside the Plugins screen (or users can sideload plugins manually).
  hasPlugins = SETTINGS.pluginsEnabled != 0;
  menuPage = 0;  // Reset to first menu page

  hasAo3Library = true;

  backPressSeen = false;
  selectorIndex = 0;
  recentsLoaded = false;
  recentsLoading = false;
  firstRenderDone = false;
  coverRendered = false;
  coverBufferStored = false;
  const auto& metrics = UITheme::getInstance().getMetrics();
  if (UITheme::getInstance().hasCoverGridHome()) {
    // Screen-lifetime interaction tables and component properties exceed the stack budget.
    coverGridUi = makeUniqueNoThrow<CoverGridHomeUi>(renderer);
    if (!coverGridUi) LOG_ERR("HOME", "OOM: cover grid UI; using standard home");
  }
  loadRecentBooks(coverGridUi ? CoverGridHomeUi::MAX_BOOKS : metrics.homeRecentBooksCount);
  hasContinueReading = !recentBooks.empty();
  if (coverGridUi) {
    fillCoverGridFromLibrary();
    resolveGridCoverPaths();
    coverGridUi->begin(recentBooks, false, hasPlugins, hasContinueReading);
  } else if (hasContinueReading &&
             (SETTINGS.uiTheme == CrossPointSettings::LYRA || SETTINGS.uiTheme == CrossPointSettings::COVER_GRID)) {
    continueReadingProgress = loadBookProgress(recentBooks.front().path);
  }

  selectorIndex = 0;

  // Trigger first update
  requestUpdate();
}

void HomeActivity::onExit() {
  Activity::onExit();

  coverGridUi.reset();

  // Free the stored cover buffer if any
  freeCoverBuffer();
}

bool HomeActivity::storeCoverBuffer() {
  // render() must have already set the cover rect; without it we'd be back to
  // cloning the whole framebuffer.
  if (coverRectW <= 0 || coverRectH <= 0) return false;
  freeCoverBuffer();
  const size_t needed = renderer.getRegionByteSize(coverRectX, coverRectY, coverRectW, coverRectH);
  if (needed == 0) return false;
  coverBuffer = static_cast<uint8_t*>(malloc(needed));
  if (!coverBuffer) {
    LOG_ERR("HOME", "OOM: cover buffer (%u bytes)", (unsigned)needed);
    return false;
  }
  coverBufferSize = needed;
  coverBufferInverted = display.isInverted();
  if (!renderer.copyRegionToBuffer(coverRectX, coverRectY, coverRectW, coverRectH, coverBuffer, coverBufferSize)) {
    free(coverBuffer);
    coverBuffer = nullptr;
    coverBufferSize = 0;
    return false;
  }
  return true;
}

bool HomeActivity::restoreCoverBuffer() {
  if (!coverBuffer || coverRectW <= 0 || coverRectH <= 0) return false;
  return renderer.copyBufferToRegion(coverRectX, coverRectY, coverRectW, coverRectH, coverBuffer, coverBufferSize);
}

void HomeActivity::freeCoverBuffer() {
  if (coverBuffer) {
    free(coverBuffer);
    coverBuffer = nullptr;
  }
  coverBufferSize = 0;
  coverBufferStored = false;
}

void HomeActivity::loop() {
  // Pin/Unpin popup (touch long-press on a cover) swallows all input while open.
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return;

  const int menuCount = getMenuItemCount();
  const auto& metrics = UITheme::getInstance().getMetrics();

  auto activateSelection = [this] {
    if (selectorIndex < static_cast<int>(recentBooks.size())) {
      onRecentBookSelected(recentBooks[selectorIndex].path);
      return;
    }

    const int menuIndex = selectorIndex - static_cast<int>(recentBooks.size());
    if (coverGridUi) {
      using T = CoverGridHomeUi::Tab;
      switch (CoverGridHomeUi::tabAt(menuPage, menuIndex, false, hasPlugins)) {
        case T::Ao3:       onAo3LibraryOpen(); break;
        case T::Dashboard: onRecentsOpen(); break;
        case T::Library:   onLibraryOpen(); break;
        case T::Bookmarks: onBookmarksOpen(); break;
        case T::Transfer:  onFileTransferOpen(); break;
        case T::Files:     onFileBrowserOpen(); break;
        case T::Settings:  onSettingsOpen(); break;
        case T::Plugins:   onPluginsOpen(); break;
        case T::Next:      switchGridPage(1); break;
        case T::Prev:      switchGridPage(0); break;
        default:           break;
      }
      return;
    }

    if (menuPage == 1) {
      if (menuIndex == 0) {
        onFileBrowserOpen();
      } else if (menuIndex == 1) {
        onSettingsOpen();
      } else if (hasPlugins && menuIndex == 2) {
        onPluginsOpen();
      }
      return;
    }


    // Page 0
    switch (menuIndex) {
      case 0:
        onAo3LibraryOpen();
        break;
      case 1:
        onRecentsOpen();
        break;
      case 2:
        onLibraryOpen();
        break;
      case 3:
        onBookmarksOpen();
        break;
      case 4:
        onFileTransferOpen();
        break;
      default:
        break;
    }
  };

if (coverGridUi) {
    int lx = 0;
    int ly = 0;
    // Live position first: wasScreenLongPress() suppresses the whole contact once consumed.
    if (mappedInput.isScreenTouchHeld(lx, ly) && coverGridUi->isHero(lx, ly) &&
        mappedInput.wasScreenLongPress(lx, ly)) {
      openHeroPinPopup();
      return;
    }
    const int touched = coverGridUi->selectedAction(mappedInput);
    if (touched >= 0 && touched < menuCount) {
      selectorIndex = touched;
      activateSelection();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      activateSelection();
      return;
    }
    // Side page buttons walk the covers, front Left/Right walk the tabs
    // (selectorIndex is flat: books first, then the tab items). A press while
    // selection sits in the other band jumps into this band first.
    const int bookCount = static_cast<int>(recentBooks.size());
    const auto cycleBand = [this](const int base, const int count, const int dir) {
      if (count <= 0) return;
      int idx = selectorIndex - base;
      if (idx < 0 || idx >= count) {
        idx = dir > 0 ? 0 : count - 1;
      } else {
        idx = (idx + count + dir) % count;
      }
      selectorIndex = base + idx;
      requestUpdate();
    };
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Up},
                                         [&cycleBand, bookCount] { cycleBand(0, bookCount, -1); });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Down},
                                         [&cycleBand, bookCount] { cycleBand(0, bookCount, +1); });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left}, [this, &cycleBand] {
      const int bookCount = static_cast<int>(recentBooks.size());
      cycleBand(bookCount, getMenuItemCount() - bookCount, -1);
    });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right}, [this, &cycleBand] {
      const int bookCount = static_cast<int>(recentBooks.size());
      cycleBand(bookCount, getMenuItemCount() - bookCount, +1);
    });
    return;
  }

  if (SETTINGS.uiTheme == CrossPointSettings::LYRA_3_COVERS) {
    const int booksCount = static_cast<int>(recentBooks.size());

    // Horizontal (Front buttons) - Linear (Release) | Jump to Menu / Skip 2 (Hold)
    buttonNavigator.onRelease(ButtonNavigator::getFrontNextButtons(), [this, menuCount] {
      selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);
      requestUpdate();
    });

    buttonNavigator.onFrontNextContinuous([this, booksCount, menuCount] {
      if (selectorIndex < booksCount) {
        selectorIndex = booksCount;  // Jump to menu
      } else {
        selectorIndex = (selectorIndex + 2) % menuCount;
      }
      requestUpdate();
    });

    buttonNavigator.onRelease(ButtonNavigator::getFrontPreviousButtons(), [this, menuCount] {
      selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
      requestUpdate();
    });

    buttonNavigator.onFrontPreviousContinuous([this, menuCount] {
      selectorIndex = (selectorIndex - 2 + menuCount) % menuCount;
      requestUpdate();
    });

    // Vertical (Side buttons) - Section jumping
    buttonNavigator.onRelease(ButtonNavigator::getSideNextButtons(), [this, booksCount, menuCount] {
      if (selectorIndex < booksCount) {
        selectorIndex = booksCount;  // Jump to menu
      } else {
        selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);  // Advance 1 item normally
      }
      requestUpdate();
    });

    buttonNavigator.onSideNextContinuous([this, booksCount, menuCount] {
      if (selectorIndex < booksCount) {
        selectorIndex = booksCount;  // Jump to menu
      } else {
        selectorIndex = (selectorIndex + 2) % menuCount;  // Skip 2 menu entries
      }
      requestUpdate();
    });

    buttonNavigator.onRelease(ButtonNavigator::getSidePreviousButtons(), [this, booksCount, menuCount] {
      if (selectorIndex == booksCount && booksCount > 0) {
        selectorIndex = 0;  // Jump to first book
      } else {
        selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
      }
      requestUpdate();
    });

    buttonNavigator.onSidePreviousContinuous([this, booksCount, menuCount] {
      if (selectorIndex == booksCount && booksCount > 0) {
        selectorIndex = 0;  // Jump to first book
      } else {
        selectorIndex = (selectorIndex - 2 + menuCount) % menuCount;
      }
      requestUpdate();
    });
  } else {
    // Classic, Lyra, RoundedRaff: same hold-action shortcuts, mapped through
    // the unified NavNext/NavPrevious logical buttons (front + side combined).
    const int booksCount = static_cast<int>(recentBooks.size());

    // Release: step one item at a time
    buttonNavigator.onNextRelease([this, menuCount] {
      selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);
      requestUpdate();
    });

    buttonNavigator.onPreviousRelease([this, menuCount] {
      selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
      requestUpdate();
    });

    // Hold Next: jump from book section to menu, then skip 2 within menu
    buttonNavigator.onNextContinuous([this, booksCount, menuCount] {
      if (selectorIndex < booksCount) {
        selectorIndex = booksCount;  // Jump to menu
      } else {
        selectorIndex = (selectorIndex + 2) % menuCount;  // Skip 2 menu entries
      }
      requestUpdate();
    });

    // Hold Previous: jump from first menu item back to book, then skip 2 backwards
    buttonNavigator.onPreviousContinuous([this, booksCount, menuCount] {
      if (selectorIndex == booksCount && booksCount > 0) {
        selectorIndex = 0;  // Jump to first book
      } else {
        selectorIndex = (selectorIndex - 2 + menuCount) % menuCount;
      }
      requestUpdate();
    });
  }

  // v1.5 swipe support
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up) {
    selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);
    requestUpdate();
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Down) {
    selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
    requestUpdate();
    return;
  }

  // Touch menu paging. Additive: the Back handler below is unchanged, so the
  // physical buttons behave exactly as before. Swipe left -> page 2, swipe
  // right -> page 1. Horizontal swipes are always consumed here so that a
  // left-edge swipe (which the input manager folds into Button::Back) cannot
  // fall through and pin a book or switch the page a second time.
  auto switchPage = [this, &metrics](const int target) {
    if (target == menuPage || (target == 1 && getPage1ItemCount() == 0)) return;
    menuPage = target;
    selectorIndex = (metrics.homeContinueReadingInMenu && !recentBooks.empty())
                        ? 0
                        : static_cast<int>(recentBooks.size());
    requestUpdate();
  };
  if (swipe == MappedInputManager::SwipeDir::Left || swipe == MappedInputManager::SwipeDir::Right) {
    switchPage(swipe == MappedInputManager::SwipeDir::Left ? 1 : 0);
    return;
  }
  // Tapping the page dots toggles the page.
  int tapX = 0;
  int tapY = 0;
  if (mappedInput.hasTouch() && getPage1ItemCount() > 0 && mappedInput.wasScreenTapped(tapX, tapY)) {
    const int dotsTop = renderer.getScreenHeight() - metrics.buttonHintsHeight - kPageDotsFromBottom - 14;
    if (tapX >= 0 && tapX < renderer.getScreenWidth() && tapY >= dotsTop && tapY < dotsTop + 40) {
      switchPage(1 - menuPage);
      return;
    }
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    backPressSeen = true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (backPressSeen) {
      backPressSeen = false;
      const int booksCount = static_cast<int>(recentBooks.size());
      if (selectorIndex < booksCount) {
        // Pin/unpin for recent books
        const RecentBook& selectedBook = recentBooks[selectorIndex];
        const int maxPinned = UITheme::getInstance().getMetrics().homeRecentBooksCount;
        if (selectedBook.pinned || RECENT_BOOKS.getPinnedCount() < maxPinned) {
          std::string toggledPath = selectedBook.path;
          RECENT_BOOKS.togglePinned(toggledPath);
          loadRecentBooks(maxPinned);
          for (int i = 0; i < static_cast<int>(recentBooks.size()); ++i) {
            if (recentBooks[i].path == toggledPath) { selectorIndex = i; break; }
          }
          freeCoverBuffer();
          coverRendered = false;
          requestUpdate();
        }
      } else {
        // Switch menu page
        const int targetPage = (menuPage == 0) ? 1 : 0;
        if (targetPage == 0 || getPage1ItemCount() > 0) {
          menuPage = targetPage;
          const auto& switchMetrics = UITheme::getInstance().getMetrics();
          // In RoundedRaff (homeContinueReadingInMenu) there is no separate
          // book section; the first menu slot is always Continue Reading.
          selectorIndex = (switchMetrics.homeContinueReadingInMenu && !recentBooks.empty())
                              ? 0
                              : booksCount;
          requestUpdate();
        }
      }
    }
    return;
  }

  // Match the rendered cover grid, which lays tiles inside getContentArea()
  // (origin content.x + contentSidePadding, span content.width). Using
  // screen-relative getScreenWidth()/contentSidePadding here offset the touch
  // targets from the drawn covers by content.x on bezel-inset panels (EEGO A4).
  const Rect content = UITheme::getInstance().getContentArea(renderer);
  const int coverColumnCount = std::max(1, metrics.homeRecentBooksCount);
  const int recentCount = std::min(static_cast<int>(recentBooks.size()), coverColumnCount);
  const int coverColumnWidth = (content.width - 2 * metrics.contentSidePadding) / coverColumnCount;
  // Long-press on a cover opens a Pin/Unpin popup (touch only). The live
  // position is checked first because wasScreenLongPress() suppresses the whole
  // contact as soon as it is consumed, wherever the finger is.
  int lpX = 0;
  int lpY = 0;
  if (mappedInput.hasTouch() && !recentBooks.empty() && mappedInput.isScreenTouchHeld(lpX, lpY) &&
      lpY >= metrics.homeTopPadding && lpY < metrics.homeTopPadding + metrics.homeCoverTileHeight &&
      mappedInput.wasScreenLongPress(lpX, lpY)) {
    int pressedBook = (lpX - (content.x + metrics.contentSidePadding)) / coverColumnWidth;
    if (pressedBook < 0 || pressedBook >= recentCount) pressedBook = 0;
    const RecentBook& book = recentBooks[pressedBook];
    // Same limit guard as the Back-button pin toggle.
    if (book.pinned || RECENT_BOOKS.getPinnedCount() < metrics.homeRecentBooksCount) {
      const char* label = I18N.get(book.pinned ? StrId::STR_UNPIN : StrId::STR_PIN);
      optionPopup.show("Pin/Unpin to Home", &label, 1, 0, [this, path = book.path](int) {
        const int maxPinned = UITheme::getInstance().getMetrics().homeRecentBooksCount;
        RECENT_BOOKS.togglePinned(path);
        loadRecentBooks(maxPinned);
        for (int i = 0; i < static_cast<int>(recentBooks.size()); ++i) {
          if (recentBooks[i].path == path) { selectorIndex = i; break; }
        }
        freeCoverBuffer();
        coverRendered = false;
      });
      requestUpdate();
    }
    return;
  }
  int touchedBook = -1;
  const auto coverTouch = mappedInput.colTouch(touchedBook, content.x + metrics.contentSidePadding, coverColumnWidth,
                                               recentCount, metrics.homeTopPadding,
                                               metrics.homeTopPadding + metrics.homeCoverTileHeight, coverColumnWidth);
  if (coverTouch != MappedInputManager::RowTouch::None) {
    // No touch-down highlight: repainting it cost a full panel refresh before
    // the tap's own. The tap selects and activates in one refresh.
    if (coverTouch != MappedInputManager::RowTouch::Down) {
      selectorIndex = touchedBook;
      haptic_feedback::touchAction();
      activateSelection();
    }
    return;
  }

  if (!recentBooks.empty() && mappedInput.wasScreenTapped(tapX, tapY) && tapX >= 0 &&
      tapX < renderer.getScreenWidth() && tapY >= metrics.homeTopPadding &&
      tapY < metrics.homeTopPadding + metrics.homeCoverTileHeight) {
    selectorIndex = 0;
    activateSelection();
    return;
  }
  
  const int menuTop = metrics.homeTopPadding + metrics.homeCoverTileHeight + metrics.homeMenuTopOffset - 1;
  const int renderedMenuCount =
      menuCount - (metrics.homeContinueReadingInMenu ? 0 : static_cast<int>(recentBooks.size()));
  int menuRow = -1;
  // Row height from the theme, not the metrics table: RoundedRaff draws
  // font-derived rows and the touch grid must match the visuals exactly.
  const int menuRowHeight = GUI.getMenuRowHeight(renderer);
  const auto menuTouch = mappedInput.rowTouch(menuRow, menuTop, menuRowHeight + metrics.menuSpacing, renderedMenuCount,
                                              0, INT32_MAX, menuRowHeight);
  if (menuTouch != MappedInputManager::RowTouch::None) {
    const int touchedIndex =
        metrics.homeContinueReadingInMenu ? menuRow : menuRow + static_cast<int>(recentBooks.size());
    if (menuTouch != MappedInputManager::RowTouch::Down) {  // no touch-down highlight, as above
      selectorIndex = touchedIndex;
      haptic_feedback::touchAction();
      activateSelection();
    }
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateSelection();
  }
}

void HomeActivity::render(RenderLock&&) {
  // Pin/Unpin popup draws over the last frame without clearing it.
  if (optionPopup.processRender(renderer, mappedInput)) return;

  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  // Content columns clear the bezel insets on rounded panels. The header
  // self-insets in drawHeader, so only the cover/menu need it here.
  const Rect content = UITheme::getInstance().getContentArea(renderer);

  renderer.clearScreen();
  if (coverGridUi) {
    const auto drawGrid = [&] {
      renderer.clearScreen();
      coverGridUi->setSelection(selectorIndex);
      UITheme::getInstance().drawCoverGridHome(*coverGridUi);
      // Front Left/Right walk the tabs, so their hints read Left/Right; the
      // side page buttons (unhinted) walk the covers.
      const auto labels = mappedInput.mapLabels(hasContinueReading ? tr(STR_RESUME) : "", tr(STR_SELECT),
                                                tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    };
    drawGrid();

    // Slot heights are recorded during the draw above; a change (first layout
    // pass, orientation switch) means the paths must point at those sizes and
    // any missing thumbs must be generated. Resolve the covers before the
    // panel is touched and redraw into the framebuffer, so Home paints once
    // instead of three e-ink refreshes (placeholder, placeholder, covers).
    const bool heightChanged = coverGridUi->takeThumbHeightChanged();
    if (heightChanged) {
      coverGridUi->refreshCoverPaths();
      recentsLoaded = false;
    }
    // Redraw only when the covers changed: the draw above already used them.
    if (!recentsLoaded && !recentsLoading && (loadRecentCovers(CoverGridHomeUi::THUMB_HEIGHT) || heightChanged)) {
      coverGridUi->refreshCoverPaths();
      drawGrid();
      if (coverGridUi->takeThumbHeightChanged()) {
        coverGridUi->refreshCoverPaths();
        recentsLoaded = false;
        requestUpdate();
      }
    }
    renderer.displayBuffer(cleanInitialRefresh && !firstRenderDone ? HalDisplay::HALF_REFRESH
                                                                   : HalDisplay::FAST_REFRESH);
    firstRenderDone = true;
    return;
  }
  // A cover snapshot from the other output polarity holds the other byte form (night mode keeps images pre-inverted so
  // they stay positive): pasting it back after a theme switch showed the cover as a negative. Redraw it instead.
  if (coverBufferStored && coverBufferInverted != display.isInverted()) {
    freeCoverBuffer();
    coverRendered = false;
  }
  bool bufferRestored = coverRendered && coverBufferStored && restoreCoverBuffer();

  // Band spans topPadding..homeTopPadding: the cover tile starts at the fixed
  // homeTopPadding, so the height must shrink by topPadding or the band (and a
  // centered title, e.g. RoundedRaff's book title) sinks into the tile.
  // Home is the stack root: no back button in its header.
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.homeTopPadding - metrics.topPadding},
                 metrics.homeContinueReadingInMenu && !recentBooks.empty() ? recentBooks[0].title.c_str() : nullptr,
                 nullptr, false);

  // Record the tile rect so storeCoverBuffer (called from the theme) knows
  // which sub-region of the framebuffer to snapshot. ~16 KB in Portrait
  // instead of the 48 KB full framebuffer the previous bind captured.
  coverRectX = content.x;
  coverRectY = metrics.homeTopPadding;
  coverRectW = content.width;
  coverRectH = metrics.homeCoverTileHeight;

  GUI.drawRecentBookCover(renderer, Rect{content.x, metrics.homeTopPadding, content.width, metrics.homeCoverTileHeight},
                          recentBooks, selectorIndex, coverRendered, coverBufferStored, bufferRestored,
                          std::bind(&HomeActivity::storeCoverBuffer, this), continueReadingProgress);

  std::vector<const char*> menuItems;
  std::vector<UIIcon> menuIcons;

  if (menuPage == 0) {
    menuItems = {"AO3 Fanfiction", "Dashboard", tr(STR_LIBRARY), "AO3 Bookmarks", tr(STR_FILE_TRANSFER)};
    menuIcons = {Ao3Library, Recent, Library, BookmarkHeart, Transfer};
    if (metrics.homeContinueReadingInMenu && !recentBooks.empty()) {
      menuItems.insert(menuItems.begin(), tr(STR_CONTINUE_READING));
      menuIcons.insert(menuIcons.begin(), Book);
    }
  } else {
    // Page 2: prepend Continue Reading first (same as page 1) so the user
    // always sees it as the first entry regardless of which page they're on.
    if (metrics.homeContinueReadingInMenu && !recentBooks.empty()) {
      menuItems.push_back(tr(STR_CONTINUE_READING));
      menuIcons.push_back(Book);
    }
    menuItems.push_back(tr(STR_BROWSE_FILES));
    menuIcons.push_back(Folder);
    menuItems.push_back(tr(STR_SETTINGS_TITLE));
    menuIcons.push_back(Settings);
    if (hasPlugins) {
      menuItems.push_back(tr(STR_PLUGINS));
      menuIcons.push_back(Plugins);
    }
  }


  GUI.drawButtonMenu(
      renderer,
      Rect{content.x, metrics.homeTopPadding + metrics.homeCoverTileHeight + metrics.homeMenuTopOffset - 1, content.width,
           pageHeight - (metrics.headerHeight + metrics.homeTopPadding + metrics.verticalSpacing +
                         metrics.homeMenuTopOffset + metrics.buttonHintsHeight)},
      static_cast<int>(menuItems.size()),
      metrics.homeContinueReadingInMenu ? selectorIndex : selectorIndex - static_cast<int>(recentBooks.size()),
      [&menuItems](int index) { return std::string(menuItems[index]); },
      [&menuIcons](int index) { return menuIcons[index]; });

  // Page indicator: circles on touch builds, 9x9 corner-clipped squares on button devices.
  if (getPage1ItemCount() > 0) {
    if (mappedInput.hasTouch()) {
      constexpr int kDot = 12;
      constexpr int kGap = 16;
      const int dotsX = (pageWidth - (2 * kDot + kGap)) / 2;
      const int dotsY = pageHeight - metrics.buttonHintsHeight - kPageDotsFromBottom;
      for (int i = 0; i < 2; ++i) {
        const int x = dotsX + i * (kDot + kGap);
        if (i == menuPage) {
          renderer.fillRoundedRect(x, dotsY, kDot, kDot, kDot / 2, Black);
        } else {
          renderer.drawRoundedRect(x, dotsY, kDot, kDot, 1, kDot / 2, true);
        }
      }
    } else {
      constexpr int kSquare = 9;
      constexpr int kGap = 7;
      constexpr int kFromBottom = 54;
      const int squaresX = (pageWidth - (2 * kSquare + kGap)) / 2;
      const int squaresY = pageHeight - kFromBottom - kSquare;
      for (int i = 0; i < 2; ++i) {
        const int x = squaresX + i * (kSquare + kGap);
        if (i == menuPage) {
          renderer.fillRoundedRect(x, squaresY, kSquare, kSquare, 1, Black);
        } else {
          renderer.drawRoundedRect(x, squaresY, kSquare, kSquare, 1, 1, true);
        }
      }
    }
  }

const char* backLabel = "";
  if (selectorIndex < static_cast<int>(recentBooks.size())) {
    // Books are highlighted
    if (recentBooks[selectorIndex].pinned) {
      backLabel = tr(STR_UNPIN);
    } else if (RECENT_BOOKS.getPinnedCount() < metrics.homeRecentBooksCount) {
      backLabel = tr(STR_PIN);
    }
  } else {
    // Menu entries are highlighted
    if (getPage1ItemCount() > 0) {
      backLabel = "Switch";
    }
  }

  const auto labels = mappedInput.mapLabels(backLabel, tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  renderer.displayBuffer(cleanInitialRefresh && !firstRenderDone ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);

  firstRenderDone = true;
  if (!recentsLoaded && !recentsLoading) {
    recentsLoading = true;
    const int themeThumbHeight = GUI.homeCoverThumbHeight(renderer);
    loadRecentCovers(themeThumbHeight > 0 ? themeThumbHeight : metrics.homeCoverHeight);
  }
}

void HomeActivity::switchGridPage(int page) {
  menuPage = page;
  coverGridUi->setMenuPage(page);
  // Land on the first real tab, not on the chevron that was just activated.
  selectorIndex = static_cast<int>(recentBooks.size()) + (page == 1 ? 1 : 0);
  requestUpdate();
}

void HomeActivity::openHeroPinPopup() {
  if (recentBooks.empty()) return;
  // Pinned books sort first, so an unpinned hero means nothing is pinned: no cap check needed.
  const RecentBook& hero = recentBooks.front();
  const char* label = I18N.get(hero.pinned ? StrId::STR_UNPIN : StrId::STR_PIN);
  coverGridUi->app.clearTapFlash();  // the suppressed release never reaches the grid's routing
  optionPopup.show("Pin/Unpin to Home", &label, 1, 0, [this, path = hero.path](int) {
    RECENT_BOOKS.togglePinned(path);
    RenderLock lock(*this);
    if (!recentBooks.empty() && recentBooks.front().path == path) {
      // Mirror the store, so the dot only shows if the pin really took.
      recentBooks.front().pinned = RECENT_BOOKS.isPinned(path);
    }
  });
  requestUpdate();
}

void HomeActivity::onRecentBookSelected(const std::string& path) { activityManager.goToReader(path); }

void HomeActivity::onFileBrowserOpen() { activityManager.goToFileBrowser(); }

void HomeActivity::onRecentsOpen() { activityManager.goToRecentBooks(); }

void HomeActivity::onLibraryOpen() { activityManager.goToLibrary(); }

void HomeActivity::onSettingsOpen() { activityManager.goToSettings(); }

void HomeActivity::onFileTransferOpen() { activityManager.goToFileTransfer(); }

void HomeActivity::onOpdsBrowserOpen() { activityManager.goToBrowser(); }

void HomeActivity::onAo3LibraryOpen() { activityManager.goToAo3Library(); }

void HomeActivity::onBookmarksOpen() { activityManager.goToAo3Library(0, Ao3LibraryMode::BOOKMARKS); }

void HomeActivity::onPluginsOpen() { activityManager.goToPlugins(); }