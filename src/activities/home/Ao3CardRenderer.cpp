#include "Ao3CardRenderer.h"

#include <GfxRenderer.h>
#include <algorithm>
#include <cstdio>

#include "../../fontIds.h"

// ---------------------------------------------------------------------------
//  Symbol Renderers (4 quadrants of the AO3 square)
// ---------------------------------------------------------------------------

namespace {

void renderSymbol(GfxRenderer& renderer, int x, int y, int s, char c, bool tl, bool tr, bool bl,
                  bool br, int yOffset) {
  Color bg = White;
  if (c == 'T') bg = LightGray;
  if (c == 'M') bg = DarkGray;
  if (c == 'E') bg = Black;
  if (bg != White) renderer.fillRoundedRect(x, y, s, s, 6, tl, tr, bl, br, bg);
  char buf[2] = {c, 0};
  if (c == '-' || c == 0) buf[0] = '-';
  const int tw = renderer.getTextWidth(UI_10_FONT_ID, buf);
  const int th = renderer.getTextHeight(UI_10_FONT_ID);
  renderer.drawText(UI_10_FONT_ID, x + (s - tw) / 2, y + (s - th) / 2 + yOffset, buf,
                    (bg == DarkGray || bg == Black) ? false : true);
}

void renderStatusSymbol(GfxRenderer& renderer, int x, int y, int s, BookStatus status, bool tl,
                        bool tr, bool bl, bool br, int yOffset, int markedPosition) {
  if (status == BookStatus::MARKED_FOR_LATER) {
    if (markedPosition > 0) {
      char buf[3];
      snprintf(buf, sizeof(buf), "%d", markedPosition);
      const int tw = renderer.getTextWidth(UI_10_FONT_ID, buf);
      const int th = renderer.getTextHeight(UI_10_FONT_ID);
      renderer.drawText(UI_10_FONT_ID, x + (s - tw) / 2, y + (s - th) / 2 + yOffset, buf, true);
    }
    return;
  }

  // Handle geometric custom renders for chapter status updates
  if (status == BookStatus::WAITING_FOR_CHAPTER || status == BookStatus::NEW_CHAPTER_AVAILABLE) {
    // 1. Calculate an upward-pointing triangle centered inside the quadrant
    const int triW = s / 2;
    const int triH = s / 2;
    const int triX = x + (s - triW) / 2;
    const int triY = y + (s - triH) / 2 + yOffset;

    const int xPts[] = {triX + triW / 2, triX, triX + triW};
    const int yPts[] = {triY, triY + triH, triY + triH};

    // Draw the black filled triangle (Both statuses get this on a white background)
    renderer.fillPolygon(xPts, yPts, 3, Black);

    // 2. If a new chapter is available, add the 9x9 circle notification badge
    if (status == BookStatus::NEW_CHAPTER_AVAILABLE) {
      const int dotW = 11;
      const int dotH = 10;
      // Positioned with a 1-pixel margin inside the top-right corner radius padding
      const int dotX = x + s - 6;
      int dotY = y - 3;

      // A corner radius of 4 on a 9x9 square forces a perfect circle primitive
      renderer.fillRoundedRect(dotX, dotY, dotW, dotH, 4, true, true, true, true, Black);
    }
    return;
  }

  // --- Fallback text rendering for standard statuses (READING, FINISHED, etc.) ---
  const char* txt = "-";
  Color bg = White;
  if (status == BookStatus::READING) {
    bg = LightGray;
    txt = "R";
  }
  if (status == BookStatus::FINISHED) {
    bg = Black;
    txt = "F";
  }

  if (bg != White) renderer.fillRoundedRect(x, y, s, s, 6, tl, tr, bl, br, bg);
  const int tw = renderer.getTextWidth(UI_10_FONT_ID, txt);
  const int th = renderer.getTextHeight(UI_10_FONT_ID);
  renderer.drawText(UI_10_FONT_ID, x + (s - tw) / 2, y + (s - th) / 2 + yOffset, txt,
                    (bg == Black) ? false : true);
}

void renderWarningSymbol(GfxRenderer& renderer, int x, int y, int s, char warning, bool tl, bool tr,
                         bool bl, bool br, int yOffset) {
  Color bg = White;
  const char* txt = "-";
  if (warning == 'B') {
    bg = DarkGray;
    txt = "!?";
  }
  if (warning == '!') {
    bg = Black;
    txt = "!";
  }
  if (bg != White) renderer.fillRoundedRect(x, y, s, s, 6, tl, tr, bl, br, bg);
  const int tw = renderer.getTextWidth(UI_10_FONT_ID, txt);
  const int th = renderer.getTextHeight(UI_10_FONT_ID);
  renderer.drawText(UI_10_FONT_ID, x + (s - tw) / 2, y + (s - th) / 2 + yOffset, txt,
                    (bg == DarkGray || bg == Black) ? false : true);
}

void renderCompletionSymbol(GfxRenderer& renderer, int x, int y, int s, bool completed, bool tl,
                            bool tr, bool bl, bool br, int yOffset) {
  const Color bg = completed ? LightGray : Black;
  renderer.fillRoundedRect(x, y, s, s, 6, tl, tr, bl, br, bg);

  if (completed) {
    // Draw a sharp 3px thick black checkmark using line primitives
    for (int dy = 0; dy < 4; dy++) {
      // Left short downward stroke
      renderer.drawLine(x + 8, y + 14 + yOffset + dy, x + 12, y + 18 + yOffset + dy);
      // Right long upward stroke
      renderer.drawLine(x + 12, y + 18 + yOffset + dy, x + 19, y + 11 + yOffset + dy);
    }
  } else {
    // Draw a 4px thick cross (X) using white line primitives
    // The 5th parameter (4) sets the thickness, and the 6th parameter (false) forces it to draw White

    // Line 1: Top-Left to Bottom-Right
    renderer.drawLine(x + 7, y + 8 + yOffset, x + 18, y + 18 + yOffset, 4, false);

    // Line 2: Bottom-Left to Top-Right
    renderer.drawLine(x + 7, y + 18 + yOffset, x + 18, y + 8 + yOffset, 4, false);
  }
}

}  // namespace

