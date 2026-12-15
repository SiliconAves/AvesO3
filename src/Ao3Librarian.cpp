#include "Ao3Librarian.h"
#include "Ao3UpdateTracker.h"
#include "BookStatus.h"
#include "activities/Ao3ArchiveHelper.h"
#include <memory>
#include <Epub.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Serialization.h>
#include <functional>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>

namespace {

// Read a broad status only during indexing / explicit index maintenance.
// A missing progress.bin means the book has not been opened (Unread).
// A present but unreadable/invalid file must NOT be classified as Unread.
uint8_t readingCategoryFromProgress(uint32_t cacheHash) {
    const std::string path = "/.crosspoint/epub_" + std::to_string(cacheHash) + "/progress.bin";
    if (!Storage.exists(path.c_str())) return AO3_READING_CATEGORY_UNREAD;
    HalFile f;
    if (!Storage.openFileForRead("AO3L", path, f)) return AO3_READING_CATEGORY_UNKNOWN;
    uint8_t data[11] = {};
    const int count = f.read(data, sizeof(data));
    f.close();
    if (count != 7 && count != 11) return AO3_READING_CATEGORY_UNKNOWN;
    const auto status = static_cast<BookStatus>(data[count == 7 ? 6 : 10]);
    switch (status) {
      case BookStatus::START:
      case BookStatus::MARKED_FOR_LATER: return AO3_READING_CATEGORY_UNREAD;
      case BookStatus::READING:
      case BookStatus::WAITING_FOR_CHAPTER:
      case BookStatus::NEW_CHAPTER_AVAILABLE: return AO3_READING_CATEGORY_READING;
      case BookStatus::FINISHED: return AO3_READING_CATEGORY_FINISHED;
    }
    return AO3_READING_CATEGORY_UNKNOWN;
}

/**
 * @brief Internal stream consumer that parses AO3 metadata on the fly.
 * Uses fixed-size buffers to avoid heap fragmentation during heavy indexing.
 */
class HtmlScraper : public Print {
 public:
  enum class SummaryMode {
    NONE,
    FFF,
    NATIVE_BLOCKQUOTE
  };

  Ao3LibraryMetadata& meta;
  char buffer[1024];
  size_t bufferSize = 0;
  SummaryMode summaryMode = SummaryMode::NONE;
  bool inTag = false;
  size_t summaryBytes = 0;
  bool isInProgress = false;
  bool sawChaptersNoSlash = false;
  std::string scrapedWorkId;
  std::string scrapedDate;
  bool hasUpdatedDate = false;
  char scrapedFandom[32];
  char scrapedRel1[32];
  char scrapedRel2[32];

  explicit HtmlScraper(Ao3LibraryMetadata& m) : meta(m), scrapedWorkId(""), scrapedDate(""), hasUpdatedDate(false) {
    memset(buffer, 0, sizeof(buffer));
    bufferSize = 0;
    summaryBytes = 0;
    summaryMode = SummaryMode::NONE;
    inTag = false;
    isInProgress = false;
    memset(scrapedFandom, 0, sizeof(scrapedFandom));
    memset(scrapedRel1, 0, sizeof(scrapedRel1));
    memset(scrapedRel2, 0, sizeof(scrapedRel2));
  }

  void extractCommaSeparatedFields(const char* anchor, char* const outputs[], int maxCount, bool isRelationship = false) {
    const char* pos = strstr(buffer, anchor);
    if (!pos) return;

    const char* scan = pos + strlen(anchor);

    // Skip to the start of the first value: HTML tags (</dt>, <dd ...>,
    // <a href="...">, </b>), whitespace, and leading punctuation/quotes
    // (":", the opening '"' in FFF's quoted string, etc).
    while (scan < buffer + bufferSize) {
        if (*scan == '<') {
            while (scan < buffer + bufferSize && *scan != '>') scan++;
            if (scan < buffer + bufferSize) scan++;
        } else if (isspace(static_cast<unsigned char>(*scan)) || *scan == ':' ||
                   *scan == '"' || *scan == '/' || *scan == '-' || *scan == '_') {
            scan++;
        } else break;
    }

    int filled = 0;
    while (filled < maxCount && scan < buffer + bufferSize) {
        const char* comma = strchr(scan, ',');
        const char* lt    = strchr(scan, '<');
        const char* quote = isRelationship ? nullptr : strchr(scan, '"');

        // Earliest of the three terminators that is non-null
        const char* end = nullptr;
        for (const char* cand : { comma, lt, quote }) {
            if (cand && (!end || cand < end)) end = cand;
        }
        if (!end) break;

        // Native AO3: scan sits directly on <a href="...">. Step into its
        // text content, then re-evaluate — </a> becomes the terminator.
        if (lt && lt == scan) {
            while (scan < buffer + bufferSize && *scan != '>') scan++;
            if (scan < buffer + bufferSize) scan++;
            lt = strchr(scan, '<');
            if (!lt) break;
            end = lt;
        }

        size_t rawLen = (size_t)(end - scan);
        if (rawLen == 0) {
            // Empty token (consecutive delimiters) — skip and retry
            scan = end + 1;
            continue;
        }

        if (isRelationship) {
            // If the number of quotes in the extracted token is odd,
            // the final quote is an unbalanced wrapping quote from FFF.
            size_t qCount = 0;
            for (size_t i = 0; i < rawLen; i++) {
                if (scan[i] == '"') qCount++;
            }
            if (qCount % 2 != 0 && rawLen > 0 && scan[rawLen - 1] == '"') {
                rawLen--;
            }
        }

        // &amp; cleanup
        size_t outIdx = 0;
        size_t srcIdx = 0;
        while (srcIdx < rawLen && outIdx < 31) {
            if (scan[srcIdx] == '&' && (rawLen - srcIdx) >= 5 &&
                strncasecmp(&scan[srcIdx], "&amp;", 5) == 0) {
                outputs[filled][outIdx++] = '&';
                srcIdx += 5;
            } else {
                outputs[filled][outIdx++] = scan[srcIdx++];
            }
        }
        outputs[filled][outIdx] = '\0';
        size_t len = outIdx;

        // Trim trailing whitespace
        for (int i = (int)len - 1;
             i >= 0 && isspace(static_cast<unsigned char>(outputs[filled][i])); i--)
            outputs[filled][i] = '\0';
        //tag spillover prevention
        if (strcmp(outputs[filled], "Status:") == 0 ||
            strcmp(outputs[filled], "Characters:") == 0 ) {
            outputs[filled][0] = '\0'; // Clear out the bogus metadata label
            break;                     // Stop parsing further slots
        }
        filled++;

        if (end == lt) {
            // Native AO3: skip past </a>
            scan = lt;
            while (scan < buffer + bufferSize && *scan != '>') scan++;
            if (scan < buffer + bufferSize) scan++;
        } else {
            // FFF / plain text: skip past the comma or closing quote
            scan = end + 1;
        }
        // Skip the separator: whitespace, ',', and stray '"' characters
        // (covers native AO3's ", " between anchors and FFF's ", ")
        while (scan < buffer + bufferSize &&
               (isspace(static_cast<unsigned char>(*scan)) || *scan == ',' || *scan == '"')) scan++;
    }
  }


  size_t write(uint8_t b) override {
    char c = (char)b;

    if (bufferSize < sizeof(buffer) - 1) {
      buffer[bufferSize++] = c;
      buffer[bufferSize] = 0;
    }

    if (summaryMode != SummaryMode::NONE) {
      if (c == '<') {
        inTag = true;
      } else if (c == '>') {
        inTag = false;
        switch (summaryMode) {
          case SummaryMode::NATIVE_BLOCKQUOTE:
            if (bufferSize >= 13 && strncasecmp(buffer + bufferSize - 13, "</blockquote>", 13) == 0) {
              summaryMode = SummaryMode::NONE;
            }
            break;
          case SummaryMode::FFF:
            if (summaryBytes > 30 &&
                ((bufferSize >= 4 && strncasecmp(buffer + bufferSize - 4, "</p>", 4) == 0) ||
                 (bufferSize >= 5 && strncasecmp(buffer + bufferSize - 5, "</dd>", 5) == 0) ||
                 (bufferSize >= 6 && strncasecmp(buffer + bufferSize - 6, "</div>", 6) == 0))) {
              summaryMode = SummaryMode::NONE;
            }
            break;
          case SummaryMode::NONE:
            break;
        }
      } else if (!inTag) {
        if (summaryBytes < sizeof(meta.summary) - 1) {
          meta.summary[summaryBytes++] = c;
          meta.summary[summaryBytes] = '\0';
        }
        if (summaryBytes >= sizeof(meta.summary) - 1) {
          summaryMode = SummaryMode::NONE;
          inTag = false;
        }
      }
    }

    if (bufferSize > 800) {
      processBuffer();
      int overlap = bufferSize - 400;
      memmove(buffer, buffer + 400, overlap);
      bufferSize = overlap;
      buffer[bufferSize] = 0;
      yield();
    }
    return 1;
  }

