#pragma once

#include <string>
#include <vector>

#include "../../Ao3LibraryMetadata.h"
#include "../../Ao3ViewEntry.h"
#include "../../BookStatus.h"

class GfxRenderer;
class RenderLock;

struct Ao3CardListLayout {
  int entrySlot = 0;
  int entryTop[3] = {0, 0, 0};

  static Ao3CardListLayout compute(const GfxRenderer& renderer, int contentTop, int contentEnd);
  int hitTest(int x, int y, int screenWidth, int pageStartIdx, int totalEntries) const;
};

namespace Ao3CardRenderer {

void renderCard(GfxRenderer& renderer, RenderLock& lock, int y, const ViewEntry& ve,
                const Ao3LibraryMetadata& meta, BookStatus status,
                const std::vector<std::string>& wrappedSummary, bool selected,
                int markedPosition = -1);

void drawAo3Square(GfxRenderer& renderer, RenderLock& lock, int x, int y, int s, char rating,
                   char warning, bool completed, BookStatus status, int markedPosition = -1);

}  // namespace Ao3CardRenderer