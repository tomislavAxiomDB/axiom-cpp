#include "database.h"
#include "column_family_registry.h"
#include "external_run.h"
#include "file_number_allocator.h"
#include "sorted_run_reader.h"
#include "ttl_value.h"

#include <array>
#include <set>
#include <thread>
#include <atomic>
#include <zstd.h>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
Status Io() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
// One compressed and one decoded chunk per open witness, independent of run
// size. Only fresh, full-width offline witnesses are accepted here (OPS-2);
// ordinary live compaction never consumes persistence witnesses.
class WitnessReader {
public:
    explicit WitnessReader(const std::string& path) : fd_(storage::open(path.c_str(), O_RDONLY | O_CLOEXEC)),
        stream_(ZSTD_createDStream()) {
        if (fd_ < 0) status_ = Io();
        else if (!stream_) status_ = Status::Busy("witness decoder allocation failed");
        else if (ZSTD_isError(ZSTD_initDStream(stream_))) status_ = Status::Corruption("invalid witness decoder");
    }
    ~WitnessReader() { if (fd_ >= 0) storage::close(fd_); ZSTD_freeDStream(stream_); }
    Status Next(uint64_t* hash, bool* end) {
        *end = false;
        if (!status_.ok()) return status_;
        uint8_t bytes[9];
        for (size_t i = 0; i < 9; ++i) {
            if (!Byte(&bytes[i])) {
                if (!status_.ok()) return status_;
                if (i) return status_ = Status::Corruption("partial external witness entry");
                *end = true; return {};
            }
        }
        if (bytes[0] != 64) return status_ = Status::Corruption("external witness is not full-width");
        *hash = 0;
        for (unsigned b = 0; b < 8; ++b) *hash |= uint64_t(bytes[b + 1]) << (8 * b);
        return {};
    }
    Status Finish() {
        uint64_t hash; bool end;
        const auto status = Next(&hash, &end);
        return !status.ok() ? status : end ? Status{} : Status::Corruption("extra external witness entries");
    }
private:
    bool Byte(uint8_t* byte) {
        while (out_pos_ == out_size_) {
            if (finished_) return false;
            if (input_.pos == input_.size && !input_eof_) {
                ssize_t n;
                do { n = storage::read(fd_, compressed_.data(), compressed_.size()); } while (n < 0 && errno == EINTR);
                if (n < 0) { status_ = Io(); return false; }
                input_eof_ = n == 0;
                input_ = {compressed_.data(), static_cast<size_t>(n), 0};
            }
            ZSTD_outBuffer out{decoded_.data(), decoded_.size(), 0};
            const size_t remaining = ZSTD_decompressStream(stream_, &out, &input_);
            if (ZSTD_isError(remaining)) { status_ = Status::Corruption("invalid compressed external witness"); return false; }
            out_pos_ = 0; out_size_ = out.pos;
            // A decoder may still own a partially emitted block after it
            // consumes the last compressed input byte. Drain that block
            // before diagnosing EOF as truncation.
            if (remaining != 0 && out_size_ == 0 && input_eof_) {
                status_ = Status::Corruption("truncated external witness"); return false;
            }
            if (remaining == 0) {
                uint8_t extra; ssize_t n;
                do { n = storage::read(fd_, &extra, 1); } while (n < 0 && errno == EINTR);
                if (n < 0) { status_ = Io(); return false; }
                if (input_.pos != input_.size || n != 0) {
                    status_ = Status::Corruption("trailing external witness frame"); return false;
                }
                finished_ = true;
            }
            if (out_size_ == 0 && finished_) return false;
        }
        *byte = decoded_[out_pos_++]; return true;
    }
    int fd_;
    ZSTD_DStream* stream_;
    Status status_;
    std::array<uint8_t, 65536> compressed_{}, decoded_{};
    ZSTD_inBuffer input_{nullptr, 0, 0};
    size_t out_pos_ = 0, out_size_ = 0;
    bool finished_ = false;
    bool input_eof_ = false;
};
std::string Witness(const std::string& sst) { return sst.substr(0, sst.size() - 4) + ".trl"; }
std::string RangePath(const std::string& directory, const std::string& id, uint64_t checksum) {
    char suffix[32]; std::snprintf(suffix, sizeof(suffix), ".rdel-%016llx", static_cast<unsigned long long>(checksum));
    return directory + "/" + id + suffix;
}
bool FamilyKey(Slice key, const std::string& prefix) {
    return key.size() >= prefix.size() && std::memcmp(key.data(), prefix.data(), prefix.size()) == 0;
}
void Crash(const char* name) { if (const char* value = std::getenv(name); value && value[0] == '1') _exit(87); }
}