  std::string extractDate(const char* anchor) {
    const char* pos = strstr(buffer, anchor);
    if (!pos) return "";

    const char* scan = pos + strlen(anchor);
    bool inHtm = false;
    while (scan < buffer + bufferSize) {
      if (*scan == '<') {
        inHtm = true;
        scan++;
        continue;
      }
      if (*scan == '>') {
        inHtm = false;
        scan++;
        continue;
      }
      if (inHtm) {
        scan++;
        continue;
      }
      if (isdigit(static_cast<unsigned char>(*scan))) {
        if (scan + 10 <= buffer + bufferSize) {
          bool valid = true;
          for (int i = 0; i < 10; i++) {
            if (i == 4 || i == 7) {
              if (scan[i] != '-') { valid = false; break; }
            } else {
              if (!isdigit(static_cast<unsigned char>(scan[i]))) { valid = false; break; }
            }
          }
          if (valid) {
            return std::string(scan, 10);
          }
        }
      }
      scan++;
    }
    return "";
  }

  void processBuffer() {
    if (meta.rating == '-') {
      findFuzzyField("Rating:", [this](const char* val) {
        meta.rating = Ao3Librarian::mapRating(val);
      });
    }

    if (meta.warning == 0 || meta.warning == '-') {
      findFuzzyField("Warnings:", [this](const char* val) {
        char w = Ao3Librarian::mapWarning(val);
        if (w != '-' || meta.warning == 0) meta.warning = w;
      });
      findFuzzyField("Archive Warning:", [this](const char* val) {
        char w = Ao3Librarian::mapWarning(val);
        if (w != '-' || meta.warning == 0) meta.warning = w;
      });
    }

    findFuzzyField("Words:", [this](const char* val) {
      char clean[32] = {0};
      int j = 0;
      for(int i=0; val[i] && j < 31; i++) if(isdigit(val[i])) clean[j++] = val[i];
      else if(val[i] != ',') break;
      meta.wordCount = strtoul(clean, nullptr, 10);
    });

    if (strstr(buffer, "In-Progress")) {
      isInProgress = true;
      if (sawChaptersNoSlash) {
        meta.isCompleted = false;
        meta.totalChapters = 0;
      }
    }

    findFuzzyField("Chapters:", [this](const char* val) {
      const char* slash = strchr(val, '/');
      if (slash) {
        unsigned published = 0;
        for (const char* p = val; p < slash && isdigit(static_cast<unsigned char>(*p)); ++p) {
          published = published * 10u + static_cast<unsigned>(*p - '0');
          if (published > 65535u) break;
        }
        meta.chapterCount = static_cast<uint16_t>(published);
        const char* after = slash + 1;
        bool okTotal = (*after != '\0');
        for (const char* p = after; okTotal && *p; ++p) {
          if (!isdigit(static_cast<unsigned char>(*p))) okTotal = false;
        }
        unsigned total = 0;
        if (okTotal) total = static_cast<unsigned>(atoi(after));
        meta.totalChapters = okTotal ? static_cast<uint16_t>(total) : 0;
        meta.isCompleted = okTotal && total > 0 && meta.chapterCount == static_cast<uint16_t>(total);
      } else {
        sawChaptersNoSlash = true;
        meta.chapterCount = static_cast<uint16_t>(atoi(val));
        meta.isCompleted = !isInProgress;
        meta.totalChapters = meta.isCompleted ? meta.chapterCount : 0;
      }
    });

    if (strstr(buffer, "Genre:")) extractTagsFromAnchor("Genre:");
    if (!meta.tags[3][0] && strstr(buffer, "Additional Tags:")) {
      extractTagsFromAnchor("Additional Tags:");
    }
    if (strstr(buffer, "Series:")) extractSeries();

    // Fandom: native AO3 uses "Fandom:" (singular, one fandom) or "Fandoms:"
    // (plural, multiple fandoms). FFF uses "Category:".
    // IMPORTANT: native AO3 epubs also contain a "Category:" field (M/M, F/F,
    // Gen, etc.) that appears *before* the fandom label in the HTML. Always try
    // both AO3 fandom labels first — falling through to "Category:" is correct
    // only for FFF epubs, which have no "Fandom:"/"Fandoms:" label at all.
    bool foundNativeFandom = false;
    char* fandomTarget[1] = { scrapedFandom };

    if (strstr(buffer, "Fandoms:")) {
        extractCommaSeparatedFields("Fandoms:", fandomTarget, 1);
        foundNativeFandom = true;
    } else if (strstr(buffer, "Fandom:")) {
        extractCommaSeparatedFields("Fandom:", fandomTarget, 1);
        foundNativeFandom = true;
    }

    // Only look for Category if no native fandom tag was found in this specific chunk,
    // AND the destination string is completely empty.
    if (!foundNativeFandom && scrapedFandom[0] == '\0') {
        if (strstr(buffer, "Category:")) {
            extractCommaSeparatedFields("Category:", fandomTarget, 1);
        }
    }

    // Relationships: native AO3 uses "Relationships:" (plural) or "Relationship:" (singular).
    // Take up to two comma-separated values. Pass true to enable custom nickname processing.
    if (scrapedRel1[0] == '\0' && scrapedRel2[0] == '\0') {
        const char* relAnchor = nullptr;
        if (strstr(buffer, "Relationships:")) {
            relAnchor = "Relationships:";
        } else if (strstr(buffer, "Relationship:")) {
            relAnchor = "Relationship:";
        }

        if (relAnchor) {
            char* targets[2] = { scrapedRel1, scrapedRel2 };
            extractCommaSeparatedFields(relAnchor, targets, 2, true);

            for (char* rel : targets) {
                if (rel[0] == '\0') continue;

                char cleanBuf[32];
                size_t cIdx = 0;
                bool inParen = false;

                // Look at the raw string we grabbed, but process it intelligently
                for (size_t i = 0; rel[i] != '\0'; i++) {
                    if (rel[i] == '(') {
                        inParen = true;
                        // Backtrack to remove a single space before the parenthesis if present
                        if (cIdx > 0 && cleanBuf[cIdx - 1] == ' ') {
                            cIdx--;
                        }
                    } else if (rel[i] == ')') {
                        inParen = false;
                    } else if (!inParen) {
                        // The 31-character limit is evaluated here,
                        // after skipping everything inside parentheses!
                        if (cIdx < 31) {
                            // Prevent duplicate spaces caused by stripping from the middle
                            if (rel[i] == ' ' && cIdx > 0 && cleanBuf[cIdx - 1] == ' ') {
                                continue;
                            }
                            cleanBuf[cIdx++] = rel[i];
                        }
                    }
                }
                cleanBuf[cIdx] = '\0';

                // Trim any leftover trailing whitespace safely
                while (cIdx > 0 && isspace(static_cast<unsigned char>(cleanBuf[cIdx - 1]))) {
                    cleanBuf[--cIdx] = '\0';
                }

                // Copy the isolated, clean string back into the persistent variable
                strcpy(rel, cleanBuf);
            }
        }
    }

    const char* sumPos = strstr(buffer, "Summary:");
    if (sumPos && summaryMode == SummaryMode::NONE && meta.summary[0] == '\0') {
      const char* scan = sumPos + (sizeof("Summary:") - 1);
      bool htm = false;
      while (scan < buffer + bufferSize) {
        if (*scan == '<') htm = true;
        else if (*scan == '>') htm = false;
        else if (!htm && !isspace(static_cast<unsigned char>(*scan)) && *scan != ':' && *scan != '-' && *scan != '/') {
            summaryMode = SummaryMode::FFF;
            inTag = false;
            while (scan < buffer + bufferSize && summaryBytes < sizeof(meta.summary) - 1) {
                if (*scan == '<') {
                  inTag = true;
                  if (summaryBytes > 30 &&
                      ((static_cast<size_t>(buffer + bufferSize - scan) >= 4 && strncasecmp(scan, "</p>", 4) == 0) ||
                       (static_cast<size_t>(buffer + bufferSize - scan) >= 5 && strncasecmp(scan, "</dd>", 5) == 0) ||
                       (static_cast<size_t>(buffer + bufferSize - scan) >= 6 && strncasecmp(scan, "</div>", 6) == 0))) {
                    summaryMode = SummaryMode::NONE;
                    inTag = false;
                    break;
                  }
                } else if (*scan == '>') {
                  inTag = false;
                } else if (!inTag) {
                  meta.summary[summaryBytes++] = *scan;
                }
                scan++;
            }
            meta.summary[summaryBytes] = '\0';
            if (summaryBytes >= sizeof(meta.summary) - 1) {
              summaryMode = SummaryMode::NONE;
              inTag = false;
            }
            break;
        }
        scan++;
      }
    }

    if (meta.summary[0] == '\0' && summaryMode == SummaryMode::NONE) tryExtractNativeSummary();

    // Native AO3: extract work ID from works/ URL in HTML
    const char* pos = strstr(buffer, "archiveofourown.org/works/");
    if (pos) {
      const char* p = pos + 26;
      std::string extractedId = "";
      while (*p && isdigit(static_cast<unsigned char>(*p))) {
        extractedId += *p;
        p++;
      }
      if (extractedId.size() > scrapedWorkId.size()) {
        scrapedWorkId = extractedId;
      }
    }

    // Extract last updated or published date with Updated having absolute precedence
    std::string tempDate = extractDate("Updated:");
    if (!tempDate.empty()) {
      scrapedDate = tempDate;
      hasUpdatedDate = true;
    } else if (!hasUpdatedDate) {
      tempDate = extractDate("Published:");
      if (!tempDate.empty()) {
        scrapedDate = tempDate;
      }
    }
  }

