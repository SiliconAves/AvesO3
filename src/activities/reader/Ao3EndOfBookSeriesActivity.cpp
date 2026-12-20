#include "Ao3EndOfBookSeriesActivity.h"

#include <BoardConfig.h>
#include <HalStorage.h>
#include <I18n.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <new>

#include "../../Ao3Librarian.h"
#include "../../MappedInputManager.h"
#include "../../components/HeaderBackTapTarget.h"
#include "../../components/UITheme.h"
#include "../../components/icons/headerIcons.h"
#include "../../fontIds.h"
#include "ReaderUtils.h"

// ---------------------------------------------------------------------------
//  onEnter
// ---------------------------------------------------------------------------

void Ao3EndOfBookSeriesActivity::onEnter() {
  Activity::onEnter();
  buttonNavigator.setMappedInputManager(mappedInput);
  loadViewEntries();
  requestUpdate();
}

// ---------------------------------------------------------------------------
//  loadViewEntries
// ---------------------------------------------------------------------------

void Ao3EndOfBookSeriesActivity::loadViewEntries() {
  viewEntries.clear();
  const char* indexPath = "/.crosspoint/ao3_library_index.bin";
  if (!Storage.exists(indexPath)) return;

  HalFile f;
  if (!Storage.openFileForRead("AO3S", indexPath, f)) return;

  char     magic[4];
  uint8_t  version;
  uint16_t recordCount;
  uint32_t nextSequence;
  uint8_t  reserved;

  const bool readOk =
      f.read(magic, 4) == 4 &&
      f.read(&version, 1) == 1 &&
      f.read((uint8_t*)&recordCount, 2) == 2 &&
      f.read((uint8_t*)&nextSequence, 4) == 4 &&
      f.read(&reserved, 1) == 1;

  if (!readOk || memcmp(magic, "AO3X", 4) != 0 || version != 1 || recordCount > MAX_LIBRARY_BOOKS) {
    f.close();
    return;
  }

  CompactIndexRecord rec;
  for (uint16_t i = 0; i < recordCount; i++) {
    if (f.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)) break;
    if (rec.flags & 0x01) continue;                     // tombstone
    if (fnv1a(rec.seriesName) != seriesHash_) continue;  // different series
    viewEntries.push_back(buildViewEntry(rec));
    yield();
  }
  f.close();

  // Always sort by series part ascending
  std::sort(viewEntries.begin(), viewEntries.end(), [](const ViewEntry& a, const ViewEntry& b) {
    return a.seriesPart < b.seriesPart;
  });

  // Position selector on the just-closed book
  for (size_t i = 0; i < viewEntries.size(); i++) {
    if (viewEntries[i].cacheHash == originCacheHash_) {
      selectorIndex = i;
      break;
    }
  }
}

// ---------------------------------------------------------------------------
//  getBookStatus
// ---------------------------------------------------------------------------

BookStatus Ao3EndOfBookSeriesActivity::getBookStatus(uint32_t cacheHash) {
  std::string cachePath = "/.crosspoint/epub_" + std::to_string(cacheHash) + "/progress.bin";
  HalFile f;
  if (Storage.openFileForRead("AO3S", cachePath, f)) {
    uint8_t data[11];
    int dataSize = f.read(data, sizeof(data));
    f.close();
    if (dataSize == 7)  return static_cast<BookStatus>(data[6]);   // legacy 7-byte format
    if (dataSize == 11) return static_cast<BookStatus>(data[10]);  // new 11-byte format
  }
  return BookStatus::START;
}

// ---------------------------------------------------------------------------
//  loadPageCache
// ---------------------------------------------------------------------------

void Ao3EndOfBookSeriesActivity::loadPageCache(int page) {
  const int startIdx = page * 3;
  const int endIdx   = std::min(startIdx + 3, static_cast<int>(viewEntries.size()));

  for (int i = 0; i < 3; i++) {
    new (&pageCache[i]) Ao3LibraryMetadata();
    pageCacheStatus[i] = BookStatus::START;
  }

  for (int i = startIdx; i < endIdx; i++) {
    const int slot = i - startIdx;
    std::string infoPath =
        "/.crosspoint/epub_" + std::to_string(viewEntries[i].cacheHash) + "/ao3_library_info";
    HalFile f;
    if (Storage.openFileForRead("AO3S", infoPath, f)) {
      f.read((uint8_t*)&pageCache[slot], sizeof(Ao3LibraryMetadata));
      f.close();
    }
    pageCacheStatus[slot] = getBookStatus(viewEntries[i].cacheHash);
  }

  cachedPage = page;

  const int textWidth = renderer.getScreenWidth() - 40;
  for (int i = 0; i < 3; i++) {
    wrappedSummary[i].clear();
    if (pageCache[i].summary[0] != 0) {
      for (int j = 0; pageCache[i].summary[j] != '\0'; j++) {
        if (pageCache[i].summary[j] == '\n' || pageCache[i].summary[j] == '\r') {
          pageCache[i].summary[j] = ' ';
        }
      }
      wrappedSummary[i] = renderer.wrappedText(SMALL_FONT_ID, pageCache[i].summary, textWidth, 3);
    }
  }
}

