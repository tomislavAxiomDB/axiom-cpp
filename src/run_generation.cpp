#include "run_generation.h"

#include "bucket_metadata.h"
#include "storage_io.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <map>
#include <set>
#include <string_view>
#include <fcntl.h>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {

constexpr uint64_t kMagicV1 = 0x314e45474d4f4958ULL;  // XIOMGEN1, little-endian.
constexpr size_t kMaxInputs = kMaxRunGenerationInputs;
constexpr uint64_t kMagicV2 = 0x324e45474d4f4958ULL;  // XIOMGEN2.
constexpr size_t kHeaderV1 = 40, kInputV1 = 24;
constexpr size_t kHeaderV2 = 48, kInputV2 = 32;
constexpr size_t kMaxBytes = kHeaderV2 + kMaxInputs * kInputV2 + 8;
constexpr size_t kChecksumBytes = 8;

std::error_code Invalid() {
    return std::make_error_code(std::errc::illegal_byte_sequence);
}

std::string Stem(uint16_t id) { return "bucket-" + std::to_string(id); }
std::string Path(const std::string& directory, uint16_t id) {
    return directory + '/' + Stem(id) + ".rbind";
}

void Put64(uint8_t* out, uint64_t value) {
    for (size_t i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(value >> (8 * i));
}
uint64_t Get64(const uint8_t* in) {
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) value |= uint64_t{in[i]} << (8 * i);
    return value;
}

std::error_code SyncDirectory(const std::string& directory) {
    const int fd = storage::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return {errno, std::system_category()};
    const int result = storage::fsync(fd);
    const int saved = errno;
    const int closed = storage::close(fd);
    if (result != 0) return {saved, std::system_category()};
    return closed == 0 ? std::error_code{} : std::error_code(errno, std::system_category());
}

bool Valid(const RunGeneration& generation) {
    if (generation.inputs.empty() || generation.inputs.size() > kMaxInputs ||
        generation.min_seq > generation.max_seq || generation.file_number == UINT64_MAX) return false;
    std::set<uint16_t> inputs;
    uint64_t minimum = UINT64_MAX, maximum = 0;
    for (const auto& input : generation.inputs) {
        if (input.physical == generation.physical || input.min_seq > input.max_seq ||
            input.file_number == UINT64_MAX ||
            !inputs.insert(input.physical).second) return false;
        minimum = std::min(minimum, input.min_seq);
        maximum = std::max(maximum, input.max_seq);
    }
    return minimum == generation.min_seq && maximum == generation.max_seq;
}

bool Number(std::string_view text, uint64_t& value) {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return !text.empty() && result.ec == std::errc{} &&
        result.ptr == text.data() + text.size();
}

bool Starts(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}
bool Ends(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

bool Marker(std::string_view name, RunGenerationInput& identity) {
    const auto marker = ParseRunMarker(name);
    if (!marker || marker->bucket > UINT16_MAX || marker->file_number == UINT64_MAX) return false;
    identity = {static_cast<uint16_t>(marker->bucket), marker->min_seq,
                marker->max_seq, marker->file_number};
    return true;
}

bool Same(const RunGenerationInput& a, const RunGenerationInput& b) {
    return a.physical == b.physical && a.min_seq == b.min_seq && a.max_seq == b.max_seq &&
        a.file_number == b.file_number;
}

std::error_code DeleteCommittedInput(const std::string& directory, uint16_t id) {
    // The caller has proved an exact committed replacement and marker match.
    // Withdraw recovery metadata before reclaiming payload; interrupted cleanup
    // is completed from the same durable replacement record on the next open.
    const std::string stem = Stem(id);
    std::error_code error;
    for (const char* suffix : {".vpmeta", ".rmeta", ".rmanifest"}) {
        storage::fs::remove(directory + '/' + stem + suffix, error);
        if (error) return error;
    }
    if (auto ec = SyncDirectory(directory)) return ec;
    std::vector<std::filesystem::path> files;
    for (const auto& entry : storage::fs::directory_iterator(directory, stem, error)) {
        if (error) return error;
        if (!entry.is_regular_file(error)) {
            if (error) return error;
            continue;
        }
        const std::string name = entry.path().filename().string();
        if (name.size() <= stem.size() || name.compare(0, stem.size(), stem) != 0) continue;
        const char boundary = name[stem.size()];
        if (boundary != '.' && boundary != '-') continue;
        const std::string extension = entry.path().extension().string();
        if (extension == ".sst" || extension == ".trl" || extension == ".marker" ||
            extension == ".bmeta" || extension == ".csmeta" || extension == ".rbind" ||
            extension == ".l0gen" || Starts(name, stem + ".rfrag-") ||
            Starts(name, stem + ".rdel-"))
            files.push_back(entry.path());
    }
    if (error) return error;
    for (const auto& file : files) {
        storage::fs::remove(file, error);
        if (error) return error;
    }
    return SyncDirectory(directory);
}

}  // namespace