  void tryExtractNativeSummary() {
    const char* mark = strstr(buffer, ">Summary</");
    if (!mark) mark = strstr(buffer, ">Summary<");
    if (!mark) return;
    const char* bq = strstr(mark, "<blockquote");
    if (!bq) return;
    const char* gt = strchr(bq, '>');
    if (!gt) return;
    const char* scan = gt + 1;
    inTag = false;
    summaryBytes = strlen(meta.summary);
    bool closed = false;
    while (scan < buffer + bufferSize && summaryBytes < sizeof(meta.summary) - 1) {
      if (*scan == '<') {
        if (static_cast<size_t>(buffer + bufferSize - scan) >= 13 &&
            strncasecmp(scan, "</blockquote>", 13) == 0) {
          closed = true;
          break;
        }
        inTag = true;
      } else if (*scan == '>') {
        inTag = false;
      } else if (!inTag) {
        meta.summary[summaryBytes++] = *scan;
      }
      scan++;
    }
    meta.summary[summaryBytes] = '\0';
    if (!closed && summaryBytes < sizeof(meta.summary) - 1) {
      summaryMode = SummaryMode::NATIVE_BLOCKQUOTE;
    } else {
      summaryMode = SummaryMode::NONE;
      inTag = false;
    }
  }

  void findFuzzyField(const char* anchor, std::function<void(const char*)> callback) {
    const char* pos = strstr(buffer, anchor);
    if (!pos) return;

    const char* scan = pos + strlen(anchor);
    bool inHtm = false;
    const char* valStart = nullptr;

    while (scan < buffer + bufferSize) {
      if (*scan == '<') { inHtm = true; scan++; continue; }
      if (*scan == '>') { inHtm = false; scan++; continue; }
      if (!inHtm && !isspace(*scan) && *scan != ':' && *scan != '-' && *scan != '/' && *scan != 's' && *scan != 'S') {
        valStart = scan;
        break;
      }
      scan++;
    }

    if (!valStart) return;

    const char* valEnd = strchr(valStart, '<');
    if (valEnd) {
      char temp[128];
      size_t len = std::min((size_t)(valEnd - valStart), sizeof(temp) - 1);
      strncpy(temp, valStart, len);
      temp[len] = 0;
      while (len > 0 && isspace(temp[len-1])) temp[--len] = 0;
      callback(temp);
    }
  }

  void extractSeries() {
    const char* pos = strstr(buffer, "Series:");
    if (!pos) return;

    const char* scan = pos + (sizeof("Series:") - 1);
    // Skip to the start of the value
    while (scan < buffer + bufferSize) {
      if (*scan == '<') {
        while (scan < buffer + bufferSize && *scan != '>') scan++;
        if (scan < buffer + bufferSize) scan++;
      } else if (isspace(*scan) || *scan == ':' || *scan == '/' || *scan == '-' || *scan == '_') {
        scan++;
      } else {
        break;
      }
    }

    if (scan >= buffer + bufferSize) return;

    // Read characters, ignoring HTML tags, until we hit a newline or EOF.
    char seriesText[256];
    size_t outIdx = 0;
    while (scan < buffer + bufferSize && *scan != '\n' && *scan != '\r' && outIdx < sizeof(seriesText) - 1) {
      if (*scan == '<') {
        while (scan < buffer + bufferSize && *scan != '>') scan++;
      } else if (*scan != '>') {
        seriesText[outIdx++] = *scan;
      }
      scan++;
    }
    seriesText[outIdx] = 0;

    // Clean up trailing spaces
    while (outIdx > 0 && isspace(seriesText[outIdx - 1])) {
      seriesText[--outIdx] = 0;
    }

    // Native AO3: "part N of Series Title"
    {
      char* p = seriesText;
      while (*p && isspace(static_cast<unsigned char>(*p))) p++;
      if (strncasecmp(p, "part ", 5) == 0) {
        const char* num = p + 5;
        int part = atoi(num);
        while (*num && isdigit(static_cast<unsigned char>(*num))) num++;
        while (*num && isspace(static_cast<unsigned char>(*num))) num++;
        if (strncasecmp(num, "of ", 3) == 0) {
          num += 3;
          while (*num && isspace(static_cast<unsigned char>(*num))) num++;
          if (part > 0 && *num) {
            meta.seriesPart = static_cast<uint16_t>(part);
            strncpy(meta.seriesName, num, sizeof(meta.seriesName) - 1);
            meta.seriesName[sizeof(meta.seriesName) - 1] = '\0';
            return;
          }
        }
      }
    }

    // FanFicFare: "Title [N]"
    char* bracketPos = strrchr(seriesText, '[');
    if (bracketPos) {
      int part = atoi(bracketPos + 1);
      if (part > 0) meta.seriesPart = part;

      *bracketPos = 0; // Terminate name before bracket
      size_t nameLen = strlen(seriesText);
      while (nameLen > 0 && isspace(seriesText[nameLen - 1])) {
        seriesText[--nameLen] = 0;
      }
      strncpy(meta.seriesName, seriesText, sizeof(meta.seriesName) - 1);
      meta.seriesName[sizeof(meta.seriesName) - 1] = '\0';
    } else {
      strncpy(meta.seriesName, seriesText, sizeof(meta.seriesName) - 1);
      meta.seriesName[sizeof(meta.seriesName) - 1] = '\0';
    }
  }

void extractTagsFromAnchor(const char* anchor) {
    const char* pos = strstr(buffer, anchor);
    if (!pos) return;

    const char* scan = pos + strlen(anchor);
    // Properly skip whole HTML tags and delimiters, so </b> doesn't leave 'b>' behind
    while (scan < buffer + bufferSize) {
      if (*scan == '<') {
        while (scan < buffer + bufferSize && *scan != '>') scan++;
        if (scan < buffer + bufferSize) scan++; // skip '>'
      } else if (isspace(*scan) || *scan == ':' || *scan == '/' || *scan == '-' || *scan == '_') {
        scan++;
      } else {
        break;
      }
    }
    // Skip past already-extracted tags in the HTML source so the scan
    // position stays in sync with the destination slot index.
    int alreadyFilled = 0;
    while (alreadyFilled < 4 && meta.tags[alreadyFilled][0]) alreadyFilled++;

    for (int i = 0; i < alreadyFilled && scan < buffer + bufferSize; i++) {
      const char* closingA = strstr(scan, "</a>");
      if (!closingA) break;
      scan = closingA + 4;
      while (scan < buffer + bufferSize && (isspace(*scan) || *scan == ',' || *scan == '"')) scan++;
    }

    // check tagIdx and find the first empty slot
    int tagIdx = alreadyFilled;

    while (tagIdx < 4 && scan < buffer + bufferSize) {
      const char* comma = strchr(scan, ',');
      const char* lt = strchr(scan, '<');
      const char* actualEnd = (comma && lt) ? std::min(comma, lt) : (comma ? comma : lt);
      if (!actualEnd) break;

      if (lt && lt == scan) {
        // Native AO3: scan is sitting on an <a href="...">, skip into its text content
        while (scan < buffer + bufferSize && *scan != '>') scan++;

        // boundary check after pointer advancement
        if (scan >= buffer + bufferSize) break;
        scan++; // skip '>'

        // Recalculate lt and actualEnd now that we're inside the tag text
        lt = strchr(scan, '<');
        if (!lt) break;
        actualEnd = lt;
      }

      size_t rawLen = (size_t)(actualEnd - scan);
      if (rawLen == 0) { scan = lt; continue; } // empty text node, skip

      // Decode HTML entities while copying into dst.
      // Currently handles &amp; → &. Returns decoded byte count.
      auto decodeEntities = [](char* dst, size_t dstMax, const char* src, size_t srcLen) -> size_t {
        size_t out = 0, in = 0;
        while (in < srcLen && out < dstMax) {
          if (src[in] == '&' && srcLen - in >= 5 &&
              strncasecmp(src + in, "&amp;", 5) == 0) {
            dst[out++] = '&';
            in += 5;
          } else {
            dst[out++] = src[in++];
          }
        }
        dst[out] = '\0';
        return out;
      };

      char tempTag[64] = {0};
      size_t processLen = 0;

      const char* auPrefix = "Alternate Universe - ";
      const size_t auLen = 21;

      const char* irPrefix = "Implied/Referenced ";
      const size_t irLen = 19;

      if (rawLen > auLen && strncasecmp(scan, auPrefix, auLen) == 0) {
        strcpy(tempTag, "AU-");
        size_t decoded = decodeEntities(tempTag + 3, sizeof(tempTag) - 4,
                                  scan + auLen, rawLen - auLen);
        processLen = 3 + decoded;

      } else if (rawLen > irLen && strncasecmp(scan, irPrefix, irLen) == 0) {
        strcpy(tempTag, "I/R ");
        size_t decoded = decodeEntities(tempTag + 4, sizeof(tempTag) - 5,
                                        scan + irLen, rawLen - irLen);
        processLen = 4 + decoded;

      } else {
        // Standard tag: decode entities before measuring/truncating
        processLen = decodeEntities(tempTag, sizeof(tempTag) - 1, scan, rawLen);
      }

      bool truncated = processLen > 15;
      size_t len = std::min(processLen, truncated ? (size_t)14 : (size_t)15);
      strncpy(meta.tags[tagIdx], tempTag, len);
      meta.tags[tagIdx][len] = 0;

      // trim space
      size_t cleanLen = len;
      while (cleanLen > 0 && isspace(static_cast<unsigned char>(meta.tags[tagIdx][cleanLen - 1]))) {
        meta.tags[tagIdx][--cleanLen] = '\0';
      }

      // remove Other tag and leave others blank
      if (tagIdx == 0 && (strcmp(meta.tags[tagIdx], "Other") == 0 || strncmp(meta.tags[tagIdx], "Other", 5) == 0)) {
        meta.tags[tagIdx][0] = '\0';
        break;
      }

      if (truncated) {
        // If cleanLen was reduced by trimming a space, we have room for 2 dots to reach 15 chars
        if (cleanLen < 14) {
          meta.tags[tagIdx][cleanLen] = '.';
          meta.tags[tagIdx][cleanLen + 1] = '.';
          meta.tags[tagIdx][cleanLen + 2] = '\0';
        } else {
          // Normal mid-word truncation (1 dot)
          meta.tags[tagIdx][cleanLen] = '.';
          meta.tags[tagIdx][cleanLen + 1] = '\0';
        }
      }

      tagIdx++;

      if (actualEnd == lt) {
        // Native AO3: skip past </a> closing tag and the ", " separator (including quotes)
        scan = lt;
        while (scan < buffer + bufferSize && *scan != '>') scan++;
        if (scan < buffer + bufferSize) scan++; // skip '>'
        while (scan < buffer + bufferSize && (isspace(*scan) || *scan == ',' || *scan == '"')) scan++;
      } else {
        // FFF: plain comma-separated text, just advance past the comma and whitespace
        scan = actualEnd + 1;
        while (scan < buffer + bufferSize && (isspace(*scan) || *scan == ',')) scan++;
      }
    }
  }
};

} // namespace