void Ao3EndOfBookSeriesActivity::goBack() {
  HeaderBackTapTarget::clear();
  if (returnMode_ == SeriesReturn::PopToCaller) {
    finish();
  } else {
    activityManager.goToReader(originEpubPath_);
  }
}

// ---------------------------------------------------------------------------
//  loop
// ---------------------------------------------------------------------------

void Ao3EndOfBookSeriesActivity::loop() {
  // Guard against slow edge swipe being interpreted as a long-press Back
  if (mappedInput.wasBackGesture()) {
    goBack();
    return;
  }

  // Long press Back → go home
  if (mappedInput.isPressed(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() >= ReaderUtils::GO_HOME_MS) {
    HeaderBackTapTarget::clear();
    onGoHome();
    return;
  }

  // Short press Back
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() < ReaderUtils::GO_HOME_MS) {
    goBack();
    return;
  }

  // --- Touch and Confirm Handling ---
  bool touchOpen = false;
  
  if (mappedInput.hasTouch()) {
    const int sw = renderer.getScreenWidth();
    int tx = 0;
    int ty = 0;

    // Page flip: swipe up = next page, swipe down = previous, wrapping at the ends.
    const auto swipe = mappedInput.wasSwipe();
    if ((swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) &&
        viewEntries.size() > 3) {
      const int pages = (static_cast<int>(viewEntries.size()) + 2) / 3;
      const int cur = static_cast<int>(selectorIndex) / 3;
      const int next = (swipe == MappedInputManager::SwipeDir::Up) ? (cur + 1) % pages : (cur + pages - 1) % pages;
      selectorIndex = static_cast<size_t>(next) * 3;
      requestUpdate();
      return;
    }

    // Header row of each visible entry (AO3 square + dithered selection band), or -1.
    if (mappedInput.wasScreenTapped(tx, ty)) {
      const int pageStart = (static_cast<int>(selectorIndex) / 3) * 3;
      const int hit =
          cardLayout_.hitTest(tx, ty, sw, pageStart, static_cast<int>(viewEntries.size()));
      if (hit >= 0) {
        selectorIndex = static_cast<size_t>(hit);
        touchOpen = true;
      }
    }
  }

  // Confirm or Tap → open the selected book
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || touchOpen) {
    if (!viewEntries.empty()) {
      const int selPage = static_cast<int>(selectorIndex) / 3;
      if (selPage != cachedPage) loadPageCache(selPage);
      const int slot = static_cast<int>(selectorIndex) % 3;
      const std::string epubPath(pageCache[slot].filepath);
      if (!epubPath.empty()) {
        HeaderBackTapTarget::clear();
        activityManager.goToReader(epubPath);
        return;
      }
    }
  }

  const int total = static_cast<int>(viewEntries.size());
  if (total > 0) {
    // All four nav buttons behave the same — no panels to open in this view.
    // Right and Down = next entry; Left and Up = prev entry.
    buttonNavigator.onPress({MappedInputManager::Button::Right}, [this, total] {
      selectorIndex = (selectorIndex + 1) % total;
      requestUpdate();
    });
    buttonNavigator.onPress({MappedInputManager::Button::Down}, [this, total] {
      selectorIndex = (selectorIndex + 1) % total;
      requestUpdate();
    });
    buttonNavigator.onPress({MappedInputManager::Button::Left}, [this, total] {
      selectorIndex = (selectorIndex + total - 1) % total;
      requestUpdate();
    });
    buttonNavigator.onPress({MappedInputManager::Button::Up}, [this, total] {
      selectorIndex = (selectorIndex + total - 1) % total;
      requestUpdate();
    });
    // Long press → skip a full page of 3 entries
    buttonNavigator.onContinuous({MappedInputManager::Button::Right}, [this, total] {
      selectorIndex = ButtonNavigator::nextPageIndex(selectorIndex, total, 3);
      requestUpdate();
    });
    buttonNavigator.onContinuous({MappedInputManager::Button::Down}, [this, total] {
      selectorIndex = ButtonNavigator::nextPageIndex(selectorIndex, total, 3);
      requestUpdate();
    });
    buttonNavigator.onContinuous({MappedInputManager::Button::Left}, [this, total] {
      selectorIndex = ButtonNavigator::previousPageIndex(selectorIndex, total, 3);
      requestUpdate();
    });
    buttonNavigator.onContinuous({MappedInputManager::Button::Up}, [this, total] {
      selectorIndex = ButtonNavigator::previousPageIndex(selectorIndex, total, 3);
      requestUpdate();
    });
  }
}

