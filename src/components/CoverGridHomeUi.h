#pragma once

#include <array>
#include <string>
#include <vector>

#include "HomeCoverCache.h"
#include "RecentBooksStore.h"
#include "UiAppHost.h"
#include "components/bars/tab-bar.h"
#include "components/media/book-card.h"
#include "components/media/cover-grid.h"

class CoverGridHomeUi final : public UiAppHost {
 public:
  static constexpr int THUMB_HEIGHT = 400;
  static constexpr int GRID_COLUMNS = 3;
  static constexpr int GRID_ROWS = 2;
  static constexpr int MAX_BOOKS = 1 + GRID_COLUMNS * GRID_ROWS;
  static_assert(MAX_BOOKS <= HomeCoverCache::MAX_COVERS);
  // What the third tab opens; NONE hides it.
  enum class SlotTab : uint8_t { NONE, PLUGINS, OPDS };

  explicit CoverGridHomeUi(GfxRenderer& renderer);
  void begin(const std::vector<RecentBook>& books, bool hasOpds, bool hasPlugins, bool hasContinueReading);

  void refreshCoverPaths();
  // Order of the first 9 values must match TAB_ICONS in the .cpp.
  enum class Tab { Ao3, Dashboard, Library, Bookmarks, Transfer, Files, Opds, Settings, Plugins, Next, Prev };
  static int tabCount(int page, bool opds, bool plugins) {
    return page == 0 ? 6 : (3 + (opds ? 1 : 0) + (plugins ? 1 : 0));
  }
  static Tab tabAt(int page, int index, bool opds, bool plugins);
  void setMenuPage(int page) { menuPage = page; }
  void setSelection(int selection) { selected = selection; }
  // Last drawn hero card, for the long-press hit test in HomeActivity.
  bool isHero(int x, int y) const {
    return x >= heroRect.x && x < heroRect.x + heroRect.width && y >= heroRect.y &&
           y < heroRect.y + heroRect.height;
  }
  int selectedAction(const MappedInputManager& input);
  // Exact generation height, shared by every slot and recorded during draw.
  // Thumbs must be generated at the drawn size: rescaling a dithered 1-bit
  // image aliases badly.
  int thumbHeightFor() const;
  bool takeThumbHeightChanged();

 private:
  static void screenFn(UiScreen& screen, void* user);
  static void onAction(const freeink::ui::ActionEvent& event, void* user);
  void draw(UiScreen& screen);
  void drawHeaderBand();
  void drawEmpty(UiScreen& screen);
  void drawCurrent(UiScreen& screen, freeink::ui::Rect rect, int coverRowHeight);
  void drawGrid(UiScreen& screen);
  freeink::ui::Rect layoutGrid(freeink::ui::Rect rect);
  void drawTabs(UiScreen& screen, freeink::ui::Rect rect);
  bool paintFramedCover(freeink::ui::DrawTarget& target, freeink::ui::Rect rect, size_t index);
  void refreshCoverPath(size_t index);
  void noteThumbHeight(int slotHeight);
  struct Ao3SlotMeta {
    bool isAo3 = false;
    std::string cachedPath;
    std::string fandom;
  };
  std::array<Ao3SlotMeta, MAX_BOOKS> ao3Meta;


  HomeCoverCache coverCache;
  GfxRenderer& renderer;
  const std::vector<RecentBook>* books = nullptr;
  std::array<std::string, MAX_BOOKS> coverPaths;
  int thumbHeight = 0;
  bool thumbHeightChanged = false;
  int selected = 0;
  int pending = -1;
  freeink::ui::Rect heroRect{};
  std::string heroTitle;  // title with the pin mark prepended
  int progress = -1;
  bool hasOpds = false;
  bool hasPlugins = false;

  bool hasContinueReading = false;
  char progressText[12]{};
  // Component styles and interaction tables stay off the render task's stack.
  freeink::ui::BookCardProps card;
  freeink::ui::CoverGridProps grid;
  freeink::ui::Rect gridBounds{};
  freeink::ui::TabBarProps tabs;
  std::array<freeink::ui::TabItem, 6> tabItems;
  int menuPage = 0;
};