bool Ao3Librarian::scrape(const Epub& epub, bool force, BatchIndexState* batchState,
                          const std::vector<uint64_t>* excludedWorkIds,
                          bool* skippedByWorkId, uint64_t expectedWorkIdHash,
                          std::string* actualWorkId, bool updateBaseline) {
  if (skippedByWorkId) *skippedByWorkId = false;
  // Archived fics are intentionally outside the library; their sidecar filepath
  // is the restore origin. Never overwrite it — return true so callers don't
  // treat this as an indexing error.
  if (Ao3ArchiveHelper::isInReadFolder(epub.getPath()) && !Ao3Paths::isInBookmarks(epub.getPath())) return true;

  const std::string infoPath = epub.getCachePath() + "/ao3_library_info";

  if (!force && Storage.exists(infoPath.c_str())) {
    auto existing = std::unique_ptr<Ao3LibraryMetadata>(new Ao3LibraryMetadata());
    if (getLibraryInfo(epub, *existing)) {
      if (existing->isValid() && existing->version >= 10 && existing->rating != '-' 
                && existing->warning != 0 && existing->summary[0] != 0 && existing->wordCount > 0) {
        // If ao3-info.bin is missing but we already have cached library info,
        // we can still attempt to rebuild ao3-info.bin if we sniff a native preface
        if (!epub.hasAo3Info() && sniffNativeAo3Preface(epub)) {
          auto meta = std::unique_ptr<Ao3LibraryMetadata>(new Ao3LibraryMetadata());
          std::string scrapedWorkId = "";
          std::string scrapedDate = "";
          char tempFandom[32] = {};
          char tempRel1[32] = {};
          char tempRel2[32] = {};
          if (parseTitlePage(epub, *meta, scrapedWorkId, scrapedDate, tempFandom, tempRel1, tempRel2)) {
            if (!scrapedWorkId.empty()) {
              epub.saveAo3Info(scrapedWorkId, scrapedDate, meta->isCompleted);
            }
          }
        }
        return true;
      }
    }
  }

  auto meta = std::unique_ptr<Ao3LibraryMetadata>(new Ao3LibraryMetadata());
  std::string scrapedWorkId = "";
  std::string scrapedDate = "";
  char scrapedFandom[32] = {};
  char scrapedRel1[32]   = {};
  char scrapedRel2[32]   = {};

  if (!parseTitlePage(epub, *meta, scrapedWorkId, scrapedDate, scrapedFandom, scrapedRel1, scrapedRel2)) return false;
  if (actualWorkId) *actualWorkId = scrapedWorkId;
  // An EPUB with a different AO3 Work ID must not overwrite an existing
  // index entry or its library sidecar. Do this before every disk mutation.
  if (expectedWorkIdHash && !scrapedWorkId.empty() &&
      Ao3UpdateTracker::hashWorkId(scrapedWorkId) != expectedWorkIdHash) {
    Ao3UpdateTracker::recordDuplicateCandidate(epub.getPath(), scrapedWorkId,
                                               "work-id-mismatch");
    return false;
  }

  strncpy(meta->filepath, epub.getPath().c_str(), 255);

  // Clean up "&amp;" in the title
  std::string title = epub.getTitle();
  size_t titlePos = 0;
  while ((titlePos = title.find("&amp;", titlePos)) != std::string::npos) {
    title.replace(titlePos, 5, "&");
    titlePos += 1; // Advance past the newly inserted '&'
  }
  strncpy(meta->title, title.c_str(), 127);
  meta->title[127] = '\0';

  // Clean up "&amp;" in the author name (covers co-authored fics!)
  std::string author = epub.getAuthor();
  size_t authorPos = 0;
  while ((authorPos = author.find("&amp;", authorPos)) != std::string::npos) {
    author.replace(authorPos, 5, "&");
    authorPos += 1;
  }
  strncpy(meta->author, author.c_str(), 127);
  meta->author[127] = '\0';

  strncpy(meta->updatedDate, scrapedDate.c_str(), sizeof(meta->updatedDate) - 1);
  meta->updatedDate[sizeof(meta->updatedDate) - 1] = '\0';

  strncpy(meta->fandom, scrapedFandom, sizeof(meta->fandom) - 1);
  meta->fandom[sizeof(meta->fandom) - 1] = '\0';

  // Generate the ao3-info.bin sidecar if missing and we extracted a valid Work ID
  if (!epub.hasAo3Info() && !scrapedWorkId.empty()) {
    epub.saveAo3Info(scrapedWorkId, scrapedDate, meta->isCompleted);
  }

  if (excludedWorkIds && !scrapedWorkId.empty()) {
    const uint64_t workIdHash = Ao3UpdateTracker::hashWorkId(scrapedWorkId);
    if (std::binary_search(excludedWorkIds->begin(), excludedWorkIds->end(), workIdHash)) {
      std::string existingPath;
      uint64_t existingSize = 0;
      const bool found = findWorkId(workIdHash, existingPath, existingSize);
      uint16_t existingChapters = 0;
      bool chaptersKnown = false;
      if (found) {
        const uint32_t existingHash = static_cast<uint32_t>(
            std::hash<std::string>{}(existingPath));
        const std::string sidecar = "/.crosspoint/epub_" +
                                    std::to_string(existingHash) + "/ao3_library_info";
        HalFile metadata;
        if (Storage.openFileForRead("AO3L", sidecar, metadata) &&
            metadata.seek(offsetof(Ao3LibraryMetadata, chapterCount)) &&
            metadata.read(&existingChapters, sizeof(existingChapters)) ==
                sizeof(existingChapters)) {
          chaptersKnown = true;
        }
        if (metadata) metadata.close();
      }
      HalFile candidate;
      uint64_t candidateSize = 0;
      if (Storage.openFileForRead("AO3L", epub.getPath(), candidate)) {
        candidateSize = candidate.fileSize64();
        candidate.close();
      }
      const char* classification =
          (found && existingPath == epub.getPath()) ? "same-path-replacement" :
          (found && (candidateSize != existingSize ||
                     (chaptersKnown && existingChapters != meta->chapterCount)))
              ? "updated-version"
              : "second-physical-copy";
      Ao3UpdateTracker::recordDuplicateCandidate(epub.getPath(), scrapedWorkId, classification);
      if (skippedByWorkId) *skippedByWorkId = true;
      return true;
    }
  }

  HalFile f;
  if (Storage.openFileForWrite("AO3L", infoPath, f)) {
    f.write((uint8_t*)meta.get(), sizeof(Ao3LibraryMetadata));
    f.close();

    CompactIndexRecord rec;
    memset(&rec, 0, sizeof(rec));

    strncpy(rec.title,         meta->title,      63);
    strncpy(rec.author,        meta->author,     31);
    strncpy(rec.seriesName,    meta->seriesName, 31);
    strncpy(rec.fandom,        scrapedFandom,    31);
    strncpy(rec.relationship1, scrapedRel1,      31);
    strncpy(rec.relationship2, scrapedRel2,      31);
    rec.wordCount  = meta->wordCount;
    rec.seriesPart = meta->seriesPart;
    rec.cacheHash  = static_cast<uint32_t>(
                         std::hash<std::string>{}(epub.getPath()));
    // Indexing is the appropriate time to establish the compact status.
    // Existing records with a known category retain it when their progress
    // sidecar is unreadable; they are never silently reset to Unread.
    rec.flags      = AO3_FLAG_HAS_META | readingCategoryFromProgress(rec.cacheHash);
    if ((rec.flags & AO3_FLAG_READING_CATEGORY_MASK) == AO3_READING_CATEGORY_FINISHED)
      rec.flags |= AO3_FLAG_FINISHED;
    if (meta->rating == 'E') rec.flags |= AO3_FLAG_EXPLICIT;
    if (meta->isCompleted) {
      rec.flags |= AO3_FLAG_COMPLETED;
      if (meta->chapterCount == 1) rec.flags |= AO3_FLAG_ONESHOT;
    }

    const char* owner = batchState ? nullptr : owningIndex(rec.cacheHash);
    const char* destination = owner ? owner : Ao3Paths::indexPathFor(epub.getPath());
    if (!writeIndexRecord(rec, destination, batchState)) {
        return false;
    }

    if (updateBaseline && !Ao3UpdateTracker::capture(
            epub.getPath(), scrapedWorkId.empty() ? epub.getAo3WorkId() : scrapedWorkId)) {
      LOG_ERR("AO3L", "Could not save EPUB refresh baseline");
      return false;
    }

    return true;
  }
  return false;
}

