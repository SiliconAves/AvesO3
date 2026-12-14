#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Ao3TagTextSearch {

constexpr char PATH[] = "/.crosspoint/ao3_tag_text.tsv";

// Streams the PC-generated TSV without rewriting or shortening tag text.
void collectMatches(const std::string& query, std::vector<uint32_t>& hashes);

}  // namespace Ao3TagTextSearch