std::error_code SaveRunGeneration(const std::string& directory,
                                 const RunGeneration& generation) {
    if (!Valid(generation)) return Invalid();
    const bool modern = generation.file_number != 0 ||
        std::any_of(generation.inputs.begin(), generation.inputs.end(),
                    [](const auto& input) { return input.file_number != 0; });
    const size_t header = modern ? kHeaderV2 : kHeaderV1;
    const size_t input_bytes = modern ? kInputV2 : kInputV1;
    std::array<uint8_t, kMaxBytes> bytes{};
    const size_t payload = header + generation.inputs.size() * input_bytes;
    Put64(bytes.data(), modern ? kMagicV2 : kMagicV1);
    Put64(bytes.data() + 8, uint64_t{generation.physical} |
        (uint64_t{generation.route_value} << 16));
    Put64(bytes.data() + 16, generation.min_seq);
    Put64(bytes.data() + 24, generation.max_seq);
    Put64(bytes.data() + 32, generation.inputs.size());
    if (modern) Put64(bytes.data() + 40, generation.file_number);
    for (size_t i = 0; i < generation.inputs.size(); ++i) {
        uint8_t* out = bytes.data() + header + i * input_bytes;
        Put64(out, generation.inputs[i].physical);
        Put64(out + 8, generation.inputs[i].min_seq);
        Put64(out + 16, generation.inputs[i].max_seq);
        if (modern) Put64(out + 24, generation.inputs[i].file_number);
    }
    Put64(bytes.data() + payload, XXH3_64bits(bytes.data(), payload));
    const std::string path = Path(directory, generation.physical), temporary = path + ".tmp";
    const int fd = storage::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return {errno, std::system_category()};
    size_t written = 0;
    std::error_code error;
    while (written < payload + kChecksumBytes) {
        const ssize_t result = storage::write(fd, bytes.data() + written,
            payload + kChecksumBytes - written);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) { error = {result < 0 ? errno : EIO, std::system_category()}; break; }
        written += static_cast<size_t>(result);
    }
    if (!error && storage::fsync(fd) != 0) error = {errno, std::system_category()};
    if (storage::close(fd) != 0 && !error) error = {errno, std::system_category()};
    if (error) return error;
    storage::fs::rename(temporary, path, error);
    return error ? error : SyncDirectory(directory);
}

std::error_code LoadRunGeneration(const std::string& directory, uint16_t physical,
                                 std::optional<RunGeneration>& generation) {
    generation.reset();
    std::error_code error;
    const std::string path = Path(directory, physical);
    const uint64_t size = storage::fs::file_size(path, error);
    if (error == std::errc::no_such_file_or_directory) return {};
    if (error) return error;
    if (size < kHeaderV1 + kInputV1 + kChecksumBytes || size > kMaxBytes) return Invalid();
    std::array<uint8_t, kMaxBytes> bytes{};
    storage::ifstream input(path, std::ios::binary);
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!input) return std::make_error_code(std::errc::io_error);
    const uint64_t magic = Get64(bytes.data());
    if (magic != kMagicV1 && magic != kMagicV2) return Invalid();
    const bool modern = magic == kMagicV2;
    const size_t header = modern ? kHeaderV2 : kHeaderV1;
    const size_t input_bytes = modern ? kInputV2 : kInputV1;
    const uint64_t identity = Get64(bytes.data() + 8), count = Get64(bytes.data() + 32);
    if ( (identity >> 32) != 0 ||
        static_cast<uint16_t>(identity) != physical || count == 0 || count > kMaxInputs ||
        size != header + count * input_bytes + kChecksumBytes ||
        Get64(bytes.data() + size - kChecksumBytes) !=
            XXH3_64bits(bytes.data(), size - kChecksumBytes)) return Invalid();
    RunGeneration result;
    result.physical = physical;
    result.route_value = static_cast<uint16_t>(identity >> 16);
    result.min_seq = Get64(bytes.data() + 16);
    result.max_seq = Get64(bytes.data() + 24);
    result.file_number = modern ? Get64(bytes.data() + 40) : 0;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* in = bytes.data() + header + i * input_bytes;
        if (Get64(in) > UINT16_MAX) return Invalid();
        result.inputs.push_back({static_cast<uint16_t>(Get64(in)), Get64(in + 8), Get64(in + 16),
                                 modern ? Get64(in + 24) : 0});
    }
    if (!Valid(result)) return Invalid();
    generation = std::move(result);
    return {};
}

