# AvesO3 PinUIRestyle customization manifest

Foundation: official `AvesO3-PinUIRestyle` source supplied by the user. The older `bookmarks-adv-filter-integration` source was used only as a feature reference.

## Implemented contracts

- Main, Bookmarks, and Repository use the unchanged 239-byte AO3 index record format.
- PSRAM builds allow 2,000 records per index. Non-PSRAM builds retain the upstream 1,000-record cap.
- Structurally valid over-capacity indexes are read-only rather than deleted, rebuilt, or truncated. A device-safe capped view can be browsed; mutations are refused.
- Repository is a third home-screen library with independent sort/filter state.
- Bookmark and Archive operations transfer index membership without moving the EPUB by default. `Move EPUBs on Bookmark/Archive` enables future physical transfers. `Move to Read` remains an explicit separate operation.
- Finished is a reading-status change only. It does not move or archive a book.
- Main indexing loads path hashes and stable AO3 Work IDs from both secondary indexes before adding records. Same-work discoveries are classified as same-path replacements, updated versions, or second physical copies and recorded under `/.crosspoint/ao3_duplicate_candidates.tsv`; files are not deleted or renamed.
- The native filter panel adds Unread, Reading, and Finished. `START` and `MARKED_FOR_LATER` map to Unread; `READING`, `WAITING_FOR_CHAPTER`, and `NEW_CHAPTER_AVAILABLE` map to Reading; `FINISHED` maps to Finished. Upstream WIP transitions are unchanged.
- Native search adds an Additional Tags scope backed by a streaming, read-only scan of `/.crosspoint/ao3_tag_text.tsv`. Full PC-generated rows are not shortened or rebuilt. Duplicate rows are deduplicated in search results and obsolete hashes cannot match a current index entry.
- Unsupported EPUBs found by Main indexing are moved to `/Skipped AO3` with relative paths preserved. Damaged EPUB repair, download-again fallback, and batch continuation are retained.
- `Refresh Updated EPUBs` is separate from Library Cleanup. It scans all three indexes, uses file size and modification time snapshots in each `/.crosspoint/epub_<hash>/ao3_refresh.bin`, consumes explicit pending markers from AvesO3 update paths, verifies stable Work ID when a baseline exists, refreshes only changed metadata in the owning index, preserves progress/status/membership, and invalidates content-derived caches only.
- End-of-book Bookmark, Finished, Archive, Move to Read, AO3 page, series, and update actions remain on the screen. Only Go Home performs home navigation. The centered reminder is exactly: `Remember to leave kudos and a comment on the AO3 story page. :)`
- Main-only automatic folder indexing is preserved. Bookmarks and Repository are not auto-scanned; they are changed by explicit membership actions and maintenance. Their normal browsing, filters, navigation, and refresh operation remain available.
- The upstream `swapNavButtons` preference, hardware navigation, and filter Back/left-edge behavior remain intact. The Settings row is disabled in secondary-library management views.

## Validation

Run from the repository root:

```bash
python3 scripts/validate_ao3_customization.py
./bin/clang-format-fix -g
pio run -e default
pio run -e x4pro
```

The static contract validator and host syntax/tests for the new core headers, snapshot tracker, and streaming TSV matcher were run in the delivery environment. Full PlatformIO builds and repository formatting require PlatformIO, the pinned FreeInk submodule, and clang-format 21; those tools were unavailable in the delivery container and must be run before merging.

Hardware checks remain required for Main auto-indexing, index-only transfers, optional movement, over-capacity read-only browsing, all four orientations, update refresh, and internal/PSRAM heap headroom.
