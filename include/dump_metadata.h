#ifndef DUMP_METADATA_H
#define DUMP_METADATA_H

#include <string>

namespace axiom {

// Dump the contents of a bmeta (bucket metadata) file
// bmeta file contains fence entries: 6 bytes per page
// Format: [prefix_byte0, prefix_byte1, diff_depth_high, diff_depth_mid, diff_depth_low, differentiator]
void DumpBMeta(const std::string& file_path);

// Dump the contents of a vpmeta (valid pages metadata) file
// vpmeta file contains a bitmap: 1 bit per page, 8 pages per byte
void DumpVPMeta(const std::string& file_path);

// Dump the contents of a plmeta (prefix length metadata) file
// plmeta file contains prefix lengths: 2 bits per page, stored as 2 bytes per 8 pages
// Format: [pl_v1 (pages 0-3), pl_v2 (pages 4-7), ...]
void DumpPLMeta(const std::string& file_path);

} // namespace axiom

#endif // DUMP_METADATA_H