// ---------------------------------------------------------------------------
//  render
// ---------------------------------------------------------------------------

void Ao3EndOfBookSeriesActivity::render(RenderLock&& lock) {
  renderer.clearScreen();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int corner = BoardConfig::ACTIVE.cornerRadius;

  int titleX = std::max(15, corner);
  if (mappedInput.hasTouch()) {
    const int backX = std::max(8, corner);
    const int size = 32;
    const int rowBytes = (size + 7) / 8;
    for (int row = 0; row < size; row++) {
      for (int col = 0; col < size; col++) {
        const uint8_t byte = icon_header_back_32.bits[row * rowBytes + (col >> 3)];
        if (((byte >> (7 - (col & 7))) & 1) == 0) {
          renderer.drawPixel(backX + col, 8 + row, true);
        }
      }
    }
    HeaderBackTapTarget::set(std::max(0, backX - 8), 0, 48, 48);
    titleX = backX + 40;
  } else {
    HeaderBackTapTarget::clear();
  }

  // Draw page counter first (when > 1 page) so we know the exact space left for the title
  int rightLimit = renderer.getScreenWidth() - std::max(15, corner + 10);
  if (static_cast<int>(viewEntries.size()) > 3) {
    const int startIdx = (selectorIndex / 3) * 3;
    char pageBuf[32];
    sprintf(pageBuf, "%d / %d",
            (startIdx / 3) + 1,
            (static_cast<int>(viewEntries.size()) + 2) / 3);
    // Anchor symmetrically to the right clear of the corner
    const int counterX =
        rightLimit - renderer.getTextWidth(SMALL_FONT_ID, pageBuf);
    renderer.drawText(SMALL_FONT_ID, counterX, 15, pageBuf);
    rightLimit = counterX - 10;
  }

  // Header: series name, truncated if needed
  const int maxTitleWidth = std::max(0, rightLimit - titleX);
  const std::string headerText = renderer.truncatedText(
      UI_12_FONT_ID, seriesName_.c_str(), maxTitleWidth, EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, titleX, 12, headerText.c_str(), true, EpdFontFamily::BOLD);
  renderer.drawLine(0, 48, renderer.getScreenWidth(), 48);

  if (viewEntries.empty()) {
    renderer.drawCenteredText(UI_10_FONT_ID, renderer.getScreenHeight() / 2,
                              "No books found in this series.");
  } else {
    const int startIdx = (selectorIndex / 3) * 3;
    const int endIdx   = std::min(startIdx + 3, static_cast<int>(viewEntries.size()));

    const int contentTop = 48;
    const int contentEnd = renderer.getScreenHeight() - metrics.buttonHintsHeight;

    // Compute and save geometry for touch hit-testing
    cardLayout_ = Ao3CardListLayout::compute(renderer, contentTop, contentEnd);

    const int currentPage = static_cast<int>(selectorIndex) / 3;
    if (currentPage != cachedPage) {
      loadPageCache(currentPage);
    }

    for (int i = startIdx; i < endIdx; i++) {
      const int slot = i - startIdx;
      const bool selected = (i == static_cast<int>(selectorIndex));
      Ao3CardRenderer::renderCard(renderer, lock, cardLayout_.entryTop[slot], viewEntries[i],
                                  pageCache[slot], pageCacheStatus[slot], wrappedSummary[slot],
                                  selected);
      if (i < endIdx - 1) {
        const int divY = contentTop + (slot + 1) * cardLayout_.entrySlot;
        renderer.drawLine(15, divY, renderer.getScreenWidth() - 15, divY);
      }
    }
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  renderer.displayBuffer();
}