bool Ao3Librarian::getLibraryInfo(const Epub& epub, Ao3LibraryMetadata& meta) {
  const std::string infoPath = epub.getCachePath() + "/ao3_library_info";
  HalFile f;
  if (Storage.openFileForRead("AO3L", infoPath, f)) {
    if (f.read((uint8_t*)&meta, sizeof(meta)) >=
        static_cast<int>(offsetof(Ao3LibraryMetadata, totalChapters))) {
      f.close();
      return meta.isValid();
    }
    f.close();
  }
  return false;
}

bool Ao3Librarian::parseTitlePage(const Epub& epub,
                                  Ao3LibraryMetadata& meta,
                                  std::string& scrapedWorkId,
                                  std::string& scrapedDate,
                                  char* scrapedFandom,
                                  char* scrapedRel1,
                                  char* scrapedRel2) {
  if (epub.getSpineItemsCount() == 0) return false;

  // Check up to the first 3 spine items to account for internal cover pages
  int itemsToCheck = std::min(3, epub.getSpineItemsCount());
  bool foundInfoSpine = false;

  for (int i = 0; i < itemsToCheck; i++) {
    std::string href = epub.getSpineItem(i).href;
    auto scraper = std::unique_ptr<HtmlScraper>(new HtmlScraper(meta));

    if (epub.readItemContentsToStream(href, *scraper, 1024)) {
      scraper->processBuffer();

      // workId/date may be in a different spine (e.g. native AO3 preface) —
      // propagate from whichever spine finds them first, as before.
      if (scrapedWorkId.empty() && !scraper->scrapedWorkId.empty()) {
        scrapedWorkId = scraper->scrapedWorkId;
      }
      if (scrapedDate.empty() && !scraper->scrapedDate.empty()) {
        scrapedDate = scraper->scrapedDate;
      }

      // Fandom/relationship: take both from the FIRST spine where fandom
      // is found, as a unit — including an empty relationship as final.
      if (!foundInfoSpine && scraper->scrapedFandom[0] != '\0') {
        foundInfoSpine = true;
        strncpy(scrapedFandom, scraper->scrapedFandom, 31);
        scrapedFandom[31] = '\0';
        strncpy(scrapedRel1, scraper->scrapedRel1, 31);
        scrapedRel1[31] = '\0';
        strncpy(scrapedRel2, scraper->scrapedRel2, 31);
        scrapedRel2[31] = '\0';
      }
    }
  }
  return meta.wordCount > 0;
}

bool Ao3Librarian::sniffNativeAo3Preface(const Epub& epub) {
  if (epub.getSpineItemsCount() <= 0) return false;

  struct PrefaceSniffer final : public Print {
    char buf[2400];
    size_t n = 0;
    bool match = false;
    size_t write(uint8_t b) override {
      if (match) return 1;
      if (n + 1 < sizeof(buf)) {
        buf[n++] = static_cast<char>(b);
        buf[n] = '\0';
      }
      if (n >= 40 && !match) {
        if (strstr(buf, "archiveofourown.org/works/")) match = true;
        else if (strstr(buf, "Posted originally on") && strstr(buf, "archiveofourown")) match = true;
      }
      return 1;
    }
  };

  auto sniffer = std::unique_ptr<PrefaceSniffer>(new PrefaceSniffer());
  epub.readItemContentsToStream(epub.getSpineItem(0).href, *sniffer, 8192);
  return sniffer->match;
}

char Ao3Librarian::mapRating(const char* s) {
  if (strcasestr(s, "General")) return 'G';
  if (strcasestr(s, "Teen")) return 'T';
  if (strcasestr(s, "Mature")) return 'M';
  if (strcasestr(s, "Explicit")) return 'E';
  return '-';
}

char Ao3Librarian::mapWarning(const char* s) {
  if (strcasestr(s, "Creator Chose Not To Use") || strcasestr(s, "Choose Not To Use Archive Warnings")) return 'B';
  if (strcasestr(s, "No Archive Warnings Apply")) return '-';
  if (strlen(s) > 3) return '!';
  return '-';
}

void Ao3Librarian::scanGlobalLibrary(std::vector<Ao3LibraryMetadata>& out) {
  const char* cacheRoot = "/.crosspoint";
  HalFile root = Storage.open(cacheRoot);
  if (!root || !root.isDirectory()) return;

  HalFile entry;
  while (entry = root.openNextFile()) {
    char name[64];
    entry.getName(name, sizeof(name));
    if (entry.isDirectory() && strncmp(name, "epub_", 5) == 0) {
      std::string infoPath = std::string(cacheRoot) + "/" + name + "/ao3_library_info";
      if (Storage.exists(infoPath.c_str())) {
        HalFile f;
        if (Storage.openFileForRead("AO3L", infoPath, f)) {
          Ao3LibraryMetadata meta;
          if (f.read((uint8_t*)&meta, sizeof(meta)) >=
              static_cast<int>(offsetof(Ao3LibraryMetadata, totalChapters))) {
            if (meta.isValid()) {
              out.push_back(meta);
            }
          }
          f.close();
        }
      }
    }
    entry.close();
    yield();
  }
  root.close();
}

bool Ao3Librarian::hasAnyAo3Fics() {
  const char* cacheRoot = "/.crosspoint";
  HalFile root = Storage.open(cacheRoot);
  if (!root || !root.isDirectory()) return false;

  bool found = false;
  HalFile entry;
  while (entry = root.openNextFile()) {
    char name[64];
    entry.getName(name, sizeof(name));
    if (entry.isDirectory() && strncmp(name, "epub_", 5) == 0) {
      std::string infoPath = std::string(cacheRoot) + "/" + name + "/ao3_library_info";
      if (Storage.exists(infoPath.c_str())) {
        found = true;
        entry.close();
        break;
      }
    }
    entry.close();
    yield();
  }
  root.close();
  return found;
}

