#include "bucket_metadata.h"
#include "varint.h"
#include <fstream>
#include <sstream>
#include <iomanip>
#include <system_error>
#include <filesystem>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <limits>
#include <type_traits>
#include <sys/stat.h>

namespace axiom {

namespace {

constexpr char kRunMetaMagic[8] = {'A', 'X', 'R', 'M', 'E', 'T', 'A', '1'};
constexpr uint32_t kRunMetaVersion = 3;
constexpr uint64_t kMaxRunMetaBytes = 4ULL * 1024 * 1024 * 1024;

uint64_t RunMetaChecksum(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

template <typename T>
void AppendScalar(std::vector<uint8_t>& out, T value) {
    static_assert(std::is_integral_v<T>);
    const size_t old = out.size();
    out.resize(old + sizeof(T));
    std::memcpy(out.data() + old, &value, sizeof(T));
}

template <typename T>
bool ConsumeScalar(const std::vector<uint8_t>& in, size_t& off, T* value) {
    static_assert(std::is_integral_v<T>);
    if (off > in.size() || in.size() - off < sizeof(T)) return false;
    std::memcpy(value, in.data() + off, sizeof(T));
    off += sizeof(T);
    return true;
}

bool WriteAll(int fd, const uint8_t* p, size_t n) {
    while (n != 0) {
        const ssize_t wrote = ::write(fd, p, n);
        if (wrote > 0) {
            p += static_cast<size_t>(wrote);
            n -= static_cast<size_t>(wrote);
            continue;
        }
        if (wrote < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

std::error_code ValidateConfiguredFenceFormat(const BucketMetadata& metadata,
                                              const char* operation) {
    const bool restart_mode = RestartFenceEnabled();
    for (size_t i = 0; i < metadata.chunks.size(); ++i) {
        const bool restart_blob =
            IsRestartFenceBlob(metadata.chunks[i].compressed_data);
        if (restart_blob == restart_mode) continue;
        std::cerr << "[bucket_metadata] fence format mismatch during "
                  << operation << " in " << metadata.bucket_id
                  << " chunk=" << i << " configured="
                  << (restart_mode ? "restart" : "legacy") << " actual="
                  << (restart_blob ? "restart" : "legacy") << '\n';
        return std::make_error_code(std::errc::illegal_byte_sequence);
    }
    return {};
}

std::error_code LoadRunMeta(const std::string& data_directory,
                            const std::string& bucket_id,
                            BucketMetadata* out) {
    const std::string path = data_directory + "/" + bucket_id + ".rmeta";
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::error_code(errno, std::system_category());
    struct stat st {};
    if (::fstat(fd, &st) != 0 || st.st_size < 0 ||
        static_cast<uint64_t>(st.st_size) > kMaxRunMetaBytes) {
        const int e = errno ? errno : EIO;
        ::close(fd);
        return std::error_code(e, std::system_category());
    }
    std::vector<uint8_t> buf(static_cast<size_t>(st.st_size));
    size_t got = 0;
    while (got < buf.size()) {
        const ssize_t n = ::read(fd, buf.data() + got, buf.size() - got);
        if (n > 0) {
            got += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        ::close(fd);
        return std::make_error_code(std::errc::io_error);
    }
    ::close(fd);
    constexpr size_t kFixedV1 = sizeof(kRunMetaMagic) + sizeof(uint32_t) * 2 + 8 +
                                sizeof(uint64_t) * 4;
    if (buf.size() < kFixedV1 + sizeof(uint64_t) ||
        std::memcmp(buf.data(), kRunMetaMagic, sizeof(kRunMetaMagic)) != 0) {
        return std::make_error_code(std::errc::illegal_byte_sequence);
    }
    uint64_t stored_checksum = 0;
    std::memcpy(&stored_checksum, buf.data() + buf.size() - sizeof(uint64_t),
                sizeof(uint64_t));
    if (RunMetaChecksum(buf.data(), buf.size() - sizeof(uint64_t)) != stored_checksum)
        return std::make_error_code(std::errc::illegal_byte_sequence);

    size_t off = sizeof(kRunMetaMagic);
    uint32_t version = 0, prefix = 0;
    uint8_t leading = 0;
    uint64_t nsst = 0, nchunk = 0, nsep = 0, nbitmap = 0, nranges = 0;
    if (!ConsumeScalar(buf, off, &version) ||
        (version != 1 && version != 2 && version != kRunMetaVersion) ||
        !ConsumeScalar(buf, off, &prefix) || prefix > 16 ||
        !ConsumeScalar(buf, off, &leading))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    // The first development build of v2 could snapshot a legacy metadata
    // object whose prefix_length field had never been initialized. All extant
    // writers use two-byte fences, so recover those images deterministically;
    // the in-struct default prevents creation of any new zero-prefix image.
    if (prefix == 0) prefix = 2;
    if (off > buf.size() || buf.size() - off < 7) return std::make_error_code(std::errc::illegal_byte_sequence);
    off += 7;
    if (!ConsumeScalar(buf, off, &nsst) || !ConsumeScalar(buf, off, &nchunk) ||
        !ConsumeScalar(buf, off, &nsep) || !ConsumeScalar(buf, off, &nbitmap) ||
        nsst > (1ULL << 32) || nchunk > (1ULL << 32) ||
        nsep > (1ULL << 32) || nbitmap > kMaxRunMetaBytes)
        return std::make_error_code(std::errc::illegal_byte_sequence);
    if (version >= 2 &&
        (!ConsumeScalar(buf, off, &nranges) || nranges > (1ULL << 20)))
        return std::make_error_code(std::errc::illegal_byte_sequence);

    BucketMetadata parsed;
    parsed.bucket_id = bucket_id;
    const size_t dash = bucket_id.find('-');
    if (dash == std::string::npos) return std::make_error_code(std::errc::invalid_argument);
    try {
        parsed.bucket_number = std::stoull(bucket_id.substr(dash + 1));
    } catch (...) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    parsed.prefix_length = prefix;
    parsed.leading_partial = leading != 0;
    parsed.sstable_ids.resize(static_cast<size_t>(nsst));
    for (uint64_t& sid : parsed.sstable_ids)
        if (!ConsumeScalar(buf, off, &sid))
            return std::make_error_code(std::errc::illegal_byte_sequence);
    parsed.chunks.reserve(static_cast<size_t>(nchunk));
    for (uint64_t i = 0; i < nchunk; ++i) {
        ChunkEntry c{};
        uint64_t compressed = 0;
        if (!ConsumeScalar(buf, off, &c.start_page_index) ||
            !ConsumeScalar(buf, off, &c.end_page_index) ||
            (version >= 3 &&
             !ConsumeScalar(buf, off, &c.readable_end_page_index)) ||
            !ConsumeScalar(buf, off, &c.num_separators) ||
            !ConsumeScalar(buf, off, &compressed) || compressed > kMaxRunMetaBytes ||
            off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
            compressed > buf.size() - off - sizeof(uint64_t))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        c.compressed_size = static_cast<size_t>(compressed);
        c.compressed_data.assign(buf.begin() + static_cast<ptrdiff_t>(off),
                                 buf.begin() + static_cast<ptrdiff_t>(off + compressed));
        off += static_cast<size_t>(compressed);
        parsed.chunks.push_back(std::move(c));
    }
    parsed.chunk_separators.reserve(static_cast<size_t>(nsep));
    for (uint64_t i = 0; i < nsep; ++i) {
        uint64_t len = 0;
        if (!ConsumeScalar(buf, off, &len) || len > kMaxRunMetaBytes ||
            off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
            len > buf.size() - off - sizeof(uint64_t))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        parsed.chunk_separators.emplace_back(
            buf.begin() + static_cast<ptrdiff_t>(off),
            buf.begin() + static_cast<ptrdiff_t>(off + len));
        off += static_cast<size_t>(len);
    }
    parsed.published_key_ranges.reserve(static_cast<size_t>(nranges));
    for (uint64_t i = 0; i < nranges; ++i) {
        uint64_t first_len = 0, last_len = 0;
        if (!ConsumeScalar(buf, off, &first_len) || first_len > kMaxRunMetaBytes ||
            off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
            first_len > buf.size() - off - sizeof(uint64_t))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        std::vector<uint8_t> first(
            buf.begin() + static_cast<ptrdiff_t>(off),
            buf.begin() + static_cast<ptrdiff_t>(off + first_len));
        off += static_cast<size_t>(first_len);
        if (!ConsumeScalar(buf, off, &last_len) || last_len > kMaxRunMetaBytes ||
            off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
            last_len > buf.size() - off - sizeof(uint64_t))
            return std::make_error_code(std::errc::illegal_byte_sequence);
        std::vector<uint8_t> last(
            buf.begin() + static_cast<ptrdiff_t>(off),
            buf.begin() + static_cast<ptrdiff_t>(off + last_len));
        off += static_cast<size_t>(last_len);
        parsed.published_key_ranges.emplace_back(std::move(first), std::move(last));
    }
    if (off > buf.size() || buf.size() - off < sizeof(uint64_t) ||
        nbitmap > buf.size() - off - sizeof(uint64_t))
        return std::make_error_code(std::errc::illegal_byte_sequence);
    parsed.valid_pages_bitmap.assign(
        buf.begin() + static_cast<ptrdiff_t>(off),
        buf.begin() + static_cast<ptrdiff_t>(off + nbitmap));
    off += static_cast<size_t>(nbitmap);
    if (off + sizeof(uint64_t) != buf.size() ||
        (!parsed.chunks.empty() && parsed.chunk_separators.size() + 1 != parsed.chunks.size()))
        return std::make_error_code(std::errc::illegal_byte_sequence);

    if (const std::error_code format =
            ValidateConfiguredFenceFormat(parsed, "run-metadata recovery");
        format)
        return format;

    for (uint64_t sid : parsed.sstable_ids) {
        std::ostringstream name;
        name << data_directory << "/" << bucket_id << "-" << std::hex
             << std::setfill('0') << std::setw(4) << sid << ".sst";
        std::error_code ec;
        if (!std::filesystem::is_regular_file(name.str(), ec))
            return ec ? ec : std::make_error_code(std::errc::no_such_file_or_directory);
    }
    *out = std::move(parsed);
    return {};
}

}  // namespace

// OLD VERSION - COMMENTED OUT
/*
std::error_code BucketMetadata::load_from_disk(
    const std::string& data_directory,
    const std::string& bucket_id_param) {
    
    this->bucket_id = bucket_id_param;
    
    // Extract bucket number from bucket_id (e.g., "bucket-0" -> 0)
    // Format: "bucket-<number>"
    size_t dash_pos = bucket_id_param.find('-');
    if (dash_pos == std::string::npos) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    try {
        bucket_number = std::stoull(bucket_id_param.substr(dash_pos + 1));
    } catch (...) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    
    // Determine prefix_length from .vpmeta filename
    // Format: bucket-X-N.vpmeta where N is the prefix length
    // First, try to find the vpmeta file
    std::filesystem::path data_dir_path(data_directory);
    prefix_length = 2;  // Default to 2 if not found in filename
    
    for (const auto& entry : std::filesystem::directory_iterator(data_dir_path)) {
        if (!entry.is_regular_file()) continue;
        
        std::string filename = entry.path().filename().string();
        std::string expected_prefix = bucket_id_param + "-";
        std::string expected_suffix = ".vpmeta";
        
        if (filename.find(expected_prefix) == 0 && 
            filename.find(expected_suffix) == filename.length() - expected_suffix.length()) {
            
            // Extract prefix length from filename (e.g., "bucket-0-2.vpmeta" -> 2)
            std::string middle_part = filename.substr(
                expected_prefix.length(),
                filename.length() - expected_prefix.length() - expected_suffix.length()
            );
            
            try {
                prefix_length = std::stoull(middle_part);
                break;
            } catch (...) {
                // Keep default of 2
            }
        }
    }
    
    // Load fence pointers from .bmeta file as flat array
    std::string bmeta_path = data_directory + "/" + bucket_id_param + ".bmeta";
    std::ifstream bmeta_file(bmeta_path, std::ios::binary);
    if (!bmeta_file.is_open()) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    
    // Get file size
    bmeta_file.seekg(0, std::ios::end);
    size_t bmeta_size = bmeta_file.tellg();
    bmeta_file.seekg(0, std::ios::beg);
    
    if (bmeta_size == 0) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    
    // Entry size = prefix_length + 4 bytes
    size_t entry_size = prefix_length + 4;
    size_t num_pages = bmeta_size / entry_size;
    if (bmeta_size % entry_size != 0) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    
    // Read all fence pointer data into flat array
    fence_pointers_raw.resize(bmeta_size);
    bmeta_file.read(reinterpret_cast<char*>(fence_pointers_raw.data()), bmeta_size);
    if (static_cast<size_t>(bmeta_file.gcount()) != bmeta_size) {
        return std::make_error_code(std::errc::io_error);
    }
    bmeta_file.close();
    
    // Replace invalid pages' fence pointers with sentinels (all 0xFF in prefix)
    // This is done after loading valid pages bitmap
    
    // Load valid pages bitmap from .vpmeta file
    std::ostringstream vpmeta_oss;
    vpmeta_oss << data_directory << "/" << bucket_id_param << "-" << prefix_length << ".vpmeta";
    std::string vpmeta_path = vpmeta_oss.str();
    std::ifstream vpmeta_file(vpmeta_path, std::ios::binary);
    if (!vpmeta_file.is_open()) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    
    vpmeta_file.seekg(0, std::ios::end);
    size_t vpmeta_size = vpmeta_file.tellg();
    vpmeta_file.seekg(0, std::ios::beg);
    
    valid_pages_bitmap.resize(vpmeta_size);
    vpmeta_file.read(reinterpret_cast<char*>(valid_pages_bitmap.data()), vpmeta_size);
    if (static_cast<size_t>(vpmeta_file.gcount()) != vpmeta_size) {
        return std::make_error_code(std::errc::io_error);
    }
    vpmeta_file.close();
    
    // Validate that vpmeta and bmeta have consistent page counts
    // Note: Sentinels for continuation pages are already written during flush,
    // so we don't need to mark them here - just read the data as-is
    size_t expected_pages_from_vpmeta = vpmeta_size * 8;
    if (expected_pages_from_vpmeta != num_pages) {
        // Adjust to the smaller of the two
        size_t min_pages = std::min(expected_pages_from_vpmeta, num_pages);
        fence_pointers_raw.resize(min_pages * entry_size);
        valid_pages_bitmap.resize((min_pages + 7) / 8);
    }
    
    // Old stuff - likely to be deleted
    // // Load prefix lengths from .plmeta file (keep packed format)
    // std::string plmeta_path = data_directory + "/" + bucket_id_param + ".plmeta";
    // std::ifstream plmeta_file(plmeta_path, std::ios::binary);
    // if (!plmeta_file.is_open()) {
    //     return std::make_error_code(std::errc::no_such_file_or_directory);
    // }
    
    // plmeta_file.seekg(0, std::ios::end);
    // size_t plmeta_size = plmeta_file.tellg();
    // plmeta_file.seekg(0, std::ios::beg);
    
    // // Read packed prefix lengths directly (2 bytes per 8 pages)
    // prefix_lengths.resize(plmeta_size);
    // plmeta_file.read(reinterpret_cast<char*>(prefix_lengths.data()), plmeta_size);
    // if (static_cast<size_t>(plmeta_file.gcount()) != plmeta_size) {
    //     return std::make_error_code(std::errc::io_error);
    // }
    // plmeta_file.close();
    
    // Scan for SSTable files and collect their IDs
    // Format: bucket-X-YYYY.sst where YYYY is hex SSTable ID
    sstable_ids.clear();
    
    for (const auto& entry : std::filesystem::directory_iterator(data_dir_path)) {
        if (!entry.is_regular_file()) continue;
        
        std::string filename = entry.path().filename().string();
        std::string expected_prefix = bucket_id_param + "-";
        
        if (filename.find(expected_prefix) == 0 && 
            filename.substr(filename.length() - 4) == ".sst") {
            
            // Extract SSTable ID from filename (e.g., "bucket-0-0000.sst" -> 0)
            std::string sstable_part = filename.substr(
                expected_prefix.length(),
                filename.length() - expected_prefix.length() - 4
            );
            
            try {
                uint64_t sstable_id = std::stoull(sstable_part, nullptr, 16);
                sstable_ids.push_back(sstable_id);
            } catch (...) {
                // Skip invalid SSTable IDs
                continue;
            }
        }
    }
    
    // Sort SSTable IDs
    std::sort(sstable_ids.begin(), sstable_ids.end());
    
    // Build chunks for hierarchical binary search
    std::error_code chunk_error = build_chunks();
    if (chunk_error) {
        return chunk_error;
    }
    
    return std::error_code{};  // Success
}
*/

// NEW VERSION - Loads chunk-based fence pointer format
std::error_code BucketMetadata::save_runmeta_atomic(
    const std::string& data_directory) const {
    if (const std::error_code format =
            ValidateConfiguredFenceFormat(*this, "run-metadata publication");
        format)
        return format;

    std::vector<uint8_t> buf;
    buf.insert(buf.end(), std::begin(kRunMetaMagic), std::end(kRunMetaMagic));
    AppendScalar<uint32_t>(buf, kRunMetaVersion);
    AppendScalar<uint32_t>(buf, static_cast<uint32_t>(prefix_length));
    AppendScalar<uint8_t>(buf, leading_partial ? 1 : 0);
    for (unsigned i = 0; i < 7; ++i) AppendScalar<uint8_t>(buf, 0);
    AppendScalar<uint64_t>(buf, sstable_ids.size());
    AppendScalar<uint64_t>(buf, chunks.size());
    AppendScalar<uint64_t>(buf, chunk_separators.size());
    AppendScalar<uint64_t>(buf, valid_pages_bitmap.size());
    AppendScalar<uint64_t>(buf, published_key_ranges.size());
    for (uint64_t sid : sstable_ids) AppendScalar<uint64_t>(buf, sid);
    for (const ChunkEntry& c : chunks) {
        AppendScalar<uint64_t>(buf, c.start_page_index);
        AppendScalar<uint64_t>(buf, c.end_page_index);
        AppendScalar<uint64_t>(buf, c.readable_end_page_index);
        AppendScalar<uint32_t>(buf, c.num_separators);
        AppendScalar<uint64_t>(buf, c.compressed_data.size());
        buf.insert(buf.end(), c.compressed_data.begin(), c.compressed_data.end());
    }
    for (const auto& sep : chunk_separators) {
        AppendScalar<uint64_t>(buf, sep.size());
        buf.insert(buf.end(), sep.begin(), sep.end());
    }
    for (const auto& range : published_key_ranges) {
        AppendScalar<uint64_t>(buf, range.first.size());
        buf.insert(buf.end(), range.first.begin(), range.first.end());
        AppendScalar<uint64_t>(buf, range.second.size());
        buf.insert(buf.end(), range.second.begin(), range.second.end());
    }
    buf.insert(buf.end(), valid_pages_bitmap.begin(), valid_pages_bitmap.end());
    AppendScalar<uint64_t>(buf, RunMetaChecksum(buf.data(), buf.size()));
    if (buf.size() > kMaxRunMetaBytes)
        return std::make_error_code(std::errc::file_too_large);

    const std::string path = data_directory + "/" + bucket_id + ".rmeta";
    const std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return std::error_code(errno, std::system_category());
    if (!WriteAll(fd, buf.data(), buf.size()) || ::fsync(fd) != 0) {
        const int e = errno ? errno : EIO;
        ::close(fd);
        std::error_code ignored;
        std::filesystem::remove(tmp, ignored);
        return std::error_code(e, std::system_category());
    }
    if (::close(fd) != 0) {
        const int e = errno;
        std::error_code ignored;
        std::filesystem::remove(tmp, ignored);
        return std::error_code(e, std::system_category());
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code ignored;
        std::filesystem::remove(tmp, ignored);
        return ec;
    }
    int dfd = ::open(data_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return std::error_code(errno, std::system_category());
    if (::fsync(dfd) != 0) {
        const int e = errno;
        ::close(dfd);
        return std::error_code(e, std::system_category());
    }
    ::close(dfd);
    return {};
}

std::optional<BucketMetadata> BucketMetadata::trim_sstable_prefix(
    size_t sstable_count) const {
    if (sstable_count == 0) return *this;
    if (sstable_count > sstable_ids.size()) return std::nullopt;
    const uint64_t cut_pages = static_cast<uint64_t>(sstable_count) *
                               PAGES_PER_SSTABLE;
    size_t first_chunk = 0;
    while (first_chunk < chunks.size() &&
           chunks[first_chunk].end_page_index <= cut_pages)
        ++first_chunk;
    // A retained chunk may not depend on a base/fence page in a deleted SST.
    if (first_chunk < chunks.size() &&
        chunks[first_chunk].start_page_index < cut_pages)
        return std::nullopt;

    BucketMetadata trimmed = *this;
    trimmed.leading_partial = true;
    trimmed.sstable_ids.erase(
        trimmed.sstable_ids.begin(),
        trimmed.sstable_ids.begin() + static_cast<ptrdiff_t>(sstable_count));
    const size_t cut_bitmap_bytes = sstable_count * (PAGES_PER_SSTABLE / 8);
    if (cut_bitmap_bytes > trimmed.valid_pages_bitmap.size()) return std::nullopt;
    trimmed.valid_pages_bitmap.erase(
        trimmed.valid_pages_bitmap.begin(),
        trimmed.valid_pages_bitmap.begin() + static_cast<ptrdiff_t>(cut_bitmap_bytes));
    trimmed.chunks.erase(trimmed.chunks.begin(),
                         trimmed.chunks.begin() + static_cast<ptrdiff_t>(first_chunk));
    for (ChunkEntry& c : trimmed.chunks) {
        c.start_page_index -= cut_pages;
        c.end_page_index -= cut_pages;
        c.readable_end_page_index =
            c.readable_end_page_index > cut_pages
                ? c.readable_end_page_index - cut_pages
                : 0;
    }
    const size_t sep_drop = std::min(first_chunk, trimmed.chunk_separators.size());
    trimmed.chunk_separators.erase(
        trimmed.chunk_separators.begin(),
        trimmed.chunk_separators.begin() + static_cast<ptrdiff_t>(sep_drop));
    if (!trimmed.chunks.empty() &&
        trimmed.chunk_separators.size() + 1 != trimmed.chunks.size())
        return std::nullopt;
    if (trimmed.chunks.empty()) trimmed.chunk_separators.clear();
    return trimmed;
}

std::error_code BucketMetadata::load_from_disk(
    const std::string& data_directory,
    const std::string& bucket_id_param) {

    const std::string runmeta_path =
        data_directory + "/" + bucket_id_param + ".rmeta";
    std::error_code runmeta_ec;
    const bool have_runmeta = std::filesystem::is_regular_file(
        runmeta_path, runmeta_ec);
    if (runmeta_ec == std::errc::no_such_file_or_directory)
        runmeta_ec.clear();
    if (runmeta_ec) return runmeta_ec;
    if (have_runmeta) return LoadRunMeta(data_directory, bucket_id_param, this);
    
    this->bucket_id = bucket_id_param;
    
    // Extract bucket number from bucket_id (e.g., "bucket-0" -> 0)
    // Format: "bucket-<number>"
    size_t dash_pos = bucket_id_param.find('-');
    if (dash_pos == std::string::npos) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    try {
        bucket_number = std::stoull(bucket_id_param.substr(dash_pos + 1));
    } catch (...) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    
    // Load chunk entries from .bmeta file
    // Format: [start_page (64-bit)][end_page (64-bit)][num_separators (32-bit)][compressed_length_varint][compressed_chunk_data]
    std::string bmeta_path = data_directory + "/" + bucket_id_param + ".bmeta";
    std::ifstream bmeta_file(bmeta_path, std::ios::binary);
    if (!bmeta_file.is_open()) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    
    chunks.clear();
    
    // Read chunk entries until EOF
    while (bmeta_file.peek() != EOF && !bmeta_file.eof()) {
        ChunkEntry entry;
        
        // Read start_page (64-bit, little-endian)
        uint64_t start_page;
        bmeta_file.read(reinterpret_cast<char*>(&start_page), sizeof(uint64_t));
        if (bmeta_file.gcount() != sizeof(uint64_t)) {
            if (bmeta_file.gcount() == 0 && bmeta_file.eof()) {
                break;  // End of file, no error
            }
            return std::make_error_code(std::errc::io_error);
        }
        entry.start_page_index = start_page;
        
        // Read end_page (64-bit, little-endian)
        uint64_t end_page;
        bmeta_file.read(reinterpret_cast<char*>(&end_page), sizeof(uint64_t));
        if (bmeta_file.gcount() != sizeof(uint64_t)) {
            return std::make_error_code(std::errc::io_error);
        }
        entry.end_page_index = end_page;
        
        // Read num_separators (32-bit, little-endian)
        uint32_t num_separators;
        bmeta_file.read(reinterpret_cast<char*>(&num_separators), sizeof(uint32_t));
        if (bmeta_file.gcount() != sizeof(uint32_t)) {
            return std::make_error_code(std::errc::io_error);
        }
        entry.num_separators = num_separators;
        
        // Read compressed_length (varint)
        // We need to read bytes one at a time to decode the varint
        std::vector<uint8_t> varint_buffer;
        varint_buffer.reserve(VARINT_MAX_BYTES);
        for (size_t i = 0; i < VARINT_MAX_BYTES; ++i) {
            uint8_t byte;
            bmeta_file.read(reinterpret_cast<char*>(&byte), 1);
            if (bmeta_file.gcount() != 1) {
                return std::make_error_code(std::errc::io_error);
            }
            varint_buffer.push_back(byte);
            // Check if this is the last byte of the varint (MSB is 0)
            if ((byte & 0x80) == 0) {
                break;
            }
        }
        
        // Decode varint
        auto [compressed_length, varint_bytes_read] = DecodeVarint(varint_buffer.data(), varint_buffer.size());
        if (varint_bytes_read == 0) {
            return std::make_error_code(std::errc::invalid_argument);
        }
        entry.compressed_size = compressed_length;
        
        // Read compressed_chunk_data
        entry.compressed_data.resize(compressed_length);
        bmeta_file.read(reinterpret_cast<char*>(entry.compressed_data.data()), compressed_length);
        if (static_cast<size_t>(bmeta_file.gcount()) != compressed_length) {
            return std::make_error_code(std::errc::io_error);
        }
        
        chunks.push_back(std::move(entry));
    }
    bmeta_file.close();

    if (const std::error_code format =
            ValidateConfiguredFenceFormat(*this, "split-metadata recovery");
        format)
        return format;
    
    // Load inter-chunk separators from .csmeta file
    // Format: [varint(length)][sep_bytes] for each separator, packed together
    std::string csmeta_path = data_directory + "/" + bucket_id_param + ".csmeta";
    std::ifstream csmeta_file(csmeta_path, std::ios::binary);
    if (!csmeta_file.is_open()) {
        // If csmeta doesn't exist but we have chunks, that's an error
        // Otherwise, it's okay (backward compatibility with old format)
        if (!chunks.empty()) {
            return std::make_error_code(std::errc::no_such_file_or_directory);
        }
        // No chunks, so no separators needed - just continue
        chunk_separators.clear();
    } else {
        chunk_separators.clear();
        
        // Read separators until EOF
    while (csmeta_file.peek() != EOF && !csmeta_file.eof()) {
        // Read varint for separator length
        std::vector<uint8_t> varint_buffer;
        varint_buffer.reserve(VARINT_MAX_BYTES);
        for (size_t i = 0; i < VARINT_MAX_BYTES; ++i) {
            uint8_t byte;
            csmeta_file.read(reinterpret_cast<char*>(&byte), 1);
            if (csmeta_file.gcount() != 1) {
                if (csmeta_file.gcount() == 0 && csmeta_file.eof()) {
                    break;  // End of file, no error
                }
                return std::make_error_code(std::errc::io_error);
            }
            varint_buffer.push_back(byte);
            // Check if this is the last byte of the varint (MSB is 0)
            if ((byte & 0x80) == 0) {
                break;
            }
        }
        
        // Decode varint
        auto [separator_length, varint_bytes_read] = DecodeVarint(varint_buffer.data(), varint_buffer.size());
        if (varint_bytes_read == 0) {
            if (csmeta_file.eof()) {
                break;  // End of file, no error
            }
            return std::make_error_code(std::errc::invalid_argument);
        }
        
        // Read separator bytes
        std::vector<uint8_t> separator;
        separator.resize(separator_length);
        csmeta_file.read(reinterpret_cast<char*>(separator.data()), separator_length);
        if (static_cast<size_t>(csmeta_file.gcount()) != separator_length) {
            return std::make_error_code(std::errc::io_error);
        }
        
        chunk_separators.push_back(std::move(separator));
    }
    csmeta_file.close();
    }
    
    // Load valid pages bitmap from .vpmeta file
    std::string vpmeta_path = data_directory + "/" + bucket_id_param + ".vpmeta";
    std::ifstream vpmeta_file(vpmeta_path, std::ios::binary);
    if (!vpmeta_file.is_open()) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    
    vpmeta_file.seekg(0, std::ios::end);
    size_t vpmeta_size = vpmeta_file.tellg();
    vpmeta_file.seekg(0, std::ios::beg);
    
    valid_pages_bitmap.resize(vpmeta_size);
    vpmeta_file.read(reinterpret_cast<char*>(valid_pages_bitmap.data()), vpmeta_size);
    if (static_cast<size_t>(vpmeta_file.gcount()) != vpmeta_size) {
        return std::make_error_code(std::errc::io_error);
    }
    vpmeta_file.close();
    
    // Scan for SSTable files and collect their IDs
    // Format: bucket-X-YYYY.sst where YYYY is hex SSTable ID
    std::filesystem::path data_dir_path(data_directory);
    sstable_ids.clear();
    
    for (const auto& entry : std::filesystem::directory_iterator(data_dir_path)) {
        if (!entry.is_regular_file()) continue;
        
        std::string filename = entry.path().filename().string();
        std::string expected_prefix = bucket_id_param + "-";
        
        if (filename.find(expected_prefix) == 0 && 
            filename.substr(filename.length() - 4) == ".sst") {
            
            // Extract SSTable ID from filename (e.g., "bucket-0-0000.sst" -> 0)
            std::string sstable_part = filename.substr(
                expected_prefix.length(),
                filename.length() - expected_prefix.length() - 4
            );
            
            try {
                uint64_t sstable_id = std::stoull(sstable_part, nullptr, 16);
                sstable_ids.push_back(sstable_id);
            } catch (...) {
                // Skip invalid SSTable IDs
                continue;
            }
        }
    }
    
    // Sort SSTable IDs
    std::sort(sstable_ids.begin(), sstable_ids.end());

    // Fence invariant validation — fail LOUDLY at load instead of as silent
    // one-in-10^5 read misses. Invariants the writers maintain by construction
    // (see close_current_chunk in flush/compaction):
    //   N chunks are joined by exactly N-1 inter-chunk separators, and every
    //   valid page belongs to a chunk (ranges tile the page space in order,
    //   except across a short sstable's unused address tail — see below).
    if (!chunks.empty()) {
        if (chunk_separators.size() + 1 != chunks.size()) {
            std::cerr << "[bucket_metadata] FENCE INVARIANT VIOLATION in " << bucket_id
                      << ": " << chunks.size() << " chunks but "
                      << chunk_separators.size() << " inter-chunk separators" << std::endl;
            return std::make_error_code(std::errc::illegal_byte_sequence);
        }
        uint64_t prev_end = chunks.front().start_page_index;
        for (const auto& c : chunks) {
            // Page indices are sstable_id * PAGES_PER_SSTABLE + offset, so the
            // address space has a hole after every sstable that closes short of
            // PAGES_PER_SSTABLE pages. Partitioned merges produce these MID-RUN
            // by construction (each partition's last sstable is partial), so a
            // chunk may legally begin at the NEXT sstable's block base with the
            // previous chunk ending inside the block before it. Demanding dense
            // tiling there rejected healthy merge outputs, which silently cost
            // those buckets their fence seek (merge fell back to scanning from
            // the subset start) and their metadata at startup. Everything else
            // is still a violation: overlaps, gaps inside an sstable, and jumps
            // that skip a whole sstable all fail both branches.
            const bool contiguous = (c.start_page_index == prev_end);
            const bool sstable_boundary =
                (c.start_page_index % PAGES_PER_SSTABLE == 0) &&
                (prev_end < c.start_page_index) &&
                (prev_end > c.start_page_index - PAGES_PER_SSTABLE);
            if (!(contiguous || sstable_boundary) ||
                c.end_page_index < c.start_page_index) {
                std::cerr << "[bucket_metadata] FENCE INVARIANT VIOLATION in " << bucket_id
                          << ": chunk ranges do not tile (chunk [" << c.start_page_index
                          << "," << c.end_page_index << ") after end " << prev_end << ")" << std::endl;
                return std::make_error_code(std::errc::illegal_byte_sequence);
            }
            prev_end = c.end_page_index;
        }
        const size_t total_pages = valid_pages_bitmap.size() * 8;
        if (chunks.back().end_page_index > total_pages) {
            std::cerr << "[bucket_metadata] FENCE INVARIANT VIOLATION in " << bucket_id
                      << ": last chunk ends at " << chunks.back().end_page_index
                      << " beyond bitmap capacity " << total_pages << std::endl;
            return std::make_error_code(std::errc::illegal_byte_sequence);
        }
    }

    return std::error_code{};  // Success
}

// OLD VERSION - COMMENTED OUT - No longer needed with new chunk-based format
// Chunks are now loaded directly from disk in load_from_disk()
/*
std::error_code BucketMetadata::build_chunks() {
    chunks.clear();
    
    size_t num_pages = this->num_pages();
    if (num_pages == 0) {
        return std::error_code{};  // No pages, no chunks needed
    }
    
    // Helper function to extract fence pointer data into ChunkEntry fields
    auto extract_fence_pointer = [&](size_t page_index, uint8_t* prefix_out, 
                                      uint32_t* diff_depth_out, uint8_t* differentiator_out,
                                      uint8_t* prefix_length_out) -> bool {
        if (page_index >= num_pages || !is_page_valid(page_index)) {
            return false;
        }
        
        size_t offset = get_fence_pointer_offset(page_index);
        
        // Old stuff - likely to be deleted
        // // Get actual prefix length for this page (stored value + 1)
        // uint8_t page_prefix_len = get_prefix_length_value(page_index) + 1;
        // *prefix_length_out = page_prefix_len;
        
        // Copy prefix bytes (zero out unused bytes)
        for (size_t i = 0; i < 4; i++) {
            if (i < page_prefix_len && i < prefix_length) {
                prefix_out[i] = fence_pointers_raw[offset + i];
            } else {
                prefix_out[i] = 0;
            }
        }
        
        // Extract diff_depth (3 bytes, big-endian)
        *diff_depth_out = get_diff_depth(page_index);
        
        // Extract differentiator
        *differentiator_out = get_differentiator(page_index);
        
        return true;
    };
    
    // Target chunk size (number of pages)
    // Chunks must be at least this size, but can be larger if overflow pages extend them
    static constexpr size_t TARGET_CHUNK_SIZE = 64;
    
    // Iterate through pages to build chunks
    size_t current_page = 0;
    
    while (current_page < num_pages) {
        // Find next valid base page (start of new chunk)
        while (current_page < num_pages && !is_page_valid(current_page)) {
            current_page++;
        }
        
        if (current_page >= num_pages) {
            break;  // No more valid pages
        }
        
        // Start of chunk
        size_t chunk_start = current_page;
        
        // Extract start fence pointer
        ChunkEntry chunk;
        if (!extract_fence_pointer(chunk_start, chunk.start_prefix, &chunk.start_diff_depth,
                                   &chunk.start_differentiator, &chunk.start_prefix_length)) {
            return std::make_error_code(std::errc::invalid_argument);
        }
        chunk.start_page_index = chunk_start;
        
        // Build chunk: add pages until we reach at least target size
        // Chunks can exceed target size only if overflow pages extend them
        size_t chunk_end = chunk_start;
        size_t pages_in_chunk = 1;
        size_t next_page = chunk_start + 1;
        
        while (next_page < num_pages) {
            if (is_page_valid(next_page)) {
                // This is a base page
                if (pages_in_chunk >= TARGET_CHUNK_SIZE) {
                    // We've reached target size at a base page - end chunk here
                    break;
                }
                // Add this base page to chunk (we're still below target size)
                chunk_end = next_page;
                pages_in_chunk++;
                next_page++;
            } else {
                // This is an overflow page - must include ALL overflow pages for the current base page
                // Include all consecutive overflow pages
                while (next_page < num_pages && !is_page_valid(next_page)) {
                    chunk_end = next_page;
                    pages_in_chunk++;
                    next_page++;
                }
                // Now we've included all overflow pages
                // If we're at/above target size and the next page is a base page, end chunk
                if (pages_in_chunk >= TARGET_CHUNK_SIZE && next_page < num_pages && is_page_valid(next_page)) {
                    // We're at/above target size and hit a base page - end chunk here
                    break;
                }
                // Otherwise, continue (we're still below target size, so keep adding pages)
            }
        }
        
        // chunk_end is now the last page in this chunk
        chunk.end_page_index = chunk_end;
        
        // Extract end fence pointer (start fence pointer of next chunk, or sentinel for last chunk)
        size_t next_chunk_start = next_page;  // Next page after chunk end
        
        // Find the actual next base page for the end fence pointer
        while (next_chunk_start < num_pages && !is_page_valid(next_chunk_start)) {
            next_chunk_start++;
        }
        
        if (next_chunk_start < num_pages) {
            // Extract fence pointer from next chunk's start page
            if (!extract_fence_pointer(next_chunk_start, chunk.end_prefix, &chunk.end_diff_depth,
                                       &chunk.end_differentiator, &chunk.end_prefix_length)) {
                return std::make_error_code(std::errc::invalid_argument);
            }
        } else {
            // Last chunk: use sentinel value (all 0xFF)
            for (size_t i = 0; i < 4; i++) {
                chunk.end_prefix[i] = 0xFF;
            }
            chunk.end_diff_depth = 0xFFFFFF;  // Max 3-byte value
            chunk.end_differentiator = 0xFF;
            chunk.end_prefix_length = 4;  // Use max prefix length for sentinel
        }
        
        // Add chunk to vector
        chunks.push_back(chunk);
        
        // Move to next chunk (start at the next base page after this chunk)
        current_page = next_chunk_start;
    }
    
    return std::error_code{};  // Success
}
*/

} // namespace axiom
