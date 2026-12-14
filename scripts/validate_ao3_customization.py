#!/usr/bin/env python3
"""Static contract checks for the AvesO3 PinUIRestyle customization."""

from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]


def text(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


def require(name: str, condition: bool) -> None:
    if not condition:
        print(f"FAIL: {name}")
        raise SystemExit(1)
    print(f"PASS: {name}")


compact = text("src/Ao3CompactIndexRecord.h")
paths = text("src/Ao3Paths.h")
librarian = text("src/Ao3Librarian.cpp")
indexer = text("src/activities/home/Ao3IndexActivity.cpp")
filter_cpp = text("src/activities/home/Ao3FilterPanel.cpp")
filter_h = text("src/activities/home/Ao3FilterPanel.h")
library = text("src/activities/home/Ao3LibraryActivity.cpp")
settings = text("src/activities/home/Ao3LibrarySettingsActivity.cpp")
archive = text("src/activities/Ao3ArchiveHelper.cpp")
end = text("src/activities/reader/Ao3EndOfBookActivity.cpp")
home = text("src/activities/home/HomeActivity.cpp")
refresh = text("src/activities/home/Ao3RefreshActivity.cpp")
tag_search = text("src/Ao3TagTextSearch.cpp")
receive = text("src/activities/network/Ao3ReceiveActivity.cpp")
sync = text("src/activities/network/AO3SyncActivity.cpp")

require("PSRAM capacity is 2000", "MAX_LIBRARY_BOOKS = 2000" in compact)
require("non-PSRAM upstream capacity is retained", "MAX_LIBRARY_BOOKS = 1000" in compact)
require("three independent indexes exist", all(token in paths for token in (
    "MAIN_INDEX", "BOOKMARKS_INDEX", "REPOSITORY_INDEX")))
require("over-capacity is distinct from corruption", "IndexHealth::OVER_CAPACITY" in librarian and
        "Refusing to replace invalid index" in librarian)
require("writer does not delete an over-capacity index", "Storage.remove(indexPath)" not in librarian)
require("Main indexing loads both secondary indexes", all(token in indexer for token in (
    "Ao3Paths::BOOKMARKS_INDEX", "Ao3Paths::REPOSITORY_INDEX", "collectWorkIdHashes")))
require("Work-ID duplicates are classified without deleting files", all(token in librarian for token in (
    "same-path-replacement", "updated-version", "second-physical-copy", "recordDuplicateCandidate")))
require("unsupported EPUBs move to Skipped AO3", 'archiveRoot = "/Skipped AO3"' in indexer)
require("damaged EPUB repair and download-again handling remain", all(token in indexer for token in (
    "patchZipHeaders", "salvageDamaged", "moveToDownloadAgain", "DIR_REPAIR")))
require("reading filter has Unread Reading Finished", all(token in filter_cpp for token in (
    '"Unread"', '"Reading"', '"Finished"', "WAITING_FOR_CHAPTER", "NEW_CHAPTER_AVAILABLE")))
require("Additional Tags uses streaming TSV search", "Ao3TagTextSearch::collectMatches" in filter_cpp and
        "while (file.available())" in tag_search)
require("TSV is not rewritten or reduced to compact tags", "openFileForWrite" not in tag_search)
require("Bookmark and Archive transfers are index-only by default", "moveEpubOnTransfer" in archive and
        "transferRecord" in archive)
require("Finished remains a status-only end-of-book action", "ROW_FINISHED" in end and
        "setRecordStatus" in end)
require("Archive and Move to Read are separate end-of-book actions", "ROW_ARCHIVE" in end and
        "ROW_MOVE_READ" in end and "moveToRepository" in end and "archiveFic" in end)
require("only Go Home invokes home navigation", "activityManager.goHome" not in end)
require("exact centered kudos reminder is preserved", "Remember to leave kudos and a comment on the AO3 story page. :)" in end and
        "bannerStyle.align = fui::TextAlign::Center" in end)
require("Refresh Updated EPUBs is separate from cleanup", "Refresh Updated EPUBs" in settings and
        "sanitizeIndex" in settings and "Ao3RefreshActivity" in settings)
require("refresh covers all three indexes", all(token in refresh for token in (
    "Ao3Paths::MAIN_INDEX", "Ao3Paths::BOOKMARKS_INDEX", "Ao3Paths::REPOSITORY_INDEX")))
require("Aves update paths mark metadata refresh pending", "Ao3UpdateTracker::markChanged" in receive and
        "Ao3UpdateTracker::markChanged" in sync)
require("Repository is available from Home", "onRepositoryOpen" in home and "AO3 Repository" in home)
require("secondary settings action is disabled", "executeManagePanel = mode_ == Ao3LibraryMode::REGULAR" in library and
        "enabled = i == 0 || mode_ == Ao3LibraryMode::REGULAR" in library)
require("auto folder indexing is Main-only", "mode_ == Ao3LibraryMode::REGULAR && autoIndexOnOpen_" in library)
require("secondary management runs refresh, not folder indexing",
        "managePanelRowIndex == 0 && mode_ != Ao3LibraryMode::REGULAR" in library and
        "std::make_unique<Ao3RefreshActivity>" in library)
require("upstream swapNavButtons preference remains", "swapNavButtons && screenState" in library)
require("filter left-edge/back handling remains", "Button::Back" in filter_cpp)

print("All AO3 customization contract checks passed.")
sys.exit(0)