bool Ao3Librarian::inspectIndex(const char* indexPath, IndexInfo& info) {
    info = IndexInfo{};
    if (!Storage.exists(indexPath)) return true;

    HalFile f;
    if (!Storage.openFileForRead("AO3L", indexPath, f)) {
        info.health = IndexHealth::CORRUPT;
        return false;
    }
    char magic[4];
    uint8_t version = 0;
    uint8_t reserved = 0;
    const bool headerOk = f.read(magic, 4) == 4 && f.read(&version, 1) == 1 &&
                          f.read(&info.recordCount, 2) == 2 &&
                          f.read(&info.nextSequence, 4) == 4 && f.read(&reserved, 1) == 1;
    const uint64_t required = static_cast<uint64_t>(INDEX_HEADER_SIZE) +
                              static_cast<uint64_t>(info.recordCount) * sizeof(CompactIndexRecord);
    if (!headerOk || memcmp(magic, "AO3X", 4) != 0 || version != 1 || f.fileSize64() < required) {
        f.close();
        info.health = IndexHealth::CORRUPT;
        return false;
    }

    CompactIndexRecord rec;
    uint16_t recordsRead = 0;
    while (recordsRead < info.recordCount && f.read(&rec, sizeof(rec)) == sizeof(rec)) {
        if (!(rec.flags & AO3_FLAG_TOMBSTONE)) info.liveCount++;
        recordsRead++;
    }
    f.close();
    if (recordsRead != info.recordCount) {
        info.health = IndexHealth::CORRUPT;
        return false;
    }
    info.health = (info.recordCount > MAX_LIBRARY_BOOKS || info.liveCount > MAX_LIBRARY_BOOKS)
                      ? IndexHealth::OVER_CAPACITY
                      : IndexHealth::VALID;
    return true;
}

bool Ao3Librarian::isIndexWritable(const char* indexPath) {
    IndexInfo info;
    return inspectIndex(indexPath, info) &&
           (info.health == IndexHealth::MISSING || info.health == IndexHealth::VALID);
}

bool Ao3Librarian::readLiveHash(const char* indexPath, uint32_t cacheHash,
                                CompactIndexRecord& out) {
    IndexInfo info;
    if (!inspectIndex(indexPath, info) || info.health == IndexHealth::MISSING ||
        info.health == IndexHealth::CORRUPT) return false;
    HalFile f;
    if (!Storage.openFileForRead("AO3L", indexPath, f) || !f.seek(INDEX_HEADER_SIZE)) return false;
    CompactIndexRecord rec;
    for (uint16_t i = 0; i < info.recordCount; ++i) {
        if (f.read(&rec, sizeof(rec)) != sizeof(rec)) break;
        if (!(rec.flags & AO3_FLAG_TOMBSTONE) && rec.cacheHash == cacheHash) {
            out = rec;
            f.close();
            return true;
        }
    }
    f.close();
    return false;
}

bool Ao3Librarian::hasLiveHash(const char* indexPath, uint32_t cacheHash) {
    CompactIndexRecord rec;
    return readLiveHash(indexPath, cacheHash, rec);
}

const char* Ao3Librarian::owningIndex(uint32_t cacheHash) {
    if (hasLiveHash(Ao3Paths::MAIN_INDEX, cacheHash)) return Ao3Paths::MAIN_INDEX;
    if (hasLiveHash(Ao3Paths::BOOKMARKS_INDEX, cacheHash)) return Ao3Paths::BOOKMARKS_INDEX;
    if (hasLiveHash(Ao3Paths::REPOSITORY_INDEX, cacheHash)) return Ao3Paths::REPOSITORY_INDEX;
    return nullptr;
}

bool Ao3Librarian::tombstoneHash(const char* indexPath, uint32_t cacheHash) {
    if (!isIndexWritable(indexPath) || !Storage.exists(indexPath)) return false;
    IndexInfo info;
    if (!inspectIndex(indexPath, info) || info.health != IndexHealth::VALID) return false;
    HalFile f = Storage.open(indexPath, O_RDWR);
    if (!f) return false;
    CompactIndexRecord rec;
    for (uint16_t i = 0; i < info.recordCount; ++i) {
        if (!f.seek(offsetOf(i)) || f.read(&rec, sizeof(rec)) != sizeof(rec)) break;
        if (!(rec.flags & AO3_FLAG_TOMBSTONE) && rec.cacheHash == cacheHash) {
            rec.flags |= AO3_FLAG_TOMBSTONE;
            const bool ok = f.seek(offsetOf(i)) && f.write(&rec, sizeof(rec)) == sizeof(rec);
            f.close();
            return ok;
        }
    }
    f.close();
    return false;
}

bool Ao3Librarian::transferRecord(uint32_t cacheHash, const char* destinationIndex) {
    if (!destinationIndex || !isIndexWritable(destinationIndex) || !hasRoom(destinationIndex)) return false;
    CompactIndexRecord rec;
    const char* source = owningIndex(cacheHash);
    if (!source || !readLiveHash(source, cacheHash, rec)) return false;
    if (strcmp(source, destinationIndex) == 0) return true;
    rec.flags &= static_cast<uint8_t>(~AO3_FLAG_TOMBSTONE);
    if (!writeIndexRecord(rec, destinationIndex)) return false;
    if (!tombstoneHash(source, cacheHash)) {
        tombstoneHash(destinationIndex, cacheHash);
        return false;
    }
    const char* indexes[] = {Ao3Paths::MAIN_INDEX, Ao3Paths::BOOKMARKS_INDEX,
                             Ao3Paths::REPOSITORY_INDEX};
    for (const char* index : indexes) {
        if (strcmp(index, source) != 0 && strcmp(index, destinationIndex) != 0) {
            tombstoneHash(index, cacheHash);
        }
    }
    return true;
}

bool Ao3Librarian::readPathForHash(uint32_t cacheHash, std::string& path) {
    static constexpr size_t kFilepathOffset = 720;
    char filepath[256] = {};
    const std::string sidecar = "/.crosspoint/epub_" + std::to_string(cacheHash) +
                                "/ao3_library_info";
    HalFile f;
    if (!Storage.openFileForRead("AO3L", sidecar, f) || !f.seek(kFilepathOffset) ||
        f.read(filepath, sizeof(filepath) - 1) <= 0) {
        if (f) f.close();
        return false;
    }
    f.close();
    if (!filepath[0]) return false;
    path = filepath;
    return true;
}

namespace {
uint64_t readWorkIdHashForCache(uint32_t cacheHash) {
    const std::string info = "/.crosspoint/epub_" + std::to_string(cacheHash) + "/ao3-info.bin";
    HalFile f;
    if (!Storage.openFileForRead("AO3L", info, f) || f.size() < 9) {
        if (f) f.close();
        return 0;
    }
    bool completed = false;
    std::string workId;
    serialization::readPod(f, completed);
    serialization::readString(f, workId);
    f.close();
    return Ao3UpdateTracker::hashWorkId(workId);
}
}

void Ao3Librarian::collectWorkIdHashes(const char* indexPath, std::vector<uint64_t>& out) {
    IndexInfo info;
    if (!inspectIndex(indexPath, info) || info.health == IndexHealth::MISSING ||
        info.health == IndexHealth::CORRUPT) return;
    HalFile f;
    if (!Storage.openFileForRead("AO3L", indexPath, f) || !f.seek(INDEX_HEADER_SIZE)) return;
    CompactIndexRecord rec;
    out.reserve(out.size() + info.liveCount);
    for (uint16_t i = 0; i < info.recordCount; ++i) {
        if (f.read(&rec, sizeof(rec)) != sizeof(rec)) break;
        if (rec.flags & AO3_FLAG_TOMBSTONE) continue;
        const uint64_t hash = readWorkIdHashForCache(rec.cacheHash);
        if (hash) out.push_back(hash);
        if ((i & 0x1F) == 0x1F) yield();
    }
    f.close();
}

bool Ao3Librarian::findWorkId(uint64_t workIdHash, std::string& existingPath,
                              uint64_t& existingSize) {
    const char* indexes[] = {Ao3Paths::BOOKMARKS_INDEX, Ao3Paths::REPOSITORY_INDEX,
                             Ao3Paths::MAIN_INDEX};
    for (const char* index : indexes) {
        IndexInfo info;
        if (!inspectIndex(index, info) || info.health == IndexHealth::MISSING ||
            info.health == IndexHealth::CORRUPT) continue;
        HalFile f;
        if (!Storage.openFileForRead("AO3L", index, f) || !f.seek(INDEX_HEADER_SIZE)) continue;
        CompactIndexRecord rec;
        for (uint16_t i = 0; i < info.recordCount; ++i) {
            if (f.read(&rec, sizeof(rec)) != sizeof(rec)) break;
            if (rec.flags & AO3_FLAG_TOMBSTONE) continue;
            if (readWorkIdHashForCache(rec.cacheHash) != workIdHash) continue;
            f.close();
            if (!readPathForHash(rec.cacheHash, existingPath)) return false;
            HalFile book;
            if (Storage.openFileForRead("AO3L", existingPath, book)) {
                existingSize = book.fileSize64();
                book.close();
            }
            return true;
        }
        f.close();
    }
    return false;
}