// ---------------------------------------------------------------------------
//  Ao3CardListLayout
// ---------------------------------------------------------------------------

Ao3CardListLayout Ao3CardListLayout::compute(const GfxRenderer& renderer, int contentTop,
                                            int contentEnd) {
  Ao3CardListLayout layout;
  layout.entrySlot = (contentEnd - contentTop) / 3;

  const int smallLineH = renderer.getLineHeight(SMALL_FONT_ID);
  const int pillH = renderer.getTextHeight(SMALL_FONT_ID) + 3;
  // Full card height: 56px header + 12px gap + (pillH + 8) tags + 3*20px summary + 10px gap + metadata line
  const int fullCardH = 56 + 12 + (pillH + 8) + 60 + 10 + smallLineH;
  const int slotPadY = std::max(6, (layout.entrySlot - fullCardH) / 2);

  for (int slot = 0; slot < 3; ++slot) {
    layout.entryTop[slot] = contentTop + slot * layout.entrySlot + slotPadY;
  }
  return layout;
}

// Header row of each visible entry (AO3 square + dithered selection band), or -1.
// Horizontal span: margin (20) .. screenWidth - 15; band height = 56 + 6.
int Ao3CardListLayout::hitTest(int x, int y, int screenWidth, int pageStartIdx,
                               int totalEntries) const {
  if (entrySlot <= 0 || x < 20 || x >= screenWidth - 15) return -1;
  for (int row = 0; row < 3; ++row) {
    const int bandTop = entryTop[row] - 3;
    if (y >= bandTop && y < bandTop + 56 + 6) {
      const int idx = pageStartIdx + row;
      return idx < totalEntries ? idx : -1;
    }
  }
  return -1;
}

