#include "axiom/sst_file_writer.h"
#include "column_family_registry.h"
#include "external_run.h"
#include "flush_range_writer.h"
#include "physical_run_files.h"
#include "storage_io.h"
#include "ttl_value.h"

#include <array>
#include <vector>
#include <thread>
#include <cerrno>
#include <filesystem>
#include <fcntl.h>
#include <zstd.h>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
constexpr size_t kManifestLimit = 64u << 20;
struct Fd {
    int value = -1;
    ~Fd() { if (value >= 0) storage::close(value); }
    Status Close() {
        const int fd = value; value = -1;
        return fd >= 0 && storage::close(fd) != 0 ? Status::FromError({errno, std::system_category()}) : Status{};
    }
};
Status IoError() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
Status WriteAll(int fd, const uint8_t* data, size_t bytes) {
    while (bytes) {
        const auto n = storage::write(fd, data, bytes);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return IoError();
        data += n; bytes -= static_cast<size_t>(n);
    }
    return {};
}
Status SyncDirectory(const std::string& directory) {
    Fd fd{storage::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (fd.value < 0 || storage::fsync(fd.value) != 0) return IoError();
    return fd.Close();
}
Status WriteFile(const std::string& path, const std::vector<uint8_t>& bytes) {
    Fd fd{storage::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644)};
    if (fd.value < 0) return IoError();
    auto status = WriteAll(fd.value, bytes.data(), bytes.size());
    if (status.ok() && storage::fsync(fd.value) != 0) status = IoError();
    const auto closed = fd.Close(); return status.ok() ? closed : status;
}
void Append64(std::vector<uint8_t>& bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
}
Status Digest(const std::string& source, const std::string* destination, ExternalRun::File* actual) {
    Fd input{storage::open(source.c_str(), O_RDONLY | O_CLOEXEC)}, output;
    if (input.value < 0) return IoError();
    struct stat st{};
    if (storage::fstat(input.value, &st) != 0) return IoError();
    if (!S_ISREG(st.st_mode) || st.st_size < 0) return Status::Corruption("external input is not a regular file");
    if (destination) {
        output.value = storage::open(destination->c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (output.value < 0) return IoError();
    }
    XXH3_state_t hash; XXH3_64bits_reset(&hash);
    std::array<uint8_t, 65536> buffer{}; uint64_t count = 0;
    for (;;) {
        const auto n = storage::read(input.value, buffer.data(), buffer.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return IoError();
        if (n == 0) break;
        count += static_cast<uint64_t>(n); XXH3_64bits_update(&hash, buffer.data(), static_cast<size_t>(n));
        if (destination) { const auto status = WriteAll(output.value, buffer.data(), static_cast<size_t>(n)); if (!status.ok()) return status; }
    }
    if (count != static_cast<uint64_t>(st.st_size)) return Status::Corruption("external file changed during read");
    if (destination && storage::fsync(output.value) != 0) return IoError();
    actual->bytes = count; actual->checksum = XXH3_64bits_digest(&hash);
    auto status = input.Close(); const auto closed = output.Close(); return status.ok() ? closed : status;
}
}

Status ExternalRun::Inspect(const std::string& path, File* file) { return Digest(path, nullptr, file); }
Status ExternalRun::CopyAndInspect(const std::string& source, const std::string& destination, File* actual) {
    return Digest(source, &destination, actual);
}
Status ExternalRun::Copy(const std::string& source, const std::string& destination, const File& expected) {
    File actual; const auto status = Digest(source, &destination, &actual);
    if (!status.ok()) return status;
    return actual.bytes == expected.bytes && actual.checksum == expected.checksum ? Status{} :
        Status::Corruption("external file checksum mismatch: " + expected.name);
}
Status ExternalRun::Save(const std::string& directory) const {
    std::vector<uint8_t> bytes{'A','X','S','S','T','0','0','1'};
    Append64(bytes, family); Append64(bytes, ttl_seconds); Append64(bytes, info.point_records);
    Append64(bytes, info.range_tombstones); Append64(bytes, info.data_bytes); Append64(bytes, files.size());
    for (const auto& file : files) {
        if (bytes.size() > kManifestLimit - 32 || file.name.size() > kManifestLimit - bytes.size() - 32)
            return Status::InvalidArgument("external manifest exceeds its format limit");
        Append64(bytes, file.name.size()); Append64(bytes, file.bytes); Append64(bytes, file.checksum);
        bytes.insert(bytes.end(), file.name.begin(), file.name.end());
    }
    Append64(bytes, XXH3_64bits(bytes.data(), bytes.size()));
    auto status = WriteFile(directory + "/EXTERNAL.tmp", bytes);
    if (status.ok() && storage::rename((directory + "/EXTERNAL.tmp").c_str(), (directory + "/EXTERNAL").c_str()) != 0)
        status = IoError();
    return status.ok() ? SyncDirectory(directory) : status;
}
Status ExternalRun::Load(const std::string& directory, ExternalRun* output) {
    if (!output) return Status::InvalidArgument("null external manifest output");
    Fd fd{storage::open((directory + "/EXTERNAL").c_str(), O_RDONLY | O_CLOEXEC)};
    if (fd.value < 0) return errno == ENOENT ? Status::Corruption("external bundle is not committed") : IoError();
    struct stat st{}; if (storage::fstat(fd.value, &st) != 0) return IoError();
    if (st.st_size < 64 || st.st_size > static_cast<off_t>(kManifestLimit)) return Status::Corruption("invalid external manifest size");
    std::vector<uint8_t> bytes(static_cast<size_t>(st.st_size));
    for (size_t done = 0; done < bytes.size();) {
        const auto n = storage::read(fd.value, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? Status::Corruption("truncated external manifest") : IoError();
        done += static_cast<size_t>(n);
    }
    const auto number = [&](size_t offset) { return TtlValue::Read64(reinterpret_cast<const char*>(bytes.data() + offset)); };
    if (std::memcmp(bytes.data(), "AXSST001", 8) || number(bytes.size() - 8) != XXH3_64bits(bytes.data(), bytes.size() - 8) ||
        number(8) > UINT32_MAX || number(16) > UINT64_MAX / 1000000u) return Status::Corruption("invalid external manifest header");
    ExternalRun decoded; decoded.family = static_cast<uint32_t>(number(8)); decoded.ttl_seconds = number(16);
    decoded.info = {number(24), number(32), number(40)}; const uint64_t count = number(48);
    if (count == 0 || count > (bytes.size() - 64) / 25) return Status::Corruption("invalid external file count");
    size_t pos = 56;
    for (uint64_t i = 0; i < count; ++i) {
        if (bytes.size() - pos < 32) return Status::Corruption("truncated external file entry");
        const uint64_t length = number(pos); File file; file.bytes = number(pos + 8); file.checksum = number(pos + 16); pos += 24;
        if (!length || length > bytes.size() - pos - 8) return Status::Corruption("invalid external filename length");
        file.name.assign(reinterpret_cast<const char*>(bytes.data() + pos), static_cast<size_t>(length)); pos += static_cast<size_t>(length);
        if (file.name.find_first_of("/\\") != std::string::npos || file.name.find('\0') != std::string::npos ||
            file.name.rfind("bucket-0", 0) != 0 || file.name.size() < 9 ||
            (file.name[8] != '-' && file.name[8] != '.') ||
            (!decoded.files.empty() && file.name <= decoded.files.back().name))
            return Status::Corruption("invalid or unordered external filename");
        decoded.files.push_back(std::move(file));
    }
    if (pos != bytes.size() - 8) return Status::Corruption("trailing external manifest bytes");
    *output = std::move(decoded); return {};
}

Status SstFileWriter::Write(const SstFileOptions& options, const std::string& directory,
                          const Source& source, ExternalFileInfo* info) {
    return WriteParallel(options, directory, std::vector<Source>{source}, info);
}

// Each source is one lane writing its own block of SST ids through the flush
// range writer; lanes run on their own threads. Afterwards the lanes' run
// metadata is stitched (StitchFlushRangeLanes) and their files are renamed to
// dense ids, so the bundle is exactly what one ordered source would produce.
Status SstFileWriter::WriteParallel(const SstFileOptions& options, const std::string& directory,
                                    const std::vector<Source>& sources, ExternalFileInfo* info) {
    if (info) *info = {};
    if (sources.empty() || directory.empty() || directory.find('\0') != std::string::npos ||
        options.ttl_seconds > UINT64_MAX / 1000000u) return Status::InvalidArgument("invalid external writer options");
    for (const auto& source : sources) if (!source) return Status::InvalidArgument("invalid external writer options");
    try {
        std::error_code error;
        if (!std::filesystem::create_directory(directory, error))
            return error ? Status::FromError(error) : Status::InvalidArgument("external output already exists");
        const std::string prefix = ColumnFamilyRegistry::Prefix(options.column_family_id);
        const uint64_t write_time = options.ttl_seconds ? ClockMicros(options.clock) : 0;
        constexpr uint64_t kLaneIds = uint64_t{1} << 32;  // SST id block per lane
        const size_t lanes = sources.size();
        if (lanes > (UINT64_MAX / 16384) / kLaneIds) return Status::InvalidArgument("too many external writer lanes");
        struct Lane {
            std::string key, previous, first, last; bool have_previous = false, any = false, last_is_end = false;
            std::vector<uint8_t> value;
            std::vector<std::pair<std::string, std::string>> markers;
            size_t marker_bytes = 0;
            uint64_t point_records = 0, range_tombstones = 0;
            Status input_status;
            FlushRangeWriteOptions writer;
            FlushRangeWriteResult result;
            std::error_code error;
            bool ok = false;
        };
        std::vector<Lane> state(lanes);
        for (size_t index = 0; index < lanes; ++index) {
            Lane& lane = state[index];
            const Source& source = sources[index];
            auto& writer = lane.writer;
            writer.bucket_id = "bucket-0"; writer.data_directory = directory;
            writer.record_format = kTypedRecordFormat;
            writer.first_sstable_id = index * kLaneIds; writer.sstable_id_limit = (index + 1) * kLaneIds;
            writer.align_small_records = true;
            writer.next_record = [&, &source = source, &lane = lane](SortedInputRecord& next, std::error_code& ec) {
                for (;;) {
                    Record record; bool end = false; lane.input_status = source(&record, &end);
                    if (!lane.input_status.ok()) { ec = std::make_error_code(std::errc::operation_canceled); return false; }
                    if (end) return false;
                    if (!record.key.valid() || !record.value.valid() || record.key.size() > UINT32_MAX - prefix.size() ||
                        record.value.size() > UINT32_MAX || (lane.have_previous && axiom::Slice(lane.previous).compare(record.key) >= 0) ||
                        (record.type != Record::Type::kPut && record.type != Record::Type::kDelete && record.type != Record::Type::kDeleteRange) ||
                        (record.type == Record::Type::kDelete && !record.value.empty())) {
                        lane.input_status = Status::InvalidArgument("external source has invalid or unordered records");
                        ec = std::make_error_code(std::errc::invalid_argument); return false;
                    }
                    // Reused buffers: no allocation per record once grown.
                    lane.previous.assign(record.key.data(), record.key.size()); lane.have_previous = true;
                    lane.key.assign(prefix).append(record.key.data(), record.key.size());
                    if (!lane.any) { lane.first = lane.previous; lane.any = true; }
                    if (record.type == Record::Type::kDeleteRange) {
                        if (record.key.compare(record.value) >= 0 || record.value.size() > UINT32_MAX - prefix.size()) {
                            lane.input_status = Status::InvalidArgument("invalid external range tombstone");
                            ec = std::make_error_code(std::errc::invalid_argument); return false;
                        }
                        const size_t bytes = lane.key.size() + prefix.size() + record.value.size() + sizeof(RangeTombstoneView) +
                            sizeof(lane.markers.front());
                        if (bytes > options.range_tombstone_byte_limit || lane.marker_bytes > options.range_tombstone_byte_limit - bytes) {
                            lane.input_status = Status::Busy("external range markers exceed their byte limit");
                            ec = std::make_error_code(std::errc::not_enough_memory); return false;
                        }
                        lane.marker_bytes += bytes; lane.markers.emplace_back(lane.key, prefix + record.value.ToString());
                        lane.last.assign(record.value.data(), record.value.size());  // exclusive range end
                        lane.last_is_end = true;
                        ++lane.range_tombstones; continue;
                    }
                    lane.last = lane.previous; lane.last_is_end = false;
                    axiom::Slice payload = record.value;
                    if (options.ttl_seconds && record.type == Record::Type::kPut) {
                        lane.input_status = TtlValue::Write(payload, write_time, options.ttl_seconds, &lane.value);
                        if (!lane.input_status.ok()) { ec = std::make_error_code(std::errc::invalid_argument); return false; }
                        payload = {lane.value.data(), lane.value.size()};
                    }
                    next = {{reinterpret_cast<const uint8_t*>(lane.key.data()), static_cast<uint32_t>(lane.key.size())},
                            {reinterpret_cast<const uint8_t*>(payload.data()), static_cast<uint32_t>(payload.size())}, 0,
                            record.type == Record::Type::kPut ? RecordType::kPut : RecordType::kDelete};
                    ++lane.point_records; return true;
                }
            };
            writer.persist_witness = [&, &lane = lane](const std::string& segment, const uint64_t* hashes, size_t count,
                                                       std::error_code& ec) {
                std::vector<uint8_t> raw(count * 9);
                for (size_t i = 0; i < count; ++i) {
                    raw[i * 9] = 64;
                    for (unsigned b = 0; b < 8; ++b) raw[i * 9 + b + 1] = static_cast<uint8_t>(hashes[i] >> (b * 8));
                }
                std::vector<uint8_t> compressed(ZSTD_compressBound(raw.size()));
                const size_t size = ZSTD_compress(compressed.data(), compressed.size(), raw.data(), raw.size(), 3);
                if (ZSTD_isError(size)) { ec = std::make_error_code(std::errc::io_error); return false; }
                compressed.resize(size); const auto status = WriteFile(directory + "/" + segment + ".trl", compressed);
                if (!status.ok()) { ec = std::make_error_code(std::errc::io_error); lane.input_status = status; return false; }
                return true;
            };
        }
        const auto run = [&](size_t index) {
            Lane& lane = state[index];
            try { lane.ok = WriteFlushRange(lane.writer, &lane.result, lane.error); }
            catch (const std::bad_alloc&) { lane.input_status = Status::Busy("external writer allocation failed"); }
            catch (const std::system_error& e) { lane.input_status = Status::FromError(e.code()); }
            catch (const std::exception& e) { lane.input_status = Status::IOError(e.what()); }
        };
        std::vector<std::thread> threads;
        threads.reserve(lanes - 1);
        try { for (size_t index = 1; index < lanes; ++index) threads.emplace_back(run, index); }
        catch (...) { run(0); for (auto& thread : threads) thread.join(); throw; }
        run(0);
        for (auto& thread : threads) thread.join();
        ExternalRun manifest; manifest.family = options.column_family_id; manifest.ttl_seconds = options.ttl_seconds;
        std::vector<std::pair<std::string, std::string>> markers;
        size_t marker_bytes = 0;
        const Lane* previous_lane = nullptr;
        for (auto& lane : state) {
            if (!lane.input_status.ok()) return lane.input_status;
            if (!lane.ok) return Status::FromError(lane.error ? lane.error : std::make_error_code(std::errc::io_error));
            if (!lane.any) continue;
            if (previous_lane && axiom::Slice(previous_lane->last).compare(lane.first) > (previous_lane->last_is_end ? 0 : -1))
                return Status::InvalidArgument("external writer lanes overlap or are out of order");
            previous_lane = &lane;
            manifest.info.point_records += lane.point_records;
            manifest.info.range_tombstones += lane.range_tombstones;
            marker_bytes += lane.marker_bytes;
            if (marker_bytes > options.range_tombstone_byte_limit)
                return Status::Busy("external range markers exceed their byte limit");
            for (auto& marker : lane.markers) markers.push_back(std::move(marker));
        }
        // Stitch the lanes that produced SSTs, then give their files dense ids.
        std::vector<FlushRangeWriteResult> written;
        for (auto& lane : state) if (!lane.result.metadata.sstable_ids.empty()) written.push_back(std::move(lane.result));
        BucketMetadata metadata;
        if (written.empty()) metadata = std::move(state[0].result.metadata);
        else if (!StitchFlushRangeLanes(written.data(), written.size(), &metadata, error)) return Status::FromError(error);
        for (size_t dense = 0; dense < metadata.sstable_ids.size(); ++dense) {
            const uint64_t id = metadata.sstable_ids[dense];
            if (id == dense) continue;
            for (const char* suffix : {".sst", ".trl"}) {
                auto from = SstablePath(directory, "bucket-0", id), to = SstablePath(directory, "bucket-0", dense);
                from.replace(from.size() - 4, 4, suffix); to.replace(to.size() - 4, 4, suffix);
                std::filesystem::rename(from, to, error);
                if (error && !(std::string(suffix) == ".trl" && error == std::errc::no_such_file_or_directory))
                    return Status::FromError(error);
                error.clear();
            }
            metadata.sstable_ids[dense] = dense;
        }
        if (!markers.empty()) {
            std::vector<RangeTombstoneView> views; views.reserve(markers.size());
            for (const auto& marker : markers) views.push_back({marker.first, marker.second, 0});
            RangeTombstoneIndex ranges;
            auto status = RangeTombstoneIndex::Build(views, options.range_tombstone_byte_limit, &ranges);
            if (status.ok()) status = RangeTombstoneImage::Create(std::move(ranges), options.range_tombstone_byte_limit,
                                                               &metadata.range_tombstones);
            if (!status.ok()) return status;
        }
        if (const auto ec = metadata.save_runmeta_atomic(directory)) return Status::FromError(ec);
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
            ExternalRun::File file; file.name = entry.path().filename().string();
            auto status = ExternalRun::Inspect(entry.path().string(), &file); if (!status.ok()) return status;
            manifest.info.data_bytes += file.bytes; manifest.files.push_back(std::move(file));
        }
        std::sort(manifest.files.begin(), manifest.files.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        const auto status = manifest.Save(directory);
        if (status.ok() && info) *info = manifest.info;
        return status;
    } catch (const std::bad_alloc&) { return Status::Busy("external writer allocation failed"); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
    catch (const std::exception& error) { return Status::IOError(error.what()); }
}
} // namespace axiom
