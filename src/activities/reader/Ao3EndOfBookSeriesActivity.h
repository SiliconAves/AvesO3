#pragma once

#include <string>
#include <vector>

#include "../Activity.h"
#include "../../Ao3LibraryMetadata.h"
#include "../../BookStatus.h"
#include "../../Ao3ViewEntry.h"
#include "../../util/ButtonNavigator.h"
#include "activities/home/Ao3CardRenderer.h"

enum class SeriesReturn : uint8_t {
  ReopenBook,
  PopToCaller
};

class Ao3EndOfBookSeriesActivity final : public Activity {
 public:
  Ao3EndOfBookSeriesActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                              std::string seriesName, uint32_t seriesHash,
                              uint32_t originCacheHash, std::string originEpubPath,
                              SeriesReturn returnMode = SeriesReturn::ReopenBook)
      : Activity("Ao3EndOfBookSeries", renderer, mappedInput),
        seriesName_(std::move(seriesName)),
        seriesHash_(seriesHash),
        originCacheHash_(originCacheHash),
        originEpubPath_(std::move(originEpubPath)),
        returnMode_(returnMode) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  SeriesReturn returnMode_;
  void goBack();
  std::string seriesName_;
  uint32_t    seriesHash_;
  uint32_t    originCacheHash_;
  std::string originEpubPath_;

  std::vector<ViewEntry> viewEntries;
  size_t selectorIndex = 0;

  Ao3LibraryMetadata       pageCache[3];
  BookStatus               pageCacheStatus[3] = {BookStatus::START, BookStatus::START, BookStatus::START};
  std::vector<std::string> wrappedSummary[3];
  int cachedPage = -1;
  // Geometry of the visible entries, recorded by render() for touch hit-testing
  Ao3CardListLayout cardLayout_;

  ButtonNavigator buttonNavigator;

  void loadViewEntries();
  void loadPageCache(int page);
  BookStatus getBookStatus(uint32_t cacheHash);
};