bool Ao3Librarian::writeIndexRecord(const CompactIndexRecord& rec,
                                    const char* indexPath,
                                    BatchIndexState* batchState) {
    IndexInfo indexInfo;
    if (batchState && Storage.exists(indexPath)) {
        HalFile check;
        if (!Storage.openFileForRead("AO3L", indexPath, check)) return false;
        char magic[4];
        uint8_t version = 0;
        uint16_t recordCount = 0;
        const bool valid = check.read(magic, 4) == 4 && check.read(&version, 1) == 1 &&
                           check.read(&recordCount, 2) == 2 &&
                           memcmp(magic, "AO3X", 4) == 0 && version == 1 &&
                           recordCount <= MAX_LIBRARY_BOOKS &&
                           check.fileSize64() >= static_cast<uint64_t>(INDEX_HEADER_SIZE) +
                                                     static_cast<uint64_t>(recordCount) *
                                                         sizeof(CompactIndexRecord);
        check.close();
        if (!valid) return false;
        indexInfo.health = IndexHealth::VALID;
    } else if (!inspectIndex(indexPath, indexInfo) || indexInfo.health == IndexHealth::CORRUPT) {
        LOG_ERR("AO3L", "Refusing to replace invalid index: %s", indexPath);
        return false;
    }
    if (indexInfo.health == IndexHealth::OVER_CAPACITY) {
        LOG_ERR("AO3L", "Index is read-only over capacity: %s", indexPath);
        return false;
    }
    const bool needsCreate = indexInfo.health == IndexHealth::MISSING;

    // --- Create fresh file with empty header if needed ---
    if (needsCreate) {
        HalFile f;
        if (!Storage.openFileForWrite("AO3L", indexPath, f)) return false;
        uint8_t  v = 1,  r = 0;
        uint16_t c = 0;
        uint32_t s = 0;
        f.write((uint8_t*)"AO3X", 4);
        f.write(&v, 1);
        f.write((uint8_t*)&c, 2);
        f.write((uint8_t*)&s, 4);
        f.write(&r, 1);
        f.close();
        if (batchState) {
            batchState->reset();
        }
    }

    // --- Open for read/write ---
    HalFile f = Storage.open(indexPath, O_RDWR);
    if (!f) return false;

    // --- O(1) fast path for known-new batch records ---
    if (batchState) {
        CompactIndexRecord recToWrite = rec;
        recToWrite.addedSequence = batchState->nextSequence;

        if (batchState->freeSlotCursor < batchState->freeSlots.size()) {
            uint16_t slot = batchState->freeSlots[batchState->freeSlotCursor];
            if (!f.seek(offsetOf(slot)) ||
                f.write((uint8_t*)&recToWrite, sizeof(recToWrite)) != sizeof(recToWrite)) {
                f.close();
                return false;
            }
            batchState->freeSlotCursor++;
            batchState->nextSequence++;
        } else {
            if (batchState->recordCount >= MAX_LIBRARY_BOOKS) {
                f.close();
                return false;
            }
            uint16_t newSlot = batchState->recordCount;
            if (!f.seek(offsetOf(newSlot)) ||
                f.write((uint8_t*)&recToWrite, sizeof(recToWrite)) != sizeof(recToWrite)) {
                f.close();
                return false;
            }
            uint16_t newRecordCount = newSlot + 1;
            uint32_t newNextSeq = batchState->nextSequence + 1;
            f.seek(5);
            f.write((uint8_t*)&newRecordCount, 2);
            f.seek(7);
            f.write((uint8_t*)&newNextSeq, 4);
            f.close();
            batchState->recordCount = newRecordCount;
            batchState->nextSequence = newNextSeq;
            return true;
        }

        uint32_t newNextSeq = batchState->nextSequence;
        f.seek(7);
        f.write((uint8_t*)&newNextSeq, 4);
        f.close();
        return true;
    }

    char     magic[4];
    uint8_t  version;
    uint16_t recordCount;
    uint32_t nextSequence;
    uint8_t  reserved[1];
    f.read(magic, 4);
    f.read(&version, 1);
    f.read((uint8_t*)&recordCount, 2);
    f.read((uint8_t*)&nextSequence, 4);
    f.read(reserved, 1);

    int32_t  updateSlot     = -1;
    uint32_t preservedSeq   = 0;
    uint8_t  preservedFlags = 0;
    int32_t  freeSlot       = -1;
    uint16_t liveCount      = 0;

    constexpr size_t CHUNK_SIZE = 16;
    auto chunkBuf = std::unique_ptr<CompactIndexRecord[]>(new (std::nothrow) CompactIndexRecord[CHUNK_SIZE]);
    CompactIndexRecord singleRec;

    uint16_t processed = 0;
    while (processed < recordCount) {
        uint16_t toRead = chunkBuf ? std::min<uint16_t>(CHUNK_SIZE, recordCount - processed) : 1;
        size_t bytesToRead = toRead * sizeof(CompactIndexRecord);
        CompactIndexRecord* records = chunkBuf ? chunkBuf.get() : &singleRec;
        int bytesRead = f.read(records, bytesToRead);
        if (bytesRead <= 0) break;
        uint16_t recordsRead = static_cast<uint16_t>(bytesRead / sizeof(CompactIndexRecord));
        if (recordsRead == 0) break;

        for (uint16_t j = 0; j < recordsRead; j++) {
            uint16_t i = processed + j;
            const auto& existing = records[j];
            if (existing.flags & 1) {
                if (freeSlot < 0) freeSlot = i;
            } else {
                liveCount++;
                if (existing.cacheHash == rec.cacheHash) {
                    updateSlot     = i;
                    preservedSeq   = existing.addedSequence;
                    preservedFlags = existing.flags &
                                     (AO3_FLAG_FINISHED | AO3_FLAG_READING_CATEGORY_MASK);
                }
            }
        }
        processed += recordsRead;
        if (recordsRead < toRead) break;
    }

    CompactIndexRecord recToWrite = rec;

    if (updateSlot >= 0) {
        recToWrite.addedSequence = preservedSeq;
        // Preserve a prior known status if the sidecar disappeared. A new
        // (genuinely unread) book is still initialized as Unread above.
        // When a valid progress file is present, its fresh status wins.
        const std::string progressPath = "/.crosspoint/epub_" +
                                         std::to_string(rec.cacheHash) + "/progress.bin";
        if ((recToWrite.flags & AO3_FLAG_READING_CATEGORY_MASK) ==
                AO3_READING_CATEGORY_UNKNOWN ||
            (!Storage.exists(progressPath.c_str()) &&
             (preservedFlags & AO3_FLAG_READING_CATEGORY_MASK) !=
                 AO3_READING_CATEGORY_UNKNOWN)) {
            recToWrite.flags &= static_cast<uint8_t>(~(AO3_FLAG_FINISHED |
                                                       AO3_FLAG_READING_CATEGORY_MASK));
            recToWrite.flags |= preservedFlags;
        }
        f.seek(offsetOf(updateSlot));
        f.write((uint8_t*)&recToWrite, sizeof(recToWrite));
        f.close();
        return true;
    }

    recToWrite.addedSequence = nextSequence;
    nextSequence++;

    if (freeSlot >= 0) {
        f.seek(offsetOf(freeSlot));
        f.write((uint8_t*)&recToWrite, sizeof(recToWrite));
    } else {
        if (liveCount >= MAX_LIBRARY_BOOKS) {
            f.close();
            return false;
        }
        f.seek(f.size());
        f.write((uint8_t*)&recToWrite, sizeof(recToWrite));
        recordCount++;
        f.seek(5);
        f.write((uint8_t*)&recordCount, 2);
    }

    f.seek(7);
    f.write((uint8_t*)&nextSequence, 4);

    f.close();
    return true;
}

bool Ao3Librarian::tombstoneRecord(const std::string& epubPath) {
    const uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(epubPath));
    const char* owner = owningIndex(hash);
    return owner && tombstoneHash(owner, hash);
}

