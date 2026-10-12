#pragma once

#include <charconv>
#include <cstdio>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace axiom {

struct RunMarkerIdentity {
    uint32_t bucket = 0;
    uint64_t min_seq = 0;
    uint64_t max_seq = 0;
    uint64_t file_number = 0;
};

inline std::string RunMarkerName(uint32_t bucket, uint64_t min_seq,
                                 uint64_t max_seq, uint64_t file_number = 0) {
    std::string name = "bucket-" + std::to_string(bucket) + '-' +
        std::to_string(min_seq) + '-' + std::to_string(max_seq);
    if (file_number != 0) {
        char suffix[20];
        std::snprintf(suffix, sizeof(suffix), ".f%016llx",
                      static_cast<unsigned long long>(file_number));
        name += suffix;
    }
    return name + ".marker";
}

inline std::optional<RunMarkerIdentity> ParseRunMarker(std::string_view name) {
    if (name.substr(0, 7) != "bucket-" || name.size() < 19 ||
        name.substr(name.size() - 7) != ".marker") return {};
    name.remove_prefix(7);
    name.remove_suffix(7);
    RunMarkerIdentity identity;
    const auto parse = [](std::string_view text, uint64_t& value, int base = 10) {
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value, base);
        return !text.empty() && result.ec == std::errc{} && result.ptr == text.data() + text.size();
    };
    const size_t suffix = name.find(".f");
    if (suffix != std::string_view::npos) {
        if (name.size() - suffix != 18 ||
            !parse(name.substr(suffix + 2), identity.file_number, 16) ||
            identity.file_number == 0) return {};
        name = name.substr(0, suffix);
    }
    const size_t first = name.find('-');
    if (first == std::string_view::npos) return {};
    const size_t second = name.find('-', first + 1);
    if (second == std::string_view::npos) return {};
    uint64_t bucket = 0;
    if (!parse(name.substr(0, first), bucket) || bucket > UINT32_MAX ||
        !parse(name.substr(first + 1, second - first - 1), identity.min_seq) ||
        !parse(name.substr(second + 1), identity.max_seq) ||
        identity.min_seq > identity.max_seq) return {};
    identity.bucket = static_cast<uint32_t>(bucket);
    return identity;
}

inline std::string PhysicalRunStem(const std::string& bucket, uint64_t file_number) {
    if (file_number == 0) return bucket;
    char suffix[20];
    std::snprintf(suffix, sizeof(suffix), "-f%016llx",
                  static_cast<unsigned long long>(file_number));
    return bucket + suffix;
}

inline std::string SstablePath(const std::string& directory, const std::string& bucket,
                              uint64_t sstable, uint64_t file_number = 0) {
    const auto format = [&](char* buffer, size_t size) {
        if (file_number == 0)
            return std::snprintf(buffer, size, "%s/%s-%04llx.sst", directory.c_str(),
                bucket.c_str(), static_cast<unsigned long long>(sstable));
        return std::snprintf(buffer, size, "%s/%s-f%016llx-%04llx.sst", directory.c_str(),
            bucket.c_str(), static_cast<unsigned long long>(file_number),
            static_cast<unsigned long long>(sstable));
    };
    char buffer[512];
    const int length = format(buffer, sizeof(buffer));
    if (length < 0) return {};
    if (static_cast<size_t>(length) < sizeof(buffer)) return {buffer, static_cast<size_t>(length)};
    std::string result(static_cast<size_t>(length) + 1, '\0');
    format(result.data(), result.size());
    result.resize(static_cast<size_t>(length));
    return result;
}

// Cold startup scan: modern SST/TRL names and markers, including orphan outputs,
// contribute to the recovered minimum. Markers also cover runs containing only
// range deletions, which have no SST. Legacy names have no physical number.
inline std::optional<uint64_t> ParsePhysicalFileNumber(std::string_view name) {
    if (auto marker = ParseRunMarker(name); marker && marker->file_number != 0)
        return marker->file_number;
    if (name.substr(0, 7) != "bucket-") return {};
    const size_t identity = name.find("-f", 7);
    if (identity == std::string_view::npos || identity == 7 ||
        name.size() < identity + 24 || name[identity + 18] != '-') return {};
    uint64_t bucket = 0, number = 0, sstable = 0;
    const auto id = std::from_chars(name.data() + 7, name.data() + identity, bucket);
    if (id.ec != std::errc{} || id.ptr != name.data() + identity || bucket > UINT16_MAX) return {};
    const auto file = std::from_chars(name.data() + identity + 2,
                                    name.data() + identity + 18, number, 16);
    if (file.ec != std::errc{} || file.ptr != name.data() + identity + 18 || number == 0) return {};
    const size_t extension = name.find('.', identity + 19);
    if (extension == std::string_view::npos || extension < identity + 23 ||
        (name.substr(extension) != ".sst" && name.substr(extension) != ".trl")) return {};
    const auto sid = std::from_chars(name.data() + identity + 19, name.data() + extension, sstable, 16);
    if (sid.ec != std::errc{} || sid.ptr != name.data() + extension) return {};
    return number;
}

} // namespace axiom
