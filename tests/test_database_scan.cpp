// Range-scan correctness across memtables, published runs, compaction, and
// restart, checked against an exact in-memory model. Deliberately tiny so the
// disk path is exercised (several flushes and merges) in well under a second.
#include "database.h"
#include "record_page.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace axiom {

// Deterministically publish fragment snapshots or invoke the production
// streaming-seal publication helper, using real flushed SSTs. No timing hooks,
// fake readers, or changes to the tiering engine.
struct ScanCoverageTestPeer {
    static bool PageAvoidsDescriptorWait(Database& db, bool warm_cache) {
        std::shared_ptr<const BucketMetadata> metadata;
        {
            std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
            if (db.bucket_metadata_.size() != 1) return false;
            metadata = db.bucket_metadata_.begin()->second;
        }
        if (metadata->sstable_ids.empty()) return false;
        alignas(4096) std::array<uint8_t, 4096> expected{}, actual{};
        if (!metadata->physical_view || axiom::storage::pread(
                metadata->physical_view->ReadHandle(0), expected.data(), expected.size(), 0) !=
                static_cast<ssize_t>(expected.size())) return false;
        if (warm_cache) {
            Database::ScanPageRead warm{metadata.get(), 0, 1, actual.data()};
            db.ReadScanPages(&warm, 1);
            if (warm.result != static_cast<ssize_t>(expected.size()) || actual != expected) return false;
            actual.fill(0);
        }
        const Database::FdCache::Key key{metadata->fd_cache_incarnation,
                                        metadata->sstable_ids.front()};
        auto& shard = db.fd_cache_->shards[Database::FdCache::ShardOf(key)];
        std::unique_lock<std::mutex> held(shard.mu);
        std::promise<void> entered;
        auto started = entered.get_future();
        auto read = std::async(std::launch::async, [&] {
            Database::ScanPageRead request{metadata.get(), 0, 1, actual.data()};
            entered.set_value();
            db.ReadScanPages(&request, 1);
            return request.result;
        });
        started.wait();
        const bool independent = read.wait_for(std::chrono::seconds(1)) ==
                                 std::future_status::ready;
        held.unlock(); // Always drain the failed baseline before destroying DB.
        const auto bytes = read.get();
        if (!independent) std::cerr << "scan waited on descriptor shard, cache=" << warm_cache << '\n';
        return independent && bytes == static_cast<ssize_t>(expected.size()) && actual == expected;
    }

    static std::vector<uint16_t> Buckets(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        std::vector<uint16_t> result;
        for (const auto& entry : db.bucket_metadata_) result.push_back(entry.first);
        std::sort(result.begin(), result.end());
        return result;
    }

    static void Publish(Database& db, const std::vector<uint16_t>& sources,
                        uint16_t output, const BucketMetadataRanges& ranges,
                        bool enabled, bool bottom = false) {
        std::unique_lock<std::shared_mutex> lifetime(db.routed_resolver_lifetime_mutex_);
        Database::MetadataWriteGuard lock(db);
        BucketMetadata snapshot = *db.bucket_metadata_.at(output);
        snapshot.published_key_ranges = ranges;
        db.PublishBucketMetadataLocked(output, std::move(snapshot));
        db.bucket_route_range_redirects_.clear();
        db.bottom_transition_.active = false;
        db.bottom_transition_.old_bucket.reset();
        db.bottom_transition_.ranges.clear();
        if (!enabled) return;
        for (size_t i = 0; i < sources.size(); ++i) {
            if (bottom && i == 0) {
                db.bottom_transition_.active = true;
                db.bottom_transition_.output_complete = false;
                db.bottom_transition_.old_bucket = sources[i];
                db.bottom_transition_.new_bucket = output;
                db.bottom_transition_.ranges = ranges;
            } else {
                db.bucket_route_range_redirects_[sources[i]] =
                    Database::BucketRangeRedirect{output, ranges};
            }
        }
    }

    static bool PersistOutput(Database& db, uint16_t output) {
        std::shared_ptr<const BucketMetadata> snapshot;
        {
            std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
            snapshot = db.bucket_metadata_.at(output);
        }
        return !snapshot->save_runmeta_atomic(db.config_.data_directory);
    }

    static void PublishSeal(Database& db, const std::vector<uint16_t>& sources,
                            uint16_t output, const BucketMetadataRanges& ranges,
                            bool enabled) {
        uint64_t max_seq = 0;
        for (uint16_t source : sources) {
            const auto seq = db.bucket_id_allocator_->GetRunSeqRange(source);
            if (!seq) std::abort();
            max_seq = std::max(max_seq, seq->second);
        }
        std::unique_lock<std::shared_mutex> lifetime(db.routed_resolver_lifetime_mutex_);
        Database::MetadataWriteGuard lock(db);
        BucketMetadata snapshot = *db.bucket_metadata_.at(output);
        snapshot.published_key_ranges = ranges;
        snapshot.pending_compaction_max_seq = max_seq;
        db.bucket_scan_range_redirects_.clear();
        if (enabled) {
            // This is the actual producer callback's helper. Do not install
            // the scan relationships from the test: the regression was their
            // absence from streaming publication, not the scan consumer.
            db.PublishCompactionSealLocked(snapshot, sources, false);
        } else {
            db.PublishBucketMetadataLocked(output, std::move(snapshot));
        }
    }

    static bool PointRedirectsEmpty(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        return db.bucket_route_redirects_.empty() &&
               db.bucket_route_range_redirects_.empty();
    }

    static bool CheckMovedBottomSeal(Database& db, uint16_t output,
                                    const BucketMetadataRanges& ranges) {
        std::unique_lock<std::shared_mutex> lifetime(db.routed_resolver_lifetime_mutex_);
        Database::MetadataWriteGuard lock(db);
        BucketMetadata snapshot = *db.bucket_metadata_.at(output);
        snapshot.published_key_ranges = ranges;
        auto prior_transition = std::move(db.bottom_transition_);
        const auto* chunks = snapshot.chunks.data();
        const auto* bitmap = snapshot.valid_pages_bitmap.data();
        const auto* sstables = snapshot.sstable_ids.data();
        // The transition must retain the sealed intervals after publication
        // takes ownership of the snapshot's metadata arrays.
        db.PublishCompactionSealLocked(std::move(snapshot), {}, true);
        const auto& published = *db.bucket_metadata_.at(output);
        const bool retained = db.bottom_transition_.active &&
            db.bottom_transition_.new_bucket == output &&
            db.bottom_transition_.ranges == ranges &&
            published.published_key_ranges == ranges &&
            (published.chunks.empty() || published.chunks.data() == chunks) &&
            (published.valid_pages_bitmap.empty() ||
             published.valid_pages_bitmap.data() == bitmap) &&
            (published.sstable_ids.empty() || published.sstable_ids.data() == sstables);
        db.bottom_transition_ = std::move(prior_transition);
        return retained;
    }