bool Ao3Librarian::setRecordStatus(const std::string& epubPath, uint8_t status) {
    const uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(epubPath));
    const char* owner = owningIndex(hash);
    if (!owner || !isIndexWritable(owner)) return false;
    IndexInfo info;
    if (!inspectIndex(owner, info) || info.health != IndexHealth::VALID) return false;

    uint8_t category = AO3_READING_CATEGORY_UNREAD;
    const BookStatus bookStatus = static_cast<BookStatus>(status);
    if (bookStatus == BookStatus::READING || bookStatus == BookStatus::WAITING_FOR_CHAPTER ||
        bookStatus == BookStatus::NEW_CHAPTER_AVAILABLE) {
        category = AO3_READING_CATEGORY_READING;
    } else if (bookStatus == BookStatus::FINISHED) {
        category = AO3_READING_CATEGORY_FINISHED;
    }

    HalFile f = Storage.open(owner, O_RDWR);
    if (!f) return false;
    CompactIndexRecord rec;
    for (uint16_t i = 0; i < info.recordCount; ++i) {
        if (!f.seek(offsetOf(i)) || f.read(&rec, sizeof(rec)) != sizeof(rec)) break;
        if (!(rec.flags & AO3_FLAG_TOMBSTONE) && rec.cacheHash == hash) {
            rec.flags &= static_cast<uint8_t>(~(AO3_FLAG_FINISHED | AO3_FLAG_READING_CATEGORY_MASK));
            rec.flags |= category;
            if (bookStatus == BookStatus::FINISHED) rec.flags |= AO3_FLAG_FINISHED;
            const bool ok = f.seek(offsetOf(i)) && f.write(&rec, sizeof(rec)) == sizeof(rec);
            f.close();
            return ok;
        }
    }
    f.close();
    return false;
}

bool Ao3Librarian::setRecordFinished(const std::string& epubPath, bool finished) {
    if (finished) return setRecordStatus(epubPath, static_cast<uint8_t>(BookStatus::FINISHED));
    const uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(epubPath));
    const char* owner = owningIndex(hash);
    if (!owner || !isIndexWritable(owner)) return false;
    IndexInfo info;
    if (!inspectIndex(owner, info) || info.health != IndexHealth::VALID) return false;
    HalFile f = Storage.open(owner, O_RDWR);
    if (!f) return false;
    CompactIndexRecord rec;
    for (uint16_t i = 0; i < info.recordCount; ++i) {
        if (!f.seek(offsetOf(i)) || f.read(&rec, sizeof(rec)) != sizeof(rec)) break;
        if (!(rec.flags & AO3_FLAG_TOMBSTONE) && rec.cacheHash == hash) {
            rec.flags &= static_cast<uint8_t>(~(AO3_FLAG_FINISHED | AO3_FLAG_READING_CATEGORY_MASK));
            const bool ok = f.seek(offsetOf(i)) && f.write(&rec, sizeof(rec)) == sizeof(rec);
            f.close();
            return ok;
        }
    }
    f.close();
    return false;
}

int Ao3Librarian::sanitizeIndex(const char* indexPath, int* statusesResolved) {
    if (statusesResolved) *statusesResolved = 0;
    IndexInfo info;
    if (!inspectIndex(indexPath, info)) return -1;
    if (info.health == IndexHealth::MISSING) return 0;
    if (info.health != IndexHealth::VALID) return -1;
    const uint16_t recordCount = info.recordCount;

    HalFile f = Storage.open(indexPath, O_RDWR);
    if (!f) return -1;

    // Byte offset of the filepath field inside Ao3LibraryMetadata:
    // magic[4] + version[1] + rating[1] + warning[1] + isCompleted[1]
    // + wordCount[4] + chapterCount[2] + seriesPart[2]
    // + seriesName[128] + summary[512] + tags[4][16] = 720
    static constexpr size_t kFilepathOffset = 720;
    static constexpr size_t kFilepathLen    = 256;

    int tombstoned = 0;
    CompactIndexRecord rec;

    for (uint16_t i = 0; i < recordCount; i++) {
        f.seek(offsetOf(i));
        if (f.read((uint8_t*)&rec, sizeof(rec)) != sizeof(rec)) break;

        if (rec.flags & 0x01) continue; // already tombstoned

        // Check whether the sidecar exists for this hash.
        std::string sidecarPath = "/.crosspoint/epub_";
        sidecarPath += std::to_string(rec.cacheHash);
        sidecarPath += "/ao3_library_info";

        bool valid = false;
        bool needsMetaBackfill = !(rec.flags & AO3_FLAG_HAS_META);
        bool needsStatusBackfill =
            (rec.flags & AO3_FLAG_READING_CATEGORY_MASK) == AO3_READING_CATEGORY_UNKNOWN;
        uint8_t metaFlags = AO3_FLAG_HAS_META;
        // A missing sidecar makes openFileForRead fail, so no separate exists() check.
        // Read only the filepath field — avoids a full 1232-byte struct on the stack.
        HalFile sf;
        if (Storage.openFileForRead("AO3L", sidecarPath, sf)) {
            if (sf.seek(kFilepathOffset)) {
                char filepath[kFilepathLen];
                memset(filepath, 0, sizeof(filepath));
                sf.read((uint8_t*)filepath, kFilepathLen - 1);
                if (filepath[0] != '\0' && Storage.exists(filepath)) {
                    valid = true;
                    // If the sidecar is valid but the index record is missing meta flags, backfill them.
                    if (needsMetaBackfill) {
                        uint8_t hdr[offsetof(Ao3LibraryMetadata, seriesPart)] = {};
                        if (sf.seek(0) && sf.read(hdr, sizeof(hdr)) == sizeof(hdr)) {
                            const char rating = static_cast<char>(hdr[offsetof(Ao3LibraryMetadata, rating)]);
                            const bool isCompleted = hdr[offsetof(Ao3LibraryMetadata, isCompleted)] != 0;
                            uint16_t chapterCount = 0;
                            memcpy(&chapterCount, hdr + offsetof(Ao3LibraryMetadata, chapterCount), sizeof(chapterCount));
                            if (rating == 'E') metaFlags |= AO3_FLAG_EXPLICIT;
                            if (isCompleted) {
                                metaFlags |= AO3_FLAG_COMPLETED;
                                if (chapterCount == 1) metaFlags |= AO3_FLAG_ONESHOT;
                            }
                        }
                    }
                }
            }
            sf.close();
        }

        bool resolvedStatus = false;
        if (valid && needsStatusBackfill) {
            // Only Library Cleanup performs legacy backfill, never filter
            // confirmation. Preserve old FINISHED flags if progress is absent;
            // leave corrupt/unreadable progress unresolved for investigation.
            uint8_t category = readingCategoryFromProgress(rec.cacheHash);
            if (category != AO3_READING_CATEGORY_UNKNOWN) {
                if (category == AO3_READING_CATEGORY_UNREAD &&
                    (rec.flags & AO3_FLAG_FINISHED) &&
                    !Storage.exists(("/.crosspoint/epub_" +
                                     std::to_string(rec.cacheHash) + "/progress.bin").c_str())) {
                    category = AO3_READING_CATEGORY_FINISHED;
                }
                rec.flags &= static_cast<uint8_t>(~(AO3_FLAG_READING_CATEGORY_MASK |
                                                    AO3_FLAG_FINISHED));
                rec.flags |= category;
                if (category == AO3_READING_CATEGORY_FINISHED) rec.flags |= AO3_FLAG_FINISHED;
                resolvedStatus = true;
            } else {
                needsStatusBackfill = false;  // Do not persist an invented status.
            }
        }

        if (!valid) {
            rec.flags |= 0x01;
            f.seek(offsetOf(i));
            f.write((uint8_t*)&rec, sizeof(rec));
            tombstoned++;
            LOG_DBG("AO3L", "sanitizeIndex: tombstoned ghost record (hash %u)", rec.cacheHash);
        } else if (needsMetaBackfill || needsStatusBackfill) {
            rec.flags |= metaFlags;
            if (f.seek(offsetOf(i)) &&
                f.write((uint8_t*)&rec, sizeof(rec)) == sizeof(rec) &&
                resolvedStatus && statusesResolved) {
                ++*statusesResolved;
            }
        }

        yield();
    }

    f.close();
    if (tombstoned > 0) {
        LOG_INF("AO3L", "sanitizeIndex: removed %d ghost record(s)", tombstoned);
    }
    return tombstoned;
}

int Ao3Librarian::liveCount(const char* indexPath) {
    IndexInfo info;
    if (!inspectIndex(indexPath, info)) return -1;
    if (info.health == IndexHealth::MISSING) return 0;
    if (info.health == IndexHealth::CORRUPT) return -1;
    return info.liveCount;
}

bool Ao3Librarian::readRecord(const std::string& epubPath, CompactIndexRecord& out) {
    const uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(epubPath));
    const char* owner = owningIndex(hash);
    return owner && readLiveHash(owner, hash, out);
}