std::error_code RecoverRunGenerations(const std::string& directory) {
    std::error_code error;
    if (!storage::fs::exists(directory, error)) return error;
    std::map<uint16_t, RunGenerationInput> markers;
    std::vector<RunGeneration> generations;
    for (const auto& entry : storage::fs::directory_iterator(directory, error)) {
        if (error) return error;
        if (!entry.is_regular_file(error)) { if (error) return error; continue; }
        const std::string name = entry.path().filename().string();
        RunGenerationInput identity;
        if (Marker(name, identity)) {
            if (!markers.emplace(identity.physical, identity).second) return Invalid();
        } else if (Starts(name, "bucket-") && Ends(name, ".rbind")) {
            uint64_t id = 0;
            if (!Number(std::string_view(name).substr(7, name.size() - 13), id) || id > UINT16_MAX)
                return Invalid();
            std::optional<RunGeneration> generation;
            if (auto ec = LoadRunGeneration(directory, static_cast<uint16_t>(id), generation)) return ec;
            if (!generation) return Invalid();
            generations.push_back(std::move(*generation));
        }
    }
    if (error) return error;
    std::sort(generations.begin(), generations.end(), [](const auto& a, const auto& b) {
        return a.max_seq > b.max_seq;
    });
    for (const auto& generation : generations) {
        const auto output = markers.find(generation.physical);
        if (output == markers.end()) {
            // No complete output commit: inputs were never invalidated. Replay
            // already reclaims uncommitted SSTs; drop only the orphan binding.
            storage::fs::remove(Path(directory, generation.physical), error);
            if (error) return error;
            continue;
        }
        if (!Same(output->second, {generation.physical, generation.min_seq, generation.max_seq, generation.file_number}))
            return Invalid();
        const bool pending = std::any_of(generation.inputs.begin(), generation.inputs.end(),
            [&](const auto& input) {
                const auto found = markers.find(input.physical);
                return found != markers.end() && Same(found->second, input);
            });
        if (!pending) continue;
        BucketMetadata metadata;
        if (auto ec = metadata.load_from_disk(directory, Stem(generation.physical))) return ec;
        if (metadata.file_number != generation.file_number ||
            metadata.leading_partial || !metadata.published_key_ranges.empty() ||
            metadata.sstable_ids.empty()) return Invalid();
        // A registered replacement is complete, never a progressive fragment.
        for (size_t index = 0; index < metadata.sstable_ids.size(); ++index) {
            const std::string file = metadata.get_sstable_path(
                index * BucketMetadata::PAGES_PER_SSTABLE,
                directory);
            if (storage::fs::file_size(file, error) == 0 || error) return error ? error : Invalid();
            auto witness = std::filesystem::path(file);
            witness.replace_extension(".trl");
            if (storage::fs::file_size(witness, error) == 0 || error) return error ? error : Invalid();
        }
        for (const auto& input : generation.inputs) {
            const auto found = markers.find(input.physical);
            if (found == markers.end() || !Same(found->second, input)) continue;
            if (auto ec = DeleteCommittedInput(directory, input.physical)) return ec;
            markers.erase(found);
        }
    }
    return generations.empty() ? std::error_code{} : SyncDirectory(directory);
}

}  // namespace axiom