    static bool ScanRedirectsEmpty(Database& db) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        return db.bucket_scan_range_redirects_.empty();
    }

    static void SetScanRedirect(Database& db, uint16_t source, uint16_t output) {
        Database::MetadataWriteGuard lock(db);
        db.bucket_scan_range_redirects_[source] = output;
    }

    static bool HasScanRedirect(Database& db, uint16_t source) {
        std::shared_lock<std::shared_mutex> lock(db.bucket_metadata_mutex_);
        return db.bucket_scan_range_redirects_.contains(source);
    }

    static bool PublishGap(Database& db, uint16_t source, uint16_t output,
                           const BucketMetadataRanges& ranges,
                           bool continuation) {
        const auto seq = db.bucket_id_allocator_->GetRunSeqRange(source);
        if (!seq) return false;
        Database::MetadataWriteGuard lock(db);
        BucketMetadata snapshot = *db.bucket_metadata_.at(output);
        if (continuation) {
            // Real unaligned 9000-byte values put key 0 on pages 0..2 and
            // key 2 on pages 4..6. Page 2 also begins key 1: it remains
            // readable as key 0's continuation, but is NOT an entry page of
            // the published first partition.
            const std::vector<uint8_t> first_key(
                ranges.front().first.begin(), ranges.front().first.end());
            const std::vector<uint8_t> last_key(
                ranges.back().first.begin(), ranges.back().first.end());
            if (snapshot.find_candidate_page(first_key) != 0 ||
                snapshot.find_candidate_page(last_key) != 4 ||
                snapshot.num_pages() != 7 || !snapshot.is_page_valid(2)) {
                std::cerr << "unexpected real continuation fixture layout\n";
                return false;
            }
            snapshot.chunks.clear();
            for (uint64_t page : {uint64_t{0}, uint64_t{4}}) {
                ChunkEntry chunk;
                chunk.start_page_index = page;
                chunk.end_page_index = page + 1;
                chunk.readable_end_page_index = page + 3;
                if (!BuildFenceBlob(nullptr, 0, 0, 1, true,
                                    &chunk.compressed_data)) return false;
                snapshot.chunks.push_back(std::move(chunk));
            }
            snapshot.chunk_separators.clear();
            snapshot.chunk_separators.emplace_back(
                ranges.back().first.begin(), ranges.back().first.end());
        } else {
            // The sealed file contains three eight-page chunks. The middle
            // chunk models a partition's open, not-yet-published fence tail;
            // a later partition keeps the run-wide fence limit beyond it.
            // Preserve ALL physical bytes and bitmap bits, exactly as the
            // streaming snapshot does at an intermediate SST seal.
            if (snapshot.chunks.size() != 3 ||
                snapshot.chunks[0].end_page_index != 8 ||
                snapshot.chunks[1].start_page_index != 8 ||
                snapshot.chunks[1].end_page_index != 16 ||
                snapshot.chunks[2].start_page_index != 16 ||
                // An exactly full final record can leave one header-only
                // trailing page in the flush's physical extent.
                snapshot.chunks[2].end_page_index < 24 ||
                snapshot.chunks[2].end_page_index > 25 ||
                snapshot.is_page_valid(24) ||
                !snapshot.is_page_valid(14)) {
                std::cerr << "unexpected real unpublished-tail fixture layout: pages="
                          << snapshot.num_pages() << " chunks=" << snapshot.chunks.size()
                          << " valid14=" << snapshot.is_page_valid(14);
                for (const auto& chunk : snapshot.chunks)
                    std::cerr << " [" << chunk.start_page_index << ','
                              << chunk.end_page_index << ')';
                std::cerr << '\n';
                return false;
            }
            snapshot.chunks.erase(snapshot.chunks.begin() + 1);
            snapshot.chunk_separators.erase(snapshot.chunk_separators.begin());
        }
        snapshot.published_key_ranges = ranges;
        snapshot.pending_compaction_max_seq = seq->second;
        db.PublishCompactionSealLocked(snapshot, {source}, false);
        return true;
    }

    static bool LeasesReleased(Database& db) {
        for (uint16_t bucket : Buckets(db)) {
            if (db.bucket_reader_refs_[bucket].load(std::memory_order_acquire) != 0)
                return false;
        }
        return true;
    }

    static std::shared_ptr<const BucketMetadata> HideOutput(Database& db, uint16_t output) {
        std::unique_lock<std::shared_mutex> lifetime(db.routed_resolver_lifetime_mutex_);
        Database::MetadataWriteGuard lock(db);
        auto snapshot = db.bucket_metadata_.at(output);
        db.RetireBucketMetadataLocked(output);
        return snapshot;
    }

    static void RestoreOutput(Database& db, const BucketMetadata& snapshot) {
        std::unique_lock<std::shared_mutex> lifetime(db.routed_resolver_lifetime_mutex_);
        Database::MetadataWriteGuard lock(db);
        db.PublishBucketMetadataLocked(static_cast<uint16_t>(snapshot.bucket_number), snapshot);
    }

    static void SetRedirect(Database& db, uint16_t source, uint16_t output,
                            const BucketMetadataRanges& ranges) {
        std::unique_lock<std::shared_mutex> lifetime(db.routed_resolver_lifetime_mutex_);
        Database::MetadataWriteGuard lock(db);
        db.bucket_route_range_redirects_[source] =
            Database::BucketRangeRedirect{output, ranges};
    }

    static void PendingSequence(Database& db, uint16_t source, uint16_t output,
                                bool enable) {
        const auto range = db.bucket_id_allocator_->GetRunSeqRange(source);
        if (!range) std::abort();
        {
            std::lock_guard<std::mutex> lock(db.compacting_mutex_);
            if (enable) db.pending_merge_outputs_[output] = {source};
            else db.pending_merge_outputs_.erase(output);
        }
        Database::MetadataWriteGuard lock(db);
        if (enable) db.read_pending_merge_.insert(output);
        else db.read_pending_merge_.erase(output);
        BucketMetadata snapshot = *db.bucket_metadata_.at(output);
        snapshot.pending_compaction_max_seq = enable
            ? std::optional<uint64_t>(range->second) : std::nullopt;
        if (enable && snapshot.record_format == kTypedRecordFormat) {
            // This fixture has one record per run, whose encoded delta is
            // zero. A real compaction preserves its source sequence. Adjust
            // the decode base as well as the legacy run-recency hint.
            const auto& original = *db.bucket_metadata_.at(source);
            snapshot.record_base_seq = original.record_base_seq;
            snapshot.record_max_seq = original.record_max_seq;
        }
        db.PublishBucketMetadataLocked(output, std::move(snapshot));
    }
};

}  // namespace axiom