// ---------------------------------------------------------------------------
//  Ao3CardRenderer
// ---------------------------------------------------------------------------

namespace Ao3CardRenderer {

void drawAo3Square(GfxRenderer& renderer, RenderLock& /*lock*/, int x, int y, int s, char rating,
                   char warning, bool completed, BookStatus status, int markedPosition) {
  const int h = s / 2;

  renderSymbol(renderer, x + 1, y + 1, h - 1, rating, true, false, false, false, -1);
  renderStatusSymbol(renderer, x + h + 1, y + 1, h - 1, status, false, true, false, false, -1,
                     markedPosition);
  renderWarningSymbol(renderer, x + 1, y + h + 1, h - 1, warning, false, false, true, false, -2);
  renderCompletionSymbol(renderer, x + h + 1, y + h + 1, h - 1, completed, false, false, false,
                         true, -2);

  renderer.drawRoundedRect(x, y, s, s, 1, 6, true);
  renderer.drawLine(x + 1, y + h, x + s - 1, y + h);
  renderer.drawLine(x + h, y + 1, x + h, y + s - 1);
}

void renderCard(GfxRenderer& renderer, RenderLock& lock, int y, const ViewEntry& ve,
                const Ao3LibraryMetadata& meta, BookStatus status,
                const std::vector<std::string>& wrappedSummary, bool selected,
                int markedPosition) {
  const int margin = 20;
  const int selectionHeight = 56;
  const int squareSize = selectionHeight;
  const int textX = margin + squareSize + 15;

  if (selected) {
    renderer.fillRoundedRect(textX - 8, y - 3, renderer.getScreenWidth() - textX - 15,
                             selectionHeight + 6, 8, LightGray);
  }

  const bool metaLoaded = meta.isValid();
  const char rating = metaLoaded ? meta.rating : '-';
  const char warning = metaLoaded ? meta.warning : 0;
  const bool completed = metaLoaded ? static_cast<bool>(meta.isCompleted) : false;

  drawAo3Square(renderer, lock, margin, y, squareSize, rating, warning, completed, status,
                markedPosition);

  std::string title =
      metaLoaded && meta.title[0] ? std::string(meta.title) : std::string(ve.title);
  std::string authorText =
      metaLoaded && meta.author[0] ? std::string(meta.author) : std::string(ve.authorKey);

  if (metaLoaded && meta.seriesName[0] != 0) {
    if (authorText.length() > 11) {
      authorText = authorText.substr(0, 11) + ".";
    }
    char seriesBuf[256];
    if (meta.seriesPart > 0) {
      sprintf(seriesBuf, " \xE2\x80\xA2 %d of %s", meta.seriesPart, meta.seriesName);
    } else {
      sprintf(seriesBuf, " \xE2\x80\xA2 %s", meta.seriesName);
    }
    authorText += seriesBuf;
  }

  const int maxTextWidth = renderer.getScreenWidth() - textX - 25;

  auto truncateToFit = [&](std::string& text, int fontId, EpdFontFamily::Style style) {
    if (renderer.getTextWidth(fontId, text.c_str(), style) > maxTextWidth) {
      while (!text.empty() &&
             renderer.getTextWidth(fontId, (text + "..").c_str(), style) > maxTextWidth) {
        while (!text.empty()) {
          const char c = text.back();
          text.pop_back();
          if ((c & 0xC0) != 0x80) break;
        }
      }
      text += "..";
    }
  };

  truncateToFit(title, UI_12_FONT_ID, EpdFontFamily::BOLD);
  truncateToFit(authorText, UI_10_FONT_ID, EpdFontFamily::REGULAR);

  const int titleH = renderer.getTextHeight(UI_12_FONT_ID);
  const int authorH = renderer.getTextHeight(UI_10_FONT_ID);
  const int headerGap = 4;
  const int headerTop = y + std::max(0, (selectionHeight - (titleH + headerGap + authorH)) / 2);

  renderer.drawText(UI_12_FONT_ID, textX, headerTop, title.c_str(), true, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, textX, headerTop + titleH + headerGap, authorText.c_str());

  if (metaLoaded) {
    const int pillH = renderer.getTextHeight(SMALL_FONT_ID) + 3;
    const int pillTextOffsetY = (pillH - renderer.getLineHeight(SMALL_FONT_ID)) / 2 - 1;
    const int pillRadius = std::min(6, pillH / 2);
    int blockY = y + selectionHeight + 12;

    // Tags (always show at least min(tagCount, 3); show 4th if it fits whole or >= 6 chars + "..")
    int tagCount = 0;
    int natW[4] = {0, 0, 0, 0};
    while (tagCount < 4 && meta.tags[tagCount][0] != '\0') {
      natW[tagCount] = renderer.getTextWidth(SMALL_FONT_ID, meta.tags[tagCount]);
      tagCount++;
    }

    if (tagCount > 0) {
      constexpr int pillPadX = 16;  // 8px left + 8px right
      constexpr int pillGap = 8;
      const int availW = renderer.getScreenWidth() - 2 * margin;

      auto truncateTag = [&](const char* src, int maxTextW, int* outChars) -> std::string {
        std::string text(src);
        if (renderer.getTextWidth(SMALL_FONT_ID, text.c_str()) <= maxTextW) {
          if (outChars) {
            int count = 0;
            for (unsigned char c : text) {
              if ((c & 0xC0) != 0x80) count++;
            }
            *outChars = count;
          }
          return text;
        }
        while (!text.empty()) {
          // Pop one UTF-8 codepoint
          while (!text.empty()) {
            const char c = text.back();
            text.pop_back();
            if ((c & 0xC0) != 0x80) break;
          }
          // Trim spaces (word boundary) and any existing dots
          bool trimmedSpace = false;
          while (!text.empty() && (text.back() == ' ' || text.back() == '.')) {
            if (text.back() == ' ') trimmedSpace = true;
            text.pop_back();
          }
          if (text.empty()) break;

          // Use ".." when trimming a space between words; use "." mid-word
          const char* suffix = trimmedSpace ? ".." : ".";
          if (renderer.getTextWidth(SMALL_FONT_ID, (text + suffix).c_str()) <= maxTextW) {
            if (outChars) {
              int count = 0;
              for (unsigned char c : text) {
                if ((c & 0xC0) != 0x80) count++;
              }
              *outChars = count;
            }
            return text + suffix;
          }
        }
        if (outChars) *outChars = 0;
        return ".";
      };

      std::string displayTags[4];
      int actualW[4] = {0, 0, 0, 0};
      int displayCount = 0;

      auto runWaterFill = [&](int count, std::string outTags[4], int outW[4], int minTruncChars[4]) -> bool {
        const int budget = std::max(0, availW - (count - 1) * pillGap - count * pillPadX);
        int allocW[4] = {0, 0, 0, 0};
        bool fixed[4] = {false, false, false, false};
        int remBudget = budget;
        int remCount = count;

        while (remCount > 0) {
          const int share = remBudget / remCount;
          bool anyFixed = false;
          for (int j = 0; j < count; j++) {
            if (!fixed[j] && natW[j] <= share) {
              allocW[j] = natW[j];
              fixed[j] = true;
              remBudget -= natW[j];
              remCount--;
              anyFixed = true;
            }
          }
          if (!anyFixed) {
            const int baseShare = remBudget / remCount;
            int extra = remBudget % remCount;
            for (int j = 0; j < count; j++) {
              if (!fixed[j]) {
                allocW[j] = baseShare + (extra > 0 ? 1 : 0);
                if (extra > 0) extra--;
              }
            }
            break;
          }
        }

        int slack = 0;
        for (int j = 0; j < count; j++) {
          if (natW[j] <= allocW[j]) {
            outTags[j] = meta.tags[j];
            outW[j] = natW[j];
          } else {
            const int targetW = allocW[j] + slack;
            int keptChars = 0;
            outTags[j] = truncateTag(meta.tags[j], targetW, &keptChars);
            if (minTruncChars && keptChars < minTruncChars[j]) {
              return false;
            }
            outW[j] = renderer.getTextWidth(SMALL_FONT_ID, outTags[j].c_str());
            slack = std::max(0, targetW - outW[j]);
          }
        }
        return true;
      };

      // 1. Try 4 tags with first 3 whole + 4th whole or >= 6 chars + ".."
      if (tagCount == 4) {
        const int usedW3 = (natW[0] + pillPadX) + pillGap + (natW[1] + pillPadX) + pillGap +
                           (natW[2] + pillPadX);
        const int remFor4 = availW - usedW3 - pillGap;
        if (remFor4 >= natW[3] + pillPadX) {
          displayCount = 4;
          for (int j = 0; j < 4; j++) {
            displayTags[j] = meta.tags[j];
            actualW[j] = natW[j];
          }
        } else if (remFor4 > pillPadX) {
          int chars4 = 0;
          std::string t4 = truncateTag(meta.tags[3], remFor4 - pillPadX, &chars4);
          if (chars4 >= 6) {
            displayCount = 4;
            for (int j = 0; j < 3; j++) {
              displayTags[j] = meta.tags[j];
              actualW[j] = natW[j];
            }
            displayTags[3] = t4;
            actualW[3] = renderer.getTextWidth(SMALL_FONT_ID, t4.c_str());
          }
        }

        // 2. Otherwise fit all 4 tags together via water-fill (matching legacy ~12-13 char fit)
        if (displayCount == 0) {
          int minChars4[4] = {10, 10, 10, 6};
          if (runWaterFill(4, displayTags, actualW, minChars4)) {
            displayCount = 4;
          }
        }
      }

      // 3. Otherwise render min(tagCount, 3) tags, keeping short ones snug and extending long ones
      if (displayCount == 0) {
        displayCount = std::min(tagCount, 3);
        runWaterFill(displayCount, displayTags, actualW, nullptr);
      }

      int tagX = margin;
      for (int j = 0; j < displayCount; j++) {
        const int tagW = actualW[j] + pillPadX;
        renderer.drawRoundedRect(tagX, blockY, tagW, pillH, 1, pillRadius, true);
        renderer.drawText(SMALL_FONT_ID, tagX + 8, blockY + pillTextOffsetY,
                          displayTags[j].c_str());
        tagX += tagW + pillGap;
      }
    }
    blockY += pillH + 8;

    // Summary (up to 3 pre-wrapped lines)
    for (const auto& line : wrappedSummary) {
      renderer.drawText(SMALL_FONT_ID, margin, blockY, line.c_str());
      blockY += 20;
    }
    blockY += 10;

    // Footer stats: chapters, words, updated date
    char chapBuf[16];
    const uint16_t tot =
        meta.totalChapters ? meta.totalChapters : (meta.isCompleted ? meta.chapterCount : 0);
    if (tot > 0) {
      snprintf(chapBuf, sizeof(chapBuf), "%u/%u", meta.chapterCount, tot);
    } else {
      snprintf(chapBuf, sizeof(chapBuf), "%u/?", meta.chapterCount);
    }

    char metaBuf[128];
    if (meta.updatedDate[0] != '\0') {
      sprintf(metaBuf, "Chapters: %s   Words: %lu   Updated: %s", chapBuf,
              (unsigned long)meta.wordCount, meta.updatedDate);
    } else {
      sprintf(metaBuf, "Chapters: %s   Words: %lu", chapBuf,
              (unsigned long)meta.wordCount);
    }
    renderer.drawText(SMALL_FONT_ID, margin, blockY, metaBuf);
  }
}

}  // namespace Ao3CardRenderer