PreparedExternalRun::~PreparedExternalRun() {
    try {
        if (directory.empty()) return;
        for (const auto& file : manifest.files) {
            std::error_code ignored; storage::fs::remove(directory + "/" + file.name, ignored);
        }
        std::error_code ignored; storage::fs::remove(directory, ignored);
    } catch (...) {} // Uncommitted private names are never recovery authority.
}

Status Database::PrepareExternalFile(const std::string& directory, uint32_t family, uint64_t ttl,
                                     std::unique_ptr<PreparedExternalRun>* output) {
    if (directory.empty() || directory.find('\0') != std::string::npos || !output)
        return Status::InvalidArgument("invalid external source or output");
    if (!config_.size_tiered || !config_.rolling_bottom || !config_.column_family_key_space)
        return Status::NotSupported("ingestion requires the public graded-bottom family layout");
    try {
        auto prepared = std::make_unique<PreparedExternalRun>();
        auto status = ExternalRun::Load(directory, &prepared->manifest);
        if (!status.ok()) return status;
        const auto& manifest = prepared->manifest;
        if (manifest.family != family || manifest.ttl_seconds != ttl)
            return Status::InvalidArgument("external family id or TTL does not match its destination");
        std::error_code error;
        prepared->file_number = file_numbers_->Allocate(error);
        if (error) return Status::FromError(error);
        const std::string staging = config_.data_directory + "/.ingest-" + std::to_string(prepared->file_number);
        if (!storage::fs::create_directories(staging, error))
            return error ? Status::FromError(error) : Status::Corruption("external staging identity already exists");
        prepared->directory = staging;
        uint64_t total_bytes = 0;
        for (const auto& file : manifest.files) {
            if (file.bytes > UINT64_MAX - total_bytes) return Status::Corruption("external byte count overflow");
            total_bytes += file.bytes;
            status = ExternalRun::Copy(directory + "/" + file.name, staging + "/" + file.name, file);
            if (!status.ok()) return status;
        }
        if (total_bytes != manifest.info.data_bytes) return Status::Corruption("external byte count mismatch");
        auto& md = prepared->metadata;
        error = md.load_from_disk(staging, "bucket-0");
        if (error) return Status::Corruption("invalid external run metadata: " + error.message());
        if (md.bucket_number != 0 || md.file_number != 0 || md.record_format != kTypedRecordFormat ||
            md.record_base_seq != 0 || md.record_max_seq != 0 || md.has_multi_versions || md.has_merge_operands ||
            md.leading_partial || (md.range_tombstones ? md.range_tombstones->count() : 0) != manifest.info.range_tombstones)
            return Status::Corruption("invalid external run identity, tags or range count");
        std::set<std::string> expected{"bucket-0.rmeta"};
        if (md.range_tombstones) expected.insert(storage::fs::path(
            RangePath(staging, "bucket-0", md.range_tombstones->checksum())).filename().string());
        std::vector<std::string> paths;
        for (size_t i = 0; i < md.sstable_ids.size(); ++i) {
            if (md.sstable_ids[i] != i) return Status::Corruption("external SST ids are not dense");
            paths.push_back(SstablePath(staging, "bucket-0", i));
            expected.insert(storage::fs::path(paths.back()).filename().string());
            expected.insert(storage::fs::path(Witness(paths.back())).filename().string());
        }
        if (expected.size() != manifest.files.size()) return Status::Corruption("external file set mismatch");
        for (const auto& file : manifest.files) {
            if (!expected.erase(file.name)) return Status::Corruption("unexpected external file");
            if (file.name.size() >= 4 && file.name.substr(file.name.size() - 4) == ".sst" &&
                (file.bytes == 0 || file.bytes > (64u << 20) || file.bytes % 4096 != 0))
                return Status::Corruption("external SST has invalid page geometry");
        }
        const auto prefix = ColumnFamilyRegistry::Prefix(family);
        if (md.range_tombstones) {
            const auto& ranges = md.range_tombstones->index();
            for (size_t i = 0; i < ranges.size(); ++i) {
                const auto marker = ranges.Entry(i);
                if (marker->sequence != 0 || !FamilyKey(marker->begin, prefix) || !FamilyKey(marker->end, prefix))
                    return Status::Corruption("external range escaped its family or sequence");
            }
        }
        uint64_t count = 0; bool deleted = false;
        if (!paths.empty()) {
            // Each SST file is validated on its own thread with the same
            // per-record checks: family, sequence, type, order, TTL, page
            // location and witness hash. A file's reader starts at the file's
            // fixed page slot and owns the records that start in that file;
            // key order across files is checked from each file's first and
            // last key afterwards. Readers and buffers scale with cores.
            struct FileResult {
                Status status; uint64_t count = 0; bool deleted = false, any = false;
                std::string first, last;
            };
            std::vector<FileResult> results(paths.size());
            const auto validate = [&](size_t index) -> Status {
                FileResult& out = results[index];
                SortedRunReader reader;
                if (!reader.Open(paths, staging + "/bucket-0.vpmeta", index != 0,
                                 static_cast<uint64_t>(index) * BucketMetadata::PAGES_PER_SSTABLE, false, nullptr, 0, {},
                                 kTypedRecordFormat, 0, 0, md.page_format, md.checksum_kind))
                    return Status::Corruption("cannot open external SST reader");
                std::vector<uint8_t> key, value, seek;
                SortedRunReader::RecordView record;
                WitnessReader witness(Witness(paths[index]));
                while (reader.NextView(record, key, value)) {
                    if (reader.GetLastRecordSstIndex() != index) {
                        if (reader.GetLastRecordSstIndex() < index)
                            return Status::Corruption("external reader started before its file");
                        break;  // the next file's first record
                    }
                    const Slice current(record.key_data, record.key_size);
                    if (!FamilyKey(current, prefix) || record.sequence != 0 ||
                        (record.type != RecordType::kPut && record.type != RecordType::kDelete) ||
                        (record.type == RecordType::kDelete && record.value_size) ||
                        (out.any && Slice(out.last).compare(current) >= 0))
                        return Status::Corruption("external records have invalid keys, tags or order");
                    if (ttl && record.type == RecordType::kPut) {
                        TtlValue decoded;
                        const auto decoded_status = TtlValue::Decode({record.value_data, record.value_size}, &decoded);
                        if (!decoded_status.ok() || decoded.reset_base || decoded.expires < decoded.first_write ||
                            decoded.expires - decoded.first_write != ttl * 1000000u)
                            return Status::Corruption("invalid external TTL value");
                    }
                    out.deleted |= record.type == RecordType::kDelete;
                    if (!out.any) out.first.assign(current.data(), current.size());
                    out.last.assign(current.data(), current.size()); out.any = true;
                    seek.assign(record.key_data, record.key_data + record.key_size);
                    if (md.find_candidate_page(seek) != reader.GetLastRecordSlotPage())
                        return Status::Corruption("external fence does not locate its record start");
                    uint64_t hash; bool end;
                    const auto next = witness.Next(&hash, &end);
                    if (!next.ok()) return next;
                    if (end || hash != XXH3_64bits(current.data(), current.size()))
                        return Status::Corruption("external witness does not match its record");
                    ++out.count;
                }
                if (reader.Status()) return Status::Corruption("invalid external SST encoding");
                return witness.Finish();
            };
            std::atomic<size_t> next{0};
            const auto worker = [&] {
                for (size_t index; (index = next.fetch_add(1)) < paths.size();) {
                    try { results[index].status = validate(index); }
                    catch (const std::bad_alloc&) { results[index].status = Status::Busy("external validation allocation failed"); }
                    catch (const std::system_error& e) { results[index].status = Status::FromError(e.code()); }
                    catch (const std::exception& e) { results[index].status = Status::Corruption(e.what()); }
                }
            };
            const size_t threads = std::min<size_t>(paths.size(), std::max(1u, std::thread::hardware_concurrency()));
            std::vector<std::thread> pool;
            pool.reserve(threads - 1);
            try { for (size_t t = 1; t < threads; ++t) pool.emplace_back(worker); }
            catch (...) { worker(); for (auto& thread : pool) thread.join(); throw; }
            worker();
            for (auto& thread : pool) thread.join();
            const std::string* previous = nullptr;
            for (const auto& result : results) {
                if (!result.status.ok()) return result.status;
                count += result.count; deleted |= result.deleted;
                if (!result.any) continue;
                if (previous && Slice(*previous).compare(result.first) >= 0)
                    return Status::Corruption("external records have invalid keys, tags or order");
                previous = &result.last;
            }
        }
        if (count != manifest.info.point_records || deleted != (md.has_point_deletions != 0))
            return Status::Corruption("external point count or deletion flag mismatch");
        *output = std::move(prepared); return {};
    } catch (const std::bad_alloc&) { return Status::Busy("external validation allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
      catch (const std::exception& error) { return Status::Corruption(error.what()); }
}

Status Database::IngestExternalFile(PreparedExternalRun& prepared) {
    if (prepared.manifest.info.point_records == 0 && prepared.manifest.info.range_tombstones == 0) return {};
    std::unique_lock<std::mutex> manual(manual_compaction_mutex_);
    bool durable = false;
    uint32_t bucket = UINT32_MAX, level = UINT32_MAX;
    bool routes = false, pending = false;
    std::vector<std::string> owned_files;
    // Roll back only the private generation. A renamed commit marker instead
    // transfers authority to recovery, even when the following fsync fails.
    const auto cleanup = [&] {
        if (durable || bucket == UINT32_MAX) return;
        if (routes) {
            std::lock_guard<std::mutex> birth(trl_generation_birth_mutex_);
            trl_map_->DrainInsertDelta(); trl_map_->ResetLevelSlot(level);
        }
        for (const auto& path : owned_files) { std::error_code ignored; storage::fs::remove(path, ignored); }
        if (pending) {
            std::lock_guard<std::mutex> claim(compacting_mutex_);
            pending_flush_buckets_.erase(bucket);
            MetadataWriteGuard metadata(*this); read_pending_flush_.erase(bucket);
        }
        std::error_code ignored; bucket_id_allocator_->RemoveRun(bucket, ignored);
        tier_ids_cv_.notify_all(); flush_backlog_cv_.notify_all();
    };
    struct Rollback { const decltype(cleanup)& run; ~Rollback() { try { run(); } catch (...) {} } } rollback{cleanup};
    try {
        // Family exclusion is held by the facade, so this publishes every
        // overlapping memtable before assigning the new import's sequence.
        uint64_t closed_before = 0; ForceFlushImpl(true, &closed_before);
        auto batch = LockBatchPreparation();
        std::unique_lock<std::shared_mutex> active(active_set_mutex_);
        if (shutdown_flag_.load(std::memory_order_acquire)) return Status::ShutdownInProgress("database is closing");
        MemtableSet* empty = nullptr;
        uint64_t generation = 0;
        if (auto* previous = active_memtable_set_.load(std::memory_order_relaxed)) {
            if (previous->L0GenerationSeq() >= UINT64_MAX / config_.k_l0 - 1)
                return Status::InvalidArgument("L0 generation clock exhausted");
            previous->Lock(); WaitForWriterSlots(previous);
            generation = previous->L0GenerationSeq();
            if (previous->GetSequenceRange()) {
                previous->SetL0SpanOverride(config_.k_l0 - previous->L0GenerationSlot());
                previous->RequestImmediateFlush();
                try {
                    std::string wal_path;
                    { std::lock_guard<std::mutex> wal(wal_mutex_); if (wal_) wal_path = current_wal_file_path_; }
                    std::lock_guard<std::mutex> queue(flush_queue_mutex_);
                    auto readable = PrepareReadableMemoryLocked(previous);
                    flush_queue_.emplace_back(previous, std::move(wal_path));
                    readable.Commit();
                    AccountImmutableMemtableSet();
                    flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
                } catch (...) { previous->ReopenAfterFailedSeal(); throw; }
                ++generation;
            } else {
                empty = previous;
                if (previous->L0GenerationSlot() != 0) ++generation;
            }
            active_memtable_set_.store(nullptr, std::memory_order_release);
            RotateWALAsync();
        } else {
            const uint64_t ordinal = next_l0_set_ordinal_.load(std::memory_order_relaxed);
            generation = ordinal / config_.k_l0 + (ordinal % config_.k_l0 != 0);
        }
        if (generation >= UINT64_MAX / config_.k_l0)
            throw std::overflow_error("L0 generation clock exhausted");
        // One whole generation, one global sequence, no global publication
        // fence across disk I/O. Later independent writers use the next cohort.
        next_l0_set_ordinal_.store((generation + 1) * config_.k_l0, std::memory_order_relaxed);
        WriteSequenceDomain::Lease lease;
        auto reservation = write_sequences_.Reserve(next_sequence_number_, lease);
        active.unlock(); batch.unlock();
        if (empty) { WaitForReaderSlots(empty); empty->WaitForReaders(); delete empty; }
        flush_backlog_cv_.notify_all(); compaction_cv_.notify_all();
        if (reservation.first() > kMaxRecordSequence) return Status::InvalidArgument("record sequence space exhausted");
        std::error_code error; std::string id;
        for (;;) {
            id = bucket_id_allocator_->AllocateForL0(reservation.first(), reservation.first(), generation,
                0, config_.k_l0, config_.k_l0, config_.l0_max_generations, error, prepared.file_number, true);
            if (!error && !id.empty()) break;
            if (error != std::errc::resource_unavailable_try_again && error != std::errc::no_space_on_device)
                return Status::FromError(error);
            if (shutdown_flag_.load(std::memory_order_acquire)) return Status::ShutdownInProgress("database is closing");
            compaction_cv_.notify_all();
            std::unique_lock<std::mutex> wait(tier_ids_mutex_); tier_ids_cv_.wait_for(wait, std::chrono::milliseconds(10));
        }
        bucket = bucket_id_allocator_->ParseBucketId(id); level = L0RoutingLevel(generation);
        {
            std::lock_guard<std::mutex> claim(compacting_mutex_);
            pending_flush_buckets_.insert(static_cast<uint16_t>(bucket)); pending = true;
            MetadataWriteGuard metadata(*this); read_pending_flush_.insert(bucket);
        }
        trl_map_->SetValueReadSuppressed(bucket, true);
        auto& md = prepared.metadata;
        owned_files.reserve(md.sstable_ids.size() * 2 + 2);
        std::vector<std::string> witnesses; witnesses.reserve(md.sstable_ids.size());
        for (auto sst : md.sstable_ids) {
            const auto from = SstablePath(prepared.directory, "bucket-0", sst);
            const auto to = SstablePath(config_.data_directory, id, sst, prepared.file_number);
            for (const auto& pair : {std::make_pair(from, to), std::make_pair(Witness(from), Witness(to))}) {
                if (storage::fs::exists(pair.second, error) || error) return Status::Corruption("external physical file identity is occupied");
                owned_files.push_back(pair.second);
                storage::fs::rename(pair.first, pair.second, error);
                if (error) return Status::FromError(error);
            }
            witnesses.push_back(Witness(to));
        }
        md.bucket_id = id; md.bucket_number = bucket; md.file_number = prepared.file_number;
        md.record_base_seq = md.record_max_seq = reservation.first();
        // External point records all receive this reserved ingestion sequence.
        md.point_max_seq = reservation.first();
        if (md.range_tombstones) {
            auto status = MergeRangeTombstoneImages({{&md.range_tombstones->index(), reservation.first()}},
                md.range_tombstones->index().RequestedBytes() * 4 + 1024, 0, &md.range_tombstones);
            if (!status.ok()) return status;
        }
        std::vector<std::string> metadata_paths{config_.data_directory + "/" + id + ".rmeta"};
        if (md.range_tombstones) metadata_paths.push_back(RangePath(config_.data_directory, id, md.range_tombstones->checksum()));
        for (const auto& path : metadata_paths) {
            // The allocator owns this free routing slot. An uncommitted
            // prior incarnation may have left metadata here; no live marker
            // names it, and readers retain immutable in-memory metadata.
            owned_files.push_back(path);
        }
        if ((error = md.save_runmeta_atomic(config_.data_directory))) return Status::FromError(error);
        {
            std::lock_guard<std::mutex> birth(trl_generation_birth_mutex_);
            trl_map_->DrainInsertDelta();
            if (trl_map_->GetLevelPackedEntryCount(level) != 0)
                return Status::Corruption("external generation still has live routes");
            const uint64_t entries = std::max<uint64_t>(1, prepared.manifest.info.point_records);
            const uint32_t k = trl_map_->ContractKeffForLevel(level, entries);
            if (k) {
                const uint8_t bsp = TRLMap::MemoryOptimalBitSpacePower(entries, k);
                const uint8_t la = static_cast<uint8_t>(std::clamp<uint32_t>(k > bsp ? k - bsp : 1, 1, 56));
                for (;;) {
                    const auto result = trl_map_->BirthEmptyLevel(level, bsp, la);
                    if (TRLMap::EmptyLevelBirthSettled(result)) break;
                    if (result == TRLMap::EmptyLevelBirth::kInvalid) return Status::Corruption("invalid external routing birth");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            trl_map_->NotifyBucketCreated(bucket); routes = true;
        }
        // PutHashBatch rebuilds every routing chunk a batch touches once, so
        // tiny batches rebuild the same chunks over and over. Batches span
        // the run's witness files, bounded at 1M hashes (8 MiB): 20M routes
        // ingested in 34.0 s with 4,096-hash batches, 11.8 s at 1M, 11.5 s
        // at 8M (range_move_bench, 2026-11-03).
        constexpr uint64_t kRouteBatch = uint64_t{1} << 20;
        std::vector<uint64_t> hashes(static_cast<size_t>(std::min<uint64_t>(kRouteBatch,
            std::max<uint64_t>(1, prepared.manifest.info.point_records))));
        size_t count = 0;
        const auto put = [&] { if (count) trl_map_->PutHashBatch(hashes.data(), count, bucket); count = 0; };
        for (const auto& path : witnesses) {
            WitnessReader witness(path); bool end = false;
            for (;;) {
                if (count == hashes.size()) put();
                auto status = witness.Next(&hashes[count], &end);
                if (!status.ok()) return status;
                if (end) break;
                ++count;
            }
        }
        put();
        if (ingest_test_hook_) ingest_test_hook_("before_commit");
        Crash("AXIOM_CRASH_INGEST_BEFORE_COMMIT");
        if (!bucket_id_allocator_->CommitL0(bucket, durable, error))
            return durable ? Status::Incomplete("external commit durability is uncertain; reopen required") : Status::FromError(error);
        Crash("AXIOM_CRASH_INGEST_AFTER_COMMIT");
        if (ingest_test_hook_) ingest_test_hook_("after_commit");
        {
            std::lock_guard<std::mutex> handoff(range_publication_mutex_);
            auto epoch = range_write_epoch_.Begin();
            {
                MetadataWriteGuard metadata(*this);
                PublishBucketMetadataLocked(bucket, std::move(md));
            }
            trl_map_->SetValueReadSuppressed(bucket, false);
            std::lock_guard<std::mutex> claim(compacting_mutex_);
            pending_flush_buckets_.erase(bucket); pending = false;
            MetadataWriteGuard metadata(*this); read_pending_flush_.erase(bucket);
        }
        reservation.Complete();
        NoteWriteActivity(); ObserveL0LogicalRuns();
        bucket_id_allocator_->NotifyL0Complete(bucket);
        compaction_cv_.notify_all(); flush_backlog_cv_.notify_all();
        return {};
    } catch (const std::bad_alloc&) {
        return durable ? Status::Incomplete("external file committed; reopen required") : Status::Busy("external publication allocation failed");
    } catch (const std::system_error& error) {
        return durable ? Status::Incomplete("external file committed; reopen required") : Status::FromError(error.code());
    } catch (const std::exception& error) {
        return durable ? Status::Incomplete("external file committed; reopen required") : Status::Corruption(error.what());
    }
}
} // namespace axiom