namespace {

using Key = std::vector<uint8_t>;
using Model = std::map<Key, std::vector<uint8_t>>;

Key EncodeKey(uint64_t value) {
    Key bytes(8);
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return bytes;
}

std::vector<uint8_t> MakeValue(uint64_t key, uint64_t version, size_t len) {
    std::vector<uint8_t> v(len);
    for (size_t i = 0; i < len; ++i)
        v[i] = static_cast<uint8_t>((key * 131 + version * 17 + i) & 0xFF);
    return v;
}

bool Put(axiom::Database& db, Model& model, uint64_t key, uint64_t version,
         size_t value_len) {
    const Key k = EncodeKey(key);
    const auto v = MakeValue(key, version, value_len);
    const std::error_code ec = db.Put(k.data(), k.size(), v.data(), v.size());
    if (ec) {
        std::cerr << "Put failed key=" << key << ": " << ec.message() << '\n';
        return false;
    }
    model[k] = v;
    return true;
}

bool CheckScan(axiom::Database& db, const Model& model, const Key& start,
               size_t limit, const char* label) {
    std::vector<axiom::Database::ScanRecord> got;
    std::error_code ec;
    if (!db.Scan(start.empty() ? nullptr : start.data(), start.size(), limit,
                 got, ec)) {
        std::cerr << label << ": Scan failed: " << ec.message() << '\n';
        return false;
    }
    std::vector<std::pair<Key, std::vector<uint8_t>>> want;
    for (auto it = model.lower_bound(start); it != model.end() && want.size() < limit; ++it)
        want.push_back(*it);
    if (got.size() != want.size()) {
        std::cerr << label << ": count mismatch got=" << got.size()
                  << " want=" << want.size() << " limit=" << limit << '\n';
        return false;
    }
    for (size_t i = 0; i < got.size(); ++i) {
        if (got[i].key != want[i].first) {
            std::cerr << label << ": key mismatch at " << i << '\n';
            return false;
        }
        if (got[i].value != want[i].second) {
            std::cerr << label << ": value mismatch at " << i << " key="
                      << std::hex;
            for (uint8_t b : got[i].key) std::cerr << static_cast<unsigned>(b);
            std::cerr << std::dec << " got_len=" << got[i].value.size()
                      << " want_len=" << want[i].second.size() << '\n';
            return false;
        }
    }
    return true;
}

bool CheckMany(axiom::Database& db, const Model& model, std::mt19937_64& rng,
               uint64_t key_space, const char* label) {
    // Random starts (including absent keys), random limits, plus the edges.
    for (int i = 0; i < 200; ++i) {
        const uint64_t k = rng() % (key_space + 16);
        const size_t limit = 1 + rng() % 120;
        if (!CheckScan(db, model, EncodeKey(k), limit, label)) return false;
    }
    if (!CheckScan(db, model, Key{}, 37, label)) return false;
    if (!CheckScan(db, model, EncodeKey(0), 1, label)) return false;
    if (!CheckScan(db, model, EncodeKey(key_space + 1000), 10, label)) return false;
    if (!CheckScan(db, model, Key{}, model.size() + 5, label)) return false;
    std::vector<axiom::Database::ScanRecord> none;
    std::error_code ec;
    if (!db.Scan(nullptr, 0, 0, none, ec) || ec || !none.empty()) {
        std::cerr << label << ": zero-limit scan misbehaved\n";
        return false;
    }
    return true;
}

axiom::DatabaseConfig Config(const std::string& dir, bool aligned,
                             size_t page_cache_bytes = 0) {
    axiom::DatabaseConfig c;
    c.data_directory = dir;
    c.page_cache_bytes = page_cache_bytes;
    c.disable_wal = true;
    c.size_tiered = true;
    c.fixed_run_size = true;
    c.align_small_records = aligned;
    c.k_l0 = 4;
    c.k_general = 4;
    c.l0_max_generations = 4;
    c.num_memtables = 4;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64;
    c.max_immutable_memtable_sets = 2;
    c.flush_backlog_slowdown_sets = 1;
    c.flush_backlog_stop_sets = 2;
    c.delayed_write_bytes_per_sec = 0;
    c.num_flush_threads = 1;
    c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1;
    c.merge_partitions = 1;
    c.trlmap_bit_space_power = 12;
    c.trlmap_lookahead_bits = 8;
    c.malloc_trim_interval_ms = 0;
    return c;
}

bool CheckScanDescriptor(bool warm_cache) {
    const auto dir = std::filesystem::temp_directory_path() /
        ("axiom-cached-scan-descriptor-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{dir};
    auto config = Config(dir.string(), true, warm_cache ? 4096 : 0);
    axiom::Database db(config);
    Model model;
    for (uint32_t i = 0; i < 128; ++i) {
        if (!Put(db, model, i, 0, 128)) return false;
    }
    db.ForceFlush();
    const bool passed = axiom::ScanCoverageTestPeer::PageAvoidsDescriptorWait(db, warm_cache);
    db.Shutdown();
    return passed;
}

bool CheckCompactedDeletionCoverage() {
    const auto dir = std::filesystem::temp_directory_path() /
        ("axiom-scan-deleted-coverage-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{dir};
    axiom::Database db(Config(dir.string(), true));
    Model model;
    for (uint64_t key = 0; key < 32; ++key)
        if (!Put(db, model, key, 1, 120)) return false;
    db.ForceFlush();
    const auto sources = axiom::ScanCoverageTestPeer::Buckets(db);
    if (sources.size() != 1) return false;
    // Two durable merged intervals, including deletions whose tombstones
    // were collected. The gap and suffix still belong to the source run.
    for (uint64_t key = 0; key < 28; ++key) {
        if ((key >= 16 && key < 24) || key == 8 || key == 24) continue;
        if (!Put(db, model, key, 2, 120)) return false;
    }
    model.erase(EncodeKey(8)); model.erase(EncodeKey(24));
    db.ForceFlush();
    auto all = axiom::ScanCoverageTestPeer::Buckets(db);
    std::vector<uint16_t> added;
    std::set_difference(all.begin(), all.end(), sources.begin(), sources.end(), std::back_inserter(added));
    if (added.size() != 1) return false;
    axiom::BucketMetadataRanges ranges{{EncodeKey(0), EncodeKey(15)}, {EncodeKey(24), EncodeKey(27)}};
    for (int publication = 0; publication < 3; ++publication) {
        if (publication == 2)
            axiom::ScanCoverageTestPeer::PublishSeal(db, sources, added[0], ranges, true);
        else axiom::ScanCoverageTestPeer::Publish(db, sources, added[0], ranges, true, publication == 1);
        for (uint64_t start : {0, 8, 15, 16, 23, 24, 27, 28})
            if (!CheckScan(db, model, EncodeKey(start), 40, "compacted deletion coverage")) return false;
        // An unbounded start cannot use the initial covered-source deferral.
        if (!CheckScan(db, model, {}, 40, "unbounded compacted deletion coverage")) return false;
        for (bool reverse : {false, true}) {
            auto cursor = db.NewIterator();
            if (reverse) cursor->SeekToLast(); else cursor->SeekToFirst();
            std::vector<std::pair<Key, std::vector<uint8_t>>> expected(model.begin(), model.end());
            if (reverse) std::reverse(expected.begin(), expected.end());
            for (const auto& item : expected) {
                if (!cursor->Valid() || cursor->key().compare({item.first.data(), item.first.size()}) ||
                    cursor->value().compare({item.second.data(), item.second.size()})) {
                    std::cerr << "iterator resurrected a compacted deletion\n"; return false;
                }
                if (reverse) cursor->Prev(); else cursor->Next();
            }
            if (cursor->Valid() || !cursor->status().ok()) return false;
        }
    }
    // A partial redirect must not borrow authority from another output range.
    axiom::ScanCoverageTestPeer::Publish(db, sources, added[0], ranges, true);
    axiom::BucketMetadataRanges narrow{{EncodeKey(0), EncodeKey(15)}};
    axiom::ScanCoverageTestPeer::SetRedirect(db, sources[0], added[0], narrow);
    model[EncodeKey(24)] = MakeValue(24, 1, 120);
    if (!CheckScan(db, model, {}, 40, "narrow compaction coverage")) return false;
    db.Shutdown(); return true;
}

bool CheckCoveredSources(bool streaming_seal = false) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
        (std::string(streaming_seal ? "axiom-seal-scan-coverage-"
                                  : "axiom-scan-coverage-") +
         std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{dir};
    auto config = Config(dir.string(), true);
    config.k_l0 = 8;
    config.k_general = 8;
    config.l0_max_generations = 8;
    config.coalesced_l0_flush = false;
    config.fused_l0_promotion = false;
    Model model;
    {
        axiom::Database db(config);
        std::vector<uint16_t> known;
        auto flush_one = [&]() -> uint16_t {
            db.ForceFlush();
            auto now = axiom::ScanCoverageTestPeer::Buckets(db);
            std::vector<uint16_t> added;
            std::set_difference(now.begin(), now.end(), known.begin(), known.end(),
                                std::back_inserter(added));
            known = std::move(now);
            if (added.size() != 1) {
                std::cerr << "coverage fixture expected one new run, got "
                          << added.size() << '\n';
                return UINT16_MAX;
            }
            return added.front();
        };
        for (uint64_t key = 0; key < 32; key += 2)
            if (!Put(db, model, key, 1, 120)) return false;
        const uint16_t source_a = flush_one();
        for (uint64_t key = 0; key < 32; ++key)
            if (!Put(db, model, key, 2, 120)) return false;
        const uint16_t source_b = flush_one();
        // The destination contains two disjoint durable intervals, with a gap
        // and a trailing suffix still present only in the input runs.
        for (uint64_t key = 0; key < 28; ++key) {
            if (key >= 16 && key < 24) continue;
            if (!Put(db, model, key, 2, 120)) return false;
        }
        const uint16_t output = flush_one();
        if (source_a == UINT16_MAX || source_b == UINT16_MAX || output == UINT16_MAX)
            return false;
        const std::vector<uint16_t> sources{source_a, source_b};
        axiom::BucketMetadataRanges ranges;
        ranges.emplace_back(EncodeKey(0), EncodeKey(15));
        ranges.emplace_back(EncodeKey(24), EncodeKey(27));
        const auto publish = [&](const axiom::BucketMetadataRanges& coverage,
                                 bool enabled, bool bottom = false) {
            if (streaming_seal) {
                axiom::ScanCoverageTestPeer::PublishSeal(
                    db, sources, output, coverage, enabled);
            } else {
                axiom::ScanCoverageTestPeer::Publish(
                    db, sources, output, coverage, enabled, bottom);
            }
        };
        const auto set_redirect = [&](uint16_t source, uint16_t destination) {
            if (streaming_seal) {
                axiom::ScanCoverageTestPeer::SetScanRedirect(db, source, destination);
            } else {
                axiom::ScanCoverageTestPeer::SetRedirect(db, source, destination, ranges);
            }
        };
        publish(ranges, false);
        if (!axiom::ScanCoverageTestPeer::PersistOutput(db, output)) return false;

        auto counted = [&](uint64_t start, size_t limit, uint64_t pages,
                           uint64_t waves, const char* label,
                           uint64_t expected_deferred = UINT64_MAX) {
            const auto before = db.GetScanStats();
            if (!CheckScan(db, model, EncodeKey(start), limit, label)) return false;
            const auto after = db.GetScanStats();
            const uint64_t actual_pages = after.pages_read - before.pages_read;
            const uint64_t actual_waves = after.waves - before.waves;
            const uint64_t deferred = after.runs_deferred - before.runs_deferred;
            const uint64_t resumed = after.runs_resumed - before.runs_resumed;
            std::cout << label << " pages=" << actual_pages
                      << " waves=" << actual_waves << " deferred=" << deferred
                      << " resumed=" << resumed << '\n';
            if (actual_pages != pages || actual_waves != waves) {
                std::cerr << label << " expected pages=" << pages
                          << " waves=" << waves << '\n';
                return false;
            }
            if (expected_deferred != UINT64_MAX)
                return deferred == expected_deferred && resumed == 0;
            if ((pages == 1 && (deferred != 2 || resumed != 0)) ||
                (waves == 2 && (deferred != 2 || resumed != 2))) return false;
            return true;
        };
        if (!counted(2, 3, 3, 1, "coverage control")) return false;
        publish(ranges, true);
        if (streaming_seal &&
            !axiom::ScanCoverageTestPeer::CheckMovedBottomSeal(db, output, ranges)) {
            std::cerr << "moved bottom seal lost published coverage\n";
            return false;
        }
        if (streaming_seal && !axiom::ScanCoverageTestPeer::PointRedirectsEmpty(db)) {
            std::cerr << "streaming scan publication changed point redirects\n";
            return false;
        }
        if (!counted(2, 3, 1, 1, "covered sources deferred")) return false;
        if (!counted(15, 1, 1, 1, "inclusive coverage end")) return false;
        if (!counted(15, 2, 3, 2, "boundary sources batched")) return false;
        const auto hidden_output = axiom::ScanCoverageTestPeer::HideOutput(db, output);
        const bool missing_ok = counted(2, 3, 2, 1, "missing output keeps sources");
        const bool retired_output_clean = !streaming_seal ||
            axiom::ScanCoverageTestPeer::ScanRedirectsEmpty(db);
        axiom::ScanCoverageTestPeer::RestoreOutput(db, *hidden_output);
        if (!missing_ok || !retired_output_clean) return false;
        if (streaming_seal) {
            // Restoring/reusing a physical destination must not resurrect a
            // relationship from its previous incarnation.
            if (!counted(2, 3, 3, 1, "retired destination clears coverage", 0))
                return false;
            publish(ranges, true);
            const auto hidden_source =
                axiom::ScanCoverageTestPeer::HideOutput(db, source_a);
            const bool source_clean =
                !axiom::ScanCoverageTestPeer::HasScanRedirect(db, source_a);
            const bool remaining_ok =
                counted(2, 3, 1, 1, "other source keeps coverage", 1);
            axiom::ScanCoverageTestPeer::RestoreOutput(db, *hidden_source);
            if (!source_clean || !remaining_ok ||
                !counted(2, 3, 2, 1, "retired source clears coverage", 1))
                return false;
        }
        for (uint16_t source : sources)
            set_redirect(source, source);
        if (!counted(2, 3, 3, 1, "self redirects keep sources")) return false;
        publish(ranges, true);
        set_redirect(output, source_a);
        if (!counted(2, 3, 3, 1, "chained redirects keep sources")) return false;
        publish(ranges, true);
        for (uint64_t start : {0, 1, 14, 15, 16, 23, 24, 25, 27, 28, 31, 32}) {
            for (size_t limit : {size_t{1}, size_t{2}, size_t{5}, size_t{40}}) {
                if (!CheckScan(db, model, EncodeKey(start), limit, "coverage edges"))
                    return false;
            }
        }
        if (!CheckScan(db, model, Key{}, 40, "empty start")) return false;
        if (!streaming_seal) {
            publish(ranges, true, true);
            if (!counted(2, 3, 1, 1, "bottom source deferred")) return false;
        }

        // A newer independent run, then a newer memtable version, must remain
        // visible: only the explicitly named merge sources may be deferred.
        if (!Put(db, model, 4, 8, 120) || flush_one() == UINT16_MAX ||
            !Put(db, model, 2, 9, 120)) return false;
        if (!CheckScan(db, model, EncodeKey(0), 20, "unrelated newer versions"))
            return false;
        if (streaming_seal) {
            for (const auto& [key, expected] : model) {
                std::vector<uint8_t> got;
                std::error_code error;
                if (!db.Get(key.data(), key.size(), got, error) || error ||
                    got != expected) {
                    std::cerr << "scan-only publication changed point result\n";
                    return false;
                }
            }
            if (!axiom::ScanCoverageTestPeer::PointRedirectsEmpty(db)) return false;
        }

        std::atomic<bool> failed{false};
        std::vector<std::thread> readers;
        for (uint64_t reader = 0; reader < 4; ++reader) {
            readers.emplace_back([&, reader] {
                std::mt19937_64 rng(17 + reader);
                for (size_t scan = 0; scan < 500; ++scan) {
                    if (!CheckScan(db, model, EncodeKey(rng() % 34),
                                   1 + rng() % 40, "replaced coverage snapshot")) {
                        failed.store(true, std::memory_order_relaxed);
                        return;
                    }
                }
            });
        }
        for (size_t replacement = 0; replacement < 500; ++replacement) {
            publish(ranges, replacement % 2 == 0, replacement % 3 == 0);
        }
        for (auto& reader : readers) reader.join();
        if (failed.load() || !axiom::ScanCoverageTestPeer::LeasesReleased(db))
            return false;
        publish({}, false);
        if (!axiom::ScanCoverageTestPeer::PersistOutput(db, output)) return false;
        db.ForceFlush();
        db.Shutdown();
    }
    {
        axiom::Database db(config);
        if (!CheckScan(db, model, Key{}, 40, "coverage fixture reopen")) return false;
        db.Shutdown();
    }
    return true;
}

bool CheckUnpublishedScanPages(bool continuation) {
    const auto dir = std::filesystem::temp_directory_path() /
        (std::string(continuation ? "axiom-scan-gap-continuation-"
                                  : "axiom-scan-gap-") +
         std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{dir};
    auto config = Config(dir.string(), !continuation);
    config.chunk_num_pages = 8;
    config.k_l0 = 8;
    config.k_general = 8;
    config.l0_max_generations = 8;
    config.coalesced_l0_flush = false;
    config.fused_l0_promotion = false;
    axiom::Database db(config);
    Model model;
    const uint64_t key_count = continuation ? 3 : 24;
    std::vector<uint16_t> known;
    const auto write_run = [&]() -> uint16_t {
        const bool output_pass = !known.empty();
        Model unpublished_output;
        for (uint64_t key = 0; key < key_count; ++key)
            // Make the continuation page's unpublished next record visibly
            // different. Its bytes are physically present but cannot replace
            // the authoritative source value outside published coverage.
            if (!Put(db, output_pass ? unpublished_output : model, key,
                     continuation && output_pass && key == 1 ? 99 : 1,
                     // Keep one complete typed record per page in the gap
                     // fixture, including the sequence tag's variable width.
                     continuation ? 9000 :
                         axiom::kChecksummedPagePayload - 11 - axiom::RecordVarint64Size((key << 3) | 1)))
                return UINT16_MAX;
        db.ForceFlush();
        auto now = axiom::ScanCoverageTestPeer::Buckets(db);
        std::vector<uint16_t> added;
        std::set_difference(now.begin(), now.end(), known.begin(), known.end(),
                            std::back_inserter(added));
        known = std::move(now);
        return added.size() == 1 ? added.front() : UINT16_MAX;
    };
    const uint16_t source = write_run();
    const uint16_t output = write_run();
    if (source == UINT16_MAX || output == UINT16_MAX) return false;
    axiom::BucketMetadataRanges ranges;
    ranges.emplace_back(EncodeKey(0), EncodeKey(continuation ? 0 : 7));
    ranges.emplace_back(EncodeKey(continuation ? 2 : 16),
                        EncodeKey(key_count - 1));
    if (!axiom::ScanCoverageTestPeer::PublishGap(
            db, source, output, ranges, continuation)) return false;

    const auto before = db.GetScanStats();
    if (!CheckScan(db, model, EncodeKey(continuation ? 0 : 14), 1,
                   continuation ? "continuation outside entry chunk"
                                : "unpublished valid-page gap")) return false;
    const auto after = db.GetScanStats();
    const uint64_t pages = after.pages_read - before.pages_read;
    const uint64_t decoded = after.pages_decoded - before.pages_decoded;
    const uint64_t waves = after.waves - before.waves;
    const uint64_t deferred = after.runs_deferred - before.runs_deferred;
    // Gap: one source page + predecessor and next published output pages.
    // Before the fix the output walks pages 7,8,...14: nine total reads in
    // eight sequential waves. Continuation: all three output pages are needed
    // for one value, even though only page zero may begin a published record.
    const uint64_t expected_waves = continuation ? 3 : 2;
    if (pages != 3 || decoded != 3 || waves != expected_waves ||
        deferred != (continuation ? 1u : 0u) || after.errors != before.errors) {
        std::cerr << "published-entry extent mismatch: continuation="
                  << continuation << " pages=" << pages << " decoded=" << decoded
                  << " waves=" << waves << " deferred=" << deferred << '\n';
        return false;
    }
    for (uint64_t start = 0; start <= key_count; ++start)
        if (!CheckScan(db, model, EncodeKey(start), key_count + 1,
                       "published-gap full result")) return false;
    if (!axiom::ScanCoverageTestPeer::LeasesReleased(db)) return false;
    db.Shutdown();
    std::cout << "published entry gap passed: continuation=" << continuation
              << " pages=" << pages << " waves=" << waves << '\n';
    return true;
}

bool CheckPendingRecency(uint32_t format) {
    const auto dir = std::filesystem::temp_directory_path() /
        ("axiom-pending-recency-" + std::to_string(format) + "-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{dir};
    auto config = Config(dir.string(), true);
    config.record_format_version = format;
    config.k_l0 = 8;
    config.k_general = 8;
    config.l0_max_generations = 8;
    config.coalesced_l0_flush = false;
    config.fused_l0_promotion = false;
    axiom::Database db(config);
    Model scratch;
    auto write_run = [&](uint64_t version) -> uint16_t {
        const auto before = axiom::ScanCoverageTestPeer::Buckets(db);
        if (!Put(db, scratch, 42, version, 120)) return UINT16_MAX;
        db.ForceFlush();
        const auto after = axiom::ScanCoverageTestPeer::Buckets(db);
        std::vector<uint16_t> added;
        std::set_difference(after.begin(), after.end(), before.begin(), before.end(),
                            std::back_inserter(added));
        return added.size() == 1 ? added.front() : UINT16_MAX;
    };
    const uint16_t source = write_run(1);
    const uint16_t newer = write_run(2);
    // Materialize an old source's compaction image after the independent
    // newer run. The test peer assigns its actual logical source frontier,
    // exactly as a streaming publication does; wall-clock creation is not
    // recency. All data/fences/readers are real flushed disk objects.
    const uint16_t output = write_run(1);
    if (source == UINT16_MAX || newer == UINT16_MAX || output == UINT16_MAX)
        return false;
    axiom::ScanCoverageTestPeer::PendingSequence(db, source, output, true);
    Model expected;
    expected[EncodeKey(42)] = MakeValue(42, 2, 120);
    std::vector<uint8_t> value;
    std::error_code error;
    const auto key = EncodeKey(42);
    const bool got = db.Get(key.data(), key.size(), value, error);
    const bool scanned = CheckScan(db, expected, key, 1, "partial output recency");
    axiom::ScanCoverageTestPeer::PendingSequence(db, source, output, false);
    if (!got || error || value != expected.begin()->second || !scanned) {
        std::cerr << "partial output hid an unrelated newer disk version\n";
        return false;
    }
    db.Shutdown();
    std::cout << "pending compaction recency passed for point and range reads\n";
    return true;
}

bool CheckScanStopsAtLimit() {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("axiom-scan-limit-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code e; std::filesystem::remove_all(path, e); }
    } cleanup{dir};
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    axiom::Database db(Config(dir.string(), true));
    Model model;
    // One record fills the checksummed page payload exactly: key varint (1),
    // key (8), sequence/type tag (1), value varint (2), then the value.
    // Advancing past any emitted
    // record therefore decodes a new page. No cache or concurrent writers.
    for (uint64_t key = 0; key < 16; ++key) {
        if (!Put(db, model, key, 1, axiom::kChecksummedPagePayload - 12)) return false;
    }
    db.ForceFlush();

    // Run in a fresh process so the adaptive initial read size starts from
    // its default. Both limits request one page per wave at this geometry.
    for (size_t limit : {size_t{1}, size_t{3}}) {
        const auto before = db.GetScanStats();
        if (!CheckScan(db, model, EncodeKey(0), limit, "stop-at-limit"))
            return false;
        const auto after = db.GetScanStats();
        const uint64_t pages = after.pages_read - before.pages_read;
        const uint64_t decoded = after.pages_decoded - before.pages_decoded;
        const uint64_t waves = after.waves - before.waves;
        const uint64_t disk_items = after.disk_items - before.disk_items;
        if (disk_items != limit || pages != limit || decoded != limit ||
            waves != limit || after.errors != before.errors) {
            std::cerr << "scan advanced after its limit: limit=" << limit
                      << " disk_items=" << disk_items << " pages=" << pages
                      << " decoded=" << decoded << " waves=" << waves << '\n';
            return false;
        }
        std::cout << "scan stopped at limit=" << limit << " pages=" << pages
                  << " decoded=" << decoded << " waves=" << waves << '\n';
    }

    // Train both iterators on a short walk before introducing a later error.
    // Their next seeks may speculate, but already verified records must remain
    // readable and the error must surface at the actual failing boundary.
    auto forward = db.NewIterator();
    auto reverse = db.NewIterator();
    const Key first = EncodeKey(0), fourth = EncodeKey(3), third = EncodeKey(2);
    forward->Seek(axiom::Slice(first.data(), first.size()));
    for (size_t i = 0; i < 3 && forward->Valid(); ++i) forward->Next();
    reverse->SeekForPrev(axiom::Slice(fourth.data(), fourth.size()));
    for (size_t i = 0; i < 2 && reverse->Valid(); ++i) reverse->Prev();
    if (!forward->Valid() || !reverse->Valid() ||
        !forward->status().ok() || !reverse->status().ok()) return false;

    // Corrupt ONLY the second page of this test's private SST. A one-record
    // result is already complete on page zero and must still succeed; asking
    // for two records must continue to surface the decoder error. This also
    // guards against merely hiding errors instead of eliminating the read.
    std::filesystem::path sstable;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() != ".sst") continue;
        if (!sstable.empty()) {
            std::cerr << "scan-limit fixture unexpectedly has multiple SSTs\n";
            return false;
        }
        sstable = entry.path();
    }
    if (sstable.empty()) return false;
    const int fd = ::open(sstable.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const uint8_t invalid_header[2] = {0, 0};
    const bool corrupted =
        ::pwrite(fd, invalid_header, sizeof(invalid_header), 4096) ==
            static_cast<ssize_t>(sizeof(invalid_header)) &&
        ::fsync(fd) == 0;
    const int close_result = ::close(fd);
    if (!corrupted || close_result != 0) return false;
    const auto at = [](const axiom::Iterator& cursor, const Key& key) {
        return cursor.Valid() && cursor.status().ok() &&
            cursor.key().compare(axiom::Slice(key.data(), key.size())) == 0;
    };
    forward->Seek(axiom::Slice(first.data(), first.size()));
    if (!at(*forward, first)) {
        std::cerr << "lookahead error invalidated a valid seek prefix\n";
        return false;
    }
    forward->Next();
    if (forward->Valid() || !forward->status().IsCorruption()) {
        std::cerr << "iterator hid the deferred forward error\n";
        return false;
    }
    forward->Seek(axiom::Slice(third.data(), third.size()));
    if (!at(*forward, third)) {
        std::cerr << "fresh seek retained an unrelated deferred error\n";
        return false;
    }
    reverse->SeekForPrev(axiom::Slice(fourth.data(), fourth.size()));
    if (!at(*reverse, fourth)) return false;
    reverse->Prev();
    if (!at(*reverse, third)) return false;
    reverse->Prev();
    if (reverse->Valid() || !reverse->status().IsCorruption()) {
        std::cerr << "iterator hid the deferred reverse error\n";
        return false;
    }
    if (!CheckScan(db, model, EncodeKey(0), 1, "unneeded-corrupt-page"))
        return false;
    std::vector<axiom::Database::ScanRecord> got;
    const Key start = EncodeKey(0);
    if (db.Scan(start.data(), start.size(), 2, got, ec) ||
        ec != std::errc::illegal_byte_sequence) {
        std::cerr << "scan failed to report corruption inside its limit\n";
        return false;
    }
    db.Shutdown();
    return true;
}

bool RunCase(bool aligned, size_t value_len, uint64_t key_space,
             const char* label, size_t page_cache_bytes = 0,
             bool check_scan_feedback = false) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("axiom-scan-" + std::string(label) + "-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code e; std::filesystem::remove_all(path, e); }
    } cleanup{dir};
    std::error_code rm;
    std::filesystem::remove_all(dir, rm);

    std::mt19937_64 rng(0x5eed + key_space);
    Model model;
    const auto config = Config(dir.string(), aligned, page_cache_bytes);
    {
        axiom::Database db(config);
        // Phase A: memtable only, inserted in shuffled order with overwrites.
        std::vector<uint64_t> keys(key_space);
        for (uint64_t i = 0; i < key_space; ++i) keys[i] = i;
        std::shuffle(keys.begin(), keys.end(), rng);
        for (uint64_t k : keys) if (!Put(db, model, k, 1, value_len)) return false;
        for (int i = 0; i < 64; ++i) {
            const uint64_t k = rng() % key_space;
            if (!Put(db, model, k, 2 + i, value_len)) return false;
        }
        if (!CheckMany(db, model, rng, key_space, "memtable")) return false;

        // Phase B: force everything to disk, then scan runs only.
        db.ForceFlush();
        if (!CheckMany(db, model, rng, key_space, "flushed")) return false;

        // Phase C: newer versions in memory over older versions on disk, plus
        // fresh keys past the old maximum, plus enough volume for more flushes
        // and a merge (k_l0 = 4 with 256 KiB shards).
        for (uint64_t round = 0; round < 6; ++round) {
            for (int i = 0; i < 400; ++i) {
                const uint64_t k = rng() % (key_space + 64);
                if (!Put(db, model, k, 100 + round, value_len)) return false;
            }
            if (!CheckMany(db, model, rng, key_space, "mixed")) return false;
            if (round % 2 == 1) db.ForceFlush();
        }
        db.ForceFlush();
        if (!CheckMany(db, model, rng, key_space, "settled")) return false;
        db.Shutdown();
    }
    {
        axiom::Database db(config);
        auto& scheduler = axiom::IoScheduler::Instance();
        const auto before = scheduler.GetStats();
        // Real disk scans must feed latency mode without opting into the
        // legacy admission path. Hold the ENTIRE background budget throughout
        // the scans: a foreground admission regression times this test out.
        const size_t held_bytes = before.bg_cap_units * 4096;
        const auto held = check_scan_feedback
            ? scheduler.Acquire(axiom::IoAccount::kCompactWrite, held_bytes)
            : axiom::IoScheduler::Ticket{};
        const bool scanned = CheckMany(db, model, rng, key_space, "reopened");
        scheduler.Complete(held, 1, held_bytes);
        if (!scanned) return false;
        if (check_scan_feedback) {
            const auto after = scheduler.GetStats();
            const auto& a = after.classes[axiom::IoAccount::kScanRead];
            const auto& b = before.classes[axiom::IoAccount::kScanRead];
            if (after.mode != axiom::IoScheduler::Mode::kLatency ||
                a.grants <= b.grants || a.service_ns <= b.service_ns ||
                a.queue_ns != 0 || after.ticks <= before.ticks ||
                after.bg_inflight_units != 0) {
                std::cerr << "real scans did not provide nonblocking feedback: grants="
                          << a.grants - b.grants << " queue_ns=" << a.queue_ns
                          << " ticks=" << after.ticks - before.ticks << '\n';
                return false;
            }
            std::cout << "real scan feedback: grants=" << a.grants - b.grants
                      << " queue_ns=" << a.queue_ns
                      << " ticks=" << after.ticks - before.ticks << '\n';
        }
        const auto stats = db.GetScanStats();
        if (stats.scans == 0 || stats.items == 0 || stats.pages_read == 0) {
            std::cerr << label << ": scan stats did not count\n";
            return false;
        }
        if (page_cache_bytes > 0) {
            // Include immediate point repeats: a one-page cache can correctly
            // get zero hits from this fixture's long/random scans, which evict
            // their own starting pages. Check real Get copies and visibility
            // as well as the exact scan model above, without requiring a tiny
            // cache to retain a multi-page scan working set.
            size_t checked = 0;
            for (const auto& [key, expected] : model) {
                for (int repeat = 0; repeat < 2; ++repeat) {
                    std::vector<uint8_t> got;
                    std::error_code error;
                    if (!db.Get(key.data(), key.size(), got, error) || error ||
                        got != expected) {
                        std::cerr << label << ": cached point repeat mismatch\n";
                        return false;
                    }
                }
                if (++checked == 64) break;
            }
            const auto pc = db.GetPageCacheStats();
            if (pc.budget_bytes != page_cache_bytes || pc.slots == 0 ||
                pc.slots * 4096 > page_cache_bytes || pc.resident > pc.slots) {
                std::cerr << label << ": page cache budget/slot bound violated\n";
                return false;
            }
            if (pc.hits == 0 || pc.inserts == 0) {
                std::cerr << label << ": page cache never hit (hits=" << pc.hits
                          << " inserts=" << pc.inserts << ")\n";
                return false;
            }
            std::cout << label << ": page cache hits=" << pc.hits << " misses=" << pc.misses
                      << " inserts=" << pc.inserts << " evictions=" << pc.evictions
                      << " drops=" << pc.drops << "\n";
        }
        db.Shutdown();
    }
    std::cout << label << " passed\n";
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    ::setenv("AXIOM_WAL_DIRECT", "0", 1);
    ::setenv("AXIOM_WAL_SFR", "0", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    if (argc == 2 && std::string(argv[1]) == "--check-cached-scan-descriptor")
        return CheckScanDescriptor(false) && CheckScanDescriptor(true) ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--check-small-cache") {
        // Exercise real cache-backed reads through flush/merge/reopen with
        // tiny budgets, including values spanning multiple physical pages.
        if (!RunCase(true, 120, 6000, "cache-64k-aligned", 64u << 10)) return 1;
        if (!RunCase(false, 700, 3000, "cache-64k-unaligned", 64u << 10)) return 1;
        if (!RunCase(false, 9000, 400, "cache-64k-spanning", 64u << 10)) return 1;
        if (!RunCase(true, 120, 6000, "cache-4k-aligned", 4u << 10)) return 1;
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--check-pending-recency")
        return CheckPendingRecency(axiom::kLegacyRecordFormat) &&
               CheckPendingRecency(axiom::kTypedRecordFormat) ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--check-scan-coverage") {
        ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
        return CheckCoveredSources() ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--check-compacted-deletion-coverage")
        return CheckCompactedDeletionCoverage() ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--check-seal-scan-coverage") {
        ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
        return CheckCoveredSources(true) ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--check-scan-unpublished-gap") {
        ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
        return CheckUnpublishedScanPages(false) ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--check-scan-gap-continuation") {
        ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
        return CheckUnpublishedScanPages(true) ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--check-scan-limit") {
        ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
        return CheckScanStopsAtLimit() ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--check-scan-feedback") {
        ::setenv("AXIOM_IO_SCHED_MODE", "latency", 1);
        ::unsetenv("AXIOM_SCAN_IO_SCHED");
        return RunCase(true, 120, 6000, "scan-feedback", 0, true) ? 0 : 1;
    }
    // Aligned pages (the production shape): records never straddle.
    if (!RunCase(true, 120, 6000, "aligned-120b")) return 1;
    // Unaligned pages with records that straddle page boundaries.
    if (!RunCase(false, 700, 3000, "unaligned-700b")) return 1;
    // Oversized values spanning several pages in both layouts.
    if (!RunCase(true, 9000, 400, "aligned-9000b")) return 1;
    if (!RunCase(false, 9000, 400, "unaligned-9000b")) return 1;
    // Page cache on (16 MiB): every phase re-checks the model after flushes,
    // compactions and a reopen, so a stale hit (a page served for a retired or
    // republished run) would surface as a scan mismatch.
    if (!RunCase(true, 120, 6000, "cache-aligned-120b", 16u << 20)) return 1;
    if (!RunCase(false, 700, 3000, "cache-unaligned-700b", 16u << 20)) return 1;
    if (!RunCase(false, 9000, 400, "cache-unaligned-9000b", 16u << 20)) return 1;
    std::cout << "database range scan passed\n";
    return 0;
}
