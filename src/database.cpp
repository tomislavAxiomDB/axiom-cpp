#include <sys/statvfs.h>
#include "storage_io.h"
#include <sys/resource.h>
#include <time.h>
#include <malloc.h>   // malloc_trim (periodic allocator trim; see DatabaseConfig)
#include <cmath>
#include <pthread.h>
#include "database.h"
#include "merge_operator_registry.h"
#include "compaction_filter_registry.h"
#include "column_family_registry.h"
#include "version_group_seek.h"
#include "file_number_allocator.h"
#include "optional_compaction_io.h"
#include "phase_trace.h"
#include "wal_write_pipeline.h"
#include "wal_frame.h"
#include "write_pace_sleep.h"
#include "flush_sort_executor.h"
#include "flush_workspace.h"
#include "compaction_executor.h"
#include "merge_pace.h"
#include "compaction_route_pipeline.h"
#include "io_account.h"
#include "uring_read.h"   // per-thread io_uring for foreground page reads
#include "compaction.h"
#include "sorted_run_reader.h"
#include "compaction_cohort_order.h"
#include "preterminal_fold_policy.h"
#include "rolling_fold_policy.h"
#include "debug_flight_recorder.h"
#include "varint.h"
#include "vma_name.h"
#include <zstd.h>
#include <filesystem>
#include <system_error>
#include <thread>
#include <chrono>
#include <charconv>
#include <iostream>
#include <iomanip>
#include <fstream>
#include <sstream>
#include <string_view>
#include <algorithm>
#include <array>
#include <set>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <limits>
#include <stdexcept>
#include "absl/container/inlined_vector.h"

namespace axiom {

namespace {

DebugFlightRecorder g_database_flight(192);

DatabaseConfig ResolveOptionalCompactionMode(DatabaseConfig config) {
    // Validate before the storage mount or filesystem can be modified.
    (void)OptionalCompactionModeName(config.optional_compaction_mode);
    if (const char* value = std::getenv("AXIOM_OPTIONAL_COMPACTION_MODE"))
        config.optional_compaction_mode = ParseOptionalCompactionMode(value);
    return config;
}

void RecordDatabaseEvent(DebugFlightKind kind,
                         std::initializer_list<uint64_t> fields = {}) {
    static const bool enabled = [] {
        const char* value = std::getenv("AXIOM_READ_FAILURE_FLIGHT");
        return value != nullptr && value[0] == '1';
    }();
    if (!enabled) return;
    g_database_flight.Record(kind, fields);
}

// Bits needed to store local values 0..range_size-1.
uint8_t BitsForRange(uint32_t range_size) {
    uint8_t bits = 1;
    while ((1u << bits) < range_size) ++bits;
    return bits;
}

// Whether a published output image can answer the key. A partial image lists
// the key intervals it covers, one [first, last] per live partition, ascending
// and disjoint (its single fence index concatenates the partitions in key
// order); a complete image lists none.
bool PublishedRangesCover(const BucketMetadataRanges& ranges, const uint8_t* key, size_t key_len) {
    if (ranges.empty()) return true;
    size_t lo = 0, hi = ranges.size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const auto& first = ranges[mid].first;
        if (std::lexicographical_compare(key, key + key_len, first.begin(), first.end())) hi = mid;
        else lo = mid + 1;
    }
    if (lo == 0) return false;
    const auto& last = ranges[lo - 1].second;
    return !std::lexicographical_compare(last.begin(), last.end(), key, key + key_len);
}

#if AXIOM_MERGE_LOCALIZE_VERIFY
thread_local bool tl_legacy_pending_resolution = false;
#endif

}  // namespace

// Recording failure never takes queue/admission locks or throws out of a ring
// consumer. Already-reserved cells still need their reclamation boundary.
bool Database::RecordWalFailure(const std::error_code& error, const char* operation) {
    if (!error) return false;
    RememberWalError(error.value());
    LogDiagnostic(LogLevel::Error, "wal", [&](std::ostream& log) {
        log << "[wal] " << operation << " failed: " << error.message() << '\n';
    });
    return true;
}

// Marker files are the live-run commit records. Authoritative TRL routing is
// safe after restart only if every SST belonging to every committed run has a
// durable witness sidecar; otherwise reads retain the conservative recency
// scan. Replay separately validates the sidecar contents.
bool Database::LiveSstsHaveTrlCoverage(const std::string& data_directory,
                                     const std::vector<std::string>& live_buckets) {
    if (live_buckets.empty()) return true;
    bool complete = true;
    for (const std::string& bucket : live_buckets) {
        BucketMetadata metadata;
        const std::error_code load_error =
            metadata.load_from_disk(data_directory, bucket);
        if (load_error ||
            (metadata.sstable_ids.empty() && !metadata.range_tombstones)) {
            complete = false;
            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                log << "[trl-replay] cannot validate committed SST coverage for "
                          << bucket << ": "
                          << (load_error ? load_error.message() : "empty run") << std::endl;
            });
            continue;
        }
        for (size_t index = 0; index < metadata.sstable_ids.size(); ++index) {
            const std::filesystem::path sst = metadata.get_sstable_path(
                index * BucketMetadata::PAGES_PER_SSTABLE, data_directory);
            std::filesystem::path trl = sst;
            trl.replace_extension(".trl");
            std::error_code ec;
            if (!axiom::storage::fs::is_regular_file(trl, ec) || ec) {
                complete = false;
                LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                    log << "[trl-replay] committed SST lacks durable witness: "
                              << sst.string() << std::endl;
                });
            }
        }
    }
    return complete;
}

Database::Database(const DatabaseConfig& config)
    : config_(ResolveOptionalCompactionMode(config)),
      storage_mount_(std::make_shared<storage::Mount>(config_.data_directory, config_.storage)),
      active_memtable_set_(nullptr),
      shutdown_flag_(false),
      in_flight_flushes_(0),
      next_sequence_number_(0),
      next_wal_id_(0) {
    if (!config_.logger && !CreateStderrLogger(LogLevel::Info, &config_.logger).ok())
        logger_failures_.fetch_add(1, std::memory_order_relaxed);
    shutdown_io_.SetDiagnostics(DiagnosticContext(config_.logger.get(), &logger_failures_));
    shutdown_io_.SetAbortOnInvariantViolation(config_.abort_on_invariant_violation);
    storage_mount_->SetLogger(config_.logger);
    DiagnosticScope constructor_diagnostics(shutdown_io_.diagnostics());
    scan_fold_policy_ = ScanFoldPolicy(config_.optional_compaction_mode);
    shutdown_io_.SetMaxTransferBytes(storage_mount_->max_transfer_bytes());
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[io-pressure-device] max_transfer_bytes=" << storage_mount_->max_transfer_bytes() << '\n';
    });
    // The pressure scheduler reads this database's pipeline fullness live.
    IoScheduler::Instance().RegisterPressurePipeline(
        pressure_pipeline_, &immutable_memtable_sets_,
        config_.flush_backlog_stop_sets != 0 ? config_.flush_backlog_stop_sets
                                             : config_.max_immutable_memtable_sets,
        &tier_runs_pct_);
    // A throwing constructor never runs ~Database. Stop borrowing these
    // counters before member unwinding releases them on any startup failure.
    struct PressureRegistrationGuard {
        IoScheduler::PressurePipeline* pipeline;
        ~PressureRegistrationGuard() {
            if (pipeline) IoScheduler::Instance().UnregisterPressurePipeline(*pipeline);
        }
    } pressure_registration{&pressure_pipeline_};
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[config] optional_compaction_mode=" << OptionalCompactionModeName(config_.optional_compaction_mode) << '\n';
    });
    // Create data directory if it doesn't exist
    std::error_code ec;
    if (config_.column_family_key_space && !config_.create_if_missing &&
        !storage::fs::is_directory(config_.data_directory, ec))
        throw std::system_error(ec ? ec : std::make_error_code(std::errc::no_such_file_or_directory),
                                "open public database directory");
    ec.clear();
    axiom::storage::fs::create_directories(config_.data_directory, ec);
    if (ec) throw std::system_error(ec, "create database logical directory");
    if (storage::fs::exists(config_.data_directory + "/CHECKPOINT.pending", ec))
        throw std::system_error(std::make_error_code(std::errc::operation_in_progress), "checkpoint is not committed");
    if (ec) throw std::system_error(ec, "inspect checkpoint state");
    // Replay is deferred. Only a durable forced-flush proof can classify
    // surviving records as already published; validate before any cleanup.
    // This also applies to a WAL-off open of a previously WAL-backed DB.
    wal_flush_coverage_ = std::make_unique<WalFlushCoverage>(config_.data_directory);
    std::vector<std::string> replay_wals;
    WalFlushCoverage::TailRepair wal_tail_repair;
    const auto covered_wals = wal_flush_coverage_->ValidateRetainedLogs(
        config_.wal_max_bytes_threshold, &replay_wals, MaximumWalPayload(), &wal_tail_repair);
    wal_covered_before_.store(wal_flush_coverage_->recovered_before(), std::memory_order_relaxed);
    wal_replaying_.store(!replay_wals.empty(), std::memory_order_relaxed);
    if (config_.column_family_key_space) {
        ColumnFamilyRegistry registry(config_.data_directory);
        const auto default_ttl = config_.ttl_seconds.find("default");
        auto status = registry.Open(config_.create_if_missing, config_.error_if_exists,
            default_ttl == config_.ttl_seconds.end() ? 0 : default_ttl->second);
        if (status.ok()) for (const auto& [name, duration] : config_.ttl_seconds) {
            const auto family = std::find_if(registry.entries.begin(), registry.entries.end(),
                [&](const auto& entry) { return entry.name == name && entry.state != ColumnFamilyRegistry::State::kDropped; });
            if (duration > UINT64_MAX / 1000000u || family == registry.entries.end() || family->ttl_seconds != duration) {
                status = Status::InvalidArgument("TTL names an unknown family or changes its persisted duration: " + name);
                break;
            }
        }
        bool hooks_changed = false;
        if (status.ok() && config_.merge_operators) status = config_.merge_operators->Initialize(registry, &hooks_changed);
        if (status.ok() && config_.compaction_filters) status = config_.compaction_filters->Initialize(registry, &hooks_changed);
        if (status.ok() && hooks_changed) status = registry.Persist();
        if (!status.ok()) throw std::system_error(std::make_error_code(status.IsCorruption()
            ? std::errc::illegal_byte_sequence : status.IsNotFound()
            ? std::errc::no_such_file_or_directory : status.IsInvalidArgument()
            ? std::errc::invalid_argument : std::errc::io_error), status.ToString());
    } else if (storage::fs::exists(config_.data_directory + "/CFREGISTRY", ec)) {
        throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                "column-family key space requires axiom::DB");
    }
    if (ec) throw std::system_error(ec, "inspect database key space");
    uint64_t recovered_file_minimum = 1;
    // Check names before allocator/TRL recovery can remove orphan outputs.
    // A missing or stale durable counter must not silently reuse their IDs.
    for (const auto& entry : storage::fs::directory_iterator(config_.data_directory, ec)) {
        const auto number = ParsePhysicalFileNumber(entry.path().filename().string());
        if (!number) continue;
        if (*number == UINT64_MAX)
            throw std::system_error(std::make_error_code(std::errc::illegal_byte_sequence),
                                    "invalid physical file identity");
        recovered_file_minimum = std::max(recovered_file_minimum, *number + 1);
    }
    if (ec) throw std::system_error(ec, "scan physical file identities");
    file_numbers_ = std::make_unique<FileNumberAllocator>(
        config_.data_directory, recovered_file_minimum);
    if (config_.storage.backend != storage::Backend::Directory) {
        const auto pool = storage_mount_->stats();
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[storage] backend="
                  << (config_.storage.backend == storage::Backend::RawDevice ? "raw" : "file")
                  << " path=" << config_.storage.path
                  << " direct=1 capacity=" << pool.capacity_bytes
                  << " usable=" << pool.usable_bytes
                  << " allocated=" << pool.allocated_bytes << '\n';
        });
    }

    // Descriptor budget. Every live SST is a file the fd cache may hold open
    // and every scanning thread pins one file per visible run; at 1B records
    // (~2,350 SSTs, 96 threads) the inherited soft limit of 1,024 failed every
    // scan and the WAL sync worker with EMFILE (2026-09-04). Raise the soft
    // limit to the hard limit once, here, so a database's correctness does not
    // depend on the launching shell's ulimit. Logged so a run records what it
    // actually had.
    {
        struct rlimit nofile{};
        if (::getrlimit(RLIMIT_NOFILE, &nofile) == 0) {
            const rlim_t before = nofile.rlim_cur;
            if (nofile.rlim_cur != RLIM_INFINITY &&
                (nofile.rlim_max == RLIM_INFINITY || nofile.rlim_cur < nofile.rlim_max)) {
                nofile.rlim_cur = nofile.rlim_max;
                if (::setrlimit(RLIMIT_NOFILE, &nofile) != 0) nofile.rlim_cur = before;
            }
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[config] nofile soft=" << before
                      << " -> " << nofile.rlim_cur
                      << " hard=" << nofile.rlim_max
                      << " fd_cache_capacity=unbounded"
                      << '\n';
            });
        }
    }
    NoteWriteActivity();
    if (config_.fold_idle_ms > 0) {
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[config] fold_idle_ms=" << config_.fold_idle_ms
                  << " fold_min_runs=" << config_.fold_min_runs
                  << " scan_fold_demand=foreground_bytes idle_delay_scope=l0_close" << '\n';
        });
    }
    if (config_.page_cache_share_pipeline && !config_.memtable_pipeline_budget_bytes)
        throw std::invalid_argument("page_cache_share_pipeline requires a memtable pipeline budget");
    if (config_.page_cache_idle_tail_policy != PipelineCachePolicy::IdleTailPolicy::kDrain &&
        config_.page_cache_idle_tail_policy != PipelineCachePolicy::IdleTailPolicy::kRetainBounded)
        throw std::invalid_argument("invalid page_cache_idle_tail_policy");
    if (!config_.page_cache_share_pipeline &&
        config_.page_cache_idle_tail_policy != PipelineCachePolicy::IdleTailPolicy::kDrain)
        throw std::invalid_argument("idle-tail retention requires page_cache_share_pipeline");
    if (config_.page_cache_bytes > 0 || config_.page_cache_share_pipeline) {
        page_cache_ = std::make_shared<SharedPageCache>(config_.page_cache_bytes);
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[config] page_cache_bytes=" << config_.page_cache_bytes
                  << " slots=" << page_cache_->GetStats().slots
                  << " enabled=" << (page_cache_->enabled() ? 1 : 0) << '\n';
        });
        if (!page_cache_->enabled() && !config_.page_cache_share_pipeline) page_cache_.reset();
    }

    // Resolve num_memtables == 0 (AUTO) FIRST: it is the memtable shard count, and every
    // use below -- the slab retention cap, the memtable pool cap, AdaptiveSetBytes(), and
    // every MemtableSet construction -- divides or multiplies by it. Resolving into
    // config_ means there is exactly one place that can be 0, and it is here.
    // shards >= concurrent writers is the rule; see database.h for the measurements.
    const unsigned detected_hw = std::thread::hardware_concurrency();
    if (config_.num_memtables == 0) {
        config_.num_memtables = std::clamp<size_t>(
            detected_hw ? detected_hw : 4, 2, 16);
    }
    const size_t useful_writer_limit = std::max<size_t>(
        detected_hw ? detected_hw : 4, 1);
    memtable_shard_limit_ = config_.adaptive_memtable_shards
        ? std::max(config_.num_memtables, useful_writer_limit)
        : config_.num_memtables;
    memtable_shard_policy_ = std::make_unique<MemtableShardPolicy>(
        memtable_shard_limit_, config_.adaptive_memtable_shards);
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[memtable-shards] mode="
              << (config_.adaptive_memtable_shards ? "adaptive" : "fixed")
              << " initial=" << config_.num_memtables
              << " maximum=" << memtable_shard_limit_
              << " shrink_confirmations=2" << std::endl;
    });
    if (config_.memtable_pipeline_budget_bytes != 0) {
        const size_t generations =
            std::max<size_t>(1, config_.max_immutable_memtable_sets) + 1;
        const long page_value = ::sysconf(_SC_PAGESIZE);
        const size_t page_bytes =
            page_value > 0 ? static_cast<size_t>(page_value) : size_t{4096};
        if (memtable_shard_limit_ >
            std::numeric_limits<size_t>::max() / page_bytes) {
            throw std::invalid_argument("memtable shard count overflows byte alignment");
        }
        const size_t set_alignment = memtable_shard_limit_ * page_bytes;
        if (config_.resident_pipeline_budget_bytes != 0 &&
            config_.resident_pipeline_budget_bytes <
                config_.memtable_pipeline_budget_bytes) {
            throw std::invalid_argument(
                "resident_pipeline_budget_bytes is below the memtable budget");
        }
        const size_t resident_pipeline_budget_bytes =
            config_.resident_pipeline_budget_bytes == 0
                ? config_.memtable_pipeline_budget_bytes
                : config_.resident_pipeline_budget_bytes;
        memtable_budget_ = std::make_unique<MemtableBudgetController>(
            config_.memtable_pipeline_budget_bytes,
            config_.memtable_pipeline_budget_bytes / generations,
            set_alignment, resident_pipeline_budget_bytes);
        const auto budget = memtable_budget_->GetSnapshot();
        memtable_min_resident_bytes_per_shard_ =
            (budget.minimum_set_bytes -
             AdditionalFlushWorkspaceBytes(budget.minimum_set_bytes)) /
            memtable_shard_limit_;
        const size_t minimum_logical_bytes_per_shard = std::min(
            config_.max_memtable_size,
            budget.minimum_set_bytes / memtable_shard_limit_);
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[memtable-budget] mode=dynamic-reservations"
                  << " configured_bytes="
                  << config_.memtable_pipeline_budget_bytes
                  << " usable_bytes=" << budget.memtable_limit_bytes
                  << " resident_pipeline_budget_bytes="
                  << budget.total_bytes
                  << " compaction_workspace_budget_bytes="
                  << budget.total_bytes - budget.memtable_limit_bytes
                  << " minimum_set_bytes=" << budget.minimum_set_bytes
                  << " preferred_set_bytes="
                  << config_.num_memtables * config_.max_memtable_size
                  << " shard_alignment_bytes=" << set_alignment << std::endl;
        });
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[flush-workspace] source=set-reservation fraction=1/1024"
                     " legacy_bytes=" << kLegacyFlushWorkspaceBytes
                  << " minimum_set_reserved_bytes="
                  << AdditionalFlushWorkspaceBytes(budget.minimum_set_bytes)
                  << std::endl;
        });
        memtable_empty_entry_fixed_bytes_ =
            Memtable::MinimumResidentBytesForEntry(
                minimum_logical_bytes_per_shard,
                config_.memtable_expected_entry_bytes, 0, 0,
                /*bounded_extent=*/true);
        if (memtable_empty_entry_fixed_bytes_ >
            memtable_min_resident_bytes_per_shard_) {
            throw std::invalid_argument(
                "minimum dynamic memtable reservation cannot admit one entry; "
                "raise memtable_pipeline_budget_bytes, reduce memtable_shards, "
                "or increase memtable_expected_entry_bytes");
        }
        constexpr size_t standard_slab = 1u << 20;
        const size_t standard_arena =
            Memtable::ArenaAllocationBytesForEntry(
                standard_slab, 0, /*bounded_extent=*/true);
        memtable_standard_entry_fits_ =
            standard_arena <= memtable_min_resident_bytes_per_shard_ &&
            memtable_empty_entry_fixed_bytes_ <=
                memtable_min_resident_bytes_per_shard_ - standard_arena;
    }

    if (config_.page_cache_share_pipeline) {
        page_cache_->EnableBorrowing(*memtable_budget_);
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[config] page_cache_share_pipeline=1 floor_bytes="
                  << config_.page_cache_bytes
                  << " elastic_slab_bytes=" << ElasticPageCache::kSlabBytes
                  << " elastic_control_bytes=" << sizeof(ElasticPageCache)
                  << " idle_tail_policy="
                  << (config_.page_cache_idle_tail_policy ==
                          PipelineCachePolicy::IdleTailPolicy::kRetainBounded
                          ? "retain-bounded" : "drain")
                  << " sample_ms=250 growth_confirmations=4" << std::endl;
        });
    }

    // CLAMP FLUSH PARALLELISM TO TIER 0'S ID SPACE. Tier 0 owns exactly k_l0 bucket ids
    // (see database.h: K_t is the id space, the merge trigger and the cap, one number),
    // and every flush in flight holds one of them. More flush threads than ids is
    // therefore unsatisfiable, not merely wasteful: the surplus workers can only sit in
    // the allocator's wait loop. Measured symptom before the ranges were tightened -- 20
    // flushers against 8 usable ids -- was individual flushes stalling 10-50s for an id,
    // continuously, with neither CPU (6.8 of 8) nor device (68%) saturated, because the
    // pipeline was starved of the token it needs to do any work at all.
    // Resolved here, alongside the other AUTO resolutions, so there is exactly one place
    // this can be wrong.
    if (config_.size_tiered && config_.k_l0 > 0 &&
        config_.num_flush_threads > config_.k_l0) {
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[config] num_flush_threads " << config_.num_flush_threads
                  << " exceeds tier-0 id space k_l0=" << config_.k_l0
                  << "; clamping (a flush without an id cannot proceed)" << std::endl;
        });
        config_.num_flush_threads = config_.k_l0;
    }

    if (config_.num_flush_sort_threads == 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        const size_t derived = std::max<size_t>(1, (hw ? hw : 4) / 4);
        config_.num_flush_sort_threads = std::min(
            memtable_shard_limit_, std::min<size_t>(derived, 8));
    } else if (config_.num_flush_sort_threads > memtable_shard_limit_) {
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[config] num_flush_sort_threads "
                  << config_.num_flush_sort_threads
                  << " exceeds maximum memtable shard count "
                  << memtable_shard_limit_
                  << "; clamping (each shard supplies at most one sort)" << std::endl;
        });
        config_.num_flush_sort_threads = memtable_shard_limit_;
    }

    // Construct the pool before any other background thread exists. If thread
    // creation itself fails, normal member unwinding remains safe and cannot
    // encounter a joinable std::thread.
    flush_sort_executor_ =
        std::make_unique<FlushSortExecutor>(config_.num_flush_sort_threads);
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[flush-sort] threads=" << config_.num_flush_sort_threads << std::endl;
    });

    // Slab recycling retention = one memtable-set budget: steady-state slab
    // turnover is syscall-free while idle residency never exceeds what one
    // live set would hold anyway.
    const bool hard_memtable_budget =
        config_.memtable_pipeline_budget_bytes != 0;
    memtable_recyclers_->slabs.SetRetentionCap(
        hard_memtable_budget
            ? 0
            : config_.num_memtables * config_.max_memtable_size);
    memtable_recyclers_->tables.SetCapCount(
        hard_memtable_budget ? 0 : config_.num_memtables);

    if (const char* enabled = std::getenv("AXIOM_ROLLING_OVERSIZED_FOLD"))
        config_.rolling_oversized_fold = std::strcmp(enabled, "1") == 0;
    if (config_.rolling_oversized_fold) {
        const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
        if (!config_.rolling_bottom || streaming == nullptr || std::strcmp(streaming, "1") != 0)
            throw std::invalid_argument("rolling oversized fold requires rolling bottom and streaming routes");
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[config] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages\n";
        });
    }
    if (config_.rolling_bottom && !config_.size_tiered)
        throw std::invalid_argument("rolling_bottom requires size_tiered=true");
    // FUSED-L0-DISABLED (2026-11-03): the fused L0 promotion experiment is commented out.
    // No production profile enabled it; the flag stays in the config only so
    // configuration lines and recorded profiles are unchanged.
    if (config_.fused_l0_promotion)
        throw std::invalid_argument("fused_l0_promotion is disabled (FUSED-L0-DISABLED)");
    if (const char* enabled = std::getenv("AXIOM_PRETERMINAL_FOLD");
        config_.rolling_bottom && enabled && std::strcmp(enabled, "1") == 0) {
        const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
        if (streaming && std::strcmp(streaming, "1") == 0) {
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[config] rolling_relative_sizing=1 reference=largest_next_tier_run "
                         "size_metric=data_pages optional_growth_bound=fanout_or_full_feeder "
                         "growth_scope=all_disk_tiers grouped_scan_sources=complete_disk_tiers "
                         "grouped_bottom=excluded optional_pressure=foreground_scan_get_write "
                      << "optional_io="
                      << (config_.optional_compaction_mode == OptionalCompactionMode::kPaced
                          ? "isolated_ranges_and_mixed_byte_rate" : "prequeue_workspace_share")
                      << " optional_runtime_cost=direct_foreground "
                         "same_tier_scans=complete_substantial_cohort\n";
            });
        }
    }
    // Replay owns startup staging only until its constructor returns. No
    // active/immutable memtable, compaction workspace, or elastic cache may
    // simultaneously consume the pipeline loan.
    if (memtable_budget_) {
        const auto startup = memtable_budget_->GetSnapshot();
        if (startup.reserved_bytes || startup.workspace_reserved_bytes ||
            startup.cache_reserved_bytes)
            throw std::logic_error("routing replay requires an idle pipeline budget");
    }
    if (!config_.size_tiered) {
        // layout.meta is written only by the tiered database layout.  The
        // TRLMap's own layout log is intentionally loadable by either
        // constructor, so without this gate a caller could reopen a tiered
        // database in legacy mode: routes replay, but the Database resolver
        // never reconstructs the stable-bottom identity/ranges.  Value 0 is
        // then mistaken for the legacy bottom sentinel and real bucket-0 keys
        // become false misses.  A mode switch is a format mismatch, not a
        // read-only way to pause compaction.
        std::error_code layout_ec;
        const std::string tiered_layout = config_.data_directory + "/layout.meta";
        const bool tiered_layout_exists =
            axiom::storage::fs::is_regular_file(tiered_layout, layout_ec);
        // A fresh legacy database has no tiered layout marker. Native
        // is_regular_file reports ENOENT for that ordinary absence.
        if (layout_ec && layout_ec != std::errc::no_such_file_or_directory) {
            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                log << "[layout] cannot inspect " << tiered_layout
                          << ": " << layout_ec.message() << std::endl;
            });
            throw std::system_error(layout_ec, "inspect tiered layout marker");
        }
        if (tiered_layout_exists) {
            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                log << "[layout] tiered layout.meta exists but "
                             "size_tiered=false; refusing incompatible reopen"
                          << std::endl;
            });
            throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                    "tiered layout requires size_tiered=true");
        }
        // Legacy single-level layout: one value space, persistence enabled.
        trl_map_ = std::make_unique<TRLMap>(
            1ULL << static_cast<unsigned>(std::clamp(config_.trlmap_bit_space_power, 1, 63)),
            static_cast<uint8_t>(std::clamp(config_.trlmap_lookahead_bits, 1, 255)),
            static_cast<uint8_t>(std::clamp(config_.trlmap_value_bits, 1, 16)),
            1, config_.data_directory, false,
            config_.trlmap_governor_fpr, 0,
            config_.memtable_pipeline_budget_bytes, shutdown_io_.diagnostics(), &shutdown_io_);
        uint32_t max_bucket_id =
            (1u << static_cast<unsigned>(std::clamp(config_.trlmap_value_bits, 1, 16))) - 1;
        bucket_id_allocator_ = std::make_unique<BucketIdAllocator>(config_.data_directory, max_bucket_id);
    } else if (config_.rolling_bottom) {
        InitializeRollingTierLayout();
    } else {
        // Size-tiered base layout: independently live L0-generation routing
        // levels, two graded levels, and a stable singleton bottom. Future
        // graded ranges append physically but are inserted logically above that
        // bottom, so its routing value and alternating file IDs never move.
        // L0's ID space must cover THREE populations, not one: k_l0 complete runs
        // awaiting the merge trigger, every flush currently IN FLIGHT, and runs
        // that complete while a merge is already running. At 2*k_l0 it covered
        // only the first, so 20 flush threads contended for 8 IDs of which ~4 sit
        // in complete-but-unmerged runs -- effective flush parallelism ~4 no
        // matter how many workers exist. Measured at steady state: individual
        // flushes stalled 10-50s awaiting an ID, continuously, and before the
        // never-drop fix that starvation ran past the 120s deadline and
        // DISCARDED a memtable set. It also explains why neither cpu (6.8 of 8)
        // nor device (68% of a bracketed ceiling) was saturated: the write
        // pipeline was starved of the token it needs to do any work at all.
        //
        // L0 is the cheapest level to buy this in. valueBits is per LEVEL --
        // ceil(log2(range)) -- and L0 holds a small transient share of entries
        // (measured 0 of 83M at rest, against 11.2M/47.5M/24.3M in L1/L2/L3), so
        // the extra bits are charged against very few entries. Deeper graded
        // tiers reserve k_general physical IDs, but their routable allocation
        // window remains the current K_t until an empty-tier regrade widens it.
        //
        // In-flight flushes draw from these SAME ids rather than from extra ones, which is
        // why num_flush_threads is clamped to k_l0 above: a flush with no id cannot
        // proceed, so more flushers than tier-0 ids is unsatisfiable by construction, and
        // contention for the last free id is resolved by waiting (the flush gate), not by
        // widening the range.
        // Geometric-front v2 starts at 8,4,2,1. Before a bottom fold that is
        // guaranteed to leave the bottom owning at least 3/4 of durable routes,
        // it appends one physical K=8 range but publishes it LOGICALLY directly
        // below L0. Existing tiers simply shift down: 8,4,2,1 -> 8,8,4,2,1.
        // No route entry, physical ID, or occupied value width changes. The
        // committed tail-insertion v1 and older fixed format remain reopenable.
        if (config_.k_l0 < 2 || config_.l0_max_generations == 0 ||
            config_.k_general < 2) {
            throw std::invalid_argument(
                "geometric tiering requires k_l0>=2, l0gens>0, and k_general>=2");
        }
        size_t tiers_needed = 3;
        bool any = false;
        {
            std::error_code fec;
            for (const auto& entry : axiom::storage::fs::directory_iterator(config_.data_directory, fec)) {
                if (fec) break;
                std::string name = entry.path().filename().string();
                if (name.rfind("bucket-", 0) != 0 || name.size() < 8) continue;
                if (name.find(".marker") == std::string::npos) continue;
                any = true;
                break;
            }
            const std::string layout_path = config_.data_directory + "/layout.meta";
            const std::string legacy_layout =
                "k_l0=" + std::to_string(config_.k_l0) +
                " k_general=" + std::to_string(config_.k_general) +
                " levels=4 l0gens=" + std::to_string(config_.l0_max_generations) +
                " l1runs=4 l2runs=2 bottom_vb=0\n";
            std::string prev;
            if (axiom::storage::fs::is_regular_file(layout_path, fec) && !fec) {
                axiom::storage::ifstream lin(layout_path);
                prev.assign(std::istreambuf_iterator<char>(lin),
                            std::istreambuf_iterator<char>());
            }
            if (prev.empty()) {
                if (any) {
                    LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                        log << "[layout] FATAL: data directory holds runs but no "
                                     "layout.meta; refusing ambiguous tier recovery"
                                  << std::endl;
                    });
                    throw std::system_error(
                        std::make_error_code(std::errc::illegal_byte_sequence),
                        "committed runs exist without geometric tier layout");
                }
                geometric_deepening_enabled_ = true;
                geometric_front_insertion_enabled_ = true;
                if (const auto error = PersistTierLayout(static_cast<uint32_t>(tiers_needed)))
                    throw std::system_error(error, "persist geometric tier layout");
            } else if (prev == legacy_layout) {
                geometric_deepening_enabled_ = false;
            } else {
                std::istringstream in(prev);
                std::string format, k0, kg, l0g, active, target;
                const bool parsed = static_cast<bool>(
                    in >> format >> k0 >> kg >> l0g >> active >> target);
                std::string guard, horizon, capacity;
                const bool has_guard_token = static_cast<bool>(in >> guard);
                const bool has_horizon_token = static_cast<bool>(in >> horizon);
                const bool has_capacity_token = static_cast<bool>(in >> capacity);
                std::string trailing;
                const bool has_trailing_token = static_cast<bool>(in >> trailing);
                const bool tail_v1 = format == "format=geometric-v1";
                const bool front_v2 = format == "format=geometric-front-v2";
                if (!parsed || has_trailing_token || (!tail_v1 && !front_v2) ||
                    (front_v2 != has_guard_token) ||
                    (!front_v2 && has_horizon_token) ||
                    (!front_v2 && has_capacity_token) ||
                    k0 != "k_l0=" + std::to_string(config_.k_l0) ||
                    kg != "k_general=" + std::to_string(config_.k_general) ||
                    l0g != "l0gens=" + std::to_string(config_.l0_max_generations) ||
                    target != "bottom_target=3/4" ||
                    active.rfind("active_graded=", 0) != 0) {
                    LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                        log << "[layout] FATAL: incompatible tier layout '"
                                  << prev.substr(0, prev.find('\n')) << "'" << std::endl;
                    });
                    throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                            "incompatible persisted tier layout");
                }
                // These persisted integers are unsigned decimal tokens. Do
                // not let stoull accept a sign, or narrow before checking the
                // range (e.g. a 2^32 horizon must not wrap to a valid zero).
                const auto parse_unsigned = [](std::string_view encoded,
                                               const char* field) {
                    uint64_t value = 0;
                    const auto conversion = std::from_chars(
                        encoded.data(), encoded.data() + encoded.size(), value);
                    if (encoded.empty() || conversion.ec != std::errc{} ||
                        conversion.ptr != encoded.data() + encoded.size())
                        throw std::system_error(
                            std::make_error_code(std::errc::illegal_byte_sequence),
                            std::string("invalid geometric layout ") + field);
                    return value;
                };
                const uint64_t parsed_depth = parse_unsigned(
                    std::string_view(active).substr(14), "active_graded");
                if (parsed_depth < 3 ||
                    config_.l0_max_generations > kTrlMaxLevels ||
                    parsed_depth >
                        kTrlMaxLevels - config_.l0_max_generations) {
                    LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                        log << "[layout] FATAL: invalid active geometric depth="
                                  << parsed_depth << std::endl;
                    });
                    throw std::system_error(
                        std::make_error_code(std::errc::illegal_byte_sequence),
                        "invalid geometric layout active_graded range");
                }
                tiers_needed = static_cast<size_t>(parsed_depth);
                geometric_deepening_enabled_ = true;
                geometric_front_insertion_enabled_ = front_v2;
                if (front_v2) {
                    const std::string guard_prefix = "guard_source_max_seq=";
                    if (guard.rfind(guard_prefix, 0) != 0) {
                        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                            log << "[layout] FATAL: invalid front-deepening guard '"
                                      << guard << "'" << std::endl;
                        });
                        throw std::system_error(
                            std::make_error_code(std::errc::illegal_byte_sequence),
                            "invalid geometric layout guard_source_max_seq token");
                    }
                    const std::string encoded_guard =
                        guard.substr(guard_prefix.size());
                    if (encoded_guard == "none") {
                        front_deepening_source_max_seq_.reset();
                    } else {
                        front_deepening_source_max_seq_ = parse_unsigned(
                            encoded_guard, "guard_source_max_seq");
                    }
                    // Early development v2 directories predate the horizon
                    // token.  Treat their absent floor as zero so they remain
                    // exactly reopenable; all newly published v2 records carry
                    // the explicit token.
                    front_regeneration_keff_floor_ = 0;
                    if (has_horizon_token) {
                        const std::string horizon_prefix = "horizon_keff=";
                        if (horizon.rfind(horizon_prefix, 0) != 0) {
                            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                                log << "[layout] FATAL: invalid front-deepening "
                                             "horizon '" << horizon << "'"
                                          << std::endl;
                            });
                            throw std::system_error(
                                std::make_error_code(std::errc::illegal_byte_sequence),
                                "invalid geometric layout horizon_keff token");
                        }
                        const uint64_t parsed_horizon = parse_unsigned(
                            std::string_view(horizon).substr(horizon_prefix.size()),
                            "horizon_keff");
                        if (parsed_horizon > 64u)
                            throw std::system_error(
                                std::make_error_code(std::errc::illegal_byte_sequence),
                                "invalid geometric layout horizon_keff range");
                        front_regeneration_keff_floor_ =
                            static_cast<uint32_t>(parsed_horizon);
                    }
                    front_leaf_capacity_entries_ = 0;
                    if (has_capacity_token) {
                        const std::string capacity_prefix = "leaf_capacity=";
                        if (capacity.rfind(capacity_prefix, 0) != 0) {
                            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                                log << "[layout] FATAL: invalid front-deepening "
                                             "capacity '" << capacity << "'"
                                          << std::endl;
                            });
                            throw std::system_error(
                                std::make_error_code(std::errc::illegal_byte_sequence),
                                "invalid geometric layout leaf_capacity token");
                        }
                        front_leaf_capacity_entries_ = parse_unsigned(
                            std::string_view(capacity).substr(capacity_prefix.size()),
                            "leaf_capacity");
                    }
                }
            }
        }
        if (config_.l0_max_generations > kTrlMaxLevels ||
            tiers_needed > kTrlMaxLevels - config_.l0_max_generations) {
            throw std::invalid_argument(
                "initial tier depth exceeds the TRL level capacity");
        }
        const uint64_t l0_range_64 =
            static_cast<uint64_t>(config_.k_l0) *
            static_cast<uint64_t>(config_.l0_max_generations);
        const uint64_t t1_range_64 = geometric_deepening_enabled_
            ? config_.k_general : config_.l0_max_generations;
        const uint64_t t2_range_64 = geometric_deepening_enabled_
            ? config_.k_general : 2u;
        if (l0_range_64 + t1_range_64 + t2_range_64 + 2u > UINT16_MAX) {
            throw std::invalid_argument(
                "initial tier IDs exceed the uint16 route value space");
        }
        std::vector<TRLMap::LevelConfig> level_cfgs;
        const uint8_t seed_bsp = static_cast<uint8_t>(
            std::clamp(config_.trlmap_bit_space_power, 10, 63));
        const uint8_t seed_la = static_cast<uint8_t>(
            std::clamp(config_.trlmap_lookahead_bits, 1, 255));
        const uint32_t l0_range_size = static_cast<uint32_t>(l0_range_64);
        const uint32_t t1_range_size = geometric_deepening_enabled_
            ? config_.k_general : config_.l0_max_generations;
        const uint32_t t2_range_size = geometric_deepening_enabled_
            ? config_.k_general : 2u;
        const uint32_t t1_base = l0_range_size;
        const uint32_t t2_base = t1_base + t1_range_size;
        const uint32_t bottom_base = t2_base + t2_range_size;

        TRLMap::LevelConfig cfg;
        cfg.bitSpacePower = seed_bsp;
        cfg.lookaheadBits = seed_la;
        cfg.valueBits = BitsForRange(config_.k_l0);
        for (uint32_t generation = 0;
             generation < config_.l0_max_generations; ++generation) {
            cfg.valueMin = static_cast<uint16_t>(generation * config_.k_l0);
            cfg.valueMax = static_cast<uint16_t>(cfg.valueMin + config_.k_l0 - 1);
            level_cfgs.push_back(cfg);
        }
        auto append_graded_cfg = [&](uint32_t k_t, uint32_t value_base) {
            TRLMap::LevelConfig level;
            level.bitSpacePower = seed_bsp;
            level.lookaheadBits = seed_la;
            level.valueBits = BitsForRange(k_t);
            level.valueMin = static_cast<uint16_t>(value_base);
            level.valueMax = static_cast<uint16_t>(value_base + k_t - 1);
            level_cfgs.push_back(level);
        };
        const uint32_t base_t1_runs = std::min<uint32_t>(config_.k_general, 4u);
        const uint32_t base_t2_runs = std::min<uint32_t>(config_.k_general, 2u);
        append_graded_cfg(
            geometric_front_insertion_enabled_
                ? base_t1_runs : RunsPerMergeForTierOf(1, tiers_needed),
            t1_base);
        append_graded_cfg(
            geometric_front_insertion_enabled_
                ? base_t2_runs : RunsPerMergeForTierOf(2, tiers_needed),
            t2_base);

        // The stable bottom is physically fixed before every future appended
        // graded range. Its TRL level therefore keeps this physical index even
        // when its LOGICAL tier index moves downward as depth grows.
        TRLMap::LevelConfig bottom_cfg;
        bottom_cfg.bitSpacePower = seed_bsp;
        bottom_cfg.lookaheadBits = seed_la;
        bottom_cfg.valueBits = 0;
        bottom_cfg.valueMin = static_cast<uint16_t>(bottom_base);
        bottom_cfg.valueMax = static_cast<uint16_t>(bottom_base);
        bottom_route_value_ = static_cast<uint16_t>(bottom_base);
        bottom_transition_.route_value = bottom_route_value_;
        bottom_routing_level_ = config_.l0_max_generations + 2u;
        level_cfgs.push_back(bottom_cfg);
        if (geometric_deepening_enabled_) {
            for (uint32_t tier = 3; tier < tiers_needed; ++tier) {
                const uint32_t value_base = bottom_base + 3u +
                    (tier - 3u) * config_.k_general;
                if (value_base > UINT16_MAX ||
                    config_.k_general - 1u > UINT16_MAX - value_base) {
                    throw std::invalid_argument(
                        "geometric tier IDs exceed the uint16 route space");
                }
                append_graded_cfg(
                    geometric_front_insertion_enabled_
                        ? config_.k_general
                        : RunsPerMergeForTierOf(tier, tiers_needed),
                    value_base);
            }
        }
        // Per-SST .trl files are startup recovery witnesses.  Supplying the
        // directory here replays them once while opening the database; live
        // compaction never invokes replay and transfers routes directly from
        // the keys it is already streaming.
        trl_map_ = std::make_unique<TRLMap>(
            level_cfgs, 1, config_.data_directory, false,
            config_.trlmap_governor_fpr,
            front_regeneration_keff_floor_,
            config_.memtable_pipeline_budget_bytes, shutdown_io_.diagnostics(), &shutdown_io_);

        // trlmap_layout.log is the first durable record in a depth change. If
        // a crash lands before layout.meta is advanced, recover the extra empty
        // or newly populated levels from that authoritative log and repair the
        // lagging scalar metadata before reconstructing allocator ranges.
        if (geometric_deepening_enabled_) {
            const size_t base_levels = config_.l0_max_generations + 3u;
            const auto actual_layout = trl_map_->GetLevelLayout();
            const size_t actual_levels = actual_layout.size();
            if (actual_levels < base_levels) {
                throw std::runtime_error("persisted TRL layout lost base geometric levels");
            }
            const size_t actual_graded = 3u + actual_levels - base_levels;
            if (actual_graded < tiers_needed) {
                throw std::runtime_error("layout.meta is ahead of durable TRL depth");
            }
            front_layout_recovered_ahead_ =
                geometric_front_insertion_enabled_ && actual_graded > tiers_needed;
            if (front_layout_recovered_ahead_) {
                // AddLevel's fsynced record is authoritative if layout.meta
                // lost the following scalar publication.  The appended level
                // was born at the prospective horizon, so its field recovers
                // that floor without guessing from population or wall time.
                for (size_t level = base_levels + (tiers_needed - 3u);
                     level < actual_levels; ++level) {
                    front_regeneration_keff_floor_ = std::max<uint32_t>(
                        front_regeneration_keff_floor_,
                        static_cast<uint32_t>(
                            actual_layout[level].cfg.bitSpacePower) +
                            static_cast<uint32_t>(
                                actual_layout[level].cfg.lookaheadBits));
                }
                front_regeneration_keff_floor_ = std::max(
                    front_regeneration_keff_floor_,
                    trl_map_->GetDurableTailLevelKeff());
                if (front_leaf_capacity_entries_ == 0 &&
                    actual_levels > base_levels) {
                    // Largest population the memory-optimal split keeps
                    // at this quotient width (whole-segment levels).
                    const uint32_t bsp =
                        actual_layout[actual_levels - 1u].cfg.bitSpacePower;
                    front_leaf_capacity_entries_ = static_cast<uint64_t>(
                        std::floor(static_cast<double>(uint64_t{1} << bsp) *
                                   TRLMap::kMemoryOptimalMaxFill));
                }
            }
            tiers_needed = actual_graded;
            auto validate_graded = [&](uint32_t tier, uint32_t level,
                                        uint32_t value_base) {
                if (level >= actual_layout.size())
                    throw std::runtime_error("persisted geometric tier level is missing");
                const auto& persisted = actual_layout[level].cfg;
                const uint32_t span =
                    static_cast<uint32_t>(persisted.valueMax - persisted.valueMin) + 1u;
                bool span_ok = false;
                if (geometric_front_insertion_enabled_) {
                    const uint32_t expected = tier == 1 ? base_t1_runs
                        : tier == 2 ? base_t2_runs : config_.k_general;
                    span_ok = span == expected;
                } else {
                    const uint32_t old_span = RunsPerMergeForTierOf(
                        tier, tiers_needed > 3 ? tiers_needed - 1u : tiers_needed);
                    const uint32_t new_span =
                        RunsPerMergeForTierOf(tier, tiers_needed);
                    span_ok = span == old_span || span == new_span;
                }
                if (persisted.valueMin != value_base ||
                    !span_ok ||
                    persisted.valueBits != BitsForRange(span)) {
                    throw std::runtime_error(
                        "persisted geometric tier has an invalid routable range");
                }
            };
            for (uint32_t generation = 0;
                 generation < config_.l0_max_generations; ++generation) {
                const auto& persisted = actual_layout[generation].cfg;
                const uint32_t value_base = generation * config_.k_l0;
                if (persisted.valueMin != value_base ||
                    persisted.valueMax != value_base + config_.k_l0 - 1u ||
                    persisted.valueBits != BitsForRange(config_.k_l0)) {
                    throw std::runtime_error(
                        "persisted geometric L0 range does not match layout.meta");
                }
            }
            validate_graded(1, config_.l0_max_generations, t1_base);
            validate_graded(2, config_.l0_max_generations + 1u, t2_base);
            const auto& persisted_bottom =
                actual_layout[bottom_routing_level_].cfg;
            if (persisted_bottom.valueBits != 0 ||
                persisted_bottom.valueMin != bottom_base ||
                persisted_bottom.valueMax != bottom_base) {
                throw std::runtime_error(
                    "persisted geometric stable-bottom identity changed");
            }
            for (uint32_t tier = 3; tier < tiers_needed; ++tier) {
                const uint32_t value_base = bottom_base + 3u +
                    (tier - 3u) * config_.k_general;
                validate_graded(tier, config_.l0_max_generations + tier,
                                 value_base);
            }
            // For front-v2, an ahead TRL log means AddLevel was durable but
            // layout.meta did not yet record which source cohort authorized
            // it. Marker loading below reconstructs that identity first; do
            // not publish an unguarded repaired depth in between.
            if (!front_layout_recovered_ahead_)
                if (const auto error = PersistTierLayout(static_cast<uint32_t>(tiers_needed)))
                    throw std::system_error(error, "reconcile geometric tier layout");
        } else {
            const auto actual_layout = trl_map_->GetLevelLayout();
            if (actual_layout.size() != level_cfgs.size()) {
                throw std::runtime_error(
                    "legacy fixed tier layout has an invalid routing level count");
            }
            for (size_t level = 0; level < level_cfgs.size(); ++level) {
                const auto& expected = level_cfgs[level];
                const auto& persisted = actual_layout[level].cfg;
                if (persisted.valueBits != expected.valueBits ||
                    persisted.valueMin != expected.valueMin ||
                    persisted.valueMax != expected.valueMax) {
                    throw std::runtime_error(
                        "legacy fixed tier layout has incompatible value ranges");
                }
            }
        }
        // INSERT DELTA. PutHashBatchSection costs O(occupied slots) per CALL (a
        // 64-bit-hash batch spans the level), so buffering routes and folding once
        // per N flushes divides that cost by N. Default 4M entries ~= 3 flushes of
        // headroom at a 128MB memtable set, so ~3x fewer folds.
        //
        // The cap is modest because the current shard representation --
        // unordered_map<hash, vector<value>> -- costs ~80B/entry (node + vector
        // header + a heap allocation for the values), so 4M entries is ~320MB.
        // Raising it meaningfully needs a packed (hash:64,value:16) flat array at
        // 10B/entry with binary search over a sorted region plus a small unsorted
        // staging area; that is the change to make before increasing this.
        {
            size_t cap = 0;   // DISABLED by default -- see the memory-ratio
                              // finding in docs/trlmap_insert_delta.md
            if (const char* e = std::getenv("AXIOM_TRL_DELTA_CAP")) {
                const long v = std::atol(e);
                if (v >= 0) cap = static_cast<size_t>(v);   // 0 disables (fold immediately)
            }
            trl_map_->SetInsertDeltaCap(cap);
        }
        std::vector<std::pair<uint32_t, uint32_t>> tier_ranges;
        tier_ranges.push_back({0, l0_range_size - 1});
        uint32_t max_bucket_id = bottom_base + 2u;
        if (geometric_front_insertion_enabled_) {
            // Physical extras are append-only; logical order is newest first
            // immediately below L0. Reversing them reconstructs repeated
            // front insertions without moving any existing bucket IDs.
            for (uint32_t tier = static_cast<uint32_t>(tiers_needed);
                 tier-- > 3u;) {
                const uint32_t lo = bottom_base + 3u +
                    (tier - 3u) * config_.k_general;
                tier_ranges.push_back({lo, lo + config_.k_general - 1u});
            }
        }
        tier_ranges.push_back({t1_base, t1_base + t1_range_size - 1});
        tier_ranges.push_back({t2_base, t2_base + t2_range_size - 1});
        if (geometric_deepening_enabled_ &&
            !geometric_front_insertion_enabled_) {
            for (uint32_t tier = 3; tier < tiers_needed; ++tier) {
                const uint32_t lo = bottom_base + 3u +
                    (tier - 3u) * config_.k_general;
                tier_ranges.push_back({lo, lo + config_.k_general - 1u});
            }
        }
        if (tiers_needed > 3u) {
            const uint32_t last_lo = bottom_base + 3u +
                (static_cast<uint32_t>(tiers_needed) - 4u) * config_.k_general;
            max_bucket_id = last_lo + config_.k_general - 1u;
        }
        tier_ranges.push_back({bottom_base, bottom_base + 2u});
        bucket_id_allocator_ = std::make_unique<BucketIdAllocator>(
            config_.data_directory, max_bucket_id, std::move(tier_ranges));
    }
    if (geometric_front_insertion_enabled_) {
        trl_map_->SetRegenerationKeffFloor(
            front_regeneration_keff_floor_);
    }
    if (!bucket_id_allocator_->Load(ec)) {
      throw std::system_error(ec, "load durable run identities");
    }
    for (uint32_t tier = 1; tier < bucket_id_allocator_->NumTiers(); ++tier)
        for (const auto& run : bucket_id_allocator_->GetCompleteRunsInTier(tier))
            if (run.route_value != run.id)
                run_generation_bindings_[static_cast<uint16_t>(run.route_value)] =
                    static_cast<uint16_t>(run.id);
    // A crash can leave only a suffix of a progressively retired L0 cohort.
    // Close its surviving scheduling slots before any new generation is
    // admitted; otherwise the oldest cohort can never become mergeable and
    // modulo reuse can mix newer routes into its whole-level retirement.
    // This changes no durable run identity or payload. Already-mixed ages are
    // rejected explicitly instead of risking stale-version resurrection.
    if (config_.size_tiered &&
        !bucket_id_allocator_->CloseRecoveredL0Cohorts(
            config_.k_l0, config_.l0_max_generations, ec)) {
        throw std::system_error(ec, "close recovered L0 cohorts");
    }
    if (geometric_front_insertion_enabled_ && front_layout_recovered_ahead_) {
        const uint32_t source_tier = static_cast<uint32_t>(
            bucket_id_allocator_->NumTiers() - 2u);
        const auto source_runs =
            bucket_id_allocator_->GetCompleteRunsInTier(source_tier);
        front_deepening_source_max_seq_.reset();
        for (const auto& run : source_runs) {
            if (!front_deepening_source_max_seq_ ||
                run.max_seq > *front_deepening_source_max_seq_) {
                front_deepening_source_max_seq_ = run.max_seq;
            }
        }
        if (const auto error = PersistTierLayout(static_cast<uint32_t>(
                bucket_id_allocator_->NumTiers() - 1u)))
            throw std::system_error(error, "repair front-deepening source identity");
        front_layout_recovered_ahead_ = false;
    }
    // The worker has two independent responsibilities: finish already-
    // published lazy migrations, and optionally make governor decisions. The
    // former is part of the routing state machine and must exist even when both
    // governor knobs are disabled; otherwise a compaction-owned migration can
    // release its demand phase with no actor available to drain cold parents.
    // Construct the shared route pool before the TRL load worker. Published
    // lazy migrations can exist after reopen, and their cold-parent tails must
    // never fall back to one governor thread merely because startup has not
    // launched compaction coordinators yet.
    if (config_.size_tiered) {
        if (config_.num_compaction_threads == 0) {
            const unsigned hw = std::thread::hardware_concurrency();
            const size_t derived = hw ? static_cast<size_t>(hw) / 2 : 1;
            config_.num_compaction_threads = std::clamp<size_t>(derived, 1, 8);
        }
        const size_t per_job =
            static_cast<size_t>(std::max(1, config_.merge_partitions));
        const size_t coordinators = config_.num_compaction_threads;
        const size_t hardware = std::max<size_t>(
            1, std::thread::hardware_concurrency());
        const size_t demand = coordinators > SIZE_MAX / per_job
            ? SIZE_MAX : coordinators * per_job;
        // Coordinators own logical tier claims; this pool owns range bodies.
        // Keep the two limits independent so non-adjacent compactions can run
        // simultaneously without giving a single job the whole machine. Half
        // the hardware remains available to the independent route stage.
        const size_t range_budget = std::max<size_t>(
            coordinators, std::max<size_t>(1, hardware / 2));
        const size_t aggregate_range_workers =
            std::max<size_t>(1, std::min(demand, range_budget));
        compaction_executor_ = std::make_unique<CompactionExecutor>(
            aggregate_range_workers, per_job,
            std::max<uint32_t>(config_.k_l0, config_.k_general), config_.optional_compaction_mode,
            shutdown_io_.diagnostics());
        trl_map_->SetMigrationRoutePipeline(
            compaction_executor_->route_pipeline());
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[compaction-executor] coordinators=" << coordinators
                  << " range-workers=" << aggregate_range_workers
                  << " per-job-partitions=" << per_job
                  << " scheduling="
                  << (config_.optional_compaction_mode == OptionalCompactionMode::kPaced
                      ? "required-first-least-active" : "least-active")
                  << " optional-range-limit=" << compaction_executor_->optional_worker_limit()
                  << std::endl;
        });
    }
    // The governor borrows this through its headroom callback. A failed
    // constructor never runs ~Database, and later-declared callback inputs
    // would otherwise unwind before TRLMap's member destructor joins it.
    // Join while the entire Database object still exists on every rejection.
    struct GovernorStartupGuard {
        TRLMap* map;
        ~GovernorStartupGuard() { if (map) map->StopLevelLoadWorkers(); }
    } governor_startup{trl_map_.get()};
    trl_map_->StartLevelLoadWorkers(
        config_.trlmap_widen_fill_ratio,
        std::chrono::milliseconds(config_.trlmap_widen_poll_ms),
        config_.trlmap_narrow_fill_ratio,
        config_.trlmap_governor_fpr,
        // Compaction-headroom gates optional governor decisions only. A
        // released migration tail is always safe to drain through its own
        // parent-authority state machine.
        [this]() {
            return GetFlushQueueSize() == 0 && CompactionQuiescent();
        }, [this]() { NotifyShutdownIoFailure(); });
    if (config_.size_tiered && !config_.rolling_bottom) {
        // Marker state must be loaded before resolving the stable value-less
        // bottom route to its currently live physical generation.  Doing this
        // before Load always observed an empty allocator, so startup replay
        // rebuilt bottom routes correctly and the resolver then discarded all
        // of them for lack of a resident bucket.
        const uint32_t bottom_tier = static_cast<uint32_t>(
            bucket_id_allocator_->NumTiers() - 1);
        const auto bottom_runs =
            bucket_id_allocator_->GetCompleteRunsInTier(bottom_tier);
        bottom_resident_bucket_.reset();
        if (bottom_runs.size() == 1) {
            bottom_resident_bucket_ =
                static_cast<uint16_t>(bottom_runs.front().id);
        } else if (bottom_runs.size() == 2) {
            // An interrupted progressive bottom fold deliberately leaves a
            // registered destination fragment beside the still-live source
            // suffix. The newer marker is the destination (its seq range is
            // the union); rmeta persists exactly the key intervals it covers.
            const auto& old_run = bottom_runs.front();
            const auto& new_run = bottom_runs.back();
            BucketMetadata partial;
            std::error_code pec = partial.load_from_disk(
                config_.data_directory,
                BucketIdAllocator::BucketIdToString(new_run.id));
            if (pec) {
                throw std::system_error(pec,
                    "cannot recover committed bottom fragment: " +
                        BucketIdAllocator::BucketIdToString(new_run.id));
            }
            bottom_resident_bucket_ = static_cast<uint16_t>(old_run.id);
            bottom_transition_.active = true;
            bottom_transition_.output_complete =
                partial.published_key_ranges.empty();
            bottom_transition_.old_bucket = static_cast<uint16_t>(old_run.id);
            bottom_transition_.new_bucket = static_cast<uint16_t>(new_run.id);
            bottom_transition_.ranges = partial.published_key_ranges;
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[tiering] recovered progressive bottom transition old="
                          << old_run.id << " new=" << new_run.id << " ranges="
                          << bottom_transition_.ranges.size() << std::endl;
            });
        } else if (bottom_runs.size() > 2) {
            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                log << "[tiering] more than one interrupted bottom "
                             "generation requires manual recovery" << std::endl;
            });
            throw std::system_error(std::make_error_code(std::errc::illegal_byte_sequence),
                                    "multiple interrupted bottom generations");
        }
    }
    {
        const std::vector<std::string> live_buckets =
            bucket_id_allocator_->GetRecencyOrder();
        const bool coverage =
            LiveSstsHaveTrlCoverage(config_.data_directory, live_buckets);
        trlmap_authoritative_ = coverage && trl_map_->ReplaySucceeded();
        if (!trlmap_authoritative_) {
            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                log << "[trl-replay] recovery is incomplete; authoritative routed "
                             "reads disabled (recency fallback remains active)"
                          << std::endl;
            });
        }
    }
    next_l0_set_ordinal_.store(
        bucket_id_allocator_->NextL0SetOrdinal(config_.k_l0),
        std::memory_order_relaxed);
    ObserveL0LogicalRuns();

    // Operation sequence numbers define run recency and newest-version wins.
    // Reopening previously reset this clock to zero once the WALs of flushed
    // sets had been retired. New L0 runs then looked OLDER than every pre-reopen
    // run, so an overwrite after restart could resolve to stale data. Recover
    // the clock from durable run markers and the forced-flush coverage proof.
    // Every surviving log was proven covered above. Its unframed tail may be
    // an unfinished record stream rather than a footer; never interpret that
    // payload as a sequence range.
    {
        uint64_t max_sequence = 0;
        bool have_sequence = false;
        for (const std::string& bucket :
             bucket_id_allocator_->GetRecencyOrder()) {
            const uint32_t id = bucket_id_allocator_->ParseBucketId(bucket);
            const auto range = bucket_id_allocator_->GetRunSeqRange(id);
            if (!range) continue;
            max_sequence = have_sequence
                ? std::max(max_sequence, range->second) : range->second;
            have_sequence = true;
        }
        if (const uint64_t before = wal_flush_coverage_->recovered_before(); before != 0) {
            max_sequence = std::max(max_sequence, before - 1);
            have_sequence = true;
        }
        if (have_sequence) {
            if (max_sequence == UINT64_MAX) {
                LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                    log << "[sequence] operation sequence exhausted"
                              << std::endl;
                });
                throw std::system_error(std::make_error_code(std::errc::value_too_large),
                                        "operation sequence exhausted");
            }
            next_sequence_number_.store(
                max_sequence + 1, std::memory_order_relaxed);
        }
    }
    
    // Load bucket metadata from existing bucket files
    LoadBucketMetadata();
    for (const auto& [bucket, metadata] : bucket_metadata_) {
        (void)bucket;
        recovered_file_minimum = std::max(recovered_file_minimum, metadata->file_number + 1);
    }
    if (const auto error = file_numbers_->ValidateRecoveredMinimum(recovered_file_minimum))
        throw std::system_error(error, "metadata exceeds durable physical file-number reservation");
    
    // Print bucket statistics
    PrintBucketStats();
    
    // Other recovery validation succeeded. Repair only the newest log's torn
    // suffix, then retire only the logs proven above,
    // before CreateNewWAL can reuse a nonempty sequence-zero segment.
    wal_flush_coverage_->RepairTail(wal_tail_repair);
    wal_flush_coverage_->RetireCoveredLogs(covered_wals);
    LoadWALMetadata();
    try {
    // Ensure active memtable set exists (this will also create the first WAL)
    EnsureActiveMemtableSet();

    // Decoupled WAL: allocate the fixed ring and start the drainer
    // (docs/wal_design.md). The initial WAL was just created synchronously by
    // EnsureActiveMemtableSet, so the drainer always has a live target.
    if (!config_.disable_wal) {
        wal_ring_.reset(new WalRingCell[kWalRingCells]);
        for (uint64_t i = 0; i < kWalRingCells; ++i) {
            wal_ring_[i].seq.store(i, std::memory_order_relaxed);
        }
        wal_sync_thread_ = std::thread(&Database::WalSyncThreadMain, this);
        wal_retire_thread_ = std::thread(&Database::WalRetireThreadMain, this);
        wal_drain_thread_ = std::thread(&Database::WalDrainThreadMain, this);
    }

    // Periodic allocator trim (opt-in; see malloc_trim_interval_ms).
    if (config_.malloc_trim_interval_ms > 0) {
        malloc_trim_thread_ = std::thread(&Database::MallocTrimThreadMain, this);
    }

    // One admitted workspace per coordinator plus the single manual owner.
    // These control slots are reserved before workers start, never on failure.
    terminal_compaction_memory_.reserve(config_.num_compaction_threads + 1);
    // Start background flush threads
    flush_threads_.reserve(config_.num_flush_threads);
    for (size_t i = 0; i < config_.num_flush_threads; ++i) {
        flush_threads_.emplace_back(&Database::FlushWorkerThread, this);
    }

    // Start background compaction threads (tiered mode).
    // num_compaction_threads == 0 means AUTO, not "none" -- see database.h. Resolving it
    // here rather than in the header keeps the default machine-dependent, and resolving
    // it back into config_ means anything that reads the config later (logging, the
    // TRLMap persistence semaphore count) sees the effective value rather than 0.
    if (config_.size_tiered) {
        compaction_threads_.reserve(config_.num_compaction_threads);
        for (size_t i = 0; i < config_.num_compaction_threads; ++i) {
            compaction_threads_.emplace_back(&Database::CompactionWorkerThread, this);
        }
    }

    // No Put can race construction, so seed the one-generation lookahead at
    // the last constructor boundary. It is enabled only with the hard resident
    // budget that accounts the extra live object and bounds it exactly.
    StartMemtablePrepareThread();
    if (config_.page_cache_share_pipeline)
        page_cache_thread_ = std::thread(&Database::PageCacheThreadMain, this);
    smoothing_sample_thread_ = std::thread(&Database::SmoothingSampleThreadMain, this);
    if (!replay_wals.empty()) ReplayWal(replay_wals);
    shutdown_io_.ThrowIfFailed();
    } catch (...) {
        const auto original = std::current_exception();
        int failure = EIO;
        try { std::rethrow_exception(original); }
        catch (const std::system_error& error) { failure = error.code().value(); }
        catch (const std::bad_alloc&) { failure = ENOMEM; }
        catch (...) {}
        // This owner now joins the governor along with all actually started
        // native workers, before member destruction can release their state.
        governor_startup.map = nullptr;
        CleanupFailedConstruction(failure);
        std::rethrow_exception(original);
    }
    governor_startup.map = nullptr;
    pressure_registration.pipeline = nullptr;
}

void Database::CleanupFailedConstruction(int error) noexcept {
    // No API client can observe this object. Replay's admitted tasks may still
    // borrow its state, so mark terminal before joining; never call the normal
    // successful-close flush/coverage path or replace the original exception.
    IoRetryScope retry_scope(&shutdown_io_);
    shutdown_io_.BeginFailure(error ? error : EIO);
    NotifyShutdownIoFailure();
    BeginShutdown();
    RememberWalError(shutdown_io_.error());
    if (const auto secondary = StopPageCacheThread()) {
        // Cleanup must preserve the original constructor cause and finish
        // every join even if optional cache reclamation also refuses.
        shutdown_io_.RecordCloseError(secondary.value());
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[startup-cleanup] cache reclaim errno=" << secondary.value()
                << " retained-charge=1 original-errno=" << shutdown_io_.error() << '\n';
        });
    }
    StopSmoothingSampleThread();
    if (wal_drain_thread_.joinable()) {
        wal_drain_stop_.store(true, std::memory_order_release);
        { std::lock_guard<std::mutex> lock(wal_drain_mutex_); wal_drain_cv_.notify_all(); }
        wal_drain_thread_.join();
    }
    StopWalSyncThread();
    StopWalRetireThread();
    if (malloc_trim_thread_.joinable()) malloc_trim_thread_.join();
    for (auto& worker : flush_threads_) if (worker.joinable()) worker.join();
    for (auto& worker : compaction_threads_) if (worker.joinable()) worker.join();
    // The terminal budget predicate wakes a preparer even when the active
    // set still owns its reservation; no healthy-close headroom wait applies.
    StopMemtablePrepareThread();
    if (trl_map_) trl_map_->StopLevelLoadWorkers();

    // Every ring/sync/retirement job has joined. Poison only these live WAL
    // objects so Close drains descriptors without replaying a buffered frame.
    // Original replay logs and committed output authority remain untouched.
    if (wal_failed_retire_) {
        wal_failed_retire_->RememberError(std::error_code(shutdown_io_.error(), std::system_category()));
        (void)wal_failed_retire_->Close();
        wal_failed_retire_.reset();
    }
    if (wal_) {
        wal_->RememberError(std::error_code(shutdown_io_.error(), std::system_category()));
        (void)wal_->Close();
    }

    // A failed allocation must not require another allocation to release its
    // memory. No external reader exists and every borrowed task has joined.
    readable_memory_.ClearAfterReadersJoined();
    coflush_pending_.clear(); // aliases, all also owned by flushing_sets_
    while (!flush_queue_.empty()) {
        auto* set = flush_queue_.front().first;
        flush_queue_.pop_front();
        delete set;
    }
    for (auto* set : flushing_sets_) delete set;
    flushing_sets_.clear();
    delete active_memtable_set_.exchange(nullptr, std::memory_order_acq_rel);
    retired_batch_empty_.reset();
    prepared_memtable_set_.reset();
    preparing_batch_set_ = batch_empty_predecessor_ = nullptr;
    retired_batch_empty_pending_.store(false, std::memory_order_release);
    immutable_memtable_sets_.store(0, std::memory_order_release);
    in_flight_flushes_.store(0, std::memory_order_release);
    flush_queue_len_.store(0, std::memory_order_release);
    // Physical routing owners retire before their retained workspace debts.
    RetireTerminalRouting();
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        const auto budget = memtable_budget_ ? memtable_budget_->GetSnapshot()
                                            : MemtableBudgetController::Snapshot{};
        log << "[startup-cleanup] joined=1 reserved=" << budget.reserved_bytes
            << " workspace=" << budget.workspace_reserved_bytes
            << " cache=" << budget.cache_reserved_bytes
            << " original-errno=" << error << '\n';
    });
    shutdown_complete_.store(true, std::memory_order_release);
}

Database::~Database() {
    // Explicit Shutdown reports a failed durability boundary. Destruction must
    // still be safe and must not retry that terminal error or throw it again.
    try { Shutdown(); }
    catch (const std::system_error& error) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[shutdown] durability failure: " << error.what() << '\n';
        });
    }
    // The governor borrows Database through its compaction-headroom callback.
    // Join it while every borrowed member (including trl_map_) still exists.
    if (trl_map_) trl_map_->StopLevelLoadWorkers();
    IoScheduler::Instance().UnregisterPressurePipeline(pressure_pipeline_);
    // Healthy Shutdown retains raw routing-observer lifetimes. Observers must
    // have left before destruction, as for an ordinary healthy closed DB.
    if (shutdown_io_.terminal_routing_stop()) RetireTerminalRouting();
}

Database::CompactionConcurrencyStats
Database::GetCompactionConcurrencyStats() const {
    CompactionExecutor::Stats executor;
    if (compaction_executor_ != nullptr)
        executor = compaction_executor_->GetStats();
    return {
        active_compaction_work_.load(std::memory_order_relaxed),
        peak_compaction_work_.load(std::memory_order_relaxed),
        compaction_executor_ != nullptr
            ? static_cast<uint64_t>(compaction_executor_->thread_count()) : 0,
        executor.active_workers,
        executor.peak_workers,
        executor.batches,
        executor.tasks,
        route_visibility_transitions_.load(std::memory_order_relaxed),
        route_visibility_wait_ns_.load(std::memory_order_relaxed),
        route_visibility_hold_ns_.load(std::memory_order_relaxed),
        retired_reader_wait_ns_.load(std::memory_order_relaxed),
    };
}

Database::RouteTransientMemoryStats
Database::GetRouteTransientMemoryStats() const {
    if (compaction_executor_ == nullptr ||
        compaction_executor_->route_pipeline() == nullptr) {
        return {};
    }
    const auto stats =
        compaction_executor_->route_pipeline()->GetRouteMemoryStats();
    return {
        stats.sequence,
        stats.scratch_reserved_live_bytes,
        stats.scratch_reserved_peak_bytes,
        stats.map_debt_reserved_live_bytes,
        stats.map_debt_reserved_peak_bytes,
        stats.map_transient_reserved_live_bytes,
        stats.map_transient_reserved_peak_bytes,
        stats.gate_reserved_live_bytes,
        stats.gate_reserved_peak_bytes,
    };
}

Database::MemtableMemoryStats Database::GetMemtableMemoryStats() const {
    MemtableMemoryStats out;
    {
        SharedActiveSetLock lock(shutdown_io_, active_set_mutex_);
        if (MemtableSet* active = active_memtable_set_.load(std::memory_order_acquire)) {
            out.active = active->GetMemoryUsage();
            out.active_sets = 1;
        }
    }
    {
        std::lock_guard<std::mutex> lock(flush_queue_mutex_);
        for (const auto& item : flush_queue_) {
            if (item.first) {
                out.immutable += item.first->GetMemoryUsage();
                ++out.immutable_sets;
            }
        }
        for (const MemtableSet* set : flushing_sets_) {
            if (set) {
                out.immutable += set->GetMemoryUsage();
                ++out.immutable_sets;
            }
        }
        // Batch publication transfers private ownership into this queue.
        // Sample both sides under the same lock order as that handoff so
        // moving an image cannot make it disappear between the two samples.
        std::lock_guard<std::mutex> batch_lock(batch_state_mutex_);
        for (const MemtableSet* set : {preparing_batch_set_, batch_empty_predecessor_}) {
            if (set) {
                out.prepared += set->GetMemoryUsage();
                ++out.prepared_sets;
            }
        }
    }
    {
        IoAdmissionLock<std::unique_lock<std::mutex>> lock(shutdown_io_, memtable_prepare_mutex_);
        if (prepared_memtable_set_) {
            out.prepared += prepared_memtable_set_->GetMemoryUsage();
            ++out.prepared_sets;
        }
    }
    out.pooled = memtable_recyclers_->tables.GetMemoryStats();
    out.recycled_slab_bytes = memtable_recyclers_->slabs.HeldBytes();
    return out;
}

size_t Database::TierBacklogLocked(uint32_t tier) const {
    // Complete runs in this tier that no merge has claimed. INFORMATIONAL ONLY (the
    // diag prints backlog+claimed so a full tier's reason is visible); the invariant
    // below is enforced on the PHYSICAL count. Caller must hold compacting_mutex_.
    const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(tier);
    size_t backlog = 0;
    for (const auto& r : runs)
        if (!compacting_ids_.count(r.id)) ++backlog;
    return backlog;
}

bool Database::FusedL0GenerationReady() const {
    // FUSED-L0-DISABLED (2026-11-03): never ready; fused_sets stays empty.
#if 0  // FUSED-L0-DISABLED
    if (!config_.size_tiered || !config_.fused_l0_promotion ||
        batch_write_active_.load(std::memory_order_acquire) ||
        force_flush_active_.load(std::memory_order_acquire) ||
        cache_idle_write_drain_.load(std::memory_order_acquire))
        return false;

    const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(0);
    if (runs.empty() || !runs.front().generation_seq.has_value()) return false;

    const uint64_t generation = *runs.front().generation_seq;
    std::vector<uint8_t> present(config_.k_l0, 0);
    for (const auto& run : runs) {
        if (!run.generation_seq.has_value() ||
            *run.generation_seq != generation)
            break;
        if (run.generation_slot.has_value()) {
            const uint32_t first = *run.generation_slot;
            if (first >= present.size()) continue;
            const uint32_t span = std::min<uint32_t>(
                std::max<uint32_t>(1, run.generation_span),
                static_cast<uint32_t>(present.size()) - first);
            const uint32_t last = first + span;
            for (uint32_t slot = first; slot < last; ++slot)
                present[slot] = 1;
        }
    }

    std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
    for (const auto& queued : flush_queue_) {
        MemtableSet* set = queued.first;
        if (set == nullptr || set->L0GenerationSeq() != generation) continue;
        if (set->L0GenerationSlot() < present.size())
            present[set->L0GenerationSlot()] = 1;
    }
    return !present.empty() &&
           std::all_of(present.begin(), present.end(),
                       [](uint8_t value) { return value != 0; });
#endif  // FUSED-L0-DISABLED
    return false;
}

bool Database::L0GenerationReadyOnDisk() const {
    const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(0);
    if (runs.empty() || !runs.front().generation_seq.has_value()) return false;
    const uint64_t generation = *runs.front().generation_seq;
    std::vector<uint8_t> present(config_.k_l0, 0);
    for (const auto& run : runs) {
        if (!run.generation_seq.has_value() ||
            *run.generation_seq != generation)
            break;
        if (!run.generation_slot.has_value()) continue;
        const uint32_t first = *run.generation_slot;
        if (first >= present.size()) continue;
        const uint32_t span = std::min<uint32_t>(
            std::max<uint32_t>(1, run.generation_span),
            static_cast<uint32_t>(present.size()) - first);
        const uint32_t last = first + span;
        for (uint32_t slot = first; slot < last; ++slot)
            present[slot] = 1;
    }
    return !present.empty() &&
           std::all_of(present.begin(), present.end(),
                       [](uint8_t value) { return value != 0; });
}

std::vector<std::vector<uint8_t>> Database::RangeSplitPoints(const std::vector<uint8_t>& begin,
                                                             const std::vector<uint8_t>& end,
                                                             size_t parts) const {
    std::vector<std::vector<uint8_t>> splits;
    if (parts < 2) return splits;
    std::vector<std::shared_ptr<const BucketMetadata>> runs;
    {
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        runs.reserve(bucket_metadata_.size());
        for (const auto& [id, md] : bucket_metadata_) runs.push_back(md);
    }
    const auto less = [](const auto& a, const auto& b) {
        return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end());
    };
    // Candidate boundaries: every run's inter-chunk separators inside the
    // range (already resident metadata, one per chunk of a few MB).
    std::vector<std::vector<uint8_t>> candidates;
    for (const auto& md : runs) {
        if (!md) continue;
        const auto& separators = md->chunk_separators;
        auto at = std::upper_bound(separators.begin(), separators.end(), begin, less);
        for (; at != separators.end() && less(*at, end); ++at) candidates.emplace_back(at->begin(), at->end());
    }
    std::sort(candidates.begin(), candidates.end(), less);
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    const uint64_t total = ApproximateDiskBytes(begin, end);
    if (candidates.empty() || total == 0) return splits;
    // Balance bytes across all runs: for each fraction i/parts, the first
    // candidate whose estimated prefix size reaches it.
    size_t from = 0;
    for (size_t i = 1; i < parts && from < candidates.size(); ++i) {
        const uint64_t target = total / parts * i;
        size_t lo = from, hi = candidates.size();
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (ApproximateDiskBytes(begin, candidates[mid]) < target) lo = mid + 1; else hi = mid;
        }
        if (lo == candidates.size()) break;
        splits.push_back(candidates[lo]);
        from = lo + 1;
    }
    return splits;
}

std::vector<size_t> Database::RunsPerTier() const {
    std::vector<size_t> out;
    if (!bucket_id_allocator_) return out;
    const size_t n = bucket_id_allocator_->NumTiers();
    out.reserve(n);
    for (size_t t = 0; t < n; ++t) {
        out.push_back(t == 0
            ? bucket_id_allocator_->GetPhysicalRunCountInTier(0)
            : bucket_id_allocator_->GetCompleteRunsInTier(static_cast<uint32_t>(t)).size());
    }
    return out;
}
void Database::NoteWriteActivity() {
    last_write_activity_ns_.store(
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count()),
        std::memory_order_relaxed);
}
void Database::ObserveScanFoldPolicy(uint64_t now_ns) const {
    std::lock_guard<std::mutex> lock(scan_fold_mutex_);
    // Coordinators and the optional-I/O gate timestamp before taking this
    // lock. A delayed caller must not erase a newer foreground observation.
    if (now_ns <= scan_fold_sample_ns_) return;
    if (!scan_fold_policy_.NeedsSample(now_ns)) return;
    ScanFoldPolicy::Sample sample;
    sample.now_ns = now_ns;
    sample.scans = scan_stat_completed_.load(std::memory_order_relaxed);
    sample.gets = get_segs_[kGetTotal].count.load(std::memory_order_relaxed);
    sample.runs = scan_stat_completed_runs_.load(std::memory_order_relaxed);
    sample.pages = scan_stat_pages_.load(std::memory_order_relaxed);
    sample.get_pages = stat_get_page_reads_.load(std::memory_order_relaxed);
    // Per-database foreground traffic, independent of optional instrumentation
    // and of the process-global counters of any other database instance.
    sample.scan_io_pages = scan_stat_device_bytes_.load(std::memory_order_relaxed) / 4096;
    sample.get_io_pages = sample.get_pages;
    for (const auto& counter : foreground_write_counters_) {
        sample.writes += counter.operations.load(std::memory_order_relaxed);
        sample.write_bytes += counter.bytes.load(std::memory_order_relaxed);
    }
    sample.write_pressure_pct = WritePressurePct();
    sample.geometry_epoch = tier_geometry_epoch_.load(std::memory_order_acquire);
    // Interference feedback is product behavior. Diagnostic builds and other
    // databases must not determine whether this instance can observe service.
    sample.scan_io_ns = scan_stat_device_ns_.load(std::memory_order_relaxed);
    sample.scan_io_ops = scan_stat_device_ops_.load(std::memory_order_relaxed);
    sample.outstanding_scan_transfers = scan_compaction_pressure_.OutstandingScans();
    sample.get_io_ns = stat_get_device_ns_.load(std::memory_order_relaxed);
    sample.get_io_ops = stat_get_device_ops_.load(std::memory_order_relaxed);
    timespec cpu{};
    if (::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) != 0) return;
    sample.process_cpu_ns = static_cast<uint64_t>(cpu.tv_sec) * 1000000000ull + cpu.tv_nsec;
    static const uint32_t cpu_count = std::max(1u, std::thread::hardware_concurrency());
    sample.cpu_count = cpu_count;
    sample.merge_active = in_flight_compactions_.load(std::memory_order_relaxed) != 0;
    scan_fold_policy_.Observe(sample);
    scan_fold_sample_ns_ = now_ns;
    PublishScanCompactionPressureLocked();
}
void Database::PublishScanCompactionPressureLocked() const {
    if (IoScheduler::Instance().mode() != IoScheduler::Mode::kPressure) return;
    ScanFoldPolicy::Target target;
    target.removed_runs = static_cast<uint32_t>(
        std::min<uint64_t>(scan_compaction_removed_runs_, UINT32_MAX));
    const double total = scan_fold_policy_.ScanPressure() +
        scan_fold_policy_.PointPressure() + 2 * scan_fold_policy_.WriteBytesPerSecond();
    const double pressure = total > 0
        ? scan_fold_policy_.ReliefBytesPerSecond(target) / total /
            std::max(1.0, scan_fold_policy_.GetServiceRatio())
        : 0;
    scan_compaction_pressure_.SetPressure(pressure);
    pressure_pipeline_.SetFoldRelief(pressure);
}
void Database::ChangeScanCompactionRuns(int64_t change) const {
    std::lock_guard<std::mutex> lock(scan_fold_mutex_);
    if (change < 0) {
        const uint64_t removed = static_cast<uint64_t>(-change);
        if (scan_compaction_removed_runs_ < removed) std::abort();
        scan_compaction_removed_runs_ -= removed;
    } else {
        scan_compaction_removed_runs_ += static_cast<uint64_t>(change);
    }
    PublishScanCompactionPressureLocked();
}
bool Database::IdleFoldEligible() const {
    if (optional_compaction_closed_.load(std::memory_order_acquire) ||
        config_.fold_idle_ms == 0) return false;
    const uint64_t now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    // Keep observing during required work so interference never becomes the
    // healthy baseline and workload switches discard obsolete scan demand.
    ObserveScanFoldPolicy(now);
    if (scan_optional_l0_generation_.load(std::memory_order_relaxed) != 0) return false;
    if (flush_queue_len_.load(std::memory_order_relaxed) != 0) return false;
    if (in_flight_flushes_.load(std::memory_order_relaxed) != 0) return false;
    if (in_flight_compactions_.load(std::memory_order_relaxed) != 0) return false;
    if (L0GenerationReadyOnDisk()) return false;   // the normal path owns that
    std::lock_guard<std::mutex> lock(scan_fold_mutex_);
    return scan_fold_policy_.Eligible();
}
bool Database::PlanIdleL0CloseLocked(IdleL0ClosePlan* plan) const {
    if (config_.fold_idle_ms == 0 || config_.fold_l0_min_runs == 0) return false;
    // Closing an ACTIVE generation deliberately creates a short flush, unlike
    // coalescing already-complete disk runs. Keep its anti-trickle quiet guard
    // local: a recent publication must not veto every other topology target.
    const uint64_t now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    const uint64_t last = last_write_activity_ns_.load(std::memory_order_relaxed);
    if (now < last || now - last < static_cast<uint64_t>(config_.fold_idle_ms) * 1000000ull)
        return false;
    // A voluntary close must not manufacture a capacity cascade merely to
    // obtain its own output slot. The global planner can first free tier 1.
    if (bucket_id_allocator_->NumTiers() < 2 || !TierHasRoomFor(1)) return false;
    const uint32_t k = config_.k_l0;
    // The oldest L0 generation on disk must be the OPEN one: partial, and the
    // active set must be its next slot. Anything else is either complete
    // (ordinary merge) or not ours to touch.
    const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(0);
    if (runs.size() < 2 || !runs.front().generation_seq.has_value()) return false;
    const uint64_t gen = *runs.front().generation_seq;
    std::vector<uint8_t> present(k, 0);
    for (const auto& r : runs) {
        if (!r.generation_seq || *r.generation_seq != gen) return false;  // two generations on disk
        if (!r.generation_slot) continue;
        const uint32_t first = *r.generation_slot;
        if (first >= k) continue;
        const uint32_t span = std::min<uint32_t>(std::max<uint32_t>(1, r.generation_span), k - first);
        for (uint32_t s = first; s < first + span; ++s) present[s] = 1;
    }
    const size_t filled = static_cast<size_t>(std::count(present.begin(), present.end(), uint8_t{1}));
    if (filled >= k || filled < config_.fold_l0_min_runs) return false;
    uint32_t next_slot = 0;
    while (next_slot < k && present[next_slot]) ++next_slot;
    if (next_slot >= k) return false;
    for (uint32_t s = next_slot; s < k; ++s) if (present[s]) return false;  // holes: not ours
    MemtableSet* active = active_memtable_set_.load(std::memory_order_relaxed);
    if (active == nullptr) return false;
    if (active->L0GenerationSeq() != gen || active->L0GenerationSlot() != next_slot) return false;
    uint64_t active_bytes = 0;
    for (Memtable* mt : active->GetMemtables()) active_bytes += mt->GetSize();
    if (active_bytes == 0) return false; // nothing to flush; the generation stays open
    {
        std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
        if (!flush_queue_.empty()) return false;
    }
    if (in_flight_flushes_.load(std::memory_order_relaxed) != 0) return false;
    // Account for the new flush plus the closed generation's read+write
    // promotion in the topology-wide cost comparison. No filesystem calls or scan
    // hot-path work: publication caches this scalar.
    uint64_t disk_pages = 0;
    {
        std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
        for (const auto& run : runs) {
            const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
            if (found == bucket_metadata_.end() || !found->second ||
                found->second->data_pages() == 0) return false;
            const uint64_t pages = found->second->data_pages();
            if (pages > UINT64_MAX - disk_pages) return false;
            disk_pages += pages;
        }
    }
    uint64_t resident_pages = 0;
    if (config_.rolling_bottom && CanGrowYoungResident(0, true)) {
        const auto residents = bucket_id_allocator_->GetCompleteRunsInTier(1);
        std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
        if (!residents.empty()) {
            const auto found = bucket_metadata_.find(static_cast<uint16_t>(residents.back().id));
            if (found != bucket_metadata_.end() && found->second)
                resident_pages = found->second->data_pages();
        }
    }
    const unsigned __int128 estimated =
        (static_cast<unsigned __int128>(disk_pages) + resident_pages) * 2u +
        ((static_cast<unsigned __int128>(active_bytes) + 4095u) / 4096u) * 3u;
    if (estimated > UINT64_MAX || gen == UINT64_MAX || gen + 1 > UINT64_MAX / k) return false;
    // Compare the pre-close topology with the final promoted run: the active
    // memtable was not a disk run, so closing N disk runs removes N-1, not N.
    *plan = {gen, next_slot, static_cast<uint32_t>(filled),
             {static_cast<uint64_t>(estimated),
              static_cast<uint32_t>(runs.size() - 1 + (resident_pages != 0))},
             tier_geometry_epoch_.load(std::memory_order_acquire), resident_pages};
    return true;
}

bool Database::TryCloseL0GenerationIdle(const IdleL0ClosePlan& planned) {
    ActiveSetLock lock(shutdown_io_, active_set_mutex_);
    IdleL0ClosePlan actual;
    if (!PlanIdleL0CloseLocked(&actual) || actual.generation != planned.generation ||
        actual.next_slot != planned.next_slot || actual.target.work_pages != planned.target.work_pages ||
        actual.target.removed_runs != planned.target.removed_runs ||
        actual.resident_pages != planned.resident_pages) return false;
    {
        // Serialize just the claim with other optional jobs. Never retain this
        // mutex across writer/flush drain, allocation, or publication waits.
        std::lock_guard<std::mutex> claim_lock(compacting_mutex_);
        if (tier_geometry_epoch_.load(std::memory_order_acquire) != planned.geometry_epoch ||
            geometric_deepening_pending_.load(std::memory_order_acquire)) return false;
        if (!IdleFoldEligible()) return false;
        std::lock_guard<std::mutex> policy_lock(scan_fold_mutex_);
        if (!scan_fold_policy_.CanStart(actual.target)) return false;
        scan_optional_l0_resident_pages_.store(actual.resident_pages, std::memory_order_relaxed);
        scan_optional_l0_generation_.store(actual.generation + 1, std::memory_order_release);
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[scan-fold-policy] source-tier=0 close-l0=1 estimated-work-pages="
                      << actual.target.work_pages << " removed-runs=" << actual.target.removed_runs
                      << " scan-rate=" << scan_fold_policy_.ScanRate()
                      << " get-rate=" << scan_fold_policy_.GetRate()
                      << " scan-read-bytes-per-sec=" << scan_fold_policy_.ScanReadBytesPerSecond()
                      << " avoidable-scan-bytes-per-sec=" << scan_fold_policy_.AvoidableScanBytesPerSecond()
                      << " point-read-bytes-per-sec=" << scan_fold_policy_.PointPressure()
                      << " relief-per-work-page=" << scan_fold_policy_.ReliefPerWorkPage(actual.target) << '\n';
        });
    }
    const uint64_t gen = actual.generation;
    const uint32_t k = config_.k_l0, next_slot = actual.next_slot, filled = actual.filled;
    MemtableSet* active = active_memtable_set_.load(std::memory_order_relaxed);
    std::string wal_file_path;
    {
        std::lock_guard<std::mutex> wal_lock(wal_mutex_);
        if (wal_) wal_file_path = current_wal_file_path_;
    }
    WaitForImmutableMemtableSlot();
    MemtableSet* sealing = active;
    sealing->Lock();
    WaitForWriterSlots(sealing);
    sealing->SetL0SpanOverride(k - next_slot);
    const size_t successor_shards = sealing->GetCount();
    {
        std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
        auto readable = PrepareReadableMemoryLocked(sealing);
        flush_queue_.push_back({sealing, wal_file_path});
        readable.Commit();
        AccountImmutableMemtableSet();
        flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
        active_memtable_set_ = nullptr;
    }
    // The next set opens generation gen+1 at slot 0.
    const uint64_t want = (gen + 1) * static_cast<uint64_t>(k);
    uint64_t cur = next_l0_set_ordinal_.load(std::memory_order_relaxed);
    while (cur < want &&
           !next_l0_set_ordinal_.compare_exchange_weak(cur, want, std::memory_order_relaxed)) {}
    active_memtable_set_ = AcquirePreparedMemtableSet(
        AdaptiveSetBytes(), successor_shards);
    RotateWALAsync();
    compaction_cv_.notify_all();
    flush_backlog_cv_.notify_all();
    stat_l0_closes_.fetch_add(1, std::memory_order_relaxed);
    NoteWriteActivity();
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[tiering] idle-l0-close generation=" << gen << " filled=" << filled
                  << " sealed_slot=" << next_slot << " span=" << (k - next_slot) << std::endl;
    });
    return true;
}

std::vector<ScanFoldPlan> Database::SnapshotScanFoldTopology(size_t num_tiers) const {
    std::vector<std::vector<BucketIdAllocator::TierRun>> runs(num_tiers);
    std::vector<ScanFoldLevel> levels(num_tiers);
    std::vector<size_t> physical(num_tiers);
    for (size_t t = 0; t < num_tiers; ++t) {
        runs[t] = bucket_id_allocator_->GetCompleteRunsInTier(static_cast<uint32_t>(t));
        physical[t] = bucket_id_allocator_->GetPhysicalRunCountInTier(static_cast<uint32_t>(t));
        levels[t].runs = static_cast<uint32_t>(runs[t].size());
        levels[t].fanout = RunsPerMergeForTier(static_cast<uint32_t>(t));
        levels[t].complete = physical[t] == runs[t].size();
        levels[t].output_has_room = t + 1 < num_tiers &&
            TierHasRoomFor(static_cast<uint32_t>(t + 1));
    }
    {
        // One metadata snapshot for the whole topology. Cached payload sizes
        // exclude sparse ordinal holes; no filesystem calls or per-key work.
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        for (size_t t = 0; t < num_tiers; ++t) {
            for (const auto& run : runs[t]) {
                const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
                if (found == bucket_metadata_.end() || !found->second ||
                    found->second->leading_partial || !found->second->published_key_ranges.empty() ||
                    found->second->data_pages() == 0 ||
                    found->second->data_pages() > UINT64_MAX - levels[t].pages) {
                    levels[t].complete = false;
                    break;
                }
                levels[t].pages += found->second->data_pages();
                levels[t].youngest_pages = found->second->data_pages();
                levels[t].largest_pages = std::max(levels[t].largest_pages, found->second->data_pages());
            }
        }
    }
    const char* enabled = std::getenv("AXIOM_PRETERMINAL_FOLD");
    const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
    if (num_tiers >= 5 && (geometric_front_insertion_enabled_ || config_.rolling_bottom) &&
        enabled && std::strcmp(enabled, "1") == 0 &&
        streaming && std::strcmp(streaming, "1") == 0 &&
        trl_map_ && compaction_executor_ && compaction_executor_->route_pipeline()) {
        for (size_t t = 2; t + 2 < num_tiers; ++t)
            levels[t].grouped_source_legal = true;
    }
    if (config_.rolling_bottom && num_tiers >= 4 && enabled &&
        std::strcmp(enabled, "1") == 0 && streaming && std::strcmp(streaming, "1") == 0) {
        // No tiny penultimate cohort can cascade into a bottom rewrite.
        levels[num_tiers - 2].promotion_blocked = RollingPreterminalNeedsMass();
        if (trl_map_ && compaction_executor_ && compaction_executor_->route_pipeline())
            for (size_t t = 1; t + 1 < num_tiers; ++t)
                levels[t].sibling_coalescence_legal = TierHasRoomFor(static_cast<uint32_t>(t));
        // Upper edges use the next tier as their size reference. At the
        // bottom, the older sibling supplies that reference. L0 is priced
        // by its generation-close planner, including any resident rewritten.
        for (size_t feeder = 0; feeder + 1 < num_tiers; ++feeder) {
            const bool bottom_destination = feeder + 2 == num_tiers;
            if (feeder >= 1 && !bottom_destination)
                levels[feeder].grouped_resident_legal =
                    CanGrowYoungResident(static_cast<uint32_t>(feeder), true, true);
            if (!CanGrowYoungResident(static_cast<uint32_t>(feeder), true)) continue;
            // Offer actual growth jobs alongside downstream coalescing. The
            // possibility of a future upstream arrival is not a dependency:
            // it must not veto a runnable job when that feeder is empty or
            // still accumulating its batch. Full-cost ranking chooses among
            // real jobs; the independent bottom mass guard remains above.
            if (feeder == 0) continue; // L0 generation-close owns this edge.
            const bool ready = RollingGrowthScanBatchReady(levels[feeder].pages,
                levels[feeder + 1].youngest_pages,
                RunsPerMergeForTier(static_cast<uint32_t>(feeder + 1)),
                levels[feeder].runs, RunsPerMergeForTier(static_cast<uint32_t>(feeder)));
            levels[feeder].rolling_growth = ready;
            // This replaces the small bottom sibling, not the large reference
            // run. The promotion mass guard must not veto that growth job.
            levels[feeder].promotion_blocked = bottom_destination
                ? !ready : levels[feeder].promotion_blocked || !ready;
        }
    }
    if (num_tiers >= 4 && geometric_front_insertion_enabled_ &&
        enabled && std::strcmp(enabled, "1") == 0 &&
        streaming && std::strcmp(streaming, "1") == 0 &&
        trl_map_ && compaction_executor_ && compaction_executor_->route_pipeline()) {
        const size_t t = num_tiers - 3;
        const auto& residents = runs[t + 1];
        bool legal = !runs[t].empty() && (residents.size() == 1 || residents.size() == 2) &&
            runs.back().size() == 1 && physical[t] == runs[t].size() &&
            physical[t + 1] == residents.size() && physical.back() == 1 &&
            RunsPerMergeForTier(static_cast<uint32_t>(t + 1)) == 2 &&
            TierAddressableWindow(static_cast<uint32_t>(t + 1)) == 2;
        if (legal) {
            CompactionCohortOrder resident_order, incoming_order;
            resident_order.Observe(residents.back().min_seq, residents.back().max_seq);
            for (const auto& run : runs[t]) incoming_order.Observe(run.min_seq, run.max_seq);
            legal = resident_order.StrictlyBefore(incoming_order);
        }
        levels[t].resident_growth_legal = legal;
    }
    if (!config_.rolling_bottom && num_tiers >= 3) {
        const size_t t = num_tiers - 2;
        bool legal = runs[t].size() == 2 && runs.back().size() == 1 &&
            levels[t].complete && levels.back().complete &&
            RunsPerMergeForTier(static_cast<uint32_t>(t)) == 2 &&
            TierAddressableWindow(static_cast<uint32_t>(t)) == 2;
        if (legal) {
            CompactionCohortOrder resident_order, incoming_order;
            resident_order.Observe(runs.back().front().min_seq, runs.back().front().max_seq);
            for (const auto& run : runs[t]) incoming_order.Observe(run.min_seq, run.max_seq);
            legal = resident_order.StrictlyBefore(incoming_order);
        }
        levels[t].bottom_fold_legal = legal;
    }
    if (config_.rolling_bottom && config_.rolling_oversized_fold && num_tiers >= 3) {
        const size_t t = num_tiers - 2;
        bool legal = levels[t].complete && levels.back().complete &&
            !runs[t].empty() && runs.back().size() == 1 &&
            TierAddressableWindow(static_cast<uint32_t>(t + 1)) == 2 &&
            ShouldFoldOversizedIncoming(levels[t].pages, levels.back().pages) &&
            UpperCompactionFusionReadChunkBytes(runs[t].size(), runs[t].size() + 1u,
                SortedRunReader::ResidentBufferBytes(false)) != 0;
        if (legal) {
            CompactionCohortOrder resident_order, incoming_order;
            resident_order.Observe(runs.back().front().min_seq, runs.back().front().max_seq);
            for (const auto& run : runs[t]) incoming_order.Observe(run.min_seq, run.max_seq);
            legal = resident_order.StrictlyBefore(incoming_order);
        }
        // This snapshot reserves nothing. The claim repeats the existing
        // resident selector while source and destination ownership are locked.
        levels[t].oversized_resident_legal = legal;
    }
    ScanFoldPolicy pressure;
    {
        std::lock_guard<std::mutex> lock(scan_fold_mutex_);
        pressure = scan_fold_policy_;
    }
    auto plans = PlanScanFolds(levels, config_.fold_min_runs, !config_.rolling_bottom, &pressure);
    auto grouped = PlanGroupedScanFolds(levels, config_.fold_min_runs, &pressure);
    plans.insert(plans.end(), grouped.begin(), grouped.end());
    auto siblings = PlanSiblingScanFolds(levels, config_.fold_min_runs);
    plans.insert(plans.end(), siblings.begin(), siblings.end());
    return plans;
}

bool Database::UpstreamNeedsRoom(uint32_t tier) const {
    if (tier == 0) return L0GenerationReadyOnDisk();
    if (tier == 1) return L0GenerationReadyOnDisk() || FusedL0GenerationReady();
    const uint32_t capacity = RunsPerMergeForTier(tier - 1);
    return capacity != 0 && bucket_id_allocator_->GetCompleteRunsInTier(tier - 1).size() >= capacity;
}

bool Database::CanGrowYoungPreterminal(uint32_t feeder_tier) const {
    return CanGrowYoungResident(feeder_tier, false);
}

bool Database::CanGrowYoungResident(uint32_t feeder_tier, bool scan_driven,
                                    bool grouped) const {
    const char* enabled = std::getenv("AXIOM_PRETERMINAL_FOLD");
    const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
    const size_t tiers = bucket_id_allocator_->NumTiers();
    const bool penultimate = static_cast<size_t>(feeder_tier) + 3 == tiers;
    const bool bottom_destination = config_.rolling_bottom &&
        static_cast<size_t>(feeder_tier) + 2 == tiers;
    if ((!geometric_front_insertion_enabled_ && !config_.rolling_bottom) ||
        (!scan_driven && (feeder_tier == 0 || (!penultimate && !bottom_destination))) ||
        (!config_.rolling_bottom && !penultimate) ||
        enabled == nullptr || std::strcmp(enabled, "1") != 0 ||
        streaming == nullptr || std::strcmp(streaming, "1") != 0 ||
        (static_cast<size_t>(feeder_tier) + 2 >= tiers && !bottom_destination) ||
        (bottom_destination && grouped) || !trl_map_ ||
        !compaction_executor_ || !compaction_executor_->route_pipeline()) return false;
    const auto source = bucket_id_allocator_->GetCompleteRunsInTier(feeder_tier);
    const auto residents = bucket_id_allocator_->GetCompleteRunsInTier(feeder_tier + 1);
    const auto bottom = bottom_destination ? std::vector<BucketIdAllocator::TierRun>{}
        : bucket_id_allocator_->GetCompleteRunsInTier(feeder_tier + 2);
    const auto range = bucket_id_allocator_->TierRange(feeder_tier + 1);
    if (config_.rolling_bottom) {
        const uint32_t fanout = TierAddressableWindow(feeder_tier + 1);
        if (residents.empty() || residents.size() > fanout ||
            (!bottom_destination && bottom.empty()) ||
            fanout < 2 ||
            (residents.size() == fanout && fanout >= range.second - range.first + 1u) ||
            bucket_id_allocator_->GetPhysicalRunCountInTier(feeder_tier) != source.size() ||
            bucket_id_allocator_->GetPhysicalRunCountInTier(feeder_tier + 1) != residents.size() ||
            (!bottom_destination &&
             bucket_id_allocator_->GetPhysicalRunCountInTier(feeder_tier + 2) != bottom.size())) return false;
        CompactionCohortOrder older, newer;
        older.Observe(residents.back().min_seq, residents.back().max_seq);
        for (const auto& run : source) newer.Observe(run.min_seq, run.max_seq);
        if (!source.empty() && !older.StrictlyBefore(newer)) return false;
        uint64_t cohort = 0, youngest = 0, reference = 0, incoming = 0;
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        for (const auto* runs : {&source, &residents, &bottom}) {
            for (const auto& run : *runs) {
                const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
                if (found == bucket_metadata_.end() || !found->second ||
                    found->second->sstable_ids.empty() || found->second->leading_partial ||
                    !found->second->published_key_ranges.empty()) return false;
                const uint64_t pages = found->second->data_pages();
                if (pages == 0) return false;
                if (runs == &residents) {
                    if (pages > UINT64_MAX - cohort) return false;
                    cohort += pages;
                    youngest = pages;
                    if (bottom_destination && run.id != residents.back().id)
                        reference = std::max(reference, pages);
                } else if (runs == &bottom) reference = std::max(reference, pages);
                else {
                    if (pages > UINT64_MAX - incoming) return false;
                    incoming += pages;
                }
            }
        }
        // Empty feeder: suppress a premature bottom cascade while waiting for
        // real arrivals, not a runnable job. Scheduler claims still require
        // an actual complete input cohort and ordinary progress/scan pressure.
        if (grouped) return scan_driven && !source.empty() && residents.size() < fanout;
        // With a free destination slot, mandatory growth must beat creating
        // an independent normally sized output. A next-tier reference can
        // prescribe a target just above R even when R already matches what
        // the actual source produces, causing an unnecessary full rewrite.
        // Full destinations still need their bounded progress path. Optional
        // scans separately pay for resident work through measured read savings.
        if (!scan_driven && residents.size() < fanout)
            return ShouldGrowResidentByIncomingSize(incoming,
                static_cast<uint32_t>(source.size()), RunsPerMergeForTier(feeder_tier),
                youngest);
        if (bottom_destination)
            return ShouldGrowRollingBottomSibling(reference, youngest,
                                                   residents.size(), fanout);
        return ShouldGrowRollingPreterminal(reference, cohort, youngest,
                                            residents.size(), fanout);
    }
    if (TierAddressableWindow(feeder_tier + 1) != 2) return false;
    if (source.empty() || residents.size() != 2 || bottom.size() != 1 ||
        range.second - range.first < 2) return false;
    CompactionCohortOrder resident_order, incoming_order;
    resident_order.Observe(residents.back().min_seq, residents.back().max_seq);
    for (const auto& run : source) incoming_order.Observe(run.min_seq, run.max_seq);
    if (!resident_order.StrictlyBefore(incoming_order)) return false;
    std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
    auto pages = [&](uint32_t id) {
        const auto found = bucket_metadata_.find(static_cast<uint16_t>(id));
        return found == bucket_metadata_.end() || found->second == nullptr ||
            !found->second->published_key_ranges.empty() ? uint64_t{0} : found->second->data_pages();
    };
    uint64_t incoming = 0;
    for (const auto& run : source) {
        const uint64_t count = pages(run.id);
        if (count == 0 || count > UINT64_MAX - incoming) return false;
        incoming += count;
    }
    const uint64_t young = pages(residents.back().id), older = pages(residents.front().id);
    if (young == 0 || older == 0 || older > UINT64_MAX - young) return false;
    // Age determines which resident can absorb the newer feeder. Size order
    // does not: a young run overtaking its older sibling must not manufacture
    // demand for a whole-bottom rewrite.
    return scan_driven
        ? ShouldFoldPreterminalResident(pages(bottom.front().id), incoming, young, 2)
        : ShouldGrowPreterminalForProgress(pages(bottom.front().id), incoming,
                                           older + young, young, 2);
}

bool Database::TierWantsMerge(uint32_t tier, uint64_t upstream_runs_ahead) const {
    // Full-tier promotion and near-full young-resident growth both follow
    // upstream demand. The scheduler and CompactionQuiescent must agree on
    // what "work remains" means, or the drain waits for a merge the scheduler will never
    // run (a full-but-undemanded tier is now the normal resting state, so the old
    // "any tier at/above k" test would never report quiescence and drains would ride
    // their 600s cap).
    const uint32_t k = RunsPerMergeForTier(tier);
    if (k == 0) return false;
    if (tier == 0) return L0GenerationReadyOnDisk();
    const size_t runs = bucket_id_allocator_->GetCompleteRunsInTier(tier).size();
    // The scheduler can consume K-1 source runs by growing an existing young
    // destination. Include that same required work in drain/reopen decisions,
    // even before its worker has claimed it or finished preparing routing.
    if (runs + 1 >= k && UpstreamNeedsRoom(tier) && CanGrowYoungPreterminal(tier))
        return true;
    if (runs < k) return false;
    const uint32_t k_above = RunsPerMergeForTier(tier - 1);
    if (k_above == 0) return false;
    if (tier == 1 && FusedL0GenerationReady()) return true;
    if (tier - 1 == 0) return L0GenerationReadyOnDisk();

    // upstream_runs_ahead: runs that will have arrived by the time this tier's merge
    // could finish (RequiredMergeRunwayRuns); zero asks about demand present now.
    const size_t upstream_runs =
        bucket_id_allocator_->GetCompleteRunsInTier(tier - 1).size() + upstream_runs_ahead;
    const size_t num_tiers = bucket_id_allocator_->NumTiers();
    if (config_.rolling_bottom && num_tiers >= 4) {
        const uint32_t feeder = static_cast<uint32_t>(num_tiers - 3);
        if (tier + 2u == num_tiers || tier + 1u == num_tiers) {
            // Decide the bottom hold on settled tiers only. A run withdrawn
            // by MarkRunsRetiring stays physical until RemoveRun, and
            // CanGrowYoungResident reads that transient as "cannot grow".
            // Measured in every 5B run: the 562 GB bottom rewrite began
            // inside such a 0.03-0.17 s window of an unrelated feeder fold.
            // The retiring merge's commit wakes the scheduler, so the hold
            // is re-decided on the settled state at once.
            if (!RollingTiersSettled(feeder)) return false;
            // Occupied bottom IDs do not imply comparable run sizes. A small
            // young sibling has an existing bounded replacement path; let
            // incoming work grow it instead of rewriting the large sibling
            // and adding a level. Equal-size full bottoms still progress.
            if (tier + 1u == num_tiers && CanGrowYoungResident(tier - 1, false))
                return false;
            // Required incoming work remains due by count. A destination
            // with a small bottom sibling consumes that work through growth;
            // otherwise the existing required promotion/deepening path runs.
            // Optional plain promotions and carries keep their mass guard.
        }
    }
    if (!config_.rolling_bottom && static_cast<size_t>(tier) + 2u == num_tiers) {
        // A lone feeder is not authority to rewrite the whole bottom. Preserve
        // one incoming-run slot of runway once its own upstream needs room,
        // and prefer growing the young value whenever that work is amortized.
        // Scheduler and quiescence use this same decision.
        const bool pressure = upstream_runs >= k_above ||
            (upstream_runs + 1 >= k_above && UpstreamNeedsRoom(tier - 1));
        return pressure && !CanGrowYoungPreterminal(tier - 1);
    }
    return upstream_runs >= k_above;
}

uint32_t Database::RunsPerMergeForTier(uint32_t tier) const {
    // A singleton-format last LOGICAL tier never self-triggers. In rolling
    // mode it is an ordinary K=2 tier, and a full/demanded cohort can promote.
    // Existing graded tiers adopt a deeper tree's wider K only after their
    // next whole-tier merge empties them. The TRL routable span is therefore
    // the authoritative current fanout during a regrading cascade; computing
    // directly from depth would jump 2->4 or 4->8 while the old full cohort was
    // still resident and strand it below the new trigger.
    if (bucket_id_allocator_) {
        const size_t n = bucket_id_allocator_->NumTiers();
        if (!config_.rolling_bottom && n >= 2 &&
            static_cast<size_t>(tier) + 1 == n) return 0;
        if (tier == 0) return config_.k_l0;
        return TierAddressableWindow(tier);
    }
    // K_t graded by distance from the DEEPEST tier, floored at 2 and capped at k_general:
    // 8,4,2 at three tiers, 8,8,4,2 at four, 8,8,8,4,2 at five. Tier 0 keeps k_l0 so the
    // flush-parallelism clamp has a single owner. See DatabaseConfig for why it grades
    // from the bottom rather than from a fixed anchor depth, and why re-grading moves no
    // ids. NOTE the live dependence on NumTiers(): this is meaningless before
    // bucket_id_allocator_ exists, so constructor-time code must not call it.
    return RunsPerMergeForTierOf(tier, bucket_id_allocator_
                                ? bucket_id_allocator_->NumTiers()
                                : static_cast<size_t>(tier) + 1);
}

uint32_t Database::RunsPerMergeForTierOf(uint32_t tier, size_t num_tiers) const {
    // K_t IS A FUNCTION OF DISTANCE FROM THE DEEPEST LEVEL, and therefore RE-GRADES as
    // the tree deepens:
    //     3 levels  ->  8, 4, 2
    //     4 levels  ->  8, 8, 4, 2
    //     5 levels  ->  8, 8, 8, 4, 2
    // deepest gets 2, second-deepest 4, third-deepest 8, capped at k_general.
    //
    // Anchoring it to a FIXED depth instead (what this used to do) cannot work: a tier's
    // K_t is its capacity in runs, so a tier graded to 2 fills and spills immediately and
    // can never be the level that accumulates. The accumulator then ends up wherever K_t
    // is large, which under a static schedule is OUTSIDE the graded region -- measured as
    // the graded level sitting empty (n=0) while a k=8 tier below it held 56M of 81M
    // entries, and the extra levels' chunk tables (sized by slot count, not entries) cost
    // more than the value field saved.
    //
    // Re-grading is free at the moment it is needed. A new deepest level can only be
    // created by a merge CASCADE, and a cascade empties every level it passes through:
    // the deepest merges out (creating the new level), then each level above merges its
    // full contents into the space just freed. Each ends up holding one freshly created
    // run, so the levels whose K_t just changed have no entries to rewrite -- their TRLMap
    // layout can simply be reset at the new valueBits.
    if (tier == 0) return config_.k_l0;
    const uint32_t cap = config_.k_general;
    const size_t deepest = (num_tiers > 0) ? (num_tiers - 1) : 0;
    if (deepest >= tier) {
        const size_t dist = deepest - tier;           // 0 == deepest
        const uint32_t graded = (dist >= 30) ? cap : (1u << (dist + 1));
        return std::max(2u, std::min(cap, graded));
    }
    // tier deeper than the current deepest: only reachable transiently while a tier is
    // being appended. Treat it as the new deepest.
    return 2u;
}

uint32_t Database::TierAddressableWindow(uint32_t tier) const {
    // How many ids this tier can currently NAME, read from the TRLMap level that has to
    // encode them. NOT KForTier: K_t is policy and is computed live from the tier count,
    // so it jumps the moment a tier is appended, whereas a level's span only widens when
    // WidenLevelValueSpace actually runs. Deriving the window from K_t therefore opens it
    // ahead of the span, and an id in that gap matches no level's [valueMin,valueMax] --
    // LevelForValue falls through to its "misconfigured" default and the route is lost.
    // MEASURED: 188-192 missing keys per 50M churn run with the re-grade enabled, and a
    // hard "insert under an unroutable value" throw with it disabled.
    // Taking the bound from the structure that must satisfy it makes the mismatch
    // impossible rather than merely unlikely.
    const auto levels = trl_map_->GetLevelLayout();
    const uint32_t routing_level = RoutingLevelForTier(tier);
    if (routing_level < levels.size()) {
        const auto& c = levels[routing_level].cfg;
        return static_cast<uint32_t>(c.valueMax - c.valueMin) + 1u;
    }
    return config_.k_general;
}

uint64_t Database::ForegroundWriteBytes() const {
    uint64_t bytes = 0;
    for (const auto& counter : foreground_write_counters_)
        bytes += counter.bytes.load(std::memory_order_relaxed);
    return bytes;
}

Database::ForegroundLoad Database::SampleForegroundLoad() {
    const uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    std::lock_guard<std::mutex> lock(foreground_load_mutex_);
    if (foreground_load_ns_ != 0 && now >= foreground_load_ns_ &&
        now - foreground_load_ns_ < CompactionExecutor::kGateRecheckNs)
        return foreground_load_;
    const auto callers = caller_slack_.Sum();
    pressure_pipeline_.SetCallersInside(callers.active);
    const uint64_t writes = ForegroundWriteBytes();
    const uint64_t reads = scan_stat_device_bytes_.load(std::memory_order_relaxed) +
        stat_get_page_reads_.load(std::memory_order_relaxed) * 4096ull;
    if (foreground_load_ns_ != 0 && now > foreground_load_ns_) {
        const double seconds = static_cast<double>(now - foreground_load_ns_) / 1e9;
        const auto& p = foreground_load_callers_;
        auto delta = [](uint64_t a, uint64_t b) { return a >= b ? a - b : 0; };
        const uint64_t inside = delta(callers.inside_ns, p.inside_ns);
        const uint64_t outside = delta(callers.outside_ns, p.outside_ns);
        const uint64_t outside_cpu = std::min(outside, delta(callers.outside_cpu_ns, p.outside_cpu_ns));
        ForegroundLoad load;
        if (callers.calls == p.calls) {
            // No call completed: either nobody calls (idle) or every caller
            // is stuck inside the engine (saturated). The live gauge decides.
            load.idle_share = callers.active == 0 ? 1.0 : 0.0;
        } else {
            const uint64_t total = inside + outside;
            load.idle_share = total == 0 ? 1.0
                : static_cast<double>(outside - outside_cpu) / static_cast<double>(total);
        }
        load.ingest_bps = static_cast<double>(delta(writes, foreground_load_writes_)) / seconds;
        load.foreground_read_bps = static_cast<double>(delta(reads, foreground_load_reads_)) / seconds;
        foreground_load_ = load;
    }
    foreground_load_callers_ = callers;
    foreground_load_writes_ = writes;
    foreground_load_reads_ = reads;
    foreground_load_ns_ = now;
    return foreground_load_;
}

uint64_t Database::L0SlackBytes() const {
    if (!bucket_id_allocator_) return 0;
    // Ingest bytes per future L0 run: the active generation's granted set,
    // i.e. what the next flush will retire. No pipeline budget -> set target.
    uint64_t run_bytes = 0;
    if (memtable_budget_) run_bytes = memtable_budget_->GetSnapshot().last_grant_bytes;
    if (run_bytes == 0) run_bytes = AdaptiveSetBytes();
    // The next L0 merge is due when the generation after the one in flight
    // is complete: two generations of logical runs, counting the claimed one.
    const uint64_t l0_runs = bucket_id_allocator_->GetLogicalRunCountInTier(0);
    const uint64_t l0_due = 2ull * config_.k_l0;
    if (l0_runs >= l0_due) return 0;
    const uint64_t runs = l0_due - l0_runs;
    return run_bytes != 0 && runs > UINT64_MAX / run_bytes ? UINT64_MAX : runs * run_bytes;
}

uint64_t Database::RequiredMergeRunwayRuns(uint32_t tier) {
    // A full tier's merge is demanded once its upstream fills (TierWantsMerge).
    // Started only then, a deep merge begins with just the L0 ring as runway and
    // the writers stop for the rest of it. Its inputs cannot change while the tier
    // is full, so demand is anticipated by exactly the merge's own duration: the
    // upstream runs that will arrive by the time it could finish. The duration is
    // the merge that will actually run -- the tier's runs plus the resident the
    // scheduler's own fold predicates select -- at the last required deep merge's
    // achieved rate. Nothing is anticipated before that rate has been measured.
    if (tier < 2 || !bucket_id_allocator_) return 0;
    if (geometric_deepening_pending_.load(std::memory_order_acquire)) return 0;
    const uint64_t rate = required_merge_work_bps_.load(std::memory_order_relaxed);
    if (rate == 0) return 0;
    const uint32_t k = RunsPerMergeForTier(tier);
    const auto source = bucket_id_allocator_->GetCompleteRunsInTier(tier);
    if (k == 0 || source.size() < k) return 0;
    const auto upstream = bucket_id_allocator_->GetCompleteRunsInTier(tier - 1);
    const bool young_fold = CanGrowYoungPreterminal(tier);
    const auto residents = young_fold ? bucket_id_allocator_->GetCompleteRunsInTier(tier + 1)
                                      : std::vector<BucketIdAllocator::TierRun>{};
    uint64_t resident_bytes = 0;
    if (!young_fold) {
        std::vector<uint32_t> incoming;
        incoming.reserve(source.size());
        for (const auto& run : source) incoming.push_back(run.id);
        std::lock_guard<std::mutex> lock(compacting_mutex_);
        if (const auto selected = SelectOversizedRollingResident(tier, incoming))
            resident_bytes = selected->resident_pages * 4096ull;
    }
    uint64_t source_bytes = 0, upstream_bytes = 0;
    {
        std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
        const auto bytes = [&](uint32_t id) -> uint64_t {
            const auto found = bucket_metadata_.find(static_cast<uint16_t>(id));
            return found != bucket_metadata_.end() && found->second
                ? found->second->data_pages() * 4096ull : 0;
        };
        for (const auto& run : source) source_bytes += bytes(run.id);
        for (const auto& run : upstream) upstream_bytes += bytes(run.id);
        if (!residents.empty()) resident_bytes = bytes(residents.back().id);   // the youngest
    }
    if (source_bytes == 0) return 0;
    // One upstream run's worth of ingest, as the merge pacer counts slack.
    const uint64_t upstream_run_bytes = !upstream.empty()
        ? upstream_bytes / upstream.size()
        : source_bytes / source.size() /
              std::max<uint64_t>(1, RunsPerMergeForTier(tier - 1));
    if (upstream_run_bytes == 0) return 0;
    const double ingest = SampleForegroundLoad().ingest_bps;
    if (!(ingest > 0)) return 0;
    const double work = 2.0 * static_cast<double>(source_bytes + resident_bytes);
    const double arriving = ingest * work / static_cast<double>(rate) -
        static_cast<double>(L0SlackBytes());
    if (arriving <= 0) return 0;
    return static_cast<uint64_t>(std::ceil(arriving / static_cast<double>(upstream_run_bytes)));
}

uint64_t Database::MergeSlackBytes(uint32_t source_tier,
                                   uint64_t upstream_run_bytes) const {
    if (!bucket_id_allocator_) return 0;
    // Ingest bytes per future L0 run: the active generation's granted set,
    // i.e. what the next flush will retire. No pipeline budget -> set target.
    auto saturating_product = [](uint64_t runs, uint64_t bytes) {
        return bytes != 0 && runs > UINT64_MAX / bytes ? UINT64_MAX : runs * bytes;
    };
    uint64_t slack = L0SlackBytes();
    // A source >= 2 claim blocks (source-1) -> source. While geometric
    // deepening is pending no claim of any kind starts, so only L0 slack
    // remains for every in-flight merge.
    if (source_tier >= 2 &&
        !geometric_deepening_pending_.load(std::memory_order_acquire)) {
        const uint32_t upstream = source_tier - 1;
        const uint64_t runs = bucket_id_allocator_->GetPhysicalRunCountInTier(upstream);
        const uint64_t trigger = RunsPerMergeForTier(upstream);
        if (runs < trigger) {
            const uint64_t extra = saturating_product(trigger - runs, upstream_run_bytes);
            slack = extra > UINT64_MAX - slack ? UINT64_MAX : slack + extra;
        }
    }
    return slack;
}

double Database::MergeReliefBytesPerSecond(uint32_t source_tier, uint32_t removed_runs,
                                           uint32_t* runs) const {
    uint64_t total = removed_runs;
    // Tier u-1 queued behind tier u: its runs merge only after u has room,
    // and u gains room only once the merge out of it (ultimately this one)
    // completes. Stop at the first tier that is not waiting.
    if (bucket_id_allocator_) {
        for (uint32_t u = source_tier; u > 0 && UpstreamNeedsRoom(u); --u) {
            const size_t queued = bucket_id_allocator_->GetCompleteRunsInTier(u - 1).size();
            if (queued > 1) total += queued - 1;
        }
    }
    const uint32_t counted = static_cast<uint32_t>(std::min<uint64_t>(total, UINT32_MAX));
    if (runs != nullptr) *runs = counted;
    if (counted == 0) return 0;
    const uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    ObserveScanFoldPolicy(now);
    ScanFoldPolicy::Target target;
    target.removed_runs = counted;
    std::lock_guard<std::mutex> lock(scan_fold_mutex_);
    return scan_fold_policy_.ReliefBytesPerSecond(target);
}

uint32_t Database::TierHardCap(uint32_t tier) const {
    // The tier's HARD run limit, derived from its BUCKET-ID SPACE -- not from k, and not
    // from bytes. Every physical run holds one id out of [lo,hi], and that range is what
    // the TRLMap level's valueBits names; a run with no id cannot be addressed by the map
    // at all. The allocator already enforces this downstream (AllocateForL0's
    // wait-never-drop loop, merges failing resource_unavailable_try_again on a full output
    // range), which converts a structural limit into retry storms. This is the same bound
    // expressed upstream where it can be honoured by admission control.
    //
    // The range IS K_t (s0 = k_l0, s = k_general -- no multiplier, no additive slack), so
    // this returns K_t and there is nothing to subtract. A reservation margin here would
    // reintroduce exactly the discrepancy being removed: it would cap complete runs below
    // the number the level's valueBits can name, so K_t would again mean two different
    // things. In-flight flushes and merge outputs draw from these same K_t ids, and
    // contention for the last free one is resolved by WAITING (the flush gate and the
    // allocator's wait-never-drop loop), not by giving the tier more ids than K_t.
    if (tier == 0)
        return config_.k_l0 * config_.l0_max_generations;
    return TierAddressableWindow(tier);
}

uint32_t Database::L0RoutingLevelForBucket(uint32_t bucket_id) const {
    // Legacy runs all share one routing level; only tiered layouts reserve
    // separate levels for independently live L0 generations.
    if (!config_.size_tiered) return 0;
    // The allocator binds an age to an available physical range. Derive the
    // route from the allocated/claimed ID, never from the logical age clock.
    return (bucket_id - bucket_id_allocator_->TierRange(0).first) /
           std::max<uint32_t>(1, config_.k_l0);
}

uint32_t Database::RoutingLevelForTier(uint32_t tier) const {
    if (tier == 0) return 0;  // callers handling L0 must select its generation
    if (config_.rolling_bottom) return config_.l0_max_generations + tier - 1u;
    const size_t num_tiers = bucket_id_allocator_
        ? bucket_id_allocator_->NumTiers() : 4u;
    if (static_cast<size_t>(tier) + 1 == num_tiers)
        return bottom_routing_level_;
    if (geometric_front_insertion_enabled_) {
        // Base physical order is [L0 generations, K4, K2, bottom]. Every
        // front tier is appended physically after bottom but inserted
        // logically at tier 1. Thus logical extras are the reverse of their
        // physical append order, followed by the unchanged K4 and K2 bases.
        const size_t extras = num_tiers > 4u ? num_tiers - 4u : 0u;
        if (tier >= 1u && static_cast<size_t>(tier) <= extras) {
            return bottom_routing_level_ + static_cast<uint32_t>(
                extras - static_cast<size_t>(tier) + 1u);
        }
        if (static_cast<size_t>(tier) == extras + 1u)
            return config_.l0_max_generations;
        if (static_cast<size_t>(tier) == extras + 2u)
            return config_.l0_max_generations + 1u;
        return UINT32_MAX;
    }
    // The initial two graded tiers precede the physical bottom. Every later
    // graded tier was appended after it, even though it is inserted logically
    // above it in the allocator's tier vector.
    return tier <= 2 ? config_.l0_max_generations + tier - 1
                     : config_.l0_max_generations + tier;
}

bool Database::BottomShouldDeepen() const {
    if (config_.rolling_bottom) return false;
    if (!geometric_deepening_enabled_ || !bucket_id_allocator_ || !trl_map_)
        return false;
    const size_t num_tiers = bucket_id_allocator_->NumTiers();
    if (num_tiers < 4) return false;
    const uint32_t bottom_tier = static_cast<uint32_t>(num_tiers - 1);

    // Do not stack another depth change on an unfinished regrade. Each tier
    // first consumes its old full cohort, then widens while empty; only the
    // completed 8,...,4,2,1 shape is eligible to deepen again.
    for (uint32_t tier = 1; tier < bottom_tier; ++tier) {
        if (TierAddressableWindow(tier) !=
            RunsPerMergeForTierOf(tier, bottom_tier))
            return false;
    }

    const auto levels = trl_map_->GetLevelLayout();
    if (bottom_routing_level_ >= levels.size()) return false;
    uint64_t total = 0;
    for (const auto& level : levels) {
        const uint64_t n = trl_map_->GetLevelPackedEntryCount(level.levelIdx);
        total = total > UINT64_MAX - n ? UINT64_MAX : total + n;
    }
    const uint64_t bottom =
        trl_map_->GetLevelPackedEntryCount(bottom_routing_level_);
    if (bottom == 0 || total == 0) return false;
    return static_cast<unsigned __int128>(bottom) * 4u >=
           static_cast<unsigned __int128>(total) * 3u;
}

bool Database::BottomFoldGuaranteesDeepen() const {
    if (!geometric_front_insertion_enabled_ || !bucket_id_allocator_ ||
        !trl_map_)
        return false;
    const size_t num_tiers = bucket_id_allocator_->NumTiers();
    if (num_tiers < 4u) return false;
    const uint32_t source_tier = static_cast<uint32_t>(num_tiers - 2u);
    const auto source_runs =
        bucket_id_allocator_->GetCompleteRunsInTier(source_tier);
    if (source_runs.empty()) return false;
    uint64_t source_max_seq = 0;
    for (const auto& run : source_runs)
        source_max_seq = std::max(source_max_seq, run.max_seq);
    if (front_deepening_source_max_seq_ &&
        *front_deepening_source_max_seq_ == source_max_seq) {
        return false;
    }
    const uint32_t source_level = RoutingLevelForTier(source_tier);
    const auto levels = trl_map_->GetLevelLayout();
    if (bottom_routing_level_ >= levels.size() || source_level >= levels.size())
        return false;

    uint64_t total = 0;
    for (const auto& level : levels) {
        const uint64_t n = trl_map_->GetLevelPackedEntryCount(level.levelIdx);
        total = total > UINT64_MAX - n ? UINT64_MAX : total + n;
    }
    const uint64_t bottom =
        trl_map_->GetLevelPackedEntryCount(bottom_routing_level_);
    const uint64_t source = trl_map_->GetLevelPackedEntryCount(source_level);
    if (bottom == 0 || source == 0) return false;
    const uint64_t claimed = bottom > UINT64_MAX - source
        ? UINT64_MAX : bottom + source;
    const uint64_t upper = total > claimed ? total - claimed : 0u;
    const uint64_t guaranteed_bottom = std::max(bottom, source);
    const uint64_t guaranteed_total = guaranteed_bottom > UINT64_MAX - upper
        ? UINT64_MAX : guaranteed_bottom + upper;
    return static_cast<unsigned __int128>(guaranteed_bottom) * 4u >=
           static_cast<unsigned __int128>(guaranteed_total) * 3u;
}

bool Database::TierHasRoomFor(uint32_t tier) const {
    // THE INVARIANT (author, 2026-07-26): NO TIER MAY EXCEED ITS OWN K UNDER ANY
    // CIRCUMSTANCES. Enforced at the only place it can be -- run CREATION -- because
    // pacing is advisory: a token bucket slows arrivals but bounds nothing.
    //   flush        -> creates a run in tier 0
    //   merge of t   -> creates a run in tier t+1
    //
    // PHYSICAL count, not the unclaimed backlog. Two reasons, and the second is the
    // decisive one:
    //   1. Every physical run consumes a bucket id from the tier's range, and that range
    //      is what the TRLMap's valueBits names. Addressability is a hard structural
    //      limit -- exceed it and the map cannot route the run at all, which is why
    //      AllocateForL0 already has a wait-never-drop loop and merges can fail with
    //      resource_unavailable_try_again on a full output range.
    //   2. INCREMENTAL COMPACTION (author's stated direction) relocates keys from
    //      shallower to deeper runs and frees each input sstable as it is absorbed. Under
    //      that model an input run is not "consumed at commit" but progressively, so
    //      accounting that treats claimed runs as already-gone cannot be made correct.
    //      Bounding the physical count is the precondition for it.
    //
    // The limit is TierHardCap (id space), NOT k. k is when a tier becomes MERGEABLE and
    // pacing begins; the id range is how many runs can exist at all. Capping at k instead
    // was 7x stricter than the structure requires for tier 0 (4 vs 28 ids) and cost
    // 36% of steady-state throughput (857k -> 545k) for nothing structural.
    const uint32_t k = RunsPerMergeForTier(tier);
    if (k == 0) return true;
    return bucket_id_allocator_->GetPhysicalRunCountInTier(tier) < TierHardCap(tier);
}

uint32_t Database::FlushPressurePct() const {
    if (config_.flush_backlog_slowdown_sets > 0) {
        const size_t q = immutable_memtable_sets_.load(std::memory_order_relaxed);
        const size_t slow = config_.flush_backlog_slowdown_sets;
        const size_t stop = config_.flush_backlog_stop_sets;
        uint32_t p = 0;
        if (stop > 0 && q >= stop) {
            p = 200;
        } else if (q < slow) {
            p = static_cast<uint32_t>(q * 100ull / slow);
        } else if (stop > slow) {
            p = 100u + static_cast<uint32_t>(
                (q - slow) * 100ull / (stop - slow));
        } else {
            // stop==0 disables the hard queue stop while preserving slowdown.
            // stop<=slow has no interpolation interval below its stop point.
            p = 100;
        }
        return p;
    }
    return 0;
}

uint32_t Database::WritePressurePct(uint8_t* src) const {
    // Normalise every downstream stage onto one scale: 100 == that stage's slowdown
    // threshold, 200 == its stop threshold. Returns the worst stage, because the pipeline
    // runs at the speed of its slowest one.
    uint32_t worst = FlushPressurePct();
    if (worst != 0 && src) *src = kBpSrcQueue;
    {
        // Already normalised by TryCompactOneTier: L0 publishes 100 while its
        // inverse admission curve is active and 200 at the physical generation
        // limit; deep tiers publish 199 only when full AND demanded (99 while
        // resting). The flush queue remains an independent bounded-memory stop.
        const uint32_t p = tier_runs_pct_.load(std::memory_order_relaxed);
        if (p > worst) { worst = p; if (src) *src = kBpSrcTier; }
    }
    return worst;
}

void Database::ApplyWriteBackpressure(size_t write_bytes) {
    // Fast path: two relaxed loads and a compare. Unpressured writes pay nothing else.
    uint8_t src = kBpSrcQueue;
    uint32_t pressure = WritePressurePct(&src);
    if (pressure < 100) return;
    auto& local_pace = write_pacer_.Local();
    // These counters have one writer each; snapshots aggregate them off-path.
#if AXIOM_INSTRUMENT
    local_pace.Source(src == kBpSrcTier);

    // Pressured: from here every exit path may have slept, so time the whole
    // remainder. RAII because there are three returns below.
    struct Recorder {
        BatchedWritePacer::LocalState& site;
        std::chrono::steady_clock::time_point t0;
        ~Recorder() {
            site.Record(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t0).count()));
        }
    } rec{local_pace, std::chrono::steady_clock::now()};
#endif

    if (pressure >= 200) {
        // STOP. Timed wait, not an indefinite one: the compaction term is refreshed by a
        // poller rather than by the event that relieves it, so an indefinite wait could
        // sleep past a recovery whose notify it missed. A timeout degrades to a re-check.
        std::unique_lock<std::mutex> lk(flush_queue_mutex_);
        flush_backlog_cv_.wait_for(lk, std::chrono::milliseconds(50), [&] {
            return WritePressurePct() < 200 ||
                   shutdown_flag_.load(std::memory_order_relaxed);
        });
        pressure = WritePressurePct();
    }

    // SLOWDOWN: pace against the OBSERVED flush drain rate with the configured value as a
    // floor. Pacing below what the pipeline actually retires protects nothing -- the stop
    // gate above is the hard bound -- it just throttles writers for no reason.
    if (config_.delayed_write_bytes_per_sec == 0 || pressure < 100) return;
    const uint64_t now_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    uint64_t pace_bps = observed_flush_bps_.load(std::memory_order_relaxed);
    uint64_t job_bps = observed_flush_job_bps_.load(std::memory_order_relaxed);
    // DECAY A STALE ESTIMATE (see flush_bps_period_ns_/flush_bps_stamp_ns_).
    // Reached only inside the SLOWDOWN band, where flushes should be retiring
    // continuously; silence here means they are gated, and a held-over rate
    // would suppress the slowdown exactly when it is needed. The period is a
    // measured eligible-flush duration, not one job's bytes / aggregate throughput.
    // Halving per period of silence walks the estimate to the configured floor;
    // it remains a conservative control policy, not a progress guarantee.
    // AXIOM_PACE_DECAY=0 disables the decay, leaving the historical stale-EWMA
    // behaviour. Present so both arms of the A/B are the SAME BINARY on the same
    // box back to back: the effect is only visible in configs where the SLOWDOWN
    // band actually engages, and rebuilding between arms would put a compile in
    // the middle of a paired measurement.
    static const bool pace_decay = [] {
        const char* e = std::getenv("AXIOM_PACE_DECAY");
        return !(e && e[0] == '0');
    }();
    const uint64_t stamp_ns = pace_decay
        ? flush_bps_stamp_ns_.load(std::memory_order_relaxed) : 0;
    const uint64_t period_ns = flush_bps_period_ns_.load(std::memory_order_relaxed);
    // The triple is read without a lock, so a concurrent flush completion can
    // pair a fresh rate with a stale stamp. That mis-scales one Put's sleep and
    // self-corrects on the next; it cannot mis-order the pacing clock below.
    if (pace_bps > 0 && stamp_ns > 0 && period_ns > 0 && now_ns > stamp_ns) {
        const uint64_t halvings = (now_ns - stamp_ns) / period_ns;
        pace_bps = halvings >= 64 ? 0 : (pace_bps >> halvings);
        job_bps = halvings >= 64 ? 0 : (job_bps >> halvings);
    }
    // PACE TO CAPACITY, NOT TO THE ECHO OF THE ARRIVAL RATE. Measured
    // 2026-09-15 (5B raw-NVMe load, deep-writer run): in every no-merge window
    // the device sat at queue depth ~1.5 and 42% idle, half a flush job was in
    // flight, 13 cores were idle, and the 16 load threads spent 42% of their
    // time in this pacer's nanosleep. The aggregate estimate above divides
    // retired bytes by time-with-a-job-active; when flush is under-supplied
    // that time is wall time and the estimate is the arrival rate, so pacing
    // to it holds writers exactly where they already are. The pipeline's
    // retire capacity is one job's service rate times the parallel slots the
    // memory bound already grants (immutable slots, never more than flush
    // threads). When a merge saturates the device, jobs slow and this target
    // tightens by itself; when device and flush are idle it releases writers,
    // and the stop gate at flush_backlog_stop_sets plus the pipeline
    // reservation cap remain the hard memory bounds. The L0 admission divisor
    // below still applies on top, so compaction debt is paced as before.
    {
        const uint64_t slots = std::max<uint64_t>(1, std::min<uint64_t>(
            config_.num_flush_threads,
            std::max<size_t>(1, config_.max_immutable_memtable_sets)));
        const uint64_t capacity = job_bps > UINT64_MAX / slots
            ? UINT64_MAX : job_bps * slots;
        if (capacity > pace_bps) pace_bps = capacity;
    }
    if (pace_bps < config_.delayed_write_bytes_per_sec)
        pace_bps = config_.delayed_write_bytes_per_sec;
    // L0 debt reduces admission smoothly instead of imposing a fixed slowdown
    // whenever one generation boundary is crossed. Scale AFTER stale-rate
    // decay, then reapply the configured floor: the floor remains the minimum
    // useful forward rate, while 0 above still disables pacing altogether.
    const uint64_t l0_divisor_milli =
        l0_admission_divisor_milli_.load(std::memory_order_relaxed);
    if (l0_divisor_milli > 1000) {
        const __uint128_t scaled =
            static_cast<__uint128_t>(pace_bps) * 1000u /
            l0_divisor_milli;
        pace_bps = scaled > UINT64_MAX
            ? UINT64_MAX : static_cast<uint64_t>(scaled);
        if (pace_bps < config_.delayed_write_bytes_per_sec)
            pace_bps = config_.delayed_write_bytes_per_sec;
    }
    // This is measured flush service, not a promise that compaction has equal
    // capacity. The L0 divisor above and all physical/memory stop gates remain
    // independent constraints; no configured-worker multiplier is applied.
    // Smallest deficit worth expressing as a sleep. MEASURED on this box
    // (scratchpad/sleepgran.cpp, 2000 samples per point): sleep_for adds a
    // roughly CONSTANT ~54us regardless of the interval asked for --
    //   request 2.86us -> 56.10us (19.6x)   request 30us -> 83.50us (2.78x)
    //   request  100us -> 154.02us (1.54x)  request 300us -> 354.90us (1.18x)
    // so the rate error of sleeping per put is C/(cost+C) = 54/(2.86+54) = 95%.
    // With the deficit carried instead, the error falls to C/(T+C); T=500us
    // puts it near 10% while bounding one put's added sleep to ~T+C = 554us,
    // an order of magnitude inside the existing p99.99 of 4.7ms.
    // 0 restores sleep-every-put, so both A/B arms are the SAME BINARY.
    static const uint64_t kMinPaceSleepNs = [] {
        const char* e = std::getenv("AXIOM_PACE_MINSLEEP_US");
        const long v = e ? std::strtol(e, nullptr, 10) : 0;
        return static_cast<uint64_t>(v > 0 ? v : 0) * 1000ull;
    }();
    // OVERHEAD COMPENSATION -- strictly better than the threshold above, because
    // the measured cost is a constant ADDED to the request, not a floor the
    // request is clamped to (100us -> 154.02us, 300us -> 354.90us). Subtracting
    // it makes each sleep land on the interval actually intended, so the rate
    // needs no threshold at all: a deficit at or under the overhead clamps to
    // zero and is carried on the pacing clock exactly as before, but the carry
    // window is now set by the hardware instead of by a constant I chose.
    // Consequence for the tail: the clock leads real time by at most
    // overhead + num_writers*cost, so one put's added sleep is bounded near the
    // overhead (~77us here) rather than T+C (~590us measured at T=500us).
    // MEASURED at startup, never hardcoded -- it is a property of this kernel
    // and machine, and a wrong constant would mis-pace every write.
    // CAVEAT: measured on a quiet process at construction, while the windows
    // that matter have 8 writers, 8 readers, flush and compaction competing, so
    // real wakeup latency there is HIGHER and this constant under-compensates.
    // That is the safe direction: the residual overshoot is absorbed by the
    // clock (fewer puts admitted, never more), and it cannot reintroduce the
    // 10x collapse because the carry still elides every sub-overhead sleep.
    // An adaptive EWMA of requested-vs-actual would close the gap; it is not
    // worth the machinery until a measurement shows the residual matters.
    static const uint64_t kSleepOverheadNs = [] {
        std::array<uint64_t, 21> s{};   // median: robust to a stray preemption
        for (auto& v : s) {
            const auto t0 = std::chrono::steady_clock::now();
            std::this_thread::sleep_for(std::chrono::nanoseconds(1));
            v = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t0).count());
        }
        std::sort(s.begin(), s.end());
        return s[s.size() / 2];
    }();
    static const bool pace_compensate = [] {
        const char* e = std::getenv("AXIOM_PACE_COMPENSATE");
        return e && e[0] == '1';
    }();
    static const bool pace_coalesce = [] {
        const char* e = std::getenv("AXIOM_PACE_COALESCE");
        return e && e[0] == '1';
    }();
    const uint64_t cost_ns = static_cast<uint64_t>(write_bytes) * 1000000000ull / pace_bps;
    // Prepay at most one measured sleep overhead across ALL writers. Each
    // write still pays its current rate and checks pressure before using credit.
    // The existing coalesced sleep quantum is larger than this global bound.
    const uint64_t slot = write_pacer_.Reserve(local_pace, now_ns, cost_ns,
        pace_compensate && pace_coalesce ? kSleepOverheadNs : 0);
    if (slot > now_ns) {
        const uint64_t deficit_ns = slot - now_ns;
        // SLEEP GRANULARITY, not pace_bps, was the binding limit on admission.
        // A 96-byte put owes 2.86us at the 32 MB/s floor, but nanosleep on this
        // box delivers ~30us minimum: measured bp avg=0.03ms with ~251k sleep
        // events/s against 224k puts/s, i.e. essentially EVERY paced put slept
        // ~10x its own debt. That pins aggregate admission at
        // num_writers/granularity (8/30us ~= 266k puts/s) no matter what rate
        // was computed above -- 21.5 MB/s observed against a 32 MB/s floor,
        // while the same window sustained 250-316 MiB/s of device writes.
        //
        // So sub-granularity debt is CARRIED, not slept: the pacing clock already
        // includes it, so a put that skips its sleep
        // leaves the clock further ahead and a later put pays the whole arrears
        // in one correctly-sized sleep. The long-run rate is identical -- this
        // changes only the quantisation, trading many mistimed 30us sleeps for
        // few accurate ones. The threshold is the measured floor of what a sleep
        // can actually express here, not a tuning knob.
        if (pace_compensate) {
            const uint64_t sleep_ns = detail::CompensatedPaceSleepNs(
                deficit_ns, kSleepOverheadNs, pace_coalesce, kMinPaceSleepNs);
            if (sleep_ns != 0) {
                std::this_thread::sleep_for(
                    std::chrono::nanoseconds(sleep_ns));
            }
        } else if (deficit_ns >= kMinPaceSleepNs) {
            std::this_thread::sleep_for(std::chrono::nanoseconds(deficit_ns));
        }
    }
}

std::error_code Database::Put(const uint8_t* key, size_t key_len,
                              const uint8_t* value, size_t value_len) {
    return WriteRecord(key, key_len, value, value_len, RecordType::kPut);
}

std::error_code Database::Delete(const uint8_t* key, size_t key_len) {
    static constexpr uint8_t empty = 0;
    return WriteRecord(key, key_len, &empty, 0, RecordType::kDelete);
}

std::error_code Database::WriteRecord(const uint8_t* key, size_t key_len,
                                      const uint8_t* value, size_t value_len,
                                      RecordType type) {
    return WriteRecordImpl<false>(key, key_len, value, value_len, type);
}

Status Database::Put(const WriteOptions& options, Slice key, Slice value) {
    return WriteWithOptions(options, key, value, RecordType::kPut);
}

Status Database::Merge(const WriteOptions& options, Slice key, Slice operand) {
    if (!key.valid() || !operand.valid()) return Status::InvalidArgument("invalid merge key or operand");
    if (!config_.merge_operators || !config_.merge_operators->Lookup(key))
        return Status::NotSupported("no merge operator registered for this family");
    return WriteWithOptions(options, key, operand, RecordType::kMerge);
}

Status Database::Delete(const WriteOptions& options, Slice key) {
    return WriteWithOptions(options, key, Slice{}, RecordType::kDelete);
}

Status Database::WriteWithOptions(const WriteOptions& options, Slice key,
                                   Slice value, RecordType type) {
    if (!key.valid() || !value.valid())
        return Status::InvalidArgument("invalid write slice");
    if (options.sync) {
        WriteBatch batch;
        const auto status = type == RecordType::kPut ? batch.Put(key, value) :
            type == RecordType::kMerge ? batch.Merge(key, value) : batch.Delete(key);
        return status.ok() ? Write(options, batch) : status;
    }
    if (options.no_slowdown && !config_.disable_wal &&
        (key.size() > kWalCellPayload || value.size() > kWalCellPayload - key.size()))
        return Status::NotSupported("no_slowdown WAL record exceeds the bounded ring cell");
    try {
        const auto* k = reinterpret_cast<const uint8_t*>(key.data());
        const auto* v = reinterpret_cast<const uint8_t*>(value.data());
        auto status = Status::FromError(options.no_slowdown
            ? WriteRecordImpl<true>(k, key.size(), v, value.size(), type)
            : WriteRecordImpl<false>(k, key.size(), v, value.size(), type));
        if (options.no_slowdown && status.IsBusy())
            no_slowdown_rejections_.fetch_add(1, std::memory_order_relaxed);
        return status;
    } catch (const std::bad_alloc&) {
        // Allocation failures after successful WAL admission are not a Busy
        // rejection. Recovery/error-state hardening remains separate work.
        return Status::IOError("write allocation failed");
    } catch (const std::system_error& error) {
        return Status::FromError(error.code());
    }
}

int Database::WriteAdmissionError() const noexcept {
    if (const int failure = wal_error_.load(std::memory_order_acquire)) return failure;
    if (const int failure = shutdown_io_.error()) return failure;
    if (const int failure = shutdown_io_.background_error()) return failure;
    if (RoutingStateRequiresReopen() || shutdown_io_.background_requires_reopen()) return EIO;
    if (shutdown_io_.closing() || shutdown_flag_.load(std::memory_order_acquire)) return ECANCELED;
    return 0;
}

void Database::ThrowIfWriteAdmissionRejected() const {
    if (const int failure = WriteAdmissionError())
        throw std::system_error(failure, std::system_category(), "write admission refused");
}

Status Database::CheckWriteAdmission() const {
    if (const int failure = wal_error_.load(std::memory_order_acquire))
        return Status::FromError(std::error_code(failure, std::system_category()));
    if (const int failure = shutdown_io_.error())
        return Status::FromError(std::error_code(failure, std::system_category()));
    if (RoutingStateRequiresReopen() || shutdown_io_.background_requires_reopen())
        return Status::Incomplete("background storage state requires reopen");
    if (shutdown_io_.closing() || shutdown_flag_.load(std::memory_order_acquire))
        return Status::ShutdownInProgress("database is closing");
    if (const int failure = shutdown_io_.background_error())
        return Status::FromError(std::error_code(failure, std::system_category()));
    return Status::OK();
}

Status Database::Resume() {
    // None of these terminal/uncertain states is owned by the recoverable
    // job latch, and clearing the latch cannot repair them.
    if (wal_error_.load(std::memory_order_acquire) || shutdown_io_.error() ||
        RoutingStateRequiresReopen() || shutdown_io_.background_requires_reopen() ||
        shutdown_io_.closing() || shutdown_flag_.load(std::memory_order_acquire))
        return CheckWriteAdmission();
    switch (shutdown_io_.Resume()) {
        case IoRetryContext::ResumeResult::kBusy:
            return Status::Busy("background failed jobs are still completing");
        case IoRetryContext::ResumeResult::kReopenRequired:
            return Status::Incomplete("background storage state requires reopen");
        case IoRetryContext::ResumeResult::kClosing:
            return Status::ShutdownInProgress("database is closing");
        case IoRetryContext::ResumeResult::kTerminal:
        case IoRetryContext::ResumeResult::kReady:
            return CheckWriteAdmission();
    }
    return Status::Incomplete("unknown background recovery state");
}

bool Database::GetIntProperty(Slice name, uint64_t* value) const {
    if (!value || !name.valid()) return false;
    const auto property = name.view();
    if (property == "axiom.num-snapshots") *value = snapshots_.LiveCount();
    else if (property == "axiom.logger-errors") *value = logger_failures_.load(std::memory_order_relaxed);
    else if (property == "axiom.wal-error") *value = wal_error_.load(std::memory_order_acquire);
    else if (property == "axiom.terminal-io-error") *value = shutdown_io_.error();
    else if (property == "axiom.io-retrying-requests") *value = shutdown_io_.retrying_requests();
    else if (property == "axiom.background-error") *value = shutdown_io_.background_error();
    else if (property == "axiom.failed-background-jobs") *value = shutdown_io_.failed_background_jobs();
    else if (property == "axiom.background-recovery-requires-reopen")
        *value = shutdown_io_.background_requires_reopen();
    else if (property == "axiom.read-only-error") *value = WriteAdmissionError() != 0;
    else if (property == "axiom.shutdown-in-progress")
        *value = shutdown_io_.closing() || shutdown_flag_.load(std::memory_order_acquire);
    else if (property == "axiom.requires-reopen") *value = RoutingStateRequiresReopen();
    else if (property == "axiom.write-pressure-percent") *value = WritePressurePct();
    else if (property == "axiom.is-write-slowed") *value = WritePressurePct() >= 100;
    else if (property == "axiom.is-write-stopped") *value = WritePressurePct() >= 200;
    else if (property == "axiom.immutable-memtable-sets")
        *value = immutable_memtable_sets_.load(std::memory_order_relaxed);
    else if (property == "axiom.retired-empty-memtable-sets")
        *value = retired_batch_empty_pending_.load(std::memory_order_acquire);
    else if (property == "axiom.no-slowdown-rejections")
        *value = no_slowdown_rejections_.load(std::memory_order_relaxed);
    else if (property == "axiom.stall-timers-enabled") *value = AXIOM_INSTRUMENT != 0;
    // The configured WAL flush envelope: callers that batch their own writes
    // (relational index backfill) size each transaction from it.
    else if (property == "axiom.wal-max-bytes") *value = config_.wal_max_bytes_threshold;
    else return false;
    return true;
}

template<bool NoSlowdown>
std::error_code Database::WriteRecordImpl(const uint8_t* key, size_t key_len,
                                          const uint8_t* value, size_t value_len,
                                          RecordType type) {
    if ((key_len != 0 && key == nullptr) || (value_len != 0 && value == nullptr) ||
        key_len > UINT32_MAX || value_len > UINT32_MAX ||
        (config_.record_format_version != kLegacyRecordFormat &&
         config_.record_format_version != kTypedRecordFormat))
        return std::make_error_code(std::errc::invalid_argument);
    if (config_.record_format_version == kLegacyRecordFormat &&
        (type != RecordType::kPut || key_len == 0))
        return std::make_error_code(std::errc::operation_not_supported);
    if (const int failure = WriteAdmissionError())
        return std::error_code(failure, std::system_category());
    if (!config_.disable_wal) {
        if (const int error = wal_error_.load(std::memory_order_acquire))
            return std::error_code(error, std::system_category());
    }
    const auto caller = caller_slack_.Enter();
    // Write admission control against the SLOWEST downstream stage. See
    // WritePressurePct/ApplyWriteBackpressure. Applied at entry holding no locks.
    if constexpr (NoSlowdown) {
        if (shutdown_flag_.load(std::memory_order_acquire))
            return std::make_error_code(std::errc::operation_canceled);
        if (WritePressurePct() >= 100)
            return std::make_error_code(std::errc::resource_unavailable_try_again);
    } else {
        ApplyWriteBackpressure(key_len + value_len);
    }

    if (config_.memtable_pipeline_budget_bytes != 0) {
        constexpr size_t slab = 1u << 20;
        constexpr size_t half_slab = slab / 2;
        const bool standard_entry =
            key_len <= half_slab && value_len <= half_slab &&
            key_len <= slab - value_len;
        if (!memtable_standard_entry_fits_ || !standard_entry) {
            const size_t arena_bytes =
                Memtable::ArenaAllocationBytesForEntry(
                    key_len, value_len, /*bounded_extent=*/true);
            if (arena_bytes > memtable_min_resident_bytes_per_shard_ ||
                memtable_empty_entry_fixed_bytes_ >
                    memtable_min_resident_bytes_per_shard_ - arena_bytes) {
                return std::make_error_code(std::errc::value_too_large);
            }
        }
    }

    if (const int failure = WriteAdmissionError())
        return std::error_code(failure, std::system_category());
    // No defensive copies: WAL::Append serializes into its own buffer before
    // returning, and Memtable::Put copies key/value into its arena — neither
    // retains the caller's pointers.
    // Generate global sequence number (before WAL and memtable operations)
    static thread_local WriteSequenceDomain::Lease sequence_lease;
    auto reservation = [&] {
        if constexpr (NoSlowdown)
            return write_sequences_.TryReserve(next_sequence_number_, sequence_lease);
        else
            return write_sequences_.Reserve(next_sequence_number_, sequence_lease);
    }();
    if constexpr (NoSlowdown)
        if (!reservation.valid())
            return std::make_error_code(std::errc::resource_unavailable_try_again);
    const uint64_t sequence_number = reservation.first();
    if (sequence_number > kMaxRecordSequence)
        return std::make_error_code(std::errc::value_too_large);
    if (const int failure = WriteAdmissionError())
        return std::error_code(failure, std::system_category());

    // Key hash for KEY-DETERMINISTIC shard selection (AXIOM_MT_KEYSHARD). Computed
    // once here and reused at all three SelectMemtable sites so a retry down the
    // slow path cannot land the key in a different shard than the fast path chose
    // -- that would recreate exactly the multi-shard duplicate this is removing.
    // MUST be the same hash the memtable itself uses (MemSpanHash), because the Get
    // side derives the shard from it too; any divergence is a silent lost read.
    const uint64_t put_hash = MemtableSet::KeyShardEnabled()
        ? static_cast<uint64_t>(MemSpanHash{}(MemSpan{key, static_cast<uint32_t>(key_len)}))
        : 0;

    // Phase 1: WAL — decoupled (docs/wal_design.md). The writer enqueues into
    // the ring (one fetch_add + one memcpy, wait-free unless the ring is full)
    // and never touches the file; the drainer thread does the actual Append.
    // Previously this was a global mutex around the whole Append (buffer copy
    // + threshold file write), which serialized all writers and cost ~60% of
    // every Put (measured: 186k -> 449k puts/s single-writer without it).
    if (!NoSlowdown && !config_.disable_wal) {
        if (const int error = wal_error_.load(std::memory_order_acquire))
            return std::error_code(error, std::system_category());
        if (key_len + value_len <= kWalCellPayload) {
            WalRingEnqueue(/*kind=*/0, key, key_len, value, value_len,
                           PackRecordSequence(sequence_number, type));
        } else {
            // Oversized points must join the same ordered durability prefix.
            // A direct append could escape a subsequent read-only sync commit
            // (and could split a transaction frame streaming through the ring).
            WriteBatch batch;
            const Slice k(key, key_len), v(value, value_len);
            const auto built = type == RecordType::kPut ? batch.Put(k, v) :
                type == RecordType::kMerge ? batch.Merge(k, v) : batch.Delete(k);
            if (!built.ok()) return std::make_error_code(std::errc::invalid_argument);
            uint64_t mark = 0;
            const auto logged = EnqueueWalBatch({}, batch, sequence_number, &mark);
            if (!logged.ok()) return std::make_error_code(std::errc::io_error);
        }
        if (const int error = wal_error_.load(std::memory_order_acquire))
            return std::error_code(error, std::system_category());
    }
    
    // Phase 2: Memtable Insertion.
    // No per-Put EnsureActiveMemtableSet(): normal rotations replace the set
    // under the slow-path mutex. Pipeline sharing may leave it null after an
    // idle drain; the existing slow path then reserves/reclaims before building
    // a new set, without another lock or counter on the ordinary Put hot path.

    for (;;) {
    // Select memtable atomically, swapping set if needed
    Memtable* memtable = nullptr;
    // The SET the memtable belongs to: the store below happens OUTSIDE
    // active_set_mutex_, so rotation must be told this writer is still in
    // flight or it will seal and flush the set from under us (measured row
    // loss -- see MemtableSet::inflight_writers_).
    MemtableSet* sel_set = nullptr;
    // ─── FAST PATH: HAZARD SLOT, no lock at all ───
    // See Database::WriterSlot. Announce the set in this thread's own padded slot,
    // then validate against the published pointer. Replaces both the shared_mutex
    // acquire/release and inflight_writers_ add/sub -- four atomic RMWs on two
    // SHARED cache lines per Put, measured at ~15% of CPU (tryrdlock 6.87% +
    // unlock 7.81%) -- with two stores to a private line and one cached load.
    static thread_local HazardSlotDomain<MemtableSet>::Lease writer_lease;
    auto& writer_slot = writer_hazards_.Acquire(writer_lease);
    const size_t my_slot = writer_slot.ordinal;
    std::atomic<MemtableSet*>& my_hazard = writer_slot.value;
    {
        MemtableSet* p = active_memtable_set_.load(std::memory_order_acquire);
        if (p) {
            my_hazard.store(p, std::memory_order_release);
            // Validate AFTER announcing: if rotation republished in between, this
            // fails and we retry on the slow path rather than touching a set that
            // is being sealed.
            if (active_memtable_set_.load(std::memory_order_acquire) == p &&
                !p->IsLocked()) {
                memtable = (MemtableSet::KeyShardEnabled() ? p->SelectMemtableForKey(put_hash, my_slot) : p->SelectMemtable(my_slot));
                if (memtable) {
                    sel_set = p;   // slot stays held until the store completes
                } else {
                    // Home set full. CLEAR BEFORE TAKING THE MUTEX: rotation waits
                    // on slots, so holding one while blocking on the mutex would
                    // deadlock.
                    my_hazard.store(nullptr, std::memory_order_release);
                }
            } else {
                my_hazard.store(nullptr, std::memory_order_release);
            }
        }
    }

    // ─── SLOW PATH: EXCLUSIVE lock (first set, or the set is full/locked) ───
    if (!memtable) {
        // Count only actual contention. The fast path remains clock-free, and an
        // immediately available exclusive lock does not get mislabeled a wait.
        ActiveSetLock lock(shutdown_io_, active_set_mutex_,
                                                 std::defer_lock);
        if (!lock.try_lock()) {
            if constexpr (NoSlowdown)
                return std::make_error_code(std::errc::resource_unavailable_try_again);
            const auto wait_t0 = std::chrono::steady_clock::now();
            lock.lock();
            stall_setmutex_.Record(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - wait_t0).count()));
        }

        // Ensure we have an active set. Relaxed loads/stores suffice inside this
        // critical section: the mutex already serialises every writer of the
        // pointer. The RELEASE store is what publishes it to the lock-free fast
        // path, so it is used wherever the pointer changes.
        if (!active_memtable_set_.load(std::memory_order_relaxed)) {
            active_memtable_set_.store(AcquirePreparedMemtableSet(
                                           AdaptiveSetBytes(),
                                           current_memtable_shards_.load(std::memory_order_relaxed),
                                           NoSlowdown),
                                       std::memory_order_release);
            if constexpr (NoSlowdown)
                if (!active_memtable_set_.load(std::memory_order_relaxed))
                    return std::make_error_code(std::errc::resource_unavailable_try_again);
        }

        // Another writer may have rotated while we waited for the mutex, so retry
        // selection before deciding to rotate ourselves.
        MemtableSet* cur = active_memtable_set_.load(std::memory_order_relaxed);
        if (!cur->IsLocked()) {
            memtable = (MemtableSet::KeyShardEnabled() ? cur->SelectMemtableForKey(put_hash, my_slot) : cur->SelectMemtable(my_slot));
            if (memtable) sel_set = cur;
        }
        
        // If selection failed (all full or locked), atomically swap and select from new set
        if (!memtable) {
            if constexpr (NoSlowdown) {
                const auto busy = std::make_error_code(std::errc::resource_unavailable_try_again);
                if (immutable_memtable_sets_.load(std::memory_order_acquire) >=
                    std::max<size_t>(1, config_.max_immutable_memtable_sets)) return busy;
                cur->Lock();
                struct SealRollback {
                    MemtableSet* set;
                    ~SealRollback() { if (set) set->ReopenAfterFailedSeal(); }
                } seal_rollback{cur};
                if (!writer_hazards_.TryWaitFor(cur)) return busy;
                const size_t successor_shards = SuccessorMemtableShardCount(cur);
                std::unique_lock<std::mutex> wal_lock(wal_mutex_, std::defer_lock);
                if (!config_.disable_wal && !wal_lock.try_lock()) return busy;
                std::unique_lock<std::mutex> queue_lock(flush_queue_mutex_, std::try_to_lock);
                if (!queue_lock.owns_lock()) return busy;
                // Allocate the queue entry before publishing a WAL rotation.
                auto readable = PrepareReadableMemoryLocked(cur);
                flush_queue_.emplace_back(cur, config_.disable_wal
                    ? std::string{} : current_wal_file_path_);
                struct Rollback {
                    Database& db;
                    bool committed = false;
                    ~Rollback() { if (!committed) db.flush_queue_.pop_back(); }
                } rollback{*this};
                if (!config_.disable_wal) {
                    const uint64_t id = next_wal_id_.fetch_add(1, std::memory_order_relaxed);
                    std::string path = config_.data_directory + "/wal-" +
                                       std::to_string(id) + ".wal";
                    if (path.size() > kWalCellPayload)
                        return std::make_error_code(std::errc::filename_too_long);
                    if (!TryWalRingEnqueue(1, reinterpret_cast<const uint8_t*>(path.data()),
                                           path.size(), nullptr, 0, 0)) {
                        if (const int error = wal_error_.load(std::memory_order_acquire))
                            return std::error_code(error, std::system_category());
                        return busy;
                    }
                    current_wal_file_path_ = std::move(path);
                }
                cur->RequestImmediateFlush();
                readable.Commit();
                AccountImmutableMemtableSet();
                flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
                active_memtable_set_.store(nullptr, std::memory_order_release);
                seal_rollback.set = nullptr;
                rollback.committed = true;
                queue_lock.unlock();
                if (wal_lock.owns_lock()) wal_lock.unlock();
                flush_backlog_cv_.notify_all();
                active_memtable_set_.store(AcquirePreparedMemtableSet(
                    AdaptiveSetBytes(), successor_shards, true), std::memory_order_release);
                MemtableSet* fresh = active_memtable_set_.load(std::memory_order_relaxed);
                if (!fresh) return busy;
                memtable = MemtableSet::KeyShardEnabled()
                    ? fresh->SelectMemtableForKey(put_hash, my_slot) : fresh->SelectMemtable(my_slot);
                if (!memtable) return busy;
                sel_set = fresh;
            } else {
            // Rotation: this runs holding the GLOBAL active_set_mutex_, so its
            // duration is a hard floor on every other writer's stall (they show
            // up in stall_setmutex_). Timed unconditionally because the branch
            // is taken once per set, not once per Put.
            const auto rot_t0 = std::chrono::steady_clock::now();
            // Lock the old set to prevent new writes
            // Step timers: `step` closes the previous step and opens the next, so
            // the seven sites sum to the whole critical section.
            auto step_t = std::chrono::steady_clock::now();
            auto step = [&](RotStep s) {
                const auto now = std::chrono::steady_clock::now();
                rot_steps_[s].Record(static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(now - step_t).count()));
                step_t = now;
            };
            // Rocks-style write-buffer admission: the current generation was
            // allowed to fill alongside one flushing generation, but it may
            // not rotate until that immutable slot retires. Waiting here—not
            // on every Put while the active set is still writable—preserves
            // pipeline overlap with a hard two-generation memory bound.
            WaitForImmutableMemtableSlot();
            cur->Lock();
            // Wait for writers that announced this set before Lock() to finish
            // storing; otherwise their rows land in a set already queued for flush
            // and are lost silently (a2c903e). The hazard slots are that wait:
            // Lock() bars new selections, and every announced writer is one
            // memtable store from clearing its slot.
            WaitForWriterSlots(cur);
            const size_t successor_shards =
                SuccessorMemtableShardCount(cur);
            step(kRotLock);

            // Capture the WAL file path for this memtable set before creating a
            // new one. Under wal_mutex_ because CreateNewWAL is the other writer
            // of this field -- this IS the 137.9ms stall, kept deliberately until
            // the decision itself can move off the rotation path.
            std::string wal_file_path;
            {
                std::lock_guard<std::mutex> wal_lock(wal_mutex_);
                wal_file_path = current_wal_file_path_;
            }
            step(kRotWalPath);

            // Move to flush queue with its WAL file path
            {
                std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
                auto readable = PrepareReadableMemoryLocked(cur);
                flush_queue_.push_back({cur, wal_file_path});
                readable.Commit();
                AccountImmutableMemtableSet();
                flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
                active_memtable_set_.store(nullptr, std::memory_order_release);  // ownership -> queue
            }
            // Wake an idle flush worker immediately (they used to discover the
            // push by 10ms polling). Same CV the backpressure waiters use; the
            // predicates differ, notify_all serves both.
            flush_backlog_cv_.notify_all();
            step(kRotQPush);

            // Create the successor active generation. With a hard pipeline
            // budget, NewMemtableSet reserves the largest viable physical cap
            // up to this preferred logical size and shrinks it to remaining
            // headroom; without one, AdaptiveSetBytes retains legacy sizing.
            const size_t set_bytes = AdaptiveSetBytes();
            step(kRotBytes);
            if (config_.memtable_pipeline_budget_bytes == 0)
                memtable_recyclers_->slabs.SetRetentionCap(set_bytes);
            step(kRotSlab);
            active_memtable_set_.store(AcquirePreparedMemtableSet(
                                           set_bytes, successor_shards),
                                       std::memory_order_release);
            step(kRotAlloc);
            // Rotate the WAL asynchronously: the marker rides the ring so all
            // enqueued entries land in the old set's file first.
            RotateWALAsync();
            step(kRotWalRotate);

            // Select from new set (should always succeed since it's empty)
            MemtableSet* fresh = active_memtable_set_.load(std::memory_order_relaxed);
            memtable = (MemtableSet::KeyShardEnabled() ? fresh->SelectMemtableForKey(put_hash, my_slot) : fresh->SelectMemtable(my_slot));
            if (memtable) sel_set = fresh;
            stall_rotation_.Record(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - rot_t0).count()));
            }
        }
        // Register as in-flight WHILE STILL HOLDING active_set_mutex_ -- this is
        // what orders us against rotation.
        // Announce through the hazard slot while still holding the mutex, which is
        // what orders this writer against the NEXT rotation.
        if (sel_set) my_hazard.store(sel_set, std::memory_order_release);
    }

    // Update memtable (memtable operations are thread-safe). A hard physical
    // cap can seal a shard between selection and allocation; retry the same
    // already-WALed sequence in the next generation.
    const auto put_result = [&] {
      // Clear the hazard even if allocation raises after admission.
      struct ClearHazard {
          std::atomic<MemtableSet*>& slot;
          ~ClearHazard() { slot.store(nullptr, std::memory_order_release); }
      } clear_hazard{my_hazard};
      if constexpr (NoSlowdown) {
        struct Admission {
            Database* db;
            const uint8_t* key;
            size_t key_len;
            const uint8_t* value;
            size_t value_len;
            uint64_t sequence;
        } admission{this, key, key_len, value, value_len,
                    PackRecordSequence(sequence_number, type)};
        return memtable->TryPut(key, key_len, value, value_len, sequence_number, type,
            [](void* pointer) {
                const auto& a = *static_cast<Admission*>(pointer);
                if (a.db->WriteAdmissionError()) return false;
                return a.db->config_.disable_wal || a.db->TryWalRingEnqueue(
                    0, a.key, a.key_len, a.value, a.value_len, a.sequence);
            }, &admission);
      } else {
        return memtable->Put(key, key_len, value, value_len, sequence_number, type);
      }
    }();
    if (put_result == Memtable::PutResult::kInserted) {
        auto& counter = foreground_write_counters_[my_slot % foreground_write_counters_.size()];
        counter.bytes.fetch_add(key_len + value_len, std::memory_order_relaxed);
        counter.operations.fetch_add(1, std::memory_order_relaxed);
        break;
    }
    if (put_result == Memtable::PutResult::kTooLarge)
        return std::make_error_code(std::errc::value_too_large);
    if constexpr (NoSlowdown)
        if (put_result == Memtable::PutResult::kBusy) {
            if (const int error = WriteAdmissionError())
                return std::error_code(error, std::system_category());
            return std::make_error_code(std::errc::resource_unavailable_try_again);
        }
    }

    // Point reads already resolve the installed record by sequence. Reclamation
    // retains older outstanding reservations, but acknowledgement does not wait
    // for an unrelated writer to finish its WAL or memtable insertion.
    reservation.Complete();
    return config_.disable_wal ? std::error_code{} :
        std::error_code(wal_error_.load(std::memory_order_acquire), std::system_category());
}

// // Helper function to read a page that might be needed for spanning entries
// static bool ReadPage(const std::string& sstable_path, size_t page_offset, 
//                      void** aligned_buffer_out, uint8_t** page_buffer_out, ssize_t* bytes_read_out) {
//     int fd = open(sstable_path.c_str(), O_RDONLY | O_DIRECT);
//     if (fd < 0) {
//         return false;
//     }
    
//     off_t seek_offset = static_cast<off_t>(page_offset * 4096);
//     if (lseek(fd, seek_offset, SEEK_SET) < 0) {
//         close(fd);
//         return false;
//     }
    
//     void* aligned_buffer_raw = nullptr;
//     if (posix_memalign(&aligned_buffer_raw, 4096, 4096) != 0) {
//         close(fd);
//         return false;
//     }
    
//     ssize_t bytes_read = read(fd, aligned_buffer_raw, 4096);
//     close(fd);
    
//     if (bytes_read < 0) {
//         free(aligned_buffer_raw);
//         return false;
//     }
    
//     *aligned_buffer_out = aligned_buffer_raw;
//     *page_buffer_out = static_cast<uint8_t*>(aligned_buffer_raw);
//     *bytes_read_out = bytes_read;
//     return true;
// }

// bool Database::Get(const uint8_t* key, size_t key_len,
//                    std::vector<uint8_t>& value_out,
//                    std::error_code& error) {
//     error = std::error_code{};
//     std::vector<uint8_t> key_vec(key, key + key_len);
    
//     static std::atomic<int> get_call_count(0);
//     static std::atomic<int> memtable_checks(0);
//     static std::atomic<int> bucket_iterations(0);
//     static std::atomic<int> candidate_pages_found(0);
//     static std::atomic<int> files_opened(0);
//     static std::atomic<int> files_failed(0);
//     static std::atomic<int> pages_read(0);
//     static std::atomic<int> pages_searched(0);
    
//     int call_num = get_call_count.fetch_add(1) + 1;
//     bool debug = (call_num <= 10);  // Debug first 10 calls
    
//     if (debug) {
//         std::cout << "[Get #" << call_num << "] Key length: " << key_len << std::endl;
//     }
    
//     // First, check memtables (newest first)
//     {
//         std::lock_guard<std::shared_mutex> lock(active_set_mutex_);
//         if (active_memtable_set_.load(std::memory_order_relaxed)) {
//             auto memtables = active_memtable_set_.load(std::memory_order_relaxed)->GetMemtables();
//             memtable_checks.fetch_add(memtables.size());
//             if (debug) {
//                 std::cout << "[Get #" << call_num << "] Checking " << memtables.size() << " memtables" << std::endl;
//             }
//             // Iterate in reverse order (newest memtable first)
//             for (auto it = memtables.rbegin(); it != memtables.rend(); ++it) {
//                 Memtable* memtable = *it;
//                 if (memtable->Get(key, key_len, value_out)) {
//                     if (debug) {
//                         std::cout << "[Get #" << call_num << "] Found in memtable!" << std::endl;
//                     }
//                     return true;
//                 }
//             }
//         } else {
//             if (debug) {
//                 std::cout << "[Get #" << call_num << "] No active memtable set" << std::endl;
//             }
//         }
//     }
    
//     // If not found in memtables, check SSTables (buckets)
//     // Iterate buckets from most recent to least recent
//     {
//         std::lock_guard<std::mutex> timestamps_lock(bucket_timestamps_mutex_);
//         std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
        
//         if (debug) {
//             std::cout << "[Get #" << call_num << "] Entering bucket iteration. Total buckets: " 
//                       << buckets_by_timestamp_.size() << std::endl;
//         }
        
//         int buckets_checked = 0;
//         for (auto it = buckets_by_timestamp_.rbegin(); it != buckets_by_timestamp_.rend(); ++it) {
//             buckets_checked++;
//             bucket_iterations.fetch_add(1);
//             const std::string& bucket_id = it->second;
//             bool should_exit_bucket = false;  // Flag to exit bucket when mismatch occurs after crossing page boundary
            
//             if (debug) {
//                 std::cout << "[Get #" << call_num << "] Checking bucket: " << bucket_id << std::endl;
//             }
            
//             // Check if bucket has metadata loaded
//             auto metadata_it = bucket_metadata_.find(bucket_id);
//             if (metadata_it == bucket_metadata_.end()) {
//                 if (debug) {
//                     std::cout << "[Get #" << call_num << "] Bucket " << bucket_id << " has no metadata" << std::endl;
//                 }
//                 continue;
//             }
            
//             const BucketMetadata& metadata = metadata_it->second;
            
//             // Find candidate pages for this key
//             size_t candidate_page = metadata.find_candidate_page(key_vec);
//             if (candidate_page == SIZE_MAX) {
//                 continue;  // Key not found in this bucket
//             }
//             candidate_pages_found.fetch_add(candidate_pages.size());
            
//             if (debug) {
//                 std::cout << "[Get #" << call_num << "] Found " << candidate_pages.size() << " candidate pages in bucket " << bucket_id << std::endl;
//             }
            
//             // Search each candidate page
//             for (size_t page_index : candidate_pages) {
//                 pages_searched.fetch_add(1);
//                 // Get SSTable path and page offset
//                 std::string sstable_path = metadata.get_sstable_path(page_index, config_.data_directory);
//                 size_t page_offset_in_sstable = metadata.get_page_offset_in_sstable(page_index);
                
//                 if (debug) {
//                     std::cout << "[Get #" << call_num << "] Opening file: " << sstable_path 
//                               << " at page offset: " << page_offset_in_sstable << std::endl;
//                 }
                
//                 // Read the page (4096 bytes) with O_DIRECT for real disk I/O
//                 int fd = open(sstable_path.c_str(), O_RDONLY | O_DIRECT);
//                 if (fd < 0) {
//                     files_failed.fetch_add(1);
//                     if (debug) {
//                         std::cerr << "[Get #" << call_num << "] Failed to open file: " << sstable_path 
//                                   << " (errno: " << errno << ")" << std::endl;
//                     }
//                     // File doesn't exist or can't be opened, skip this page
//                     continue;
//                 }
//                 files_opened.fetch_add(1);
                
//                 // Seek to the page
//                 off_t seek_offset = static_cast<off_t>(page_offset_in_sstable * 4096);
//                 if (lseek(fd, seek_offset, SEEK_SET) < 0) {
//                     close(fd);
//                     continue;
//                 }
                
//                 // Allocate aligned buffer for O_DIRECT (requires 4096-byte alignment)
//                 void* aligned_buffer_raw = nullptr;
//                 if (posix_memalign(&aligned_buffer_raw, 4096, 4096) != 0) {
//                     close(fd);
//                     continue;
//                 }
//                 uint8_t* page_buffer = static_cast<uint8_t*>(aligned_buffer_raw);
//                 bool buffer_freed = false;  // Track if buffer was freed early
                
//                 // Read the page
//                 ssize_t bytes_read = read(fd, page_buffer, 4096);
//                 close(fd);
                
//                 if (bytes_read < 2) {
//                     // Page too small or read error
//                     free(aligned_buffer_raw);
//                     continue;
//                 }
                
//                 // Parse page header: first 2 bytes are offset to first key-value pair
//                 size_t data_offset = (static_cast<size_t>(page_buffer[0]) << 8) | page_buffer[1];
                
//                 if (data_offset >= 4096) {
//                     // Invalid offset
//                     free(aligned_buffer_raw);
//                     continue;
//                 }
                
//                 // Search through key-value pairs in the page
//                 size_t pos = data_offset;
//                 while (pos < static_cast<size_t>(bytes_read)) {
//                     // Decode key length
//                     if (pos + VARINT_MAX_BYTES > static_cast<size_t>(bytes_read)) {
//                         break;  // Not enough bytes for varint
//                     }
                    
//                     auto [key_len_decoded, key_len_bytes] = DecodeVarint(page_buffer + pos, bytes_read - pos);
//                     if (key_len_bytes == 0) {
//                         break;  // Invalid varint
//                     }
                    
//                     pos += key_len_bytes;
                    
//                     // Incremental key reading with early exit
//                     size_t key_start_pos = pos;
//                     size_t key_end_pos = pos + key_len_decoded;
//                     bool key_spans = key_end_pos > static_cast<size_t>(bytes_read);
                    
//                     // Track key reading state
//                     size_t key_bytes_read = 0;
//                     size_t key_bytes_remaining = key_len_decoded;
//                     bool key_matched = true;
//                     bool crossed_page_boundary = false;
                    
//                     // Read and compare key incrementally
//                     size_t current_page_idx = page_index;
//                     uint8_t* current_page_buf = page_buffer;
//                     void* current_page_aligned = aligned_buffer_raw;  // Track for cleanup
//                     bool current_page_owned = false;  // First page is already allocated
                    
//                     // Read first chunk from current page
//                     size_t bytes_available_in_current = (key_end_pos <= static_cast<size_t>(bytes_read)) 
//                         ? key_len_decoded 
//                         : (bytes_read - key_start_pos);
                    
//                     if (bytes_available_in_current > 0) {
//                         // Compare first chunk
//                         size_t compare_len = std::min(bytes_available_in_current, key_len);
//                         int cmp_result = std::memcmp(current_page_buf + key_start_pos, key, compare_len);
                        
//                         if (cmp_result != 0) {
//                             // Mismatch in first page - key doesn't match
//                             key_matched = false;
//                         } else {
//                             // Chunks match so far, check if we can determine a mismatch
//                             // If we've compared the full lookup key but stored key is longer, it's a mismatch
//                             if (compare_len >= key_len && key_len < key_len_decoded) {
//                                 key_matched = false;
//                             }
//                             // If we've compared the full stored key but lookup key is longer, it's a mismatch
//                             else if (compare_len >= key_len_decoded && key_len > key_len_decoded) {
//                                 key_matched = false;
//                             }
//                             // If keys are same length and we've compared all bytes, they match
//                             // (key_matched is already true, so no need to set it)
//                         }
                        
//                         key_bytes_read += bytes_available_in_current;
//                         key_bytes_remaining -= bytes_available_in_current;
//                     }
                    
//                     // If key spans pages and we haven't found a mismatch yet, continue reading
//                     if (key_spans && key_matched && key_bytes_remaining > 0) {
//                         crossed_page_boundary = true;
                        
//                         // Read remaining key bytes from subsequent pages
//                         size_t next_page_idx = current_page_idx + 1;
//                         size_t key_offset_in_lookup = key_bytes_read;
                        
//                         while (key_bytes_remaining > 0 && key_matched) {
//                             // Check if next page is valid
//                             if (next_page_idx >= metadata.num_pages() || !metadata.is_page_valid(next_page_idx)) {
//                                 key_matched = false;
//                                 break;
//                             }
                            
//                             // Read next page
//                             std::string next_sstable_path = metadata.get_sstable_path(next_page_idx, config_.data_directory);
//                             size_t next_page_offset = metadata.get_page_offset_in_sstable(next_page_idx);
                            
//                             void* next_aligned_buffer_raw = nullptr;
//                             uint8_t* next_page_buffer = nullptr;
//                             ssize_t next_bytes_read = 0;
                            
//                             if (!ReadPage(next_sstable_path, next_page_offset, &next_aligned_buffer_raw, &next_page_buffer, &next_bytes_read)) {
//                                 key_matched = false;
//                                 // next_aligned_buffer_raw is nullptr if ReadPage fails, so no need to free
//                                 break;
//                             }
                            
//                             // Free previous page if we allocated it (not the first page)
//                             if (current_page_owned && current_page_aligned != aligned_buffer_raw) {
//                                 free(current_page_aligned);
//                             }
                            
//                             // Update current page pointers
//                             current_page_idx = next_page_idx;
//                             current_page_buf = next_page_buffer;
//                             current_page_aligned = next_aligned_buffer_raw;
//                             current_page_owned = true;
                            
//                             // Read as much as we can from this page
//                             size_t bytes_to_read = std::min(static_cast<size_t>(next_bytes_read), key_bytes_remaining);
//                             size_t bytes_to_compare = std::min(bytes_to_read, key_len - key_offset_in_lookup);
                            
//                             if (bytes_to_compare > 0) {
//                                 // Compare this chunk
//                                 int cmp_result = std::memcmp(next_page_buffer, key + key_offset_in_lookup, bytes_to_compare);
//                                 if (cmp_result != 0) {
//                                     key_matched = false;
//                                     // Mismatch after crossing page boundary - exit bucket
//                                     free(next_aligned_buffer_raw);
//                                     free(aligned_buffer_raw);
//                                     buffer_freed = true;
//                                     should_exit_bucket = true;
//                                     break;
//                                 }
//                             }
                            
//                             // Check if we've completed comparison and keys have different lengths
//                             // If we've compared the full lookup key but stored key is longer, mismatch
//                             if (key_offset_in_lookup + bytes_to_compare >= key_len && key_len < key_len_decoded) {
//                                 key_matched = false;
//                                 free(next_aligned_buffer_raw);
//                                 free(aligned_buffer_raw);
//                                 buffer_freed = true;
//                                 should_exit_bucket = true;
//                                 break;
//                             }
//                             // If we've read the full stored key but lookup key is longer, mismatch
//                             if (key_bytes_read + bytes_to_read >= key_len_decoded && key_len > key_len_decoded) {
//                                 key_matched = false;
//                                 free(next_aligned_buffer_raw);
//                                 free(aligned_buffer_raw);
//                                 buffer_freed = true;
//                                 should_exit_bucket = true;
//                                 break;
//                             }
                            
//                             key_bytes_read += bytes_to_read;
//                             key_bytes_remaining -= bytes_to_read;
//                             key_offset_in_lookup += bytes_to_read;
                            
//                             // Move to next page if needed
//                             if (key_bytes_remaining > 0) {
//                                 next_page_idx++;
//                             }
//                         }
//                     }
                    
//                     // If we need to exit bucket (mismatch after crossing page boundary), break out of page loop
//                     if (should_exit_bucket) {
//                         break;
//                     }
                    
//                     // Clean up any pages we allocated (except first page)
//                     if (current_page_owned && current_page_aligned != aligned_buffer_raw) {
//                         free(current_page_aligned);
//                     }
                    
//                     // Check if we have a full match
//                     bool full_match = key_matched && key_bytes_read == key_len_decoded && key_len_decoded == key_len;
                    
//                     if (full_match) {
//                         // Keys match! Read the value
//                         // Calculate where value starts (accounting for page span)
//                         size_t value_start_offset = key_end_pos;
//                         size_t value_start_pos_in_page = value_start_offset;
                        
//                         // Determine which page(s) contain the value
//                         bool value_starts_in_current = value_start_pos_in_page < static_cast<size_t>(bytes_read);
//                         bool need_next_page_for_value = !value_starts_in_current || key_spans;
                        
//                         // Read value length varint (might be in current or next page)
//                         size_t value_varint_pos = value_start_pos_in_page;
//                         uint8_t value_len_decoded = 0;
//                         size_t value_len_bytes = 0;
                        
//                         if (value_starts_in_current && value_varint_pos + VARINT_MAX_BYTES <= static_cast<size_t>(bytes_read)) {
//                             // Value varint is in current page
//                             auto result = DecodeVarint(page_buffer + value_varint_pos, bytes_read - value_varint_pos);
//                             value_len_decoded = result.first;
//                             value_len_bytes = result.second;
//                         } else if (need_next_page_for_value) {
//                             // Value varint might be in next page - read next page
//                             size_t next_page_index = page_index + 1;
//                             if (next_page_index >= metadata.num_pages() || !metadata.is_page_valid(next_page_index)) {
//                                 break;
//                             }
                            
//                             std::string next_sstable_path = metadata.get_sstable_path(next_page_index, config_.data_directory);
//                             size_t next_page_offset = metadata.get_page_offset_in_sstable(next_page_index);
//                             int next_fd = open(next_sstable_path.c_str(), O_RDONLY | O_DIRECT);
//                             if (next_fd < 0) {
//                                 break;
//                             }
                            
//                             off_t next_seek_offset = static_cast<off_t>(next_page_offset * 4096);
//                             if (lseek(next_fd, next_seek_offset, SEEK_SET) < 0) {
//                                 close(next_fd);
//                                 break;
//                             }
                            
//                             void* next_aligned_buffer_raw = nullptr;
//                             if (posix_memalign(&next_aligned_buffer_raw, 4096, 4096) != 0) {
//                                 close(next_fd);
//                                 break;
//                             }
//                             uint8_t* next_page_buffer = static_cast<uint8_t*>(next_aligned_buffer_raw);
                            
//                             ssize_t next_bytes_read = read(next_fd, next_page_buffer, 4096);
//                             close(next_fd);
                            
//                             if (next_bytes_read < 0) {
//                                 free(next_aligned_buffer_raw);
//                                 break;
//                             }
                            
//                             // Value varint might start in current page or next page
//                             if (value_starts_in_current) {
//                                 // Combine varint from both pages if needed
//                                 size_t varint_bytes_in_current = bytes_read - value_varint_pos;
//                                 std::vector<uint8_t> varint_buf(VARINT_MAX_BYTES);
//                                 std::memcpy(varint_buf.data(), page_buffer + value_varint_pos, varint_bytes_in_current);
//                                 if (varint_bytes_in_current < VARINT_MAX_BYTES) {
//                                     std::memcpy(varint_buf.data() + varint_bytes_in_current, next_page_buffer, VARINT_MAX_BYTES - varint_bytes_in_current);
//                                 }
//                                 auto result = DecodeVarint(varint_buf.data(), VARINT_MAX_BYTES);
//                                 value_len_decoded = result.first;
//                                 value_len_bytes = result.second;
//                             } else {
//                                 // Value varint is entirely in next page
//                                 size_t varint_pos_in_next = value_varint_pos - bytes_read;
//                                 auto result = DecodeVarint(next_page_buffer + varint_pos_in_next, next_bytes_read - varint_pos_in_next);
//                                 value_len_decoded = result.first;
//                                 value_len_bytes = result.second;
//                             }
                            
//                             if (value_len_bytes == 0) {
//                                 free(next_aligned_buffer_raw);
//                                 break;
//                             }
                            
//                             // Read the full value (might span pages)
//                             size_t value_data_start = value_varint_pos + value_len_bytes;
//                             size_t value_data_start_in_current = (value_data_start < static_cast<size_t>(bytes_read)) ? value_data_start : bytes_read;
//                             size_t value_data_start_in_next = (value_data_start >= static_cast<size_t>(bytes_read)) ? (value_data_start - bytes_read) : 0;
                            
//                             size_t value_bytes_in_current = (value_data_start < static_cast<size_t>(bytes_read)) 
//                                 ? (bytes_read - value_data_start) : 0;
//                             size_t value_bytes_in_next = value_len_decoded - value_bytes_in_current;
                            
//                             if (value_bytes_in_next > static_cast<size_t>(next_bytes_read)) {
//                                 free(next_aligned_buffer_raw);
//                                 break;
//                             }
                            
//                             value_out.resize(value_len_decoded);
//                             if (value_bytes_in_current > 0) {
//                                 std::memcpy(value_out.data(), page_buffer + value_data_start_in_current, value_bytes_in_current);
//                             }
//                             if (value_bytes_in_next > 0) {
//                                 std::memcpy(value_out.data() + value_bytes_in_current, next_page_buffer + value_data_start_in_next, value_bytes_in_next);
//                             }
                            
//                             free(next_aligned_buffer_raw);
                            
//                             if (debug) {
//                                 std::cout << "[Get #" << call_num << "] KEY FOUND! Value length: " << value_len_decoded << std::endl;
//                             }
//                             free(aligned_buffer_raw);
//                             return true;
//                         } else {
//                             // Value varint is in current page - simple case
//                             auto result = DecodeVarint(page_buffer + value_varint_pos, bytes_read - value_varint_pos);
//                             value_len_decoded = result.first;
//                             value_len_bytes = result.second;
                            
//                             if (value_len_bytes == 0) {
//                                 break;
//                             }
                            
//                             size_t value_data_start = value_varint_pos + value_len_bytes;
                            
//                             if (value_data_start + value_len_decoded > static_cast<size_t>(bytes_read)) {
//                                 // Value spans to next page
//                                 size_t next_page_index = page_index + 1;
//                                 if (next_page_index >= metadata.num_pages() || !metadata.is_page_valid(next_page_index)) {
//                                     break;
//                                 }
                                
//                                 std::string next_sstable_path = metadata.get_sstable_path(next_page_index, config_.data_directory);
//                                 size_t next_page_offset = metadata.get_page_offset_in_sstable(next_page_index);
                                
//                                 void* next_aligned_buffer_raw = nullptr;
//                                 uint8_t* next_page_buffer = nullptr;
//                                 ssize_t next_bytes_read = 0;
                                
//                                 if (!ReadPage(next_sstable_path, next_page_offset, &next_aligned_buffer_raw, &next_page_buffer, &next_bytes_read)) {
//                                     break;
//                                 }
                                
//                                 size_t value_bytes_in_current = bytes_read - value_data_start;
//                                 size_t value_bytes_in_next = value_len_decoded - value_bytes_in_current;
                                
//                                 if (value_bytes_in_next > static_cast<size_t>(next_bytes_read)) {
//                                     free(next_aligned_buffer_raw);
//                                     break;
//                                 }
                                
//                                 value_out.resize(value_len_decoded);
//                                 std::memcpy(value_out.data(), page_buffer + value_data_start, value_bytes_in_current);
//                                 std::memcpy(value_out.data() + value_bytes_in_current, next_page_buffer, value_bytes_in_next);
                                
//                                 free(next_aligned_buffer_raw);
                                
//                                 if (debug) {
//                                     std::cout << "[Get #" << call_num << "] KEY FOUND! Value length: " << value_len_decoded << std::endl;
//                                 }
//                                 free(aligned_buffer_raw);
//                                 return true;
//                             }
                            
//                             // Value fits entirely in current page
//                             value_out.assign(page_buffer + value_data_start, page_buffer + value_data_start + value_len_decoded);
//                             if (debug) {
//                                 std::cout << "[Get #" << call_num << "] KEY FOUND! Value length: " << value_len_decoded << std::endl;
//                             }
//                             free(aligned_buffer_raw);
//                             return true;
//                         }
//                     }
                    
//                     // If key didn't match, handle accordingly
//                     if (!full_match) {
//                         // If we crossed page boundary and there was a mismatch, we already exited bucket
//                         // Otherwise, if key fits in first page and doesn't match, continue to next key
//                         if (!crossed_page_boundary) {
//                             // Key fits entirely in first page and doesn't match
//                             // Check if current key is greater than search key (we've passed it)
//                             size_t compare_len = std::min(static_cast<size_t>(key_len_decoded), key_len);
//                             int cmp_result = std::memcmp(page_buffer + key_start_pos, key, compare_len);
                            
//                             if (cmp_result > 0 || (cmp_result == 0 && key_len_decoded > key_len)) {
//                                 // Current key is greater than search key, stop searching this page
//                                 break;
//                             }
                            
//                             // Key is less than search key, skip to next entry
//                         } else {
//                             // We already exited bucket in the incremental reading loop above
//                             // This should not be reached, but handle it just in case
//                             break;
//                         }
//                     } else {
//                         // Key matched! Value reading is handled above in the full_match block
//                         // Continue to skip value reading logic below
//                         continue;
//                     }
                    
//                     // Key doesn't match and is less than search key, skip to next entry
//                     // Need to skip the full entry including value, handling page spans
//                     size_t entry_end = key_end_pos;
                    
//                     // Decode value length to know full entry size
//                     size_t value_varint_pos = entry_end;
//                     if (value_varint_pos + VARINT_MAX_BYTES > static_cast<size_t>(bytes_read)) {
//                         // Value varint spans - need to read next page
//                         size_t next_page_index = page_index + 1;
//                         if (next_page_index >= metadata.num_pages() || !metadata.is_page_valid(next_page_index)) {
//                             break;
//                         }
                        
//                         std::string next_sstable_path = metadata.get_sstable_path(next_page_index, config_.data_directory);
//                         size_t next_page_offset = metadata.get_page_offset_in_sstable(next_page_index);
                        
//                         void* next_aligned_buffer_raw = nullptr;
//                         uint8_t* next_page_buffer = nullptr;
//                         ssize_t next_bytes_read = 0;
                        
//                         if (!ReadPage(next_sstable_path, next_page_offset, &next_aligned_buffer_raw, &next_page_buffer, &next_bytes_read)) {
//                             break;
//                         }
                        
//                         // Combine varint from both pages
//                         std::vector<uint8_t> varint_buf(VARINT_MAX_BYTES);
//                         if (value_varint_pos < static_cast<size_t>(bytes_read)) {
//                             // Varint starts in current page
//                             size_t varint_bytes_in_current = bytes_read - value_varint_pos;
//                             std::memcpy(varint_buf.data(), page_buffer + value_varint_pos, varint_bytes_in_current);
//                             if (varint_bytes_in_current < VARINT_MAX_BYTES) {
//                                 std::memcpy(varint_buf.data() + varint_bytes_in_current, next_page_buffer, VARINT_MAX_BYTES - varint_bytes_in_current);
//                             }
//                         } else {
//                             // Varint is entirely in next page
//                             size_t varint_pos_in_next = value_varint_pos - bytes_read;
//                             if (varint_pos_in_next < static_cast<size_t>(next_bytes_read)) {
//                                 size_t varint_bytes_available = std::min(static_cast<size_t>(VARINT_MAX_BYTES), static_cast<size_t>(next_bytes_read) - varint_pos_in_next);
//                                 std::memcpy(varint_buf.data(), next_page_buffer + varint_pos_in_next, varint_bytes_available);
//                             }
//                         }
//                         auto result = DecodeVarint(varint_buf.data(), VARINT_MAX_BYTES);
//                         uint32_t skip_value_len = result.first;
//                         size_t skip_value_len_bytes = result.second;
                        
//                         free(next_aligned_buffer_raw);
                        
//                         if (skip_value_len_bytes == 0) {
//                             break;
//                         }
                        
//                         // Skip to after this entry (which spans pages)
//                         pos = bytes_read + (value_varint_pos + skip_value_len_bytes + skip_value_len - bytes_read);
//                         // Since entry spans, we're done with this page
//                         break;
//                     } else {
//                         // Value varint is in current page
//                         auto [skip_value_len, skip_value_len_bytes] = DecodeVarint(page_buffer + value_varint_pos, bytes_read - value_varint_pos);
//                         if (skip_value_len_bytes == 0) {
//                             break;
//                         }
                        
//                         size_t value_data_start = value_varint_pos + skip_value_len_bytes;
//                         size_t value_end = value_data_start + skip_value_len;
                        
//                         if (value_end > static_cast<size_t>(bytes_read)) {
//                             // Value spans - skip to next page
//                             pos = bytes_read;
//                             break;
//                         } else {
//                             // Entry fits in current page
//                             pos = value_end;
//                         }
//                     }
//                 }
                
//                 // Free aligned buffer after searching this page (if not already freed)
//                 if (!buffer_freed) {
//                     free(aligned_buffer_raw);
//                 }
//             }
            
//             // If we need to exit bucket, break out of bucket loop
//             if (should_exit_bucket) {
//                 break;
//             }
//         }
        
//         if (debug && call_num == 10) {
//             // Print summary after 10 calls
//             std::cout << "\n[Get Debug Summary]" << std::endl;
//             std::cout << "  Total Get calls: " << get_call_count.load() << std::endl;
//             std::cout << "  Memtable checks: " << memtable_checks.load() << std::endl;
//             std::cout << "  Bucket iterations: " << bucket_iterations.load() << std::endl;
//             std::cout << "  Candidate pages found: " << candidate_pages_found.load() << std::endl;
//             std::cout << "  Files opened: " << files_opened.load() << std::endl;
//             std::cout << "  Files failed: " << files_failed.load() << std::endl;
//             std::cout << "  Pages read: " << pages_read.load() << std::endl;
//             std::cout << "  Pages searched: " << pages_searched.load() << std::endl;
//             std::cout << std::endl;
//         }
//     }
    
//     // Key not found
//     if (debug) {
//         std::cout << "[Get #" << call_num << "] Key not found" << std::endl;
//     }
//     return false;
// }

// Helper function to read a page from a bucket by page index
// Computes SSTable path and page offset automatically from metadata
// aligned_buffer must be a pre-allocated 4096-byte aligned buffer
// Caller must already have metadata locked
std::string Database::DebugProbeKey(const uint8_t* key, size_t key_len) {
    // MISS AUTOPSY: re-walk the disk-probe chain for one key, printing every
    // decision point, so a failed Get names WHICH stage lied — candidate set,
    // metadata presence, fence lookup, file mapping, or page content.
    std::ostringstream os;
    if (trl_map_ == nullptr) return "no-map";
    auto cands = trl_map_->Get(key, key_len);
    std::vector<uint8_t> kv(key, key + key_len);
    os << "ncand=" << cands.size();
    for (uint16_t v : cands) {
        os << " |v=" << v;
        std::shared_ptr<const BucketMetadata> mp;
        {
            std::shared_lock<std::shared_mutex> l(bucket_metadata_mutex_);
            uint16_t physical = v;
            if (const auto young = young_transitions_.find(v); young != young_transitions_.end()) {
                const auto& transition = young->second;
                bool covered = transition.output_complete;
                for (const auto& range : transition.ranges) {
                    const bool before = std::lexicographical_compare(
                        key, key + key_len, range.first.begin(), range.first.end());
                    const bool after = std::lexicographical_compare(
                        range.second.begin(), range.second.end(), key, key + key_len);
                    covered = covered || (!before && !after);
                }
                if (covered) physical = transition.new_bucket;
                else if (transition.old_bucket) physical = *transition.old_bucket;
                os << " YOUNG(" << (covered ? "new" : "old") << ")->" << physical;
            } else if (const auto binding = run_generation_bindings_.find(v);
                       binding != run_generation_bindings_.end()) {
                physical = binding->second;
                os << " GENERATION->" << physical;
            }
            auto rr = bucket_route_range_redirects_.find(physical);
            if (rr != bucket_route_range_redirects_.end()) {
                for (const auto& range : rr->second.ranges) {
                    const bool before = std::lexicographical_compare(
                        key, key + key_len, range.first.begin(), range.first.end());
                    const bool after = std::lexicographical_compare(
                        range.second.begin(), range.second.end(), key, key + key_len);
                    if (!before && !after) {
                        physical = rr->second.output;
                        os << " RANGE->" << physical;
                        break;
                    }
                }
            }
            if (config_.size_tiered && !config_.rolling_bottom && physical == bottom_route_value_) {
                bool covered = false;
                if (bottom_transition_.active) {
                    covered = bottom_transition_.output_complete;
                    if (!covered) {
                        for (const auto& range : bottom_transition_.ranges) {
                            const bool before = std::lexicographical_compare(
                                key, key + key_len,
                                range.first.begin(), range.first.end());
                            const bool after = std::lexicographical_compare(
                                range.second.begin(), range.second.end(),
                                key, key + key_len);
                            if (!before && !after) {
                                covered = true;
                                break;
                            }
                        }
                    }
                    const auto selected = covered
                        ? bottom_transition_.new_bucket
                        : bottom_transition_.old_bucket;
                    if (selected.has_value()) physical = *selected;
                    os << " BOTTOM(" << (covered ? "new" : "old")
                       << ")->" << physical;
                } else if (bottom_resident_bucket_.has_value()) {
                    physical = *bottom_resident_bucket_;
                    os << " BOTTOM(resident)->" << physical;
                }
            }
            auto it = bucket_metadata_.find(physical);
            if (it == bucket_metadata_.end()) { os << " META-ABSENT"; continue; }
            mp = it->second;
        }
        const BucketMetadata& m = *mp;
        os << " ch=" << m.chunks.size() << " sep=" << m.chunk_separators.size()
           << " ids=" << m.sstable_ids.size() << " vpB=" << m.valid_pages_bitmap.size();
        if (!m.chunks.empty())
            os << " span=[" << m.chunks.front().start_page_index << ","
               << m.chunks.back().end_page_index << ")";
        const size_t cp = m.find_candidate_page(kv);
        if (cp == SIZE_MAX) { os << " fcp=NONE"; continue; }
        const size_t pos = cp / BucketMetadata::PAGES_PER_SSTABLE;
        os << " pg=" << cp << " pos=" << pos
           << " id=" << (pos < m.sstable_ids.size() ? (long long)m.sstable_ids[pos] : -1)
           << " valid=" << m.is_page_valid(cp);
        const std::string path = m.get_sstable_path(cp, config_.data_directory);
        os << " f=" << path.substr(path.find_last_of('/') + 1);
        int fd = axiom::storage::open(path.c_str(), O_RDONLY);
        if (fd < 0) { os << " OPEN-FAIL:" << errno; continue; }
        std::vector<uint8_t> buf(4096);
        const ssize_t r = axiom::storage::pread(fd, buf.data(), 4096,
                                  (off_t)m.get_page_offset_in_sstable(cp) * 4096);
        axiom::storage::close(fd);
        if (r <= 0) { os << " PREAD-FAIL:" << r; continue; }
        // Page header: big-endian start position of the first whole key.
        const uint16_t sp = (uint16_t)(buf[0] << 8 | buf[1]);
        os << " sp=" << sp;
        // Single-page record walk: is the key ON the fence-resolved page?
        // Distinguishes a lying fence (wrong page) from missing data.
        {
            size_t off = sp;
            bool found = false, spilled = false;
            size_t rec = 0;
            std::vector<uint8_t> last_k;
            while (off < 4096) {
                uint32_t kl = 0;
                bool more = true;
                while (more && off < 4096) {
                    kl = kl << 7 | (buf[off] & 0x7F);
                    more = (buf[off] & 0x80) != 0;
                    off++;
                }
                if (more || off + kl > 4096) { spilled = true; break; }
                if (kl == key_len && std::memcmp(buf.data() + off, key, kl) == 0) {
                    found = true;
                    break;
                }
                last_k.assign(buf.begin() + (ptrdiff_t)off,
                              buf.begin() + (ptrdiff_t)(off + kl));
                off += kl;
                uint32_t vl = 0;
                more = true;
                while (more && off < 4096) {
                    vl = vl << 7 | (buf[off] & 0x7F);
                    more = (buf[off] & 0x80) != 0;
                    off++;
                }
                if (more) { spilled = true; break; }
                off += vl;
                rec++;
            }
            os << " scan=" << (found ? "FOUND" : (spilled ? "SPILL" : "ABSENT"))
               << " recs=" << rec;
            if (!found && !last_k.empty()) {
                os << " last_tail=";
                for (size_t i = last_k.size() >= 4 ? last_k.size() - 4 : 0;
                     i < last_k.size(); i++)
                    os << std::hex << std::setw(2) << std::setfill('0')
                       << (int)last_k[i];
                os << std::dec;
            }
        }
        os << " want_tail=";
        for (size_t i = kv.size() >= 4 ? kv.size() - 4 : 0; i < kv.size(); i++)
            os << std::hex << std::setw(2) << std::setfill('0') << (int)kv[i];
        os << std::dec;
        // PRODUCTION-PATH read of the SAME page: published handle + O_DIRECT, exactly
        // what Get uses. A fresh-open success (above) with a prod FAIL or a
        // byte DIFF here convicts the fd/read layer, not the metadata.
        {
            static thread_local void* dbg_buf = nullptr;
            if (dbg_buf == nullptr &&
                posix_memalign(&dbg_buf, 4096, 4096) != 0)
                dbg_buf = nullptr;
            if (dbg_buf != nullptr) {
                ssize_t br = 0;
                const bool ok = ReadBucketPage(m, cp, dbg_buf, &br);
                os << " prod=" << (ok ? "OK" : "FAIL") << " br=" << br;
                if (ok && r > 0) {
                    const int cmpv = std::memcmp(dbg_buf, buf.data(), 4096);
                    if (cmpv == 0) {
                        os << " cmp=SAME";
                    } else {
                        size_t d = 0;
                        const uint8_t* pb = static_cast<const uint8_t*>(dbg_buf);
                        while (d < 4096 && pb[d] == buf[d]) d++;
                        os << " cmp=DIFF@" << d;
                    }
                }
            }
        }
        // Inode identity: the metadata-owned descriptor vs the current path.
        // The metadata lease pins this handle through the diagnostic read.
        {
            const size_t pos2 = cp / BucketMetadata::PAGES_PER_SSTABLE;
            const int read_fd = m.physical_view ? m.physical_view->ReadHandle(pos2) : -1;
            struct stat stp{};
            const bool have_path = (axiom::storage::stat(path.c_str(), &stp) == 0);
            os << " path_ino=" << (have_path ? (long long)stp.st_ino : -1)
               << " path_sz=" << (have_path ? (long long)stp.st_size : -1);
            if (read_fd < 0) {
                os << " published_fd=ABSENT";
            } else {
                struct stat stf{};
                if (axiom::storage::fstat(read_fd, &stf) == 0)
                    os << " fd_ino=" << (long long)stf.st_ino
                       << " fd_sz=" << (long long)stf.st_size
                       << (have_path && stf.st_ino != stp.st_ino
                               ? " INODE-MISMATCH" : "");
                else
                    os << " published_fd=FSTAT-FAIL:" << errno;
            }
        }
    }
    // Candidate decoding is the normal, lock-free lookup path.  Include the
    // underlying route cell as well so a miss can distinguish a genuinely
    // absent TRL route from an RCU snapshot/decoding disagreement.
    os << " |rawtrl={"
       << trl_map_->DebugScanChunkForHash(trl_map_->HashOfKey(key, key_len))
       << "}";
    return os.str();
}

std::string Database::DebugFailureSnapshot(const uint8_t* key, size_t key_len) {
    // This method is called only after the foreground Get has returned, so it
    // owns no read-path locks.  Take each subsystem snapshot independently;
    // never nest allocator/compaction/metadata/flight-recorder locks.
    std::ostringstream os;
    const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    os << "[axiom-read-failure-snapshot] mono=" << std::fixed
       << std::setprecision(6) << static_cast<double>(now_ns) / 1e9
       << "\nprobe: " << DebugProbeKey(key, key_len);

    // Establish whether the missing key is still owned by a searchable
    // memtable at the instant of failure.  This uses the same lifetime rules as
    // Get: announce an active-set hazard before taking a reader reference, and
    // take rotated-set references while holding flush_queue_mutex_.  Probing is
    // then safe outside the global locks.  A hit here with no disk route means
    // the foreground Get path lied; no hit means the key has already crossed
    // the publication boundary and the route/metadata side owns the failure.
    struct DebugMemtableSet {
        MemtableSet* set = nullptr;
        const char* owner = nullptr;
    };
    std::vector<DebugMemtableSet> debug_sets;
    {
        static thread_local HazardSlotDomain<MemtableSet>::Lease debug_lease;
        auto& slot = reader_hazards_.Acquire(debug_lease);
        for (;;) {
            MemtableSet* set = active_memtable_set_.load(std::memory_order_acquire);
            if (set == nullptr) break;
            slot.value.store(set, std::memory_order_release);
            if (active_memtable_set_.load(std::memory_order_acquire) == set) {
                set->AddReader();
                slot.value.store(nullptr, std::memory_order_release);
                debug_sets.push_back({set, "active"});
                break;
            }
            slot.value.store(nullptr, std::memory_order_release);
        }
    }
    {
        std::lock_guard<std::mutex> lock(flush_queue_mutex_);
        for (const auto& item : flush_queue_) {
            item.first->AddReader();
            debug_sets.push_back({item.first, "queued"});
        }
        for (MemtableSet* set : flushing_sets_) {
            set->AddReader();
            debug_sets.push_back({set, "flushing"});
        }
    }
    os << "\nmemtable-current sets=" << debug_sets.size();
    const uint64_t debug_hash = static_cast<uint64_t>(
        MemSpanHash{}(MemSpan{key, static_cast<uint32_t>(key_len)}));
    for (const DebugMemtableSet& item : debug_sets) {
        bool found = false;
        uint64_t best_seq = 0;
        std::vector<uint8_t> ignored;
        if (MemtableSet::KeyShardEnabled()) {
            found = item.set->MemtableForHash(debug_hash)->GetWithSeq(
                key, key_len, ignored, best_seq);
        } else {
            for (Memtable* memtable : item.set->GetMemtables()) {
                uint64_t seq = 0;
                std::vector<uint8_t> candidate;
                if (memtable->GetWithSeq(key, key_len, candidate, seq) &&
                    (!found || seq > best_seq)) {
                    found = true;
                    best_seq = seq;
                }
            }
        }
        os << "\n  owner=" << item.owner
           << " generation=" << item.set->L0GenerationSeq()
           << " slot=" << item.set->L0GenerationSlot();
        if (const auto range = item.set->GetSequenceRange())
            os << " seq=" << range->first << '-' << range->second;
        else
            os << " seq=empty";
        os << " key=" << (found ? "FOUND" : "absent");
        if (found) os << " key_seq=" << best_seq;
    }
    for (const DebugMemtableSet& item : debug_sets)
        item.set->ReleaseReader();

    if (trl_map_ != nullptr) {
        const auto layout = trl_map_->GetLevelLayout();
        os << "\ntrl-current levels=" << layout.size();
        for (const auto& level : layout) {
            os << "\n  physical=L" << level.levelIdx
               << " geometry=" << static_cast<unsigned>(level.cfg.bitSpacePower)
               << '/' << static_cast<unsigned>(level.cfg.lookaheadBits)
               << " value_bits=" << static_cast<unsigned>(level.cfg.valueBits)
               << " values=" << level.cfg.valueMin << '-' << level.cfg.valueMax
               << " widths=" << static_cast<unsigned>(level.minValueWidth)
               << '-' << static_cast<unsigned>(level.maxValueWidth)
               << " chunks=" << level.chunkCount
               << " entries="
               << trl_map_->GetLevelPackedEntryCount(level.levelIdx);
        }
        os << "\ntrl-contract: " << trl_map_->DrainDiagString();
    }

    if (bucket_id_allocator_ != nullptr) {
        const size_t tiers = bucket_id_allocator_->NumTiers();
        os << "\nlogical-tiers count=" << tiers;
        for (uint32_t tier = 0; tier < tiers; ++tier) {
            const auto range = bucket_id_allocator_->TierRange(tier);
            const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(tier);
            os << "\n  tier=" << tier << " ids=" << range.first << '-'
               << range.second << " runs=" << runs.size() << " routing=";
            if (tier == 0) {
                os << "L0-physical-ranges-" << config_.l0_max_generations;
            } else {
                os << 'L' << RoutingLevelForTier(tier);
            }
            os << " physical_ids=[";
            for (const auto& run : runs) {
                os << run.id << ':' << run.min_seq << '-' << run.max_seq;
                if (run.generation_seq)
                    os << "@g" << *run.generation_seq;
                os << ' ';
            }
            os << ']';
        }
    }

    {
        std::lock_guard<std::mutex> lock(compacting_mutex_);
        os << "\ncompaction-current inflight="
           << in_flight_compactions_.load(std::memory_order_relaxed)
           << " active_work="
           << active_compaction_work_.load(std::memory_order_relaxed)
           << " geometry_epoch="
           << tier_geometry_epoch_.load(std::memory_order_relaxed)
           << " deepening_pending="
           << geometric_deepening_pending_.load(std::memory_order_relaxed)
           << " merging_tiers=[";
        for (uint32_t tier : merging_tiers_) os << tier << ' ';
        os << "] compacting_ids=[";
        for (uint32_t id : compacting_ids_) os << id << ' ';
        os << "] pending_outputs=[";
        for (const auto& [output, inputs] : pending_merge_outputs_) {
            os << output << "<-(";
            for (uint16_t input : inputs) os << input << ' ';
            os << ") ";
        }
        os << ']';
    }

    {
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        os << "\nmetadata-current buckets=" << bucket_metadata_.size()
           << " redirects=" << bucket_route_redirects_.size()
           << " range_redirects=" << bucket_route_range_redirects_.size()
           << " bottom={active=" << bottom_transition_.active
           << " complete=" << bottom_transition_.output_complete
           << " route=" << bottom_transition_.route_value
           << " old=";
        if (bottom_transition_.old_bucket) os << *bottom_transition_.old_bucket;
        else os << "none";
        os << " new=" << bottom_transition_.new_bucket
           << " ranges=" << bottom_transition_.ranges.size() << '}';
    }

    const ReadStats reads = GetReadStats();
    os << "\nread-current gets=" << reads.gets
       << " probes=" << reads.bucket_probes
       << " misses=" << reads.probe_misses
       << " fp=" << reads.probe_fp
       << " stale=" << reads.probe_stale
       << " reprobe=" << reads.probe_reprobe
       << " zero_cand_reappear=" << reads.zero_cand_reappear
       << " page_reads=" << reads.page_reads;
    os << '\n' << g_database_flight.Snapshot("database-flight");
    if (trl_map_ != nullptr) os << '\n' << trl_map_->DebugRecentEvents();
    return os.str();
}

bool Database::ReadBucketPage(
    const BucketMetadata& metadata,
    size_t page_index,
    void* aligned_buffer,
    ssize_t* bytes_read_out,
    bool check_valid,
    std::error_code* error
) {
    AXIOM_READ_STAGE_SCOPE(page_stage, PageCacheAndDescriptors);
    // Check if page index is within bounds
    if (page_index >= metadata.num_pages()) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "Invalid page index: " << page_index << " (line " << __LINE__ << ")" << std::endl;
        });
        return false;  // Invalid page
    }
    // Optionally check if page is marked as valid (skip for value continuation pages)
    if (check_valid && !metadata.is_page_valid(page_index)) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "Invalid page index: " << page_index << " (not marked as valid, line " << __LINE__ << ")" << std::endl;
        });
        return false;  // Invalid page
    }

    const size_t page_offset_in_sstable = metadata.get_page_offset_in_sstable(page_index);
    const size_t sst_index = page_index / BucketMetadata::PAGES_PER_SSTABLE;
    const size_t file_position = metadata.sstable_ids.empty() ? sst_index
        : std::min(sst_index, metadata.sstable_ids.size() - 1);
    const uint64_t fd_sst_id = metadata.sstable_ids.empty()
        ? static_cast<uint64_t>(sst_index) : metadata.sstable_ids[file_position];
    const PageCache::Key pc_key{metadata.fd_cache_incarnation, fd_sst_id,
                                static_cast<uint64_t>(page_offset_in_sstable)};
    if (page_cache_ && page_cache_->Lookup(pc_key, aligned_buffer)) {
        *bytes_read_out = 4096;
        return true;
    }
    // Publication opened every file. The caller already owns this immutable
    // metadata image through completion, including its physical view. That
    // ownership prevents descriptor close/reuse without another hash lookup,
    // shard mutex, per-page pin, or pathname allocation.
    const auto t_open0 = std::chrono::steady_clock::now();
    const int read_fd = metadata.physical_view
        ? metadata.physical_view->ReadHandle(file_position) : -1;
    get_segs_[kGetOpen].Record(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - t_open0).count()));
    if (read_fd < 0) {
        if (error) *error = std::make_error_code(std::errc::illegal_byte_sequence);
        return false;
    }
    const auto t_pread0 = std::chrono::steady_clock::now();
    ssize_t bytes_read;
    int read_error = 0;
    {
        IoScope io(IoAccount::kGetRead, 4096, 1, shutdown_io_.max_transfer_bytes());
        const auto service_begin = std::chrono::steady_clock::now();
        // SAME CONTRACT, DIFFERENT ISSUE PATH. UringRead::Pread is synchronous and
        // returns pread(2)'s byte count, so nothing above this line changes --
        // including Database::Get's signature, which is the constraint. Default OFF
        // (AXIOM_URING_READ), and the disabled path calls ::pread directly, so one
        // binary serves both arms of an A/B.
        AXIOM_READ_STAGE_SCOPE(read_stage, ReadCompletionWait);
        bytes_read = UringRead::Enabled()
            ? UringRead::Pread(read_fd, aligned_buffer, 4096,
                               static_cast<off_t>(page_offset_in_sstable * 4096),
                               &shutdown_io_.diagnostics(), &shutdown_io_)
            : axiom::storage::pread(read_fd, aligned_buffer, 4096,
                    static_cast<off_t>(page_offset_in_sstable * 4096));
        if (bytes_read < 0) read_error = errno ? errno : EIO;
        const auto service_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - service_begin).count());
        stat_get_device_ns_.fetch_add(service_ns, std::memory_order_relaxed);
        stat_get_device_ops_.fetch_add(1, std::memory_order_relaxed);
        io.Settle(bytes_read);
    }
    get_segs_[kGetPread].Record(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - t_pread0).count()));

    if (bytes_read < 0) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "Failed to read page: " << bytes_read << " errno=" << read_error
                << " (line " << __LINE__ << ")" << std::endl;
        });
        // The immutable file handle remains owned by its metadata. A transport
        // error must not close a descriptor shared with independent readers.
        if (error) *error = std::error_code(read_error, std::system_category());
        return false;
    }
    
    if (bytes_read != kRecordPageBytes ||
        !VerifyRecordPage(aligned_buffer, metadata.page_format)) {
        if (error) *error = std::make_error_code(std::errc::illegal_byte_sequence);
        return false;
    }
    if (page_cache_) page_cache_->Insert(pc_key, aligned_buffer);
    // Set output parameters
    *bytes_read_out = bytes_read;
    stat_get_page_reads_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

uint64_t Database::TombstoneGcBefore(const std::vector<std::string>& inputs) {
    uint64_t before = write_sequences_.CompletedBefore(next_sequence_number_);
    struct Readers {
        std::vector<MemtableSet*> sets;
        ~Readers() { for (auto* set : sets) set->ReleaseReader(); }
        void Add(MemtableSet* set) {
            if (set) { sets.push_back(set); set->AddReader(); }
        }
    } readers;
    {
        // A rotating/batch writer can hold active_set_mutex_ while waiting
        // for pipeline memory. Compaction must remain able to release that
        // memory. Pin the active image through the existing hazard/refcount
        // handoff instead of depending on writer admission ownership.
        static thread_local HazardSlotDomain<MemtableSet>::Lease reader_lease;
        auto& hazard = reader_hazards_.Acquire(reader_lease).value;
        struct Clear {
            std::atomic<MemtableSet*>& hazard;
            ~Clear() { hazard.store(nullptr, std::memory_order_release); }
        } clear{hazard};
        for (;;) {
            auto* active = active_memtable_set_.load(std::memory_order_acquire);
            if (!active) break;
            hazard.store(active, std::memory_order_release);
            if (active_memtable_set_.load(std::memory_order_acquire) == active) {
                readers.Add(active);
                break;
            }
            hazard.store(nullptr, std::memory_order_release);
        }
    }
    {
        std::lock_guard<std::mutex> lock(flush_queue_mutex_);
        for (const auto& pending : flush_queue_) readers.Add(pending.first);
        for (auto* set : flushing_sets_) readers.Add(set);
    }
    for (auto* set : readers.sets)
        for (const auto* table : set->GetMemtables())
            if (const auto range = table->GetSequenceRange())
                before = std::min(before, range->first);
    // Capture runs after pinning memory. Flush publishes its run before
    // releasing its memtable image, so an older record cannot fall through a
    // gap between the two observations. Competing merges keep conservative
    // input sequence ranges in their published outputs, including fragments.
    std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
    for (const auto& entry : bucket_metadata_) {
        const auto& metadata = *entry.second;
        const std::string id = "bucket-" + std::to_string(entry.first);
        if (std::find(inputs.begin(), inputs.end(), id) != inputs.end()) continue;
        if (metadata.record_format == kTypedRecordFormat)
            before = std::min(before, metadata.record_base_seq);
        else if (const auto range = bucket_id_allocator_->GetRunSeqRange(entry.first))
            before = std::min(before, range->first);
        else
            return 0; // An unclassified legacy publication cannot prove coverage.
    }
    return before;
}

bool Database::Get(const uint8_t* key, size_t key_len,
                   std::vector<uint8_t>& value_out,
                   std::error_code& error) {
    uint64_t sequence;
    return GetWithSeq(key, key_len, value_out, sequence, error);
}

bool Database::GetWithSeq(const uint8_t* key, size_t key_len,
                          std::vector<uint8_t>& value_out, uint64_t& sequence_out,
                          std::error_code& error) {
    if (config_.merge_operators && config_.merge_operators->Any()) {
        const auto status = GetWithSeq({}, Slice(key, key_len), &value_out, &sequence_out);
        error.clear();
        if (!status.ok() && !status.IsNotFound()) error = std::make_error_code(status.IsCorruption()
            ? std::errc::illegal_byte_sequence : std::errc::io_error);
        return status.ok();
    }
    return GetAtReadBefore(key, key_len, value_out, sequence_out, error, UINT64_MAX);
}

Snapshot Database::GetSnapshot() {
    if (config_.record_format_version != kTypedRecordFormat)
        throw std::system_error(std::make_error_code(std::errc::operation_not_supported),
                                "snapshots require typed record output");
    if (shutdown_flag_.load(std::memory_order_acquire))
        throw std::system_error(std::make_error_code(std::errc::operation_canceled),
                                "database is shutting down");
    // Membership and its sequence observation share one mutex. A pending
    // non-fencing cut is reusable only while no newer sequence was reserved.
    // An already committed later image therefore forces a fresh group.
    const auto joinable_group = [&] {
        if (snapshot_group_ && snapshot_group_->captured_before &&
            !WriteSequenceDomain::IsCurrentReadBoundary(
                next_sequence_number_, *snapshot_group_->captured_before))
            snapshot_group_.reset();
        return snapshot_group_;
    };
    std::shared_ptr<SnapshotGroup> group;
    bool leader = false;
    {
        std::lock_guard<std::mutex> lock(snapshot_group_mutex_);
        group = joinable_group();
    }
    if (!group) {
        // Allocation and destruction stay outside membership ownership. A
        // simultaneous leader may have opened a group while we allocated.
        auto candidate = std::allocate_shared<SnapshotGroup>(
            TrackedHeapAllocator<SnapshotGroup, TrackedHeapTag::kSnapshotReaders>{});
        std::lock_guard<std::mutex> lock(snapshot_group_mutex_);
        if (auto current = joinable_group()) group = std::move(current);
        else {
            group = std::move(candidate);
            snapshot_group_ = group;
            leader = true;
        }
    }
    if (!leader) {
        std::unique_lock<std::mutex> lock(group->mutex);
        group->cv.wait(lock, [&] { return group->ready; });
        if (group->failure) std::rethrow_exception(group->failure);
        return group->snapshot;
    }
    try {
        auto result = CreateSnapshot(group);
        // The cut is registered and its creator has released all sequence,
        // batch and memtable ownership. Delivering it, including a delayed
        // follower or a notification syscall, is not a writer dependency.
        {
            std::lock_guard<std::mutex> lock(group->mutex);
            group->snapshot = result;
            group->ready = true;
        }
        group->cv.notify_all();
        return result;
    }
    catch (...) {
        // Neither an incomplete cut nor a failed leader may strand members.
        CloseSnapshotGroup(group);
        {
            std::lock_guard<std::mutex> lock(group->mutex);
            group->failure = std::current_exception();
            group->ready = true;
        }
        group->cv.notify_all();
        throw;
    }
}

void Database::CloseSnapshotGroup(const std::shared_ptr<SnapshotGroup>& group) {
    std::lock_guard<std::mutex> lock(snapshot_group_mutex_);
    if (snapshot_group_ == group) snapshot_group_.reset();
}

Snapshot Database::CreateSnapshot(const std::shared_ptr<SnapshotGroup>& group) {
    std::unique_lock<std::shared_mutex> filter_publication;
    if (config_.compaction_filters && config_.compaction_filters->Any())
        filter_publication = snapshot_mutations_.BeginSnapshot();
    if (shutdown_flag_.load(std::memory_order_acquire))
        throw std::system_error(std::make_error_code(std::errc::operation_canceled),
                                "database is shutting down");
    const auto register_snapshot = [&](auto& boundary) {
        auto registration = std::allocate_shared<SnapshotRegistry::Handle>(
            TrackedHeapAllocator<SnapshotRegistry::Handle, TrackedHeapTag::kSnapshotReaders>{},
            snapshots_.Register(boundary));
        Snapshot result;
        result.read_before_ = registration->read_before();
        result.registration_ = std::move(registration);
        // Non-fencing membership checks the captured clock until closure.
        // The guarded path excludes newer writes through TTL sampling.
        // Later callers form a fresh cut even while this leader is paused.
        CloseSnapshotGroup(group);
        if (config_.compaction_filters && config_.compaction_filters->HasTtl())
            result.read_time_micros_ = config_.compaction_filters->NowMicros();
        return result;
    };
    static thread_local WriteSequenceDomain::Lease lease;
    if (!(config_.compaction_filters && config_.compaction_filters->HasTtl())) {
        // Existing protected versions make later publications independent of
        // this cut. Pin the owner before observing the sequence clock, then
        // check its identity again: rotation across capture requires the
        // existing initialization/drain path instead of guessing its history.
        struct Reader {
            MemtableSet* set = nullptr;
            ~Reader() { if (set) set->ReleaseReader(); }
        } reader;
        static thread_local HazardSlotDomain<MemtableSet>::Lease reader_lease;
        auto& hazard = reader_hazards_.Acquire(reader_lease).value;
        for (;;) {
            auto* active = active_memtable_set_.load(std::memory_order_acquire);
            if (!active) break;
            hazard.store(active, std::memory_order_release);
            if (active_memtable_set_.load(std::memory_order_acquire) == active) {
                active->AddReader();
                hazard.store(nullptr, std::memory_order_release);
                reader.set = active;
                break;
            }
            hazard.store(nullptr, std::memory_order_release);
        }
        bool protected_history = reader.set != nullptr;
        if (reader.set) for (const auto* table : reader.set->GetMemtables())
            if (!table->HasProtectedHistory()) { protected_history = false; break; }
        if (protected_history) {
            // Publish the captured cut under membership ownership. A follower
            // can reuse it only while the clock still equals this boundary;
            // the first newer reservation closes it to subsequent callers.
            std::unique_lock<std::mutex> membership(snapshot_group_mutex_);
            auto boundary = write_sequences_.CaptureReadBoundary(next_sequence_number_, lease);
            group->captured_before = boundary.read_before();
            membership.unlock();
            if (active_memtable_set_.load(std::memory_order_acquire) == reader.set) {
                if (snapshot_cut_test_hook_) snapshot_cut_test_hook_(boundary.read_before());
                boundary.WaitForEarlier();
                // A point reserves its sequence before choosing a memtable.
                // Rotation during this drain may therefore install a pre-cut
                // point in an unprotected successor. Revalidate only after all
                // earlier images finish; otherwise retry with a fresh cut and
                // the existing history-initialization fence below. A later
                // rotation is safe: remaining writers are all after this cut.
                if (active_memtable_set_.load(std::memory_order_acquire) == reader.set)
                    return register_snapshot(boundary);
            }
            // The failed tentative cut returns no handle. Its slot and pin
            // release before any exclusive fallback ownership is acquired.
        }
    }
    {
        auto boundary = write_sequences_.BeginSnapshotBoundaryIfReady(next_sequence_number_, lease);
        if (boundary.ready()) {
            // A private batch can copy while this snapshot registers: it has
            // no sequence yet, and the fence excludes its eventual publication.
            // Pin the active owner using the same hazard/refcount handoff as
            // point reads; never acquire locks needed by that batch here.
            struct Reader {
                MemtableSet* set = nullptr;
                ~Reader() { if (set) set->ReleaseReader(); }
            } reader;
            static thread_local HazardSlotDomain<MemtableSet>::Lease reader_lease;
            auto& hazard = reader_hazards_.Acquire(reader_lease).value;
            for (;;) {
                auto* active = active_memtable_set_.load(std::memory_order_acquire);
                if (!active) break;
                hazard.store(active, std::memory_order_release);
                if (active_memtable_set_.load(std::memory_order_acquire) == active) {
                    active->AddReader();
                    hazard.store(nullptr, std::memory_order_release);
                    reader.set = active;
                    break;
                }
                hazard.store(nullptr, std::memory_order_release);
            }
            bool protected_history = true;
            if (reader.set) for (const auto* table : reader.set->GetMemtables()) {
                if (table->HasProtectedHistory()) continue;
                const auto range = table->GetSequenceRange();
                if (range && range->first < boundary.read_before()) {
                    protected_history = false;
                    break;
                }
            }
            // A successor born after the fence has no visible records. A
            // sealed predecessor needs only its heads at this newest boundary.
            // Already-protected active history needs no second marking pass.
            if (protected_history) return register_snapshot(boundary);
        }
    }
    // Initial history protection and unfinished unprepared writers still need
    // the existing drain order. Prepared owners finish under the fast fence
    // without closing independent batch admission. The attempted fence is released:
    // no batch/shard/rotation dependency can be held behind it.
    auto batch_lock = LockBatchPreparation();
    if (shutdown_flag_.load(std::memory_order_acquire))
        throw std::system_error(std::make_error_code(std::errc::operation_canceled),
                                "database is shutting down");
    auto boundary = write_sequences_.BeginSnapshotBoundary(next_sequence_number_, lease);
    ActiveSetLock active_lock(shutdown_io_, active_set_mutex_);
    if (auto* active = active_memtable_set_.load(std::memory_order_acquire);
        active && boundary.read_before() != 0)
        for (auto* table : active->GetMemtables())
            table->ProtectSnapshotBoundary(boundary.read_before());
    // Rotation cannot seal this protected table before registration. Sealed
    // predecessors contain only records below the fence and need their heads.
    return register_snapshot(boundary);
}

bool Database::OwnsSnapshot(const Snapshot& snapshot) const {
    return snapshot && snapshots_.Owns(
        *std::static_pointer_cast<const SnapshotRegistry::Handle>(snapshot.registration_));
}

Status Database::Get(const ReadOptions& options, Slice key, std::vector<uint8_t>* value) {
    uint64_t sequence;
    return GetWithSeq(options, key, value, &sequence);
}

Status Database::GetLatestSequence(Slice key, uint64_t* sequence) {
    if (!sequence || !key.valid() || key.size() > UINT32_MAX)
        return Status::InvalidArgument("invalid sequence lookup");
    std::vector<uint8_t> value;
    std::error_code error;
    GetAtReadBefore(reinterpret_cast<const uint8_t*>(key.data()), key.size(), value,
                    *sequence, error, UINT64_MAX);
    return Status::FromError(error);
}

Status Database::HasWriteSince(Slice key, const Snapshot& snapshot, bool* changed) {
    if (changed) *changed = false;
    if (!changed || !key.valid() || key.size() > UINT32_MAX || !OwnsSnapshot(snapshot))
        return Status::InvalidArgument("invalid conflict lookup or snapshot");
    std::vector<uint8_t> value;
    std::error_code error;
    uint64_t sequence = kNoRecordSequence;
    GetAtReadBefore(reinterpret_cast<const uint8_t*>(key.data()), key.size(), value,
                    sequence, error, UINT64_MAX, nullptr, snapshot.read_before());
    if (!error) *changed = sequence != kNoRecordSequence && sequence >= snapshot.read_before();
    return Status::FromError(error);
}

Status Database::HasWritesSinceLocked(const Slice* keys, size_t count,
                                     const Snapshot& snapshot, bool* changed) {
    if (changed) *changed = false;
    if (!changed || (count && !keys) || !OwnsSnapshot(snapshot))
        return Status::InvalidArgument("invalid conflict lookup or snapshot");
    for (size_t i = 0; i < count; ++i)
        if (!keys[i].valid() || keys[i].size() > UINT32_MAX)
            return Status::InvalidArgument("invalid conflict key");
    if (!count) return Status::OK();

    // Account for this whole engine operation once. Nested routed fallbacks
    // retain per-key read traffic, without remeasuring caller idle/CPU time.
    const auto caller = caller_slack_.Enter();
    const uint64_t minimum = snapshot.read_before();
    const auto disk_fallback = [&]() {
        for (size_t i = 0; i < count; ++i) {
            const auto status = HasWriteSince(keys[i], snapshot, changed);
            if (!status.ok() || *changed) return status;
        }
        return Status::OK();
    };
    {
        // A recent run can contain a conflict. Preserve the routed lookup,
        // including range-only runs, run leases and retained delete history.
        if (published_record_max_seq_.load(std::memory_order_acquire) >= minimum)
            return disk_fallback();
        // Exact key/range ownership already excludes relevant publications.
        // An unrelated batch's epoch is not a dependency for this validation.
        struct Readers {
            absl::InlinedVector<MemtableSet*, 8> sets;
            size_t owned = 0;
            ~Readers() { for (size_t i = 0; i < owned; ++i) sets[i]->ReleaseReader(); }
            void Add(MemtableSet* set) {
                // Allocate before taking the reference, while the hazard or
                // queue mutex still pins the owner, so bad_alloc cannot leak.
                sets.push_back(set);
                set->AddReader();
                ++owned;
            }
        } readers;
        static thread_local HazardSlotDomain<MemtableSet>::Lease lease;
        auto& hazard = reader_hazards_.Acquire(lease).value;
        {
            struct Clear {
                std::atomic<MemtableSet*>& hazard;
                ~Clear() { hazard.store(nullptr, std::memory_order_release); }
            } clear{hazard};
            for (;;) {
                auto* active = active_memtable_set_.load(std::memory_order_acquire);
                if (!active) break;
                hazard.store(active, std::memory_order_release);
                if (active_memtable_set_.load(std::memory_order_acquire) == active) {
                    readers.Add(active);
                    break;
                }
                hazard.store(nullptr, std::memory_order_release);
            }
        }
        static thread_local ReadableMemoryDomain::Lease memory_lease;
        ReadableMemoryDomain::Guard memory(readable_memory_, memory_lease);
        if (memory.get()) for (auto* set : memory->sets)
            if (std::find(readers.sets.begin(), readers.sets.end(), set) == readers.sets.end())
                readers.sets.push_back(set);
        bool conflict = false;
        // Independent keys expose their slot and record misses together, as
        // MultiGet's bounded probe does; each key keeps its own set, shard and
        // range-tombstone checks, and the first conflict ends the validation.
        constexpr size_t kBatch = Memtable::kLatestProbeBatch;
        std::array<MemSpan, kBatch> spans, shard_spans;
        std::array<uint64_t, kBatch> hashes, shard_hashes;
        std::array<const MemtableSlot*, kBatch> latest;
        const auto newer = [&](const Memtable* table, const MemSpan* probes, const uint64_t* probe_hashes, size_t n) {
            if (n == 0) return false;
            const auto range = table->GetSequenceRange();
            if (!range || range->second < minimum) return false;
            if (!table->FindLatestBatch(probes, probe_hashes, n, latest.data()))
                throw std::logic_error("invalid bounded conflict probe");
            for (size_t j = 0; j < n; ++j)
                if (latest[j] && table->Sequence(*latest[j]) >= minimum) return true;
            return false;
        };
        for (size_t first = 0; first < count && !conflict; first += kBatch) {
            const size_t n = std::min(kBatch, count - first);
#if AXIOM_INSTRUMENT
            const auto started = std::chrono::steady_clock::now();
#else
            get_segs_[kGetTotal].count.fetch_add(n, std::memory_order_relaxed);
#endif
            for (size_t j = 0; j < n; ++j) {
                spans[j] = {reinterpret_cast<const uint8_t*>(keys[first + j].data()),
                            static_cast<uint32_t>(keys[first + j].size())};
                hashes[j] = MemSpanHash{}(spans[j]);
            }
            for (const auto* set : readers.sets) {
                const auto& tables = set->GetMemtables();
                if (!tables.empty())
                    for (size_t j = 0; j < n && !conflict; ++j) {
                        const auto range = tables.front()->CoveringRangeSequence(keys[first + j], UINT64_MAX);
                        conflict = range && *range >= minimum;
                    }
                if (!conflict && MemtableSet::KeyShardEnabled()) {
                    for (const auto* table : tables) {
                        size_t m = 0;
                        for (size_t j = 0; j < n; ++j)
                            if (set->MemtableForHash(hashes[j]) == table) {
                                shard_spans[m] = spans[j]; shard_hashes[m++] = hashes[j];
                            }
                        if (newer(table, shard_spans.data(), shard_hashes.data(), m)) { conflict = true; break; }
                    }
                } else if (!conflict) {
                    for (const auto* table : tables)
                        if (newer(table, spans.data(), hashes.data(), n)) { conflict = true; break; }
                }
                if (conflict) break;
            }
#if AXIOM_INSTRUMENT
            const auto elapsed = static_cast<uint64_t>(std::chrono::duration_cast<
                std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
            for (size_t j = 0; j < n; ++j) {
                get_segs_[kGetMem].Record(elapsed / n);
                get_segs_[kGetTotal].Record(elapsed / n);
            }
#endif
        }
        // Flush raises the disk bound before removing its memory owner under
        // the queue mutex. A handoff missed by the pinned view therefore forces
        // the normal disk path. No mutation may disappear between the two.
        if (published_record_max_seq_.load(std::memory_order_acquire) < minimum) {
            *changed = conflict;
            return Status::OK();
        }
    }
    // A concurrent handoff needs the routed check, but its source memory must
    // not remain pinned through that disk I/O.
    return disk_fallback();
}

Status Database::GetWithSeq(const ReadOptions& options, Slice key,
                            std::vector<uint8_t>* value, uint64_t* sequence) {
    if (sequence) *sequence = kNoRecordSequence;
    if (value) value->clear();
    if (!value || !sequence || key.size() > UINT32_MAX || (key.size() != 0 && !key.data()))
        return Status::InvalidArgument("invalid Get arguments");
    Snapshot snapshot = options.snapshot;
    if (snapshot && !OwnsSnapshot(snapshot))
        return Status::InvalidArgument("snapshot belongs to another database");
    std::error_code error;
    RecordType type = RecordType::kPut;
    const bool found = GetAtReadBefore(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                                      *value, *sequence, error,
                                      snapshot ? snapshot.read_before() : UINT64_MAX, &type);
    if (!error && found && type == RecordType::kMerge) {
        try {
            if (!snapshot) snapshot = GetSnapshot();
            return ResolveMergeRead(snapshot.read_before(), key, value, sequence);
        } catch (const std::system_error& failure) {
            value->clear(); *sequence = kNoRecordSequence;
            return Status::FromError(failure.code());
        }
    }
    return error ? Status::FromError(error) : found ? Status::OK() : Status::NotFound();
}

bool Database::GetAtReadBefore(const uint8_t* key, size_t key_len,
                               std::vector<uint8_t>& value_out, uint64_t& sequence_out,
                               std::error_code& error, uint64_t read_before, RecordType* type_out,
                               uint64_t minimum_sequence) try {
    sequence_out = kNoRecordSequence;
    if (read_before == 0) { error.clear(); value_out.clear(); return false; }
    // Snapshot creation drains every earlier sequence reservation and protects
    // its versions before releasing the publication fence. Later publications
    // cannot contribute a visible version, even while their heads are changing.
    // Retrying such a read would only repeat work for unrelated transactions.
    if (read_before != UINT64_MAX) {
#if AXIOM_MERGE_LOCALIZE_VERIFY
        RecordType verify_type = RecordType::kPut;
        RecordType* type_slot = type_out ? type_out : &verify_type;
        const bool found = GetOnce(key, key_len, value_out, sequence_out, error, read_before,
                                   type_slot, minimum_sequence);
        if (!error)
            VerifyLocalizedRead(key, key_len, read_before, minimum_sequence, found, sequence_out,
                                *type_slot, value_out, false);
        return found;
#else
        return GetOnce(key, key_len, value_out, sequence_out, error, read_before,
                       type_out, minimum_sequence);
#endif
    }
    for (;;) {
        uint64_t epoch;
        if (!range_write_epoch_.TryRead(epoch)) { std::this_thread::yield(); continue; }
        uint64_t sequence = kNoRecordSequence;
        const bool found = GetOnce(key, key_len, value_out, sequence, error, read_before, type_out, minimum_sequence);
        if (error || range_write_epoch_.Unchanged(epoch)) {
            if (!error) sequence_out = sequence;
            return found;
        }
    }
} catch (const IoShutdownError& failure) {
    // GetOnce's invariant boundaries precede acquisition or explicitly release
    // every physical prelease. Its metadata hazard and lock owners are gone
    // before waking terminal work.
    // Never turn an unresolved authoritative route into a false NotFound.
    NotifyShutdownIoFailure();
    value_out.clear();
    sequence_out = kNoRecordSequence;
    error = failure.code();
    return false;
}

void Database::ResolveReadLeases(const PublishedReadMetadata& view,
    const uint8_t* key, size_t key_len, const uint16_t* candidates, size_t candidate_count,
    absl::InlinedVector<std::shared_ptr<const BucketMetadata>, 8>& leases,
    bool& had_unresolved) const {
    leases.clear(); had_unresolved = false;
    const auto covered = [&](const BucketMetadataRanges& ranges) {
        return !ranges.empty() && PublishedRangesCover(ranges, key, key_len);
    };
    const auto redirect_range = [&](uint16_t value) {
        const auto redirect = view.range_redirects.find(value);
        return redirect != view.range_redirects.end() && covered(redirect->second.ranges)
            ? redirect->second.output : value;
    };
    for (size_t index = 0; index < candidate_count; ++index) {
        uint16_t value = candidates[index];
        value = redirect_range(value);
        bool bound = false;
        if (const auto young = view.young.find(value); young != view.young.end()) {
            const auto& transition = young->second;
            const bool complete = transition.output_complete || covered(transition.ranges);
            if (!complete && !transition.old_bucket) continue;
            value = complete ? transition.new_bucket : *transition.old_bucket;
            bound = true;
        } else if (const auto binding = view.bindings.find(value); binding != view.bindings.end()) {
            value = binding->second; bound = true;
        }
        if (bound) value = redirect_range(value);
        else if (config_.size_tiered && !config_.rolling_bottom && value == bottom_route_value_) {
            if (view.bottom.active) {
                const bool complete = view.bottom.output_complete || covered(view.bottom.ranges);
                if (!complete && !view.bottom.old_bucket) continue;
                value = complete ? view.bottom.new_bucket : *view.bottom.old_bucket;
            } else {
                if (!view.resident) continue;
                value = *view.resident;
            }
        }
        for (unsigned hop = 0; hop < 4; ++hop) {
            const auto redirect = view.redirects.find(value);
            if (redirect == view.redirects.end() || redirect->second == value) break;
            value = redirect->second;
        }
        // Pending status and physical metadata belong to this same immutable
        // publication. No scheduler mutex, allocator lookup or second metadata
        // pass is needed to acquire the exact physical generation.
        if (view.pending_flush.count(value)) continue;
        const auto found = view.buckets.find(value);
        if (found == view.buckets.end()) {
            if (!view.pending_merge.count(value)) had_unresolved = true;
            continue;
        }
        if (view.pending_merge.count(value) &&
            !PublishedRangesCover(found->second->published_key_ranges, key, key_len)) continue;
        if (std::find(leases.begin(), leases.end(), found->second) == leases.end())
            leases.push_back(found->second);
    }
    for (size_t i = 1; i < leases.size(); ++i) {
        auto item = std::move(leases[i]); size_t at = i;
        while (at && leases[at - 1]->published_max_seq < item->published_max_seq) {
            leases[at] = std::move(leases[at - 1]); --at;
        }
        leases[at] = std::move(item);
    }
}

#if AXIOM_MERGE_LOCALIZE_VERIFY
// Retained independent oracle for verification builds only. Production readers
// resolve directly to leases through PublishedReadMetadata above.
void Database::ResolveReadCandidates(const uint8_t* key, size_t key_len,
    std::vector<uint16_t>& candidates, absl::InlinedVector<uint16_t, 8>& bucket_order,
    bool& had_unresolved) {
    bucket_order.clear();
    had_unresolved = false;
    // An empty point route has no redirects, recency or physical lease to
    // resolve. Range-only runs are handled separately by the caller.
    if (candidates.empty()) return;
    absl::InlinedVector<uint16_t, 2> generation_candidates;
    // Published sequence authority captured under the FIRST metadata guard.
    // Every routed key used to take this global reader lock again for each
    // candidate's recency (3-5 rdlock/unlock pairs per key on one shared
    // cache line); at 1B relational that line was 2.0% of all cycles and
    // 5.3% once scans stopped dominating. A miss keeps the original guarded
    // lookup, so a run published after the first guard is still found.
    absl::InlinedVector<std::pair<uint16_t, uint64_t>, 8> published_seen;
    const auto capture_published = [&](uint16_t bucket) {
        const auto it = bucket_metadata_.find(bucket);
        if (it != bucket_metadata_.end())
            published_seen.push_back({bucket, it->second->published_max_seq});
    };
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    {
        std::shared_lock<std::shared_mutex> metadata_lock(
            bucket_metadata_mutex_);
        for (uint16_t& value : candidates) {
            auto it = bucket_route_range_redirects_.find(value);
            if (it == bucket_route_range_redirects_.end()) continue;
            bool covered = false;
            for (const auto& range : it->second.ranges) {
                const bool before = std::lexicographical_compare(
                    key, key + key_len, range.first.begin(), range.first.end());
                const bool after = std::lexicographical_compare(
                    range.second.begin(), range.second.end(), key, key + key_len);
                if (!before && !after) {
                    covered = true;
                    break;
                }
            }
            if (covered) value = it->second.output;
        }
        std::sort(candidates.begin(), candidates.end());
        candidates.erase(std::unique(candidates.begin(), candidates.end()),
                         candidates.end());
        for (auto it = candidates.begin(); it != candidates.end();) {
            std::optional<uint16_t> physical;
            if (const auto young = young_transitions_.find(*it); young != young_transitions_.end()) {
                const auto& transition = young->second;
                bool covered = transition.output_complete;
                for (const auto& range : transition.ranges) {
                    const bool before = std::lexicographical_compare(
                        key, key + key_len, range.first.begin(), range.first.end());
                    const bool after = std::lexicographical_compare(
                        range.second.begin(), range.second.end(), key, key + key_len);
                    covered = covered || (!before && !after);
                }
                physical = covered ? std::optional<uint16_t>(transition.new_bucket)
                                   : transition.old_bucket;
            } else if (const auto binding = run_generation_bindings_.find(*it);
                       binding != run_generation_bindings_.end()) {
                physical = binding->second;
            }
            if (physical) {
                // A bound generation can later become an input to an
                // ordinary progressive merge. Its physical prefix redirect
                // composes with the logical binding; do not lose that edge.
                if (const auto redirect = bucket_route_range_redirects_.find(*physical);
                    redirect != bucket_route_range_redirects_.end()) {
                    for (const auto& range : redirect->second.ranges) {
                        const bool before = std::lexicographical_compare(
                            key, key + key_len, range.first.begin(), range.first.end());
                        const bool after = std::lexicographical_compare(
                            range.second.begin(), range.second.end(), key, key + key_len);
                        if (!before && !after) { physical = redirect->second.output; break; }
                    }
                }
                generation_candidates.push_back(*physical);
                capture_published(*physical);
                it = candidates.erase(it);
            } else ++it;
        }
        for (uint16_t bucket : candidates) capture_published(bucket);
    }
    absl::InlinedVector<std::pair<uint64_t, uint16_t>, 8> by_recency;
    by_recency.reserve(candidates.size());
    auto published_recency = [&](uint16_t bucket) -> std::optional<uint64_t> {
        for (const auto& [seen, sequence] : published_seen)
            if (seen == bucket) return sequence;
        {
            std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
            const auto it = bucket_metadata_.find(bucket);
            // Publication captures the physical view's sequence authority,
            // including partial outputs. The allocator is scheduler state;
            // rereading it both serializes readers and can describe a later
            // incarnation than this immutable published view.
            if (it != bucket_metadata_.end())
                return it->second->published_max_seq;
        }
        const auto range = bucket_id_allocator_->GetRunSeqRange(bucket);
        return range ? std::optional<uint64_t>(range->second) : std::nullopt;
    };
    // A stable value resolves to exactly one leased physical generation,
    // not to the pending-output fallback's complete input list.
    for (uint16_t physical : generation_candidates) {
        if (const auto sequence = published_recency(physical))
            by_recency.push_back({*sequence, physical});
        else had_unresolved = true;
    }
    // L2 has one stable route identity. Resolve it from the full lookup key
    // and the published partition frontiers to exactly one physical run.
    auto bottom_it = std::find(candidates.begin(), candidates.end(),
                               bottom_route_value_);
    if (config_.size_tiered && !config_.rolling_bottom && bottom_it != candidates.end()) {
        std::optional<uint16_t> selected;
        bool selected_new = false;
        {
            std::shared_lock<std::shared_mutex> metadata_lock(
                bucket_metadata_mutex_);
            if (bottom_transition_.active) {
                bool covered = bottom_transition_.output_complete;
                if (!covered) {
                    for (const auto& range : bottom_transition_.ranges) {
                        const bool lookup_before_first =
                            std::lexicographical_compare(
                                key, key + key_len,
                                range.first.begin(), range.first.end());
                        const bool last_before_lookup =
                            std::lexicographical_compare(
                                range.second.begin(), range.second.end(),
                                key, key + key_len);
                        if (!lookup_before_first && !last_before_lookup) {
                            covered = true;
                            break;
                        }
                    }
                }
                if (covered) {
                    selected = bottom_transition_.new_bucket;
                    selected_new = true;
                } else {
                    selected = bottom_transition_.old_bucket;
                }
            } else {
                selected = bottom_resident_bucket_;
            }
        }
        candidates.erase(bottom_it);
        if (selected.has_value()) {
            if (selected_new) {
                // Newest among its sources, not newer than unrelated
                // writes which have already flushed during this fold.
                by_recency.push_back({published_recency(*selected).value_or(
                    UINT64_MAX), *selected});
            } else if (auto sequence = published_recency(*selected)) {
                by_recency.push_back({*sequence, *selected});
            }
        }
    }
    absl::InlinedVector<uint16_t, 4> unresolved;
    absl::InlinedVector<uint16_t, 4> pending;  // in-flight merge outputs a route names
    std::unordered_set<uint16_t> pending_flush_values;
    // Bound logical generations and the stable bottom route were resolved
    // above. With no candidates left, no pending scheduler state is consulted.
#if AXIOM_MERGE_LOCALIZE_VERIFY
    // The legacy resolution captures each output's inputs under this same lock.
    std::unordered_map<uint16_t, std::vector<uint16_t>> legacy_pending;
#endif
    if (!candidates.empty()) {
        std::lock_guard<std::mutex> lock(compacting_mutex_);
        for (uint16_t v : candidates) {
            if (pending_flush_buckets_.count(v) != 0)
                pending_flush_values.insert(v);
            const auto it = pending_merge_outputs_.find(v);
            if (it == pending_merge_outputs_.end()) continue;
            pending.push_back(v);
#if AXIOM_MERGE_LOCALIZE_VERIFY
            if (tl_legacy_pending_resolution) legacy_pending.emplace(v, it->second);
#endif
        }
    }
    for (uint16_t v : candidates) {
        // Flush routes are built before metadata publication, while the
        // corresponding immutable memtable remains authoritative and was
        // already searched above. This is a primary lifecycle state, not
        // an unresolved-route retry condition.
        if (pending_flush_values.count(v) != 0) continue;
        // An in-flight merge output resolves below, against its published ranges.
        if (std::find(pending.begin(), pending.end(), v) != pending.end()) continue;
        auto sequence = published_recency(v);
        if (!sequence) {
            unresolved.push_back(v);
            continue;
        }
        by_recency.push_back({*sequence, v});
    }
#if AXIOM_MERGE_LOCALIZE_VERIFY
    if (tl_legacy_pending_resolution) {
        ResolvePendingOutputsLegacy(unresolved, legacy_pending, by_recency, had_unresolved);
    } else
#endif
    {
    // The routes already name every run that holds a version of the key, so an
    // in-flight merge output needs no expansion into its inputs. A merge moves
    // routes per key: it inserts the output's route, seals and publishes the
    // output's metadata through the seal frontier, and only then removes the
    // input routes behind it (compaction.cpp: seal -> publish -> remove). The
    // output is readable for a key exactly when the key lies inside its
    // published ranges (all of them once its image is complete); a key outside
    // them still carries its input route, and an output route ahead of the
    // published ranges cannot answer it.
    const auto resolve_pending_output = [&](uint16_t out) {
        std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
        const auto image = bucket_metadata_.find(out);
        if (image != bucket_metadata_.end() &&
            PublishedRangesCover(image->second->published_key_ranges, key, key_len))
            by_recency.push_back({image->second->published_max_seq, out});
    };
    for (uint16_t v : unresolved) {
        bool pending_flush = false, pending_merge = false;
        {
            std::lock_guard<std::mutex> lock(compacting_mutex_);
            pending_flush = pending_flush_buckets_.count(v) != 0;
            pending_merge = pending_merge_outputs_.count(v) != 0;
        }
        if (pending_flush) continue;   // memtable-covered
        if (pending_merge) { resolve_pending_output(v); continue; }
        // Stale route or commit-race straddle: skip; the retry ladder
        // re-resolves if the probe misses.
        had_unresolved = true;
    }
    for (uint16_t out : pending) resolve_pending_output(out);
    }
    // Usually one or two candidates. Stable insertion ordering keeps the
    // equal-frontier preference without a stable_sort heap allocation on
    // the point-read hot path.
    for (size_t i = 1; i < by_recency.size(); ++i) {
        const auto entry = by_recency[i];
        size_t j = i;
        while (j != 0 && by_recency[j - 1].first < entry.first) {
            by_recency[j] = by_recency[j - 1];
            --j;
        }
        by_recency[j] = entry;
    }
    for (const auto& [sq, v] : by_recency) {
        bucket_order.push_back(v);
    }
    // An input may already be a genuine TRL candidate. Preserve the first
    // occurrence and avoid duplicate I/O.
    absl::InlinedVector<uint16_t, 8> unique_order;
    unique_order.reserve(bucket_order.size());
    for (uint16_t v : bucket_order) {
        if (std::find(unique_order.begin(), unique_order.end(), v) == unique_order.end())
            unique_order.push_back(v);
    }
    bucket_order.swap(unique_order);
}

void Database::VerifyLocalizedRead(const uint8_t* key, size_t key_len, uint64_t read_before,
                                   uint64_t minimum_sequence, bool found, uint64_t sequence,
                                   RecordType type, const std::vector<uint8_t>& value,
                                   bool multiget) {
    static std::atomic<uint64_t> checked{0}, resolution_mismatch{0}, multiget_semantic{0};
    struct Read {
        bool found = false;
        uint64_t sequence = kNoRecordSequence;
        RecordType type = RecordType::kPut;
        std::vector<uint8_t> value;
        bool operator==(const Read& o) const {
            return found == o.found && sequence == o.sequence &&
                (!found || (type == o.type && value == o.value));
        }
    };
    const auto read = [&](bool legacy, Read& out) {
        std::error_code error;
        tl_legacy_pending_resolution = legacy;
        out.found = GetOnce(key, key_len, out.value, out.sequence, error, read_before, &out.type,
                            minimum_sequence);
        tl_legacy_pending_resolution = false;
        return !error;  // an I/O failure is not a resolution disagreement
    };
    Read given{found, sequence, type, value}, legacy;
    if (!read(true, legacy)) return;
    const uint64_t n = checked.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!(given == legacy)) {
        // A MultiGet result is first checked against the Get path's own localized
        // read: only a disagreement between the two resolutions is a fault of the
        // localization; a MultiGet/Get difference alone is counted and reported.
        Read local;
        const bool resolution_fault = !multiget || (read(false, local) && !(local == legacy));
        const uint64_t m = (resolution_fault ? resolution_mismatch : multiget_semantic)
                               .fetch_add(1, std::memory_order_relaxed);
        if (resolution_fault || m < 20) {
            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                log << "[merge-localize-verify] MISMATCH path=" << (multiget ? "multiget" : "get")
                          << " fault=" << (resolution_fault ? "resolution" : "multiget-semantics")
                          << " read_before=" << read_before << " minimum=" << minimum_sequence
                          << " found=" << found << " seq=" << sequence << " type=" << static_cast<int>(type)
                          << " legacy_found=" << legacy.found << " legacy_seq=" << legacy.sequence
                          << " legacy_type=" << static_cast<int>(legacy.type);
                if (multiget)
                    log << " get_found=" << local.found << " get_seq=" << local.sequence;
                log << " key_hash=" << std::hex << trl_map_->HashOfKey(key, key_len) << std::dec
                          << std::endl;
            });
        }
        if (resolution_fault) std::abort();
    }
    if (n % 4000000 == 0)
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[merge-localize-verify] checked=" << n
                      << " resolution_mismatch=" << resolution_mismatch.load(std::memory_order_relaxed)
                      << " multiget_semantic=" << multiget_semantic.load(std::memory_order_relaxed)
                      << std::endl;
        });
}

// The pre-localization resolution, kept only so the verify build can read every
// key both ways: an in-flight output expands to itself plus every live input.
void Database::ResolvePendingOutputsLegacy(
    const absl::InlinedVector<uint16_t, 4>& unresolved,
    const std::unordered_map<uint16_t, std::vector<uint16_t>>& pending,
    absl::InlinedVector<std::pair<uint64_t, uint16_t>, 8>& by_recency,
    bool& had_unresolved) {
    auto published_recency = [&](uint16_t bucket) -> std::optional<uint64_t> {
        {
            std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
            const auto it = bucket_metadata_.find(bucket);
            if (it != bucket_metadata_.end()) return it->second->published_max_seq;
        }
        const auto range = bucket_id_allocator_->GetRunSeqRange(bucket);
        return range ? std::optional<uint64_t>(range->second) : std::nullopt;
    };
    absl::InlinedVector<uint16_t, 4> pending_outputs;
    if (!unresolved.empty()) {
        for (uint16_t v : unresolved) {
            bool pending_flush = false, pending_merge = false;
            {
                std::lock_guard<std::mutex> lock(compacting_mutex_);
                pending_flush = pending_flush_buckets_.count(v) != 0;
                pending_merge = pending_merge_outputs_.count(v) != 0;
            }
            if (pending_flush) continue;   // memtable-covered
            if (pending_merge) {
                // Merge in flight: PROBE it. This was an unconditional SKIP
                // resting on "the inputs' routes are still live (removal is
                // post-commit)" — eager supersession breaks that premise:
                // the merge removes a batch's input routes once the output
                // SNAPSHOT covers it, so a covered key's ONLY route is this
                // output. Skipping it produced definitive misses for the
                // whole remaining merge (gate runs 1-3: miss=359/378,
                // healing exactly at commit; probe0 read the key back
                // through the very snapshot this gate refused to consult).
                // Probeability is decided by METADATA PRESENCE, not merge
                // state: unpublished output -> the metadata find fails and
                // saw_skip restores the old semantics; published snapshot
                // -> the key resolves. Uncovered keys clamp to a wrong
                // page, miss the page scan, and fall through to their
                // still-live input route (one bounded wasted probe).
                // A normal inline merge has no readable output metadata
                // until commit.  Do NOT probe that future bucket merely
                // because a staged route names it: the still-live input
                // route is authoritative and the speculative probe is a
                // guaranteed false positive (measured 0.80-1.06/Get at
                // bottom birth).  Eager supersession publishes a partial
                // metadata snapshot; only then is the pending output a
                // real probe target.
                bool published = false;
                {
                    std::shared_lock<std::shared_mutex> metadata_lock(
                        bucket_metadata_mutex_);
                    published = bucket_metadata_.count(v) != 0;
                }
                if (published) pending_outputs.push_back(v);
                continue;
            }
            // Stale route or commit-race straddle: skip; the retry ladder
            // re-resolves if the probe misses.
            had_unresolved = true;
        }
    }
    // Pending outputs participate in the SAME sequence ordering as all
    // other candidates. Keep output-before-input only for an equal source
    // frontier, not as an unconditional priority over unrelated runs.
    for (uint16_t v : pending_outputs) {
        by_recency.push_back({published_recency(v).value_or(UINT64_MAX), v});
    }
    for (const auto& [out, inputs] : pending) {
        absl::InlinedVector<std::pair<uint64_t, uint16_t>, 8> input_recency;
        input_recency.reserve(inputs.size());
        for (uint16_t in : inputs) {
            // The pending-merge descriptor outlives physical input
            // retirement by the short CompactRuns commit tail. Do not
            // resurrect an already-retired input as an alias candidate;
            // the destination route is authoritative once that metadata
            // has gone. route_lifetime_lock makes this presence test and
            // the later physical prelease one retirement generation.
            {
                std::shared_lock<std::shared_mutex> metadata_lock(
                    bucket_metadata_mutex_);
                const auto image = bucket_metadata_.find(in);
                if (image == bucket_metadata_.end()) continue;
                input_recency.push_back({image->second->published_max_seq, in});
            }
        }
        uint64_t inherited = 0;
        for (const auto& [seq, in] : input_recency)
            inherited = std::max(inherited, seq);
        by_recency.push_back({published_recency(out).value_or(inherited), out});
        by_recency.insert(by_recency.end(), input_recency.begin(), input_recency.end());
    }
}
#endif

bool Database::GetOnce(const uint8_t* key, size_t key_len,
                       std::vector<uint8_t>& value_out, uint64_t& sequence_out,
                       std::error_code& error, uint64_t read_before, RecordType* type_out,
                       uint64_t minimum_sequence) {
    const auto caller = caller_slack_.Enter();
    error = std::error_code{};
#if !AXIOM_INSTRUMENT
    // Policy operation traffic remains available without timing diagnostics.
    get_segs_[kGetTotal].count.fetch_add(1, std::memory_order_relaxed);
#endif
    // True start of the call. t_res0 below starts AFTER the memtable probes, so it
    // cannot see the prefix; this makes kGetMem and a whole-call kGetTotal possible.
    const auto t_all0 = std::chrono::steady_clock::now();
    // Charges the memtable-probe prefix and the whole call on a path that returns
    // early from a memtable hit -- previously those Gets recorded nothing, which
    // silently removed the cheapest population from every mean.
    bool have_best = false;
    uint64_t best_sequence = 0;
    RecordType best_type = RecordType::kPut;
    std::vector<uint8_t> best_value;
    std::vector<uint8_t> memory_candidate;
    const MemtableSlot* best_memory_record = nullptr;
    const MemSpan memory_key{key, static_cast<uint32_t>(key_len)};
    const uint64_t memory_hash = key_len <= UINT32_MAX ? MemSpanHash{}(memory_key) : 0;
    auto probe_memtable = [&](const Memtable* table) {
        // Use record bounds, never generation age: an older reservation can
        // arrive in a newer set. Point writers widen these bounds before
        // publishing their slot; batch publication is fenced by the enclosing
        // read epoch or lies beyond a fixed snapshot. Pinned owners cannot reset.
        // Ranges are captured separately and still participate in resolution.
        const auto range = table->GetSequenceRange();
        if (!range || range->first >= read_before || range->second < minimum_sequence ||
            (have_best && range->second <= best_sequence)) return;
        uint64_t sequence = 0;
        RecordType type = RecordType::kPut;
        const MemtableSlot* record = nullptr;
        bool found;
        if (read_before == UINT64_MAX) {
            record = key_len <= UINT32_MAX ? table->FindLatest(memory_key, memory_hash) : nullptr;
            found = record != nullptr;
            if (found) {
                sequence = table->Sequence(*record);
                type = record->type();
            }
        } else {
            found = table->GetAtSequence(key, key_len, read_before - 1,
                                        memory_candidate, sequence, &type);
        }
        if (found &&
            (!have_best || sequence > best_sequence)) {
            have_best = true;
            best_sequence = sequence;
            best_type = type;
            best_memory_record = record;
            if (!record) best_value.swap(memory_candidate);
        }
    };
    // The key-as-vector for find_candidate_page is built LAZILY, just before the
    // candidate loop that needs it (see kGetResolve below), not here. Built here it
    // cost a malloc + memcpy + free on EVERY Get including the ~31% that hit a
    // memtable and never reach a bucket at all, for a value used at exactly one
    // call site on the disk path.

    // Memtable probing registers as a READER and then releases the global locks
    // before touching any memtable. Holding active_set_mutex_ / flush_queue_mutex_
    // across the probes convoyed the entire write path: each probe takes a
    // shard's rw_lock_ shared, so a Get could block on a shard a Put held
    // exclusively WHILE still holding the global mutex, stalling every other
    // Put behind it. Measured at 8 readers vs 0: futex 309k/s vs 10k/s,
    // cpu-migrations 26k/s vs 264/s, sustained writes 364k vs 655k (-44%), with
    // cpu at 5.06/8 cores and writes at 50% of achievable device bandwidth —
    // idle CPU and idle disk simultaneously, the signature of a lock convoy.
    // Registration happens under the global lock so a set cannot be
    // unregistered and destroyed between the pointer load and the increment;
    // destruction drains readers (WaitForReaders), which is what keeps a key in
    // flight to disk continuously findable.
    struct SetReaderGuard {
        absl::InlinedVector<MemtableSet*, 8> sets;
        void Reset() {
            for (MemtableSet* s : sets) s->ReleaseReader();
            sets.clear();
        }
        ~SetReaderGuard() { Reset(); }
    } reader_guard;
    std::optional<uint64_t> covering_range;
    const auto include_range = [&](std::optional<uint64_t> sequence) {
        if (sequence && (!covering_range || *sequence > *covering_range)) covering_range = sequence;
    };
    const auto probe_ranges = [&](const MemtableSet* set) {
        // Batch preparation owns its ranges in shard zero, separate from the
        // per-key shard selection and latest-point slot table.
        if (!set->GetMemtables().empty())
            include_range(set->GetMemtables().front()->CoveringRangeSequence(Slice(key, key_len), read_before));
    };

    // Key hash for key-shard mode. MUST match the hash Put used to choose the
    // shard (MemSpanHash) -- a divergence is a silent LOST READ, not a slow one.
    const uint64_t get_hash = memory_hash;

    // First, check memtables (newest first)
    {
        MemtableSet* active = nullptr;
        {
            // MEASURED, DO NOT "FIX" THIS TO shared_lock. It looks wrong -- an
            // EXCLUSIVE acquisition for a pointer load plus a refcount bump, on a
            // shared_mutex, while c1ba5eb converted the PUT path to shared/hazard
            // slots for exactly this reason (+19.6% churn). Converting this site
            // too was tried 2026-07-31 and REGRESSED on every axis:
            //   churn 47.536 -> 50.775s (-6.4% ops/s), meanR 35,161 -> 30,822 (-12%)
            //   memtable-prefix cost 23.4 -> 31.8us per M puts/s (+36%), and its
            //   spread across windows blew out from 5% to 59% (19.4 .. 47.3)
            // So the exclusion this removes is cheaper than shared acquisition plus
            // whatever reader-writer fairness does to rotation latency here. The
            // prefix cost is NOT this lock: it is ~23.4us per MILLION puts/s,
            // linear over ten windows in two runs, tracking mtlock, and it is not
            // the absl rehash either (pre-sizing left it flat -- AXIOM_MT_RESERVE).
            // Whatever it is has not been isolated; kGetFqmx/kGetProbe exist to
            // split it and are NOT yet wired to Record() calls.
            // kGetFqmx: time spent ACQUIRING the global set-list locks, separated
            // from the probe work that follows, because mem lumps them and so
            // cannot say which to fix.
            // LOCK-FREE ACQUISITION via a reader hazard slot. Replaces an EXCLUSIVE
            // active_set_mutex_ acquisition per Get -- see the ReaderSlot comment in
            // database.h for why this shape and not a shared_lock (that was tried and
            // regressed 6.4%).
            //
            // ANNOUNCE THEN VALIDATE. If rotation republished between the load and the
            // announce, the validate fails and we retry against the new set; a set that
            // validates is still published, so it cannot yet have been retired, which
            // makes AddReader() safe. The slot is released immediately after the
            // refcount is taken -- from there the existing readers_ count protects the
            // set exactly as before, so WaitForReaders and every retirement path keep
            // their meaning.
            const auto fq0 = std::chrono::steady_clock::now();
            static thread_local HazardSlotDomain<MemtableSet>::Lease reader_lease;
            auto& reader_slot = reader_hazards_.Acquire(reader_lease);
            std::atomic<MemtableSet*>& my_rhazard = reader_slot.value;
            for (;;) {
                MemtableSet* p = active_memtable_set_.load(std::memory_order_acquire);
                if (p == nullptr) break;
                my_rhazard.store(p, std::memory_order_release);
                if (active_memtable_set_.load(std::memory_order_acquire) == p) {
                    p->AddReader();                 // safe: slot pins p until now
                    my_rhazard.store(nullptr, std::memory_order_release);
                    reader_guard.sets.push_back(p);
                    active = p;
                    break;
                }
                // Rotation republished mid-announce: drop the slot and retry.
                my_rhazard.store(nullptr, std::memory_order_release);
            }
            get_segs_[kGetFqmx].Record(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - fq0).count()));
        }
        if (active) {
            probe_ranges(active);
            // kGetProbe: the per-shard rw_lock_ probes themselves.
            const auto pr0 = std::chrono::steady_clock::now();
            struct ProbeTimer {
                Database* db; std::chrono::steady_clock::time_point t0;
                ~ProbeTimer() {
                    db->get_segs_[kGetProbe].Record(static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - t0).count()));
                }
            } probe_timer{this, pr0};
            // Preserve the ordered-write verifier's negative control. This
            // deliberately restores the old shard-order bug only when asked.
            static const bool stale_bug = [] {
                const char* e = std::getenv("AXIOM_MT_STALE_BUG");
                return e && e[0] == '1';
            }();
            if (stale_bug && read_before == UINT64_MAX) {
                const auto& tables = active->GetMemtables();
                for (auto it = tables.rbegin(); it != tables.rend(); ++it) {
                    uint64_t sequence;
                    RecordType type;
                    if ((*it)->GetWithSeq(key, key_len, value_out, sequence, &type) &&
                        !IsDeletion(type)) {
                        sequence_out = sequence;
                        if (type_out) *type_out = type;
                        return true;
                    }
                }
            }
            // Resolve across both shards and sets by sequence. Admission and
            // WAL reservation can cross a rotation; set order is not recency.
            if (MemtableSet::KeyShardEnabled())
                probe_memtable(active->MemtableForHash(get_hash));
            else
                for (const Memtable* table : active->GetMemtables()) probe_memtable(table);

        }
        //  else {
        //     if (debug) {
        //         std::cout << "[Get #" << call_num << "] No active memtable set" << std::endl;
        //     }
        // }
    }
    
    const auto finish_result = [&]() {
        value_out.clear();
        if (covering_range && (!have_best || *covering_range > best_sequence))
            sequence_out = *covering_range;
        else if (have_best)
            sequence_out = best_sequence;
        if (have_best && !IsDeletion(best_type) &&
            (!covering_range || best_sequence >= *covering_range)) {
            if (type_out) *type_out = best_type;
            if (best_memory_record) {
                value_out.assign(best_memory_record->value,
                                 best_memory_record->value + best_memory_record->value_len());
            } else {
                value_out.swap(best_value);
            }
            return true;
        }
        return false;
    };
    // Read membership spans queued and in-flight sets independently of worker
    // assignment. Pin once through the probes; avoid both the scheduler mutex
    // and per-set reader-counter traffic on every key.
    {
        const auto fq1 = std::chrono::steady_clock::now();
        static thread_local ReadableMemoryDomain::Lease memory_lease;
        ReadableMemoryDomain::Guard memory(readable_memory_, memory_lease);
        get_segs_[kGetFqmx].Record(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - fq1).count()));
        if (memory.get()) for (MemtableSet* set : memory->sets) {
            // Rotation may have moved the active owner after we probed it.
            if (std::find(reader_guard.sets.begin(), reader_guard.sets.end(), set) !=
                reader_guard.sets.end()) continue;
            probe_ranges(set);
            if (MemtableSet::KeyShardEnabled())
                probe_memtable(set->MemtableForHash(get_hash));
            else
                for (const Memtable* table : set->GetMemtables()) probe_memtable(table);
        }
        // Capture/probe active and immutable owners BEFORE testing this bound.
        // A flush publishes metadata (and raises the bound) before removing its
        // immutable owner under flush_queue_mutex_. Thus any concurrent handoff
        // is represented either by a pinned owner above or by this acquire-load.
        // Import uses the existing logical publication fence. Compaction cannot
        // introduce newer versions, and retirement never lowers the bound.
        const uint64_t disk_upper_bound = published_record_max_seq_.load(std::memory_order_acquire);
        if (minimum_sequence > disk_upper_bound || (have_best && best_sequence >= disk_upper_bound)) {
            const bool found = finish_result();
            const auto elapsed = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t_all0).count());
            get_segs_[kGetMem].Record(elapsed);
            get_segs_[kGetTotal].Record(elapsed);
            return found;
        }

        // A newer disk candidate may exist. Materialize the memory winner
        // before either owner guard releases it. The usual memory-only return
        // above copies straight into the caller's reusable vector, allocating
        // no temporary value and never copying losing shard/set candidates.
        if (best_memory_record) {
            best_value.assign(best_memory_record->value,
                              best_memory_record->value + best_memory_record->value_len());
            best_memory_record = nullptr;
        }
    }
    // No borrowed record or memory-owner credit survives into disk I/O.
    reader_guard.Reset();

    // Preserve the read-stat denominator for missing keys with no routes.
    // A memory result counts as a disk Get only if a newer candidate is probed.
    bool counted_disk_get = !have_best;
    if (counted_disk_get) stat_gets_.fetch_add(1, std::memory_order_relaxed);


    // Bucket probe order. TRLMap-routed when the map provably indexes every
    // persisted key: the candidate list (no false negatives; ~1.003 candidates
    // per key measured) replaces the full recency walk, probed newest-first so
    // the newest version of an overwritten key wins. Empty candidates = a
    // definitive miss. Cold-map fallback (restarted tiered DB): recency scan.
    // NO RECENCY WALKS (author axiom): a read's disk cost is bounded by its
    // candidate list at every instant — enumeration of all runs is never a
    // fallback. Every candidate class resolves in memory:
    //   registered           -> probe (recency-ordered)
    //   pending MERGE output -> redirect to its still-published input runs
    //   pending FLUSH bucket -> SKIP (keys are memtable-resident until
    //                           publish, and memtables are searched first)
    //   stale / commit-race  -> skip + flag; a miss re-resolves on the
    //                           bounded retry ladder (races are microseconds)
    const auto t_res0 = std::chrono::steady_clock::now();
    get_segs_[kGetMem].Record(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t_res0 - t_all0).count()));
    static thread_local std::vector<uint8_t> key_vec;
    size_t raw_route_candidate_count = 0;
    std::vector<uint16_t> raw_route_candidates_trace;
    struct PreleasedCandidate {
        std::shared_ptr<const BucketMetadata> metadata;
        uint16_t physical = 0;
        bool active = false;
    };
    absl::InlinedVector<PreleasedCandidate, 8> preleased;
    bool had_unresolved = false;
    {
        static thread_local ReadMetadataDomain::Lease metadata_lease;
        ReadMetadataDomain::Guard view(read_metadata_, metadata_lease);
        absl::InlinedVector<std::shared_ptr<const BucketMetadata>, 8> leases;
#if AXIOM_MERGE_LOCALIZE_VERIFY
        if (tl_legacy_pending_resolution && trlmap_authoritative_ && config_.trlmap_routed_reads) {
            std::shared_lock<std::shared_mutex> lifetime(routed_resolver_lifetime_mutex_);
            auto candidates = trl_map_->Get(key, key_len);
            raw_route_candidate_count = candidates.size();
            if (std::getenv("AXIOM_GET_MISS_TRACE") != nullptr) raw_route_candidates_trace = candidates;
            absl::InlinedVector<uint16_t, 8> order;
            ResolveReadCandidates(key, key_len, candidates, order, had_unresolved);
            if (had_unresolved) std::abort();
            std::shared_lock<std::shared_mutex> metadata(bucket_metadata_mutex_);
            for (uint16_t bucket : order) {
                for (unsigned hop = 0; hop < 4; ++hop) {
                    const auto redirect = bucket_route_redirects_.find(bucket);
                    if (redirect == bucket_route_redirects_.end() || redirect->second == bucket) break;
                    bucket = redirect->second;
                }
                const auto found = bucket_metadata_.find(bucket);
                if (found == bucket_metadata_.end()) std::abort();
                leases.push_back(found->second);
            }
            for (const auto& entry : range_tombstone_runs_)
                include_range(entry.second->index().CoveringSequence(Slice(key, key_len), read_before));
        } else
#endif
        {
        if (trlmap_authoritative_ && config_.trlmap_routed_reads) {
            TRLMap::ReadCandidates candidates;
            // Route IDs may be recycled concurrently. Pin a metadata view
            // before routing and validate it afterwards, then resolve directly
            // to physical leases in that same view. A publication during the
            // routing call retries only this short selection, never disk I/O.
            for (;;) {
                trl_map_->GetInto(key, key_len, candidates);
                if (view.Current()) break;
                view.Refresh();
            }
            raw_route_candidate_count = candidates.size();
            if (std::getenv("AXIOM_GET_MISS_TRACE") != nullptr)
                raw_route_candidates_trace.assign(candidates.begin(), candidates.end());
            ResolveReadLeases(*view, key, key_len, candidates.data(), candidates.size(), leases, had_unresolved);
            if (had_unresolved) {
                LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                    log << "[get] unresolved authoritative route" << std::endl;
                });
                FailInvariant("get-unresolved-authoritative-route", &shutdown_io_);
            }
        } else {
            // Recovery's non-authoritative path leases the physical runs from
            // the same view; allocator/scheduler state is not read per key.
            for (const auto& entry : view->buckets) leases.push_back(entry.second);
            std::sort(leases.begin(), leases.end(), [](const auto& x, const auto& y) {
                return x->published_max_seq > y->published_max_seq;
            });
        }
        for (const auto& entry : view->ranges)
            include_range(entry.second->index().CoveringSequence(Slice(key, key_len), read_before));
        }
        preleased.reserve(leases.size());
        for (auto& md : leases) {
            const auto physical = static_cast<uint16_t>(md->bucket_number);
            bucket_reader_refs_[physical].fetch_add(1, std::memory_order_acq_rel);
            preleased.push_back({std::move(md), physical, true});
        }
        // The hazard ends here. Only selected physical leases survive into I/O.
    }
    get_segs_[kGetResolve].Record(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - t_res0).count()));
    auto release_prelease = [this](PreleasedCandidate& p) {
        if (!p.active) return;
        p.active = false;
        bucket_reader_refs_[p.physical].fetch_sub(1, std::memory_order_acq_rel);
        p.metadata.reset();
    };
    auto release_all_preleases = [&]() {
        for (auto& lease : preleased) release_prelease(lease);
    };

    // Exactly one resolution and one probe pass. Publication precedes route
    // retirement, and the preleases keep selected physical files alive.
    if (!preleased.empty()) key_vec.assign(key, key + key_len);
    {
        for (size_t candidate_index = 0;
             candidate_index < preleased.size(); ++candidate_index) {
            auto& lease = preleased[candidate_index];
            const uint16_t bucket_id = lease.physical;
            std::shared_ptr<const BucketMetadata> metadata_ptr = std::move(lease.metadata);
            auto release_reader_lease = [&]() {
                release_prelease(lease);
            };
            const BucketMetadata& metadata = *metadata_ptr;
            uint64_t candidate_sequence = metadata.record_max_seq;
            if (metadata.record_format == kLegacyRecordFormat) {
                candidate_sequence = metadata.published_max_seq;
            }
            // Conflict validation needs only mutations at/after its retained
            // snapshot. These immutable bounds cover all input versions in
            // progressive and completed compaction outputs. Old runs cannot
            // conflict, so do not read their pages. Mixed/recent runs retain
            // the ordinary routed lookup and reader lease; range coverage was
            // captured separately above, including range-only runs.
            if (candidate_sequence < minimum_sequence) {
                release_reader_lease();
                continue;
            }
            if ((metadata.record_format == kTypedRecordFormat ? metadata.record_base_seq
                                                              : candidate_sequence) >= read_before) {
                release_reader_lease();
                continue;
            }
            // A run-wide sequence is an upper bound, not the record's version.
            // It lets an already newer memory/disk result avoid another probe.
            if (have_best && candidate_sequence <= best_sequence) {
                release_reader_lease();
                continue;
            }
            // Coverage is captured with the same metadata/reader leases.
            // If even this run's newest possible record predates the marker,
            // no record in it can change either the value or deletion sequence.
            // Equality is deliberately excluded: only strictly older points
            // are deleted. Mixed/newer runs still take their normal point probe.
            if (covering_range && candidate_sequence < *covering_range) {
                release_reader_lease();
                continue;
            }
            RecordType candidate_type = RecordType::kPut;

            size_t candidate_page = metadata.find_candidate_page(key_vec);
            if (candidate_page == SIZE_MAX) {
                release_reader_lease();
                continue;  // Key not found in this bucket
            }
            size_t fence_page_limit =
                metadata.fence_page_limit(candidate_page);
            size_t readable_page_limit =
                metadata.readable_page_limit(candidate_page);

            // Iterate through pages, starting from the candidate page,
            // continuing until the key is found or the end of the
            // page is reached

            // Reuse one aligned page for the caller thread, and release it
            // when that thread exits. Bucket reads finish before reuse.
            struct ThreadPageBuffer {
                void* data = nullptr;
                ~ThreadPageBuffer() { std::free(data); }
            };
            static thread_local ThreadPageBuffer tl_page_buf;
            if (tl_page_buf.data == nullptr) {
                const int allocation_error =
                    posix_memalign(&tl_page_buf.data, 4096, 4096);
                if (allocation_error != 0) {
                    LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                        log << "Failed to allocate aligned buffer" << std::endl;
                    });
                    error = std::error_code(allocation_error, std::generic_category());
                    release_all_preleases();
                    return false;
                }
            }
            uint8_t* page_buffer = static_cast<uint8_t*>(tl_page_buf.data);

            // Scan one leased immutable run. Returns 1 = found, 0 = absent,
            // -1 = failed read or malformed record. A lease prevents ordinary
            // retirement from removing these files; failure cannot be a miss.
            const char* scan_failure = nullptr;
            std::error_code page_error;
            const size_t page_end = RecordPageEnd(metadata.page_format);
            auto scan_bucket = [&]() -> int {
            auto fail = [&](const char* why) -> int {
                scan_failure = why;
                return -1;
            };
            ssize_t bytes_read = 0;

            size_t cur_page_index = candidate_page;

            if (!RewindVersionGroup(metadata, key, key_len, candidate_page,
                    [&](size_t page, bool valid) -> const uint8_t* {
                        return ReadBucketPage(metadata, page, page_buffer, &bytes_read, valid, &page_error) ?
                            page_buffer : nullptr;
                    })) {
                return fail("candidate-read");
            }
            cur_page_index = candidate_page + 1;
            fence_page_limit = metadata.fence_page_limit(candidate_page);
            readable_page_limit = metadata.readable_page_limit(candidate_page);

            // Decode start position of page's first key
            uint16_t start_pos = RecordPageOffset(page_buffer, metadata.record_format);
            size_t offset = start_pos;

            bool exited_first_page = false;

            if (metadata.record_format == kTypedRecordFormat) {
                bool following_group = false;
                auto byte = [&](uint8_t& out) {
                    if (offset >= page_end) {
                        if (cur_page_index >= readable_page_limit ||
                            !ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, false, &page_error))
                            return false;
                        ++cur_page_index;
                        offset = 2;
                    }
                    out = page_buffer[offset++];
                    return true;
                };
                auto varint = [&](uint64_t& out) {
                    out = 0;
                    for (unsigned i = 0; i < 10; ++i) {
                        uint8_t b;
                        if (!byte(b) || out > (UINT64_MAX >> 7)) return false;
                        out = (out << 7) | (b & 127);
                        if ((b & 128) == 0) return true;
                    }
                    return false;
                };
                for (;;) {
                    // The fence selected the rightmost record-start page at
                    // or below the key. Later record starts cannot match;
                    // the chunk bound only authorizes continuation bytes of
                    // a record that began on this selected page. Scanning the
                    // remaining chunk here amplifies every false candidate.
                    if (!following_group &&
                        (cur_page_index != candidate_page + 1 || offset >= page_end)) return 0;
                    if (following_group && offset >= page_end) {
                        const size_t next = metadata.next_valid_page(cur_page_index);
                        if (next == SIZE_MAX) return 0;
                        if (!ReadBucketPage(metadata, next, page_buffer, &bytes_read, true, &page_error))
                            return fail("history-next-page");
                        cur_page_index = next + 1;
                        offset = RecordPageOffset(page_buffer, metadata.record_format);
                    }
                    if (following_group) {
                        // Each next version may begin in a new fence chunk.
                        // Its own extent authorizes its continuation payload.
                        readable_page_limit = metadata.readable_page_limit(cur_page_index - 1);
                    }
                    if (offset < 2 || offset >= page_end) return fail("typed-header");
                    uint64_t ilen;
                    if (!varint(ilen)) return fail("typed-key-length");
                    if (ilen == 0) {
                        if (!following_group) return 0;
                        offset = page_end;
                        continue;
                    }
                    if (ilen > uint64_t{UINT32_MAX} + 1) return fail("typed-key-overflow");
                    const size_t n = ilen - 1;
                    bool matches = n == key_len;
                    if (following_group && !matches) return 0;
                    if (!matches && (cur_page_index != candidate_page + 1 || n >= page_end - offset))
                        return 0;
                    for (size_t pos = 0; pos < n;) {
                        if (offset >= page_end) {
                            if (!matches) return 0;
                            uint8_t b;
                            if (!byte(b)) return fail("typed-key-tail");
                            if (matches && b != key[pos]) matches = false;
                            ++pos;
                            continue;
                        }
                        const size_t take = std::min(n - pos, page_end - offset);
                        if (matches && std::memcmp(page_buffer + offset, key + pos, take) != 0)
                            matches = false;
                        offset += take;
                        pos += take;
                    }
                    if (!matches && (cur_page_index != candidate_page + 1 || offset >= page_end))
                        return 0;
                    if (following_group && !matches) return 0;
                    uint64_t tag, length, sequence;
                    RecordType type;
                    if (!varint(tag) || !DecodeRecordTag(tag, metadata.record_base_seq, sequence, type) ||
                        !varint(length) || length > UINT32_MAX || (IsDeletion(type) && length != 0))
                        return fail("typed-record-metadata");
                    if (!matches) {
                        // Skip an unneeded value in memory. If it reaches a
                        // later page, no selected-page record remains to test.
                        if (cur_page_index != candidate_page + 1 || length >= page_end - offset)
                            return 0;
                        offset += static_cast<size_t>(length);
                        continue;
                    }
                    if (sequence >= read_before) {
                        // Skip newer payload without allocating/copying it.
                        // All interior pages contain (page_end - 2) payload bytes. Only
                        // the final page is needed to locate the next version.
                        const size_t first = std::min<size_t>(length, page_end - offset);
                        offset += first;
                        const uint64_t rest = length - first;
                        if (rest != 0) {
                            const uint64_t tail = cur_page_index + RecordPageIndex(rest - 1, metadata.page_format);
                            if (tail >= readable_page_limit ||
                                !ReadBucketPage(metadata, static_cast<size_t>(tail),
                                                page_buffer, &bytes_read, false, &page_error))
                                return fail("history-value-tail");
                            cur_page_index = static_cast<size_t>(tail) + 1;
                            offset = 3 + static_cast<size_t>(RecordPagePosition(rest - 1, metadata.page_format));
                        }
                        following_group = true;
                        continue;
                    }
                    value_out.resize(static_cast<size_t>(length));
                    for (size_t pos = 0; pos < length;) {
                        if (offset >= page_end) {
                            uint8_t b;
                            if (!byte(b)) return fail("typed-value-tail");
                            if (matches) value_out[pos] = b;
                            ++pos;
                            continue;
                        }
                        const size_t take = std::min<size_t>(length - pos, page_end - offset);
                        if (matches) std::memcpy(value_out.data() + pos, page_buffer + offset, take);
                        offset += take;
                        pos += take;
                    }
                    if (matches) {
                        candidate_sequence = sequence;
                        candidate_type = type;
                        return 1;
                    }
                }
            }

            while (true) {
                // cur_page_index is one past the loaded page. A skipped
                // nonmatching record may finish beyond this chunk's entry
                // extent with offset still below page_end. Finishing it does not
                // permit starting another one beyond this chunk's fence.
                // Keep this check between records: matching keys, lengths and
                // values below may still extend to readable_page_limit.
                if (cur_page_index > fence_page_limit) {
                    break;
                }
                // Between entries: the next entry starts in the next VALID page (pages
                // holding only a spanning entry's tail never start an entry, and their
                // header bytes are meaningless). A valid page's 2-byte header is the
                // in-page offset of the first entry that starts there — the format's
                // own recovery pointer, so no overshoot arithmetic is needed here.
                if (offset >= page_end) {
                    while (cur_page_index < fence_page_limit &&
                           !metadata.is_page_valid(cur_page_index)) {
                        cur_page_index++;
                    }
                    if (cur_page_index >= fence_page_limit) {
                        break;  // no entry starts anywhere after this point
                    }
                    if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, true, &page_error)) {
                        return fail("next-valid-read");
                    }
                    cur_page_index++;
                    uint16_t next_start = page_buffer[0] << 8 | page_buffer[1];
                    if (next_start < 2 || next_start >= page_end) {
                        return fail("next-valid-header");
                    }
                    offset = next_start;
                    exited_first_page = true;
                }

                bool loading_varint = true;
                uint32_t cur_key_len = 0;
                while (loading_varint) {
                    if (offset >= page_end) {
                        // Mid-varint page crossing: continuation pages may be invalid
                        // (no entry starts there), so skip the validity check; payload
                        // resumes at byte 2 after the reserved header.
                        if (cur_page_index >= readable_page_limit) {
                            return fail("keylen-varint-eof");
                        }
                        if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, false, &page_error)) {
                            return fail("keylen-varint-read");
                        }
                        cur_page_index++;
                        offset = 2;
                        exited_first_page = true;
                    }

                    cur_key_len = cur_key_len << 7 | (page_buffer[offset] & 0x7F);
                    if (!(page_buffer[offset] & 0x80)) {
                        loading_varint = false;
                    }
                    offset++;
                }

                // A zero key length is the SST padding sentinel. The aligned
                // page format may place it after the last complete record on
                // any page. This probe is complete: fence resolution selected
                // the rightmost page whose first key is <= the lookup key. If
                // the key belonged on the next valid page, that page's fence
                // would have been selected instead. Do not turn every TRL
                // false positive into a second physical read.
                if (cur_key_len == 0) {
                    return 0;
                }

                if (cur_key_len != key_len) {
                    // Skip this key and value, then continue searching
                    offset += cur_key_len;

                    // The skipped key's tail may span pages, leaving offset overshot past
                    // page_end by more than one page's payload. Walk mid-entry pages (no
                    // validity check; (page_end - 2) payload bytes per page after the 2-byte header)
                    // until offset is in-page again — a flat reset to 2 here would land in
                    // the key's tail bytes and misparse them as the value-length varint.
                    while (offset >= page_end) {
                        if (cur_page_index >= readable_page_limit) {
                            // We already proved this entry's key length differs
                            // from the lookup key.  With no later page there is
                            // no possible matching entry left in this immutable
                            // sorted run: this is an ordinary false-positive
                            // candidate termination, not an unreadable lease.
                            return 0;
                        }
                        if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, false, &page_error)) {
                            return fail("skip-key-read");
                        }
                        cur_page_index++;
                        offset = offset - page_end + 2;
                        exited_first_page = true;
                    }

                    loading_varint = true;
                    uint32_t cur_val_len = 0;
                    while (loading_varint) {
                        if (offset >= page_end) {
                            // Mid-varint crossing: continuation page, exact boundary.
                            if (cur_page_index >= readable_page_limit) {
                                // Same nonmatching-entry end-of-run case after
                                // its value-length prefix crosses the boundary.
                                return 0;
                            }
                            if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, false, &page_error)) {
                                return fail("skip-vallen-read");
                            }
                            cur_page_index++;
                            offset = 2;
                            exited_first_page = true;
                        }

                        cur_val_len = cur_val_len << 7 | (page_buffer[offset] & 0x7F);
                        if (!(page_buffer[offset] & 0x80)) {
                            loading_varint = false;
                        }
                        offset++;
                    }

                    offset += cur_val_len;
                    // If the value crossed pages, the between-entry logic at the top of
                    // the loop seeks the next valid page's header — no page walk needed.
                    continue;
                } else {
                    // Key lengths match - need to check for matching key
                    uint32_t key_cmp_offset = 0;
                    bool key_matches = true;
                    while (key_cmp_offset < key_len) {
                        uint32_t bytes_to_cmp = std::min(key_len - key_cmp_offset, page_end - offset);

                        if (memcmp(key + key_cmp_offset, page_buffer + offset, bytes_to_cmp) != 0) {
                            offset += bytes_to_cmp;
                            key_matches = false;
                                break;
                            }
                        offset += bytes_to_cmp;
                        key_cmp_offset += bytes_to_cmp;

                        if (offset >= page_end) {
                            // Mid-key crossing: continuation page (may be invalid).
                            exited_first_page = true;
                            if (cur_page_index >= readable_page_limit) {
                                return fail("compare-key-eof");
                            }
                            if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, false, &page_error)) {
                                return fail("compare-key-read");
                            }
                            cur_page_index++;
                            offset = 2;
                        }
                    }

                    if (key_matches) {
                        loading_varint = true;
                        uint32_t cur_val_len = 0;
                        while (loading_varint) {
                            // The value-length varint can straddle a page boundary (the entry
                            // continues on the next page): load it like the value bytes do.
                            if (offset >= page_end) {
                                if (cur_page_index >= readable_page_limit) {
                                    return fail("match-vallen-eof");
                                }
                                if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, false, &page_error)) {
                                    return fail("match-vallen-read");
                                }
                                cur_page_index++;
                                offset = 2;
                            }

                            cur_val_len = cur_val_len << 7 | (page_buffer[offset] & 0x7F);
                            if (!(page_buffer[offset] & 0x80)) {
                                loading_varint = false;
                            }
                            offset++;
                        }

                        std::vector<uint8_t> value_buf(cur_val_len);
                        uint32_t val_read_offset = 0;
                        while (val_read_offset < cur_val_len) {
                            uint32_t bytes_to_read = std::min(static_cast<uint32_t>(cur_val_len - val_read_offset), static_cast<uint32_t>(page_end - offset));
                            std::memcpy(value_buf.data() + val_read_offset, page_buffer + offset, bytes_to_read);
                            val_read_offset += bytes_to_read;
                            offset += bytes_to_read;

                            // Check if we've finished reading the value
                            if (val_read_offset >= cur_val_len) {
                                // Value is complete, we're done
                                break;
                            }

                            // Value is not complete yet, check if we need to read the next page
                            if (offset >= page_end) {
                                // Try to read the next page (even if not marked as valid, since values can span pages)
                                // Only check if we're beyond the total page count
                                if (cur_page_index >= readable_page_limit) {
                                    // End of all pages with the value incomplete: truncated run
                                    return fail("match-value-eof");
                                }
                                // Try to read the next page (don't check is_page_valid - values can span to non-valid pages)
                                if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, false, &page_error)) {
                                    return fail("match-value-read");
                                }
                                cur_page_index++;
                                offset = 2;
                            }
                        }

                        value_out = std::move(value_buf);
                        return 1;
                    } else {
                        if (exited_first_page) {
                            break;
                        } else {
                            loading_varint = true;
                            uint32_t cur_val_len = 0;
                            while (loading_varint) {
                                // Break if we've reached the end of the page
                                if (offset >= page_end) {
                            break;
                        }
                        
                                cur_val_len = cur_val_len << 7 | (page_buffer[offset] & 0x7F);
                                if (!(page_buffer[offset] & 0x80)) {
                                    loading_varint = false;
                                }
                                offset++;
                            }

                            offset += cur_val_len;

                            if (offset >= page_end) {
                            break;
                        }
                        }
                    }
                }
            }
            return 0;
            };  // scan_bucket

            if (!counted_disk_get) {
                stat_gets_.fetch_add(1, std::memory_order_relaxed);
                counted_disk_get = true;
            }
            int scan_result = scan_bucket();
            if (page_error) {
                release_reader_lease();
                release_all_preleases();
                value_out.clear();
                // Completion integrity is latched before authentic I/O drains.
                // Its typed error may unwind only after every physical lease
                // and ReadBucketPage's descriptor pin have been released.
                if (page_error.value() == EILSEQ) shutdown_io_.ThrowIfFailed();
                // These errno values violate ownership of our pinned fd or
                // aligned, live destination buffer. Apply the owner policy
                // only after releasing every manually held reader reference;
                // ordinary transport refusals retain their exact Status.
                if (IoErrnoIsBug(page_error.value()))
                    FailInvariant("get-pinned-page-io", &shutdown_io_);
                error = page_error;
                return false;
            }
            // page buffer is thread_local now -- no per-probe free
            stat_bucket_probes_.fetch_add(1, std::memory_order_relaxed);
            if (scan_result == 1) {
                if (!have_best || candidate_sequence > best_sequence) {
                    have_best = true;
                    best_sequence = candidate_sequence;
                    best_type = candidate_type;
                    best_value.swap(value_out);
                }
                release_reader_lease();
                continue;
            }
            release_reader_lease();
            stat_probe_misses_.fetch_add(1, std::memory_order_relaxed);
            // WASTED-PROBE ATTRIBUTION. A single lumped miss counter cannot be acted on:
            // the three causes have three different fixes, and the TRLMap is a MAPLET, so
            // none of them should scale with how many runs a tier holds. Runs are
            // IMMUTABLE, which is what makes the first two separable:
            //
            //   scan_result == 0  -> the run still exists and does NOT contain the key.
            //       An immutable run either has the key or never did, and a route means
            //       the map said it does, so this is a FINGERPRINT FALSE POSITIVE. Should
            //       track n_total / 2^K_effective and nothing else.
            //   scan_result == -1 -> malformed record or failed page read.
            //       The historical stale-probe counter retains this failure
            //       attribution; a leased run cannot retire beneath this read.
            //   probe_attempt > 0 -> this probe is a RE-PROBE from the transition retry
            //       ladder, so one logical Get charged several probes. Charged to commit
            //       races, not to the filter either.
            //
            // Only the first is the FPR the collision model predicts (n/2^K). At K=31 with
            // 88.7M entries that model says 0.041 wasted probes/Get and we measure 0.181,
            // so at most a quarter of the residual can be the filter -- these counters say
            // which of the other two owns the rest.
            if (scan_result == 0) {
                stat_probe_fp_.fetch_add(1, std::memory_order_relaxed);
                // Attribute the false positive to the TIER whose run we probed,
                // so the measured rate can be compared level-by-level against
                // the fcN prediction in the TRLMap diag line. Parse cost is
                // paid only on this rare path (~0.2/get), never on hits.
                if (bucket_id_allocator_) {
                    const int t = bucket_id_allocator_->TierOfBucket(bucket_id);
                    if (t >= 0 && static_cast<size_t>(t) < stat_probe_fp_tier_.size())
                        stat_probe_fp_tier_[static_cast<size_t>(t)].fetch_add(
                            1, std::memory_order_relaxed);
                }
            } else if (scan_result == -1) {
                stat_probe_stale_.fetch_add(1, std::memory_order_relaxed);
            }
            if (scan_result == -1) {
                LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                    log << "[get] leased-run scan failure reason="
                              << (scan_failure ? scan_failure : "unknown")
                              << " bucket=" << lease.physical
                              << " candidate-page=" << candidate_page
                              << " pages=" << metadata.num_pages() << std::endl;
                });
                // ReadBucketPage supplied any transport/checksum error above.
                // A remaining parser failure describes corrupt immutable
                // bytes, including a record with a valid page checksum. Do
                // not fall back to older versions or leave later candidates
                // pinned after returning the error.
                release_all_preleases();
                value_out.clear();
                error = std::make_error_code(std::errc::illegal_byte_sequence);
                return false;
            }
        }
    }

    // The routed-read contract says "empty candidates = a definitive miss",
    // and the retry ladder only fires on saw_skip/had_unresolved -- so a read
    // that got ZERO candidates gets no retry at all. If the map can
    // transiently hide a live route, that path returns a false miss with no
    // recovery. Test the assumption where it is cheapest and least ambiguous:
    // at the failure itself, re-ask the map. Candidates appearing on the
    // immediate re-ask prove transient invisibility (and are counted, not
    // acted on -- the fix belongs at the hiding site, not here).
    get_segs_[kGetTotal].Record(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - t_all0).count()));
    release_all_preleases();
    if (!have_best && trlmap_authoritative_ && config_.trlmap_routed_reads &&
        raw_route_candidate_count == 0) {
        const auto reappeared = trl_map_->Get(key, key_len);
        if (!reappeared.empty()) {
            stat_zero_cand_reappear_.fetch_add(1, std::memory_order_relaxed);
            if (std::getenv("AXIOM_GET_MISS_TRACE") != nullptr) {
                static std::atomic<uint32_t> traces{0};
                const uint32_t n = traces.fetch_add(1, std::memory_order_relaxed);
                if (n < 16) {
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << "[get-zero-reappear] raw=" << raw_route_candidate_count
                             << " first=[";
                        for (uint16_t v : raw_route_candidates_trace) log << " " << v;
                        log << " ]"
                             << " second=[";
                        for (uint16_t v : reappeared) log << " " << v;
                        log << " ] pending_flush=[";
                        {
                            std::lock_guard<std::mutex> lock(compacting_mutex_);
                            for (uint16_t v : pending_flush_buckets_) log << " " << v;
                        }
                        log << " ]" << std::endl;
                    });
                }
            }
        }
    }
    return finish_result();
}

size_t Database::GetActiveMemtableCount() const {
    ActiveSetLock lock(shutdown_io_, active_set_mutex_);
    if (active_memtable_set_.load(std::memory_order_relaxed)) {
        return active_memtable_set_.load(std::memory_order_relaxed)->GetCount();
    }
    return 0;
}

size_t Database::GetFlushQueueSize() const {
    std::lock_guard<std::mutex> lock(flush_queue_mutex_);
    return flush_queue_.size();
}

void Database::ForceFlush() try {
    ForceFlushImpl(false, nullptr);
} catch (const IoShutdownError&) {
    // ForceFlushImpl has released its completion/active/WAL locks. A cold
    // foreground coverage failure owns the same wake/join boundary as a
    // failed background producer; do not leave native waiters asleep.
    NotifyShutdownIoFailure();
    throw;
}

void Database::MaybeCloseSealedL0Generation(uint64_t generation) {
    if (generation >= sealed_l0_before_.load(std::memory_order_acquire)) return;
    std::error_code error;
    {
        // The seal is published under active_set_mutex_: no later owner can
        // receive this generation. Observe its remaining owners without that
        // mutex, which a writer can hold while waiting for flush memory.
        // Rotation transfers active ownership under flush_queue_mutex_, so
        // the queue census cannot miss an active-to-flushing transition.
        std::lock_guard<std::mutex> queue(flush_queue_mutex_);
        static thread_local HazardSlotDomain<MemtableSet>::Lease reader_lease;
        auto& hazard = reader_hazards_.Acquire(reader_lease).value;
        struct Clear {
            std::atomic<MemtableSet*>& hazard;
            ~Clear() { hazard.store(nullptr, std::memory_order_release); }
        } clear{hazard};
        for (;;) {
            auto* current = active_memtable_set_.load(std::memory_order_acquire);
            if (!current) break;
            hazard.store(current, std::memory_order_release);
            if (active_memtable_set_.load(std::memory_order_acquire) == current) {
                if (current->L0GenerationSeq() == generation) return;
                break;
            }
            hazard.store(nullptr, std::memory_order_release);
        }
        for (const auto& item : flush_queue_)
            if (item.first->L0GenerationSeq() == generation) return;
        for (const auto* set : flushing_sets_)
            if (set->L0GenerationSeq() == generation) return;
        // A source may have left the census while draining its last readers.
        // Its allocated run remains incomplete until destruction/charge release.
        bucket_id_allocator_->CloseSealedL0Cohort(
            generation, config_.k_l0, config_.l0_max_generations, error);
    }
    if (error) {
        // Never normalize inconsistent ownership or leave a live database
        // waiting forever for a fabricated cohort. Retain recovery authority
        // and use the existing terminal error/join protocol, without aborting.
        shutdown_io_.BeginFailure(error.value());
        NotifyShutdownIoFailure();
        shutdown_io_.ThrowIfFailed();
    }
    compaction_cv_.notify_all();
}

void Database::MaybeCloseSealedL0Predecessors() {
    const uint64_t before = sealed_l0_before_.load(std::memory_order_acquire);
    uint64_t first = 0;
    while (const auto generation = bucket_id_allocator_->L0GenerationAtOrAfter(first)) {
        if (*generation >= before) break;
        MaybeCloseSealedL0Generation(*generation);
        first = *generation + 1;
    }
}

Status Database::WaitForPreIngestFlushes(uint64_t generation) {
    // The import has not committed. It may roll its private output back while
    // existing flushed owners keep retrying, unlike an admitted WAL mutation.
    IoRetryContext::AdmissionWait waiter(shutdown_io_);
    for (;;) {
        const auto epoch = waiter.epoch();
        if (const auto status = CheckWriteAdmission(); !status.ok()) return status;
        bool ready = true;
        {
            std::lock_guard<std::mutex> queue(flush_queue_mutex_);
            for (const auto& item : flush_queue_)
                if (item.first->L0GenerationSeq() < generation) ready = false;
            for (const auto* set : flushing_sets_)
                if (set->L0GenerationSeq() < generation) ready = false;
        }
        if (ready) return {};
        waiter.Wait(epoch);
    }
}

void Database::ForceFlushImpl(bool close_generation, uint64_t* closed_before,
                              bool terminal) {
    shutdown_io_.ThrowIfFailed();
    if (const int error = wal_error_.load(std::memory_order_acquire))
        throw std::system_error(error, std::system_category(), "WAL failed before force-flush");
    IoRetryScope io_scope(&shutdown_io_);
    // CompletedBefore excludes every unfinished reservation. All earlier
    // writes are already in a published memory owner (or an SST) before this
    // forced seal; later concurrent writes cannot inflate the coverage proof.
    const uint64_t durable_before = config_.disable_wal ? 0 :
        std::min<uint64_t>(write_sequences_.CompletedBefore(next_sequence_number_),
                           kMaxRecordSequence + 1);
    const bool previous_force = force_flush_active_.exchange(
        true, std::memory_order_acq_rel);
    struct ForceFlushGuard {
        Database* db;
        bool previous;
        ~ForceFlushGuard() {
            db->force_flush_active_.store(previous, std::memory_order_release);
            db->flush_backlog_cv_.notify_all();
        }
    } force_guard{this, previous_force};
    // Release workers that may be deliberately holding a partial generation
    // for a fused promotion; a forced boundary must drain whatever exists.
    flush_backlog_cv_.notify_all();

    // Serialize with rotation and drain any queued WAL writes before this
    // explicit boundary. The ring retains its existing ordered drain protocol.
    std::error_code wal_flush_error;
    {
        std::lock_guard<std::mutex> wal_lock(wal_mutex_);
        if (wal_) wal_flush_error = wal_->Flush();
    }
    if (RecordWalFailure(wal_flush_error, "force-flush"))
        throw std::system_error(wal_flush_error, "force-flush WAL");
    
    MemtableSet* retired_empty = nullptr;
    // Lock active set and move to flush queue if it exists and has data
    {
        ActiveSetLock lock(shutdown_io_, active_set_mutex_);
        if (active_memtable_set_.load(std::memory_order_relaxed)) {
            // Check if any memtables have data
            const auto& memtables =
                active_memtable_set_.load(std::memory_order_relaxed)->GetMemtables();
            bool has_data = false;
            for (Memtable* memtable : memtables) {
                if (memtable->GetSize() > 0) {
                    has_data = true;
                    break;
                }
            }
            
            // Also check if WAL has buffered data or if WAL file exists (even if empty)
            std::string wal_file_path;
            bool wal_has_data = false;
            {
                std::lock_guard<std::mutex> wal_lock(wal_mutex_);
                if (wal_) {
                    wal_has_data = (wal_->GetBufferedEntries() > 0 || wal_->GetBufferedBytes() > 0);
                    wal_file_path = current_wal_file_path_;
                    
                    // Also check if WAL file exists and has content (even if buffer is empty)
                    if (!wal_has_data && !wal_file_path.empty()) {
                        std::error_code ec;
                        if (axiom::storage::fs::exists(wal_file_path, ec)) {
                            auto file_size = axiom::storage::fs::file_size(wal_file_path, ec);
                            // WAL file has header (8 bytes) + potentially footer (16 bytes)
                            // If larger than just header, it has data
                            if (!ec && file_size > 8) {
                                wal_has_data = true;
                            }
                        }
                    }
                }
            }
            
            const bool close_partial = close_generation &&
                active_memtable_set_.load(std::memory_order_relaxed)->L0GenerationSlot() != 0;
            if (has_data || wal_has_data || close_partial) {
                WaitForImmutableMemtableSlot();
                // Lock the set to prevent new writes
                MemtableSet* sealing = active_memtable_set_.load(std::memory_order_relaxed);
                if (close_generation &&
                    sealing->L0GenerationSeq() >= UINT64_MAX / config_.k_l0)
                    throw std::overflow_error("manual L0 generation clock exhausted");
                sealing->Lock();
                // ...and wait for already-announced writers to finish storing.
                // Hazard slots, not inflight_writers_ -- see WaitForWriterSlots.
                WaitForWriterSlots(sealing);
                if (close_generation) {
                    has_data = false;
                    for (auto* table : sealing->GetMemtables()) has_data |= table->GetSize() != 0;
                    const uint64_t next = sealing->L0GenerationSeq() + 1;
                    sealing->SetL0SpanOverride(config_.k_l0 - sealing->L0GenerationSlot());
                    next_l0_set_ordinal_.store(next * config_.k_l0, std::memory_order_relaxed);
                    if (closed_before) *closed_before = next;
                }
                // ForceFlush may seal a partial generation. Preserve its
                // geometry rather than treating a partial writer census as a
                // shrink signal.
                const size_t successor_shards = sealing->GetCount();
                const uint64_t sealed_before = close_generation ? sealing->L0GenerationSeq() + 1 : 0;

                // Move to flush queue with its WAL file path
                {
                    std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
                    if (!close_generation || has_data) {
                        auto readable = PrepareReadableMemoryLocked(sealing);
                        flush_queue_.push_back({active_memtable_set_, wal_file_path});
                        readable.Commit();
                        AccountImmutableMemtableSet();
                    } else {
                        retired_empty = sealing;
                    }
                    flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
                    active_memtable_set_ = nullptr;  // Transfer ownership to queue
                }
                compaction_cv_.notify_all();

                if (close_generation) {
                    sealed_l0_before_.store(sealed_before, std::memory_order_release);
                    // An empty trailing set has no run to carry its span.
                    // Close existing predecessors before allocating a new
                    // owner, which can itself need those cohorts to drain.
                    MaybeCloseSealedL0Predecessors();
                }
                // Create new active MemtableSet
                if (!terminal)
                    active_memtable_set_ = AcquirePreparedMemtableSet(
                        AdaptiveSetBytes(), successor_shards);
                // Rotate asynchronously (marker rides the ring).
                RotateWALAsync();
            }
            // Keep the current WAL linked even when it is empty. A later
            // synchronous write still uses its open descriptor; unlinking it
            // here would acknowledge data that no restart could discover.
            if (close_generation && !has_data && !close_partial) {
                const uint64_t before = active_memtable_set_.load(std::memory_order_relaxed)->L0GenerationSeq();
                if (closed_before) *closed_before = before;
                sealed_l0_before_.store(before, std::memory_order_release);
                MaybeCloseSealedL0Predecessors();
            }
        } else if (close_generation) {
            // Atomic batches publish their sealed set directly and can leave
            // no active successor. Close that partial generation too; looking
            // only at active point records would miss a range-only batch.
            const uint64_t ordinal = next_l0_set_ordinal_.load(std::memory_order_relaxed);
            const uint64_t next = ordinal / config_.k_l0 + (ordinal % config_.k_l0 != 0);
            if (next > UINT64_MAX / config_.k_l0)
                throw std::overflow_error("manual L0 generation clock exhausted");
            next_l0_set_ordinal_.store(next * config_.k_l0, std::memory_order_relaxed);
            if (closed_before) *closed_before = next;
            sealed_l0_before_.store(next, std::memory_order_release);
            MaybeCloseSealedL0Predecessors();
        }
    }
    if (retired_empty) {
        WaitForMemtableSetUsers(retired_empty);
        delete retired_empty;
    }
    
    // Wait for all flush threads to process the queue and complete in-flight flushes
    std::unique_lock<std::mutex> lock(flush_complete_mutex_);
    flush_complete_cv_.wait(lock, [this] {
        if (shutdown_io_.error() != 0) return true;
        std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
        return flush_queue_.empty() && in_flight_flushes_.load(std::memory_order_relaxed) == 0;
    });
    shutdown_io_.ThrowIfFailed();
    // Do not delete active_memtable_set_ here: it is the new empty set we created for the
    // next phase. Deleting it would cause the next Put() to call EnsureActiveMemtableSet(),
    // which would create another set and call CreateNewWAL() again (creating wal-N+1 instead
    // of reusing the WAL we just created).

    // Clean up any remaining items in flush queue (should be empty, but be safe)
    {
        std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
        while (!flush_queue_.empty()) {
            auto& front = flush_queue_.front();
            if (front.first) {
                auto readable = PrepareReadableMemoryLocked(nullptr, &front.first, 1);
                readable.Commit();
                WaitForMemtableSetUsers(front.first);   // slot holders are about to AddReader
                delete front.first;
                const size_t old = immutable_memtable_sets_.fetch_sub(
                    1, std::memory_order_acq_rel);
                if (old == 0) std::abort();
            }
            flush_queue_.pop_front();
        }
        flush_queue_len_.store(0, std::memory_order_relaxed);
    }
    flush_backlog_cv_.notify_all();
    shutdown_io_.NotifyAdmissionWaiters();
    if (!config_.disable_wal) {
        if (const int error = wal_error_.load(std::memory_order_acquire))
            throw std::system_error(error, std::system_category(), "WAL failed during force-flush");
        // Retry the complete idempotent publication. In-memory coverage only
        // advances after the replacement and directory sync both succeed.
        for (uint64_t attempt = 1;; ++attempt) {
            try {
                if (wal_before_coverage_test_hook_) wal_before_coverage_test_hook_();
                wal_flush_coverage_->Publish(durable_before);
                auto previous = wal_covered_before_.load(std::memory_order_relaxed);
                while (previous < durable_before && !wal_covered_before_.compare_exchange_weak(
                    previous, durable_before, std::memory_order_release)) {}
                break;
            } catch (const IoShutdownError&) {
                throw;
            } catch (const std::system_error& error) {
                const int failure = error.code().value();
                if (IoErrnoIsBug(failure)) {
                    LogDiagnostic(LogLevel::Error, "wal", [&](std::ostream& log) {
                        log << "[wal-flush-coverage] bug-class errno=" << failure
                            << " message=" << error.what() << '\n';
                    });
                    FailInvariant("wal-flush-coverage", &shutdown_io_);
                }
                if (error.code() == std::errc::illegal_byte_sequence)
                    FailIoTerminal(failure, "wal-flush-coverage", &shutdown_io_);
                IoRetryBackoff("wal-flush-coverage", failure, attempt,
                               config_.data_directory.c_str());
            }
        }
    }
}

void Database::BeginShutdown() {
    // Linearize against BOTH optional admission paths, including plans taken
    // before close began. Never retain the claim lock across a close-time wait.
    // A job claimed before this boundary still owns its normal drain/publication.
    std::lock_guard<std::mutex> claim_lock(compacting_mutex_);
    optional_compaction_closed_.store(true, std::memory_order_release);
}

Status Database::CompactRange(std::optional<Slice> begin, std::optional<Slice> end) {
    // This is the public DB's graded-bottom operation. Legacy native layouts
    // use a different singleton publication protocol and cannot enter it.
    if (!config_.size_tiered || !config_.rolling_bottom)
        return Status::NotSupported("manual compaction requires the public graded-bottom layout");
    if ((begin && !begin->valid()) || (end && !end->valid()))
        return Status::InvalidArgument("invalid compaction bound");
    if (begin && end) {
        const int order = begin->compare(*end);
        if (order > 0) return Status::InvalidArgument("compaction bounds are reversed");
        if (order == 0) return {};
    }
    std::unique_lock<std::mutex> manual_lock(manual_compaction_mutex_);
    if (shutdown_flag_.load(std::memory_order_acquire)) {
        if (const int error = shutdown_io_.error())
            return Status::FromError(std::error_code(error, std::system_category()));
        return Status::ShutdownInProgress("database is closing");
    }
    uint64_t closed_before = 0;
    try {
        // Flush before excluding new automatic claims: a flush waiting for
        // L0 capacity still needs the ordinary scheduler to release its slot.
        ForceFlushImpl(true, &closed_before);
        {
            std::lock_guard<std::mutex> claim(compacting_mutex_);
            manual_compaction_active_.store(true, std::memory_order_release);
        }
        struct Resume {
            Database* db;
            ~Resume() {
                db->manual_compaction_active_.store(false, std::memory_order_release);
                db->compaction_cv_.notify_all();
                db->flush_backlog_cv_.notify_all();
            }
        } resume{this};
        {
            std::unique_lock<std::mutex> wait(compaction_cv_mutex_);
            while (in_flight_compactions_.load(std::memory_order_acquire) != 0)
                compaction_cv_.wait_for(wait, std::chrono::milliseconds(10));
        }
        auto overlaps = [&](const BucketIdAllocator::TierRun& run) {
            std::shared_ptr<const BucketMetadata> metadata;
            {
                std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
                const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
                if (found == bucket_metadata_.end()) throw std::logic_error("manual compaction lost source metadata");
                metadata = found->second;
            }
            // Range markers can overlap without a point in the requested
            // interval. Conservatively include their bounded source cohort.
            if (metadata->range_tombstones) return true;
            if (metadata->data_pages() == 0) return false;
            if (!begin && !end) return true;
            std::vector<std::string> paths;
            for (auto id : metadata->sstable_ids)
                paths.push_back(SstablePath(config_.data_directory, metadata->bucket_id, id, metadata->file_number));
            std::vector<uint8_t> lower;
            if (begin && !begin->empty()) lower.assign(begin->data(), begin->data() + begin->size());
            size_t page = begin ? metadata->find_candidate_page(lower) : 0;
            if (page == SIZE_MAX) page = 0;
            SstableReadExtents read_extents;
            if (const auto extent_error = metadata->BuildSstableReadExtents(&read_extents))
                throw std::system_error(extent_error, "manual range extents");
            SortedRunReader reader;
            if (!reader.Open(paths, config_.data_directory + "/" + metadata->bucket_id + ".vpmeta",
                             page != 0 || metadata->leading_partial, page, false, nullptr, 4096, nullptr,
                             metadata->record_format, metadata->record_base_seq, run.max_seq,
                             metadata->page_format, metadata->checksum_kind,
                             current_diagnostic_context, &read_extents))
                throw std::system_error(reader.Status() ? reader.Status() :
                    std::make_error_code(std::errc::io_error), "manual range seek");
            SortedRunReader::RecordView record;
            std::vector<uint8_t> key, value;
            while (reader.NextView(record, key, value)) {
                const Slice candidate(record.key_data, record.key_size);
                if (begin && candidate.compare(*begin) < 0) continue;
                return !end || candidate.compare(*end) < 0;
            }
            if (reader.Status()) throw std::system_error(reader.Status(), "manual range seek");
            return false;
        };
        // Work is bounded by the closed L0 generations and the tiers already
        // in this database. New writes use the next generation and the normal
        // admission budget; readers retain their ordinary leases throughout.
        for (size_t tier = 0; tier < bucket_id_allocator_->NumTiers(); ++tier) {
            for (;;) {
                if (shutdown_flag_.load(std::memory_order_acquire)) {
                    shutdown_io_.ThrowIfFailed();
                    return Status::ShutdownInProgress("database is closing");
                }
                const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(static_cast<uint32_t>(tier));
                if (runs.empty()) break;
                if (tier == 0 && (!runs.front().generation_seq || *runs.front().generation_seq >= closed_before)) break;
                bool selected = false;
                for (const auto& run : runs) {
                    if (tier == 0 && run.generation_seq != runs.front().generation_seq) break;
                    selected |= overlaps(run);
                }
                // An earlier L0 generation can be non-overlapping while a
                // later closed generation intersects. Advance it as a whole
                // cohort to preserve the source-level ownership protocol.
                if (!selected && tier != 0) break;
                const bool bottom = tier + 1 == bucket_id_allocator_->NumTiers();
                if (!bottom && !TierHasRoomFor(static_cast<uint32_t>(tier + 1))) {
                    if (!TryCompactOneTier(static_cast<int>(tier + 1), true))
                        return Status::Busy("manual compaction destination cannot be claimed");
                }
                if (!TryCompactOneTier(static_cast<int>(tier), bottom))
                    return Status::Busy("manual compaction cohort cannot be claimed");
                if (bottom || tier != 0) break;
            }
        }
        return {};
    } catch (const IoShutdownError& error) {
        NotifyShutdownIoFailure();
        return Status::FromError(error.code());
    } catch (const std::system_error& error) { return Status::FromError(error.code()); }
      catch (const CompactionStopped&) { return Status::ShutdownInProgress("terminal compaction stop"); }
      catch (const std::exception& error) { return Status::Corruption(error.what()); }
}

void Database::Shutdown() {
    // Graceful shutdown is a durability boundary, not merely a thread join.
    // Rotate and publish the final partial active set while workers and WAL
    // draining are still alive. Previously only already-queued sets were
    // flushed; a load-only process could lose its entire final set on reopen
    // (41,588/1,000,000 uniform reads failed after a 100M YCSB load).
    if (shutdown_complete_.load(std::memory_order_acquire)) {
        shutdown_io_.ThrowIfFailed();
        if (const int failure = shutdown_io_.background_error())
            throw std::system_error(failure, std::system_category(), "background storage error retained at close");
        return;
    }
    IoRetryScope retry_scope(&shutdown_io_);
    shutdown_io_.BeginClose();
    const auto shutdown_begin = std::chrono::steady_clock::now();
    BeginShutdown();
    // An already reported WAL failure predates this optional reclamation.
    if (const int error = wal_error_.load(std::memory_order_acquire))
        shutdown_io_.RecordCloseError(error);
    if (const auto error = StopPageCacheThread()) {
        shutdown_io_.BeginFailure(error.value());
        NotifyShutdownIoFailure();
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[shutdown] cache reclaim errno=" << error.value()
                << " retained-charge=1; draining accepted owners\n";
        });
    }
    ReclaimRetiredBatchEmpty(true);
    try { ForceFlushImpl(false, nullptr, true); }
    catch (const IoShutdownError&) { NotifyShutdownIoFailure(); }
    catch (const std::system_error& error) {
        shutdown_io_.RecordCloseError(error.code().value());
        NotifyShutdownIoFailure();
    }

    // The forced-flush counter includes fused memory owners until durable
    // publication. Remaining disk-only producers need not finish the whole
    // maintenance cascade. Stop them at bounded I/O boundaries, then join all
    // submitted work while preserving durable sources/committed fragments.
    if (shutdown_io_.error() == 0) shutdown_io_.RequestCompactionStop();
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[shutdown] stop-request monotonic_ns=" << std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count()
            << " compactions=" << in_flight_compactions_.load(std::memory_order_acquire)
            << " active-work=" << active_compaction_work_.load(std::memory_order_acquire)
            << " io-errno=" << shutdown_io_.error() << '\n';
    });
    if (memtable_budget_) memtable_budget_->NotifyAdmissionWaiters();

    // Set shutdown flag
    shutdown_flag_.store(true, std::memory_order_release);
    StopSmoothingSampleThread();
    // Release any writers blocked in Put's backpressure stop-wait (their
    // predicate checks shutdown_flag_).
    flush_backlog_cv_.notify_all();
    compaction_cv_.notify_all();

    // Reclaim every reserved WAL cell before touching wal_. On failure the
    // consumer discards remaining cells, never claiming their durability.
    if (wal_drain_thread_.joinable()) {
        wal_drain_stop_.store(true, std::memory_order_relaxed);
        wal_drain_thread_.join();
    }
    // The drainer can no longer enqueue a barrier. Finish any barrier holding
    // a duplicate of an older WAL before the final synchronous boundary below.
    StopWalSyncThread();
    // Every rotated-out WAL must be footered, synced and closed before the
    // final synchronous boundary and before any WAL path can be reused.
    StopWalRetireThread();
    if (wal_failed_retire_) {
        wal_failed_retire_->RememberError(std::error_code(wal_error_.load(std::memory_order_acquire), std::system_category()));
        RecordWalFailure(wal_failed_retire_->Close(), "failed WAL retirement close");
        wal_failed_retire_.reset();
    }
    // Trim worker exits on shutdown_flag_ (already set by the caller).
    if (malloc_trim_thread_.joinable()) {
        malloc_trim_thread_.join();
    }

    // Flush WAL
    {
        std::lock_guard<std::mutex> wal_lock(wal_mutex_);
        if (wal_) {
            wal_->RememberError(std::error_code(wal_error_.load(std::memory_order_acquire), std::system_category()));
            RecordWalFailure(wal_->Close(), "shutdown WAL close");
        }
    }
    if (const int error = wal_error_.load(std::memory_order_acquire)) {
        shutdown_io_.RecordCloseError(error);
        NotifyShutdownIoFailure();
    }
    {
        std::lock_guard<std::mutex> lock(wal_sync_mutex_);
        if (!wal_error_.load(std::memory_order_acquire))
            wal_durable_before_.store(wal_ring_enq_.position.load(std::memory_order_acquire),
                                     std::memory_order_release);
    }
    wal_durable_cv_.notify_all();

    // Wait for all flush threads to complete
    for (auto& thread : flush_threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }

    // Wait for compaction threads (a worker finishes its in-flight merge before exiting)
    for (auto& thread : compaction_threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    compaction_threads_.clear();
    
    // Process any remaining flush queue items
    while (true) {
        if (shutdown_io_.error() != 0) break;
        std::pair<MemtableSet*, std::string> item;
        {
            std::lock_guard<std::mutex> lock(flush_queue_mutex_);
            if (flush_queue_.empty()) {
                break;
            }
            item = std::move(flush_queue_.front());
            flush_queue_.pop_front();
            flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
            flushing_sets_.push_back(item.first);  // stays readable while being written
            in_flight_flushes_.fetch_add(1, std::memory_order_relaxed);
        }
        flush_backlog_cv_.notify_all();  // backlog shrank: release stop-stalled writers
        if (item.first) {
            std::vector<std::pair<MemtableSet*, std::string>> batch;
            batch.push_back(std::move(item));
            try { FlushMemtableSets(std::move(batch)); }
            catch (const IoShutdownError&) {
                NotifyShutdownIoFailure();
                break;
            }
            
            // Decrement in-flight counter and notify waiters
            {
                std::lock_guard<std::mutex> lock(flush_complete_mutex_);
                in_flight_flushes_.fetch_sub(1, std::memory_order_relaxed);
                flush_complete_cv_.notify_all();
            }
        }
    }

    if (shutdown_io_.error() != 0) {
        // All producers/readers of these sets have joined. A failed close is
        // not a durability acknowledgement: retain every WAL and committed
        // disk fragment, and release the terminal in-memory fallback only now.
        // The queue and rendezvous borrow objects also named in flushing_sets_.
        std::vector<MemtableSet*> abandoned;
        {
            std::lock_guard<std::mutex> lock(flush_queue_mutex_);
            auto readable = PrepareEmptyReadableMemoryLocked();
            abandoned.swap(flushing_sets_);
            for (const auto& item : flush_queue_) abandoned.push_back(item.first);
            for (const auto& item : coflush_pending_) abandoned.push_back(item.first);
            flush_queue_.clear();
            coflush_pending_.clear();
            flush_queue_len_.store(0, std::memory_order_relaxed);
            readable.Commit();
        }
        std::sort(abandoned.begin(), abandoned.end(), std::less<MemtableSet*>());
        abandoned.erase(std::unique(abandoned.begin(), abandoned.end()), abandoned.end());
        for (MemtableSet* set : abandoned) {
            if (!set) continue;
            WaitForReaderSlots(set);
            WaitForWriterSlots(set);
            set->WaitForReaders();
            delete set;
        }
        immutable_memtable_sets_.store(0, std::memory_order_release);
        in_flight_flushes_.store(0, std::memory_order_release);
    }

    // Raw routing observers may continue sampling through either successful
    // or failed Shutdown. Keep the map AND its actual charges until database
    // destruction, after observers leave (included in benchmark Close).

    // Terminal ForceFlush creates no successor. An unrotated empty set, or
    // an active set retained after an error, still needs terminal retirement.
    {
        ActiveSetLock lock(shutdown_io_, active_set_mutex_);
        MemtableSet* empty = active_memtable_set_.exchange(
            nullptr, std::memory_order_acq_rel);
        if (empty) {
            WaitForReaderSlots(empty);
            WaitForWriterSlots(empty);
            empty->WaitForReaders();
            delete empty;
        }
    }
    // Return the final active reservation before joining a preparer that may
    // be waiting for exactly that headroom at the existing hard byte cap.
    StopMemtablePrepareThread();
    // No writer, flush or compaction remains, so nothing needs the routing-map
    // governor. Join it here, not only in ~Database: a resize still running
    // when Shutdown returns holds route transient memory and route workers
    // past the shutdown boundary (seen: a level-5 relayout holding 25,785 B
    // when bottom_epoch_crash_recovery read the ledger after Shutdown).
    // The map itself stays until destruction for raw routing observers.
    if (trl_map_) trl_map_->StopLevelLoadWorkers();
    // Directory mode is a no-op. Pool mode must report catalog/barrier errors
    // at this explicit durability boundary, not only from Mount's destructor.
    try { storage_mount_->sync(); }
    catch (const std::system_error& error) {
        shutdown_io_.RecordCloseError(error.code().value());
        routing_state_requires_reopen_.store(true, std::memory_order_release);
    }
    const auto shutdown_end = std::chrono::steady_clock::now();
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[shutdown] joined monotonic_ns=" << std::chrono::duration_cast<std::chrono::nanoseconds>(
            shutdown_end.time_since_epoch()).count()
            << " elapsed_ns=" << std::chrono::duration_cast<std::chrono::nanoseconds>(shutdown_end - shutdown_begin).count()
            << " routing-requires-reopen=" << (RoutingStateRequiresReopen() ? 1 : 0)
            << " retained-workspaces=" << terminal_compaction_memory_.size()
            << " workspace-bytes=" << (memtable_budget_ ? memtable_budget_->GetSnapshot().workspace_reserved_bytes : 0)
            << " io-errno=" << shutdown_io_.error() << '\n';
    });
    shutdown_complete_.store(true, std::memory_order_release);
    if (config_.logger && !config_.logger->Flush().ok())
        logger_failures_.fetch_add(1, std::memory_order_relaxed);
    shutdown_io_.ThrowIfFailed();
    if (const int failure = shutdown_io_.background_error())
        throw std::system_error(failure, std::system_category(), "background storage error retained at close");
}

void Database::RetireTerminalRouting() {
    if (!trl_map_) return;
    // reset() clears trl_map_ BEFORE invoking ~TRLMap. Its destructor's join
    // is too late for a governor callback that reads Database::trl_map_.
    trl_map_->StopLevelLoadWorkers();
    if (shutdown_io_.error() != 0)
        routing_state_requires_reopen_.store(true, std::memory_order_release);
    // No producer/consumer remains. Free physical routes BEFORE their debt
    // and retained resident reservations, keeping the existing memory bound.
    trl_map_.reset();
    if (compaction_executor_ && compaction_executor_->route_pipeline()) {
        auto* pipeline = compaction_executor_->route_pipeline();
        const auto memory = pipeline->GetRouteMemoryStats();
        pipeline->ReleaseRouteMemory(memory.scratch_reserved_live_bytes,
            memory.map_debt_reserved_live_bytes, memory.map_transient_reserved_live_bytes);
    }
    terminal_compaction_memory_.clear();
}

void Database::NotifyShutdownIoFailure() {
    if (shutdown_io_.error() == 0 || !shutdown_io_.closing()) std::abort();
    routing_state_requires_reopen_.store(true, std::memory_order_release);
    shutdown_flag_.store(true, std::memory_order_release);
    // A preparer may hold its control mutex while waiting for the full byte
    // budget. Wake admission first, before any lock an active caller may hold.
    if (memtable_budget_) memtable_budget_->NotifyAdmissionWaiters();
    { IoAdmissionLock<std::unique_lock<std::mutex>> lock(shutdown_io_, memtable_prepare_mutex_); memtable_prepare_cv_.notify_all(); }
    // Pair each notification with its predicate mutex. Do not hold two of
    // these locks together: ForceFlush evaluates queue state under its own
    // completion lock, and publication has different ownership boundaries.
    { std::lock_guard<std::mutex> lock(flush_queue_mutex_); flush_backlog_cv_.notify_all(); }
    { std::lock_guard<std::mutex> lock(flush_complete_mutex_); flush_complete_cv_.notify_all(); }
    { std::lock_guard<std::mutex> lock(compaction_cv_mutex_); compaction_cv_.notify_all(); }
    { std::lock_guard<std::mutex> lock(tier_ids_mutex_); tier_ids_cv_.notify_all(); }
}

void Database::EnsureActiveMemtableSet() {
    ActiveSetLock lock(shutdown_io_, active_set_mutex_);
    if (!active_memtable_set_.load(std::memory_order_relaxed)) {
        active_memtable_set_ = NewMemtableSet(
            AdaptiveSetBytes(), config_.num_memtables);
        // Create a new WAL for this memtable set
        CreateNewWAL();
    }
}

void Database::TriggerFlushIfNeeded() {
    ActiveSetLock lock(shutdown_io_, active_set_mutex_);
    
    // Check if all memtables are full
    if (!active_memtable_set_ || !active_memtable_set_.load(std::memory_order_relaxed)->AreAllFull()) {
        return;
    }
    
    WaitForImmutableMemtableSlot();

    // Lock the MemtableSet to prevent new writes
    MemtableSet* sealing = active_memtable_set_.load(std::memory_order_relaxed);
    sealing->Lock();
    // ...and wait for writers that announced before the Lock, so their stores
    // cannot land in a set already queued for flush (silent row loss, a2c903e).
    WaitForWriterSlots(sealing);
    const size_t successor_shards =
        SuccessorMemtableShardCount(sealing);

    // Capture the WAL file path for this memtable set before creating a new one
    std::string wal_file_path;
    {
        std::lock_guard<std::mutex> wal_lock(wal_mutex_);
        wal_file_path = current_wal_file_path_;
    }

    // Move to flush queue with its WAL file path
    {
        std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
        auto readable = PrepareReadableMemoryLocked(sealing);
        flush_queue_.push_back({active_memtable_set_, wal_file_path});
        readable.Commit();
        AccountImmutableMemtableSet();
        flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
        active_memtable_set_ = nullptr;  // Transfer ownership to queue
    }
    compaction_cv_.notify_all();

    // Create new active MemtableSet
    active_memtable_set_ = AcquirePreparedMemtableSet(
        AdaptiveSetBytes(), successor_shards);
    // Rotate asynchronously (marker rides the ring).
    RotateWALAsync();
}

Database::ReadableMemoryDomain::PreparedPublication
Database::PrepareReadableMemoryLocked(MemtableSet* add, MemtableSet* const* remove, size_t count) {
    ReadableMemory::Sets sets;
    const auto* previous = readable_memory_.PublishedForWriter();
    sets.reserve((previous ? previous->sets.size() : 0) + (add ? 1 : 0));
    if (add) sets.push_back(add);
    if (previous) for (auto* set : previous->sets) {
        if (set == add) throw std::logic_error("readable memory set registered twice");
        bool removed = false;
        for (size_t i = 0; i < count; ++i) if (remove[i] == set) { removed = true; break; }
        if (!removed) sets.push_back(set);
    }
    return readable_memory_.PreparePublication(std::make_unique<ReadableMemory>(std::move(sets)));
}

Database::ReadableMemoryDomain::PreparedPublication
Database::PrepareEmptyReadableMemoryLocked() {
    return readable_memory_.PreparePublication(std::make_unique<ReadableMemory>(ReadableMemory::Sets{}));
}

void Database::AccountImmutableMemtableSet() {
    const size_t now = immutable_memtable_sets_.fetch_add(
                           1, std::memory_order_acq_rel) + 1;
    size_t peak = peak_immutable_memtable_sets_.load(std::memory_order_relaxed);
    while (now > peak &&
           !peak_immutable_memtable_sets_.compare_exchange_weak(
               peak, now, std::memory_order_relaxed)) {}
}

void Database::WaitForImmutableMemtableSlot(bool cancellable) {
    const auto wait_t0 = std::chrono::steady_clock::now();
    const size_t limit = std::max<size_t>(1, config_.max_immutable_memtable_sets);
    const auto ready = [this, limit] {
        return immutable_memtable_sets_.load(std::memory_order_acquire) < limit ||
               shutdown_flag_.load(std::memory_order_acquire) || shutdown_io_.error() != 0;
    };
    if (cancellable) {
        IoRetryContext::AdmissionWait waiter(shutdown_io_);
        for (;;) {
            const auto epoch = waiter.epoch();
            ThrowIfWriteAdmissionRejected();
            { std::lock_guard<std::mutex> lock(flush_queue_mutex_); if (ready()) break; }
            waiter.Wait(epoch);
        }
    } else {
        std::unique_lock<std::mutex> lock(flush_queue_mutex_);
        flush_backlog_cv_.wait(lock, ready);
    }
    shutdown_io_.ThrowIfFailed();
    stall_immutslot_.Record(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - wait_t0).count()));
}

void Database::FlushWorkerThread() {
    IoRetryScope retry_scope(&shutdown_io_);
    // Named so perf can attribute cycles PER THREAD CLASS: every thread shares
    // the "axiom-cpp" comm otherwise, which makes "where does flush spend its
    // 1.62 cores" unanswerable without call-graph unwinding (broken through libc
    // here -- no frame pointers). With names, perf --sort comm,sym separates them.
    pthread_setname_np(pthread_self(), "axiom-flush");
    NameCurrentThreadStack();
    while (!shutdown_flag_.load(std::memory_order_acquire)) {
        ReclaimRetiredBatchEmpty(false);
        std::vector<std::pair<MemtableSet*, std::string>> flush_batch;
        bool held_for_fused_l0 = false;
        
        // Lock queue, form one publishable batch, unlock. Ordinary co-flush has
        // a rendezvous separate from flush_queue_: the first rotated set parks
        // there and the next consecutive set closes the cohort. This is what
        // makes co-flush effective with many flush workers; claiming only the
        // queue prefix let eight workers turn every set into a singleton before
        // a second rotation could arrive.
        {
            std::lock_guard<std::mutex> lock(flush_queue_mutex_);
            if (!flush_queue_.empty()) {
                bool hold_for_fused_l0 = false;
                // FUSED-L0-DISABLED (2026-11-03): sealed sets are never held back for a fused
                // merge, so the branch below that holds them is unreachable.
#if 0  // FUSED-L0-DISABLED
                if (config_.size_tiered && config_.fused_l0_promotion &&
                    !force_flush_active_.load(std::memory_order_acquire) &&
                    !batch_write_active_.load(std::memory_order_acquire) &&
                    !flush_queue_.front().first->RequiresImmediateFlush() &&
                    !cache_idle_write_drain_.load(std::memory_order_acquire)) {
                    const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(0);
                    if (!runs.empty() && runs.front().generation_seq.has_value()) {
                        const uint64_t generation = *runs.front().generation_seq;
                        size_t disk_runs = 0;
                        for (const auto& run : runs) {
                            if (!run.generation_seq.has_value() ||
                                *run.generation_seq != generation)
                                break;
                            disk_runs += std::max<uint32_t>(
                                1, run.generation_span);
                        }
                        const size_t needed = config_.k_l0 > disk_runs
                            ? config_.k_l0 - disk_runs : 0;
                        MemtableSet* front_set = flush_queue_.front().first;
                        hold_for_fused_l0 = needed > 0 &&
                            needed <= std::max<size_t>(
                                1, config_.max_immutable_memtable_sets) &&
                            front_set != nullptr &&
                            front_set->L0GenerationSeq() == generation;
                    }
                }
#endif  // FUSED-L0-DISABLED
                if (hold_for_fused_l0) {
                    // The immutable bound is the batching bound: writers can
                    // fill only the exact missing generation tail. Once it is
                    // present TryCompactOneTier consumes it atomically.
                    compaction_cv_.notify_all();
                    held_for_fused_l0 = true;
                } else {
                    const bool coflush = config_.coalesced_l0_flush &&
                        !config_.fused_l0_promotion;
                    if (coflush) {
                        // Drain all newly rotated work into the rendezvous.
                        // Rotation order is preserved, and in-flight accounting
                        // starts here even though the first set is deliberately
                        // waiting for a partner.
                        while (!flush_queue_.empty()) {
                            MemtableSet* set = flush_queue_.front().first;
                            if (set == nullptr) std::abort();
                            coflush_pending_.push_back(
                                std::move(flush_queue_.front()));
                            flush_queue_.pop_front();
                            flushing_sets_.push_back(set);
                            in_flight_flushes_.fetch_add(
                                1, std::memory_order_relaxed);
                        }

                        if (!coflush_pending_.empty()) {
                            const MemtableSet* first =
                                coflush_pending_.front().first;
                            const uint64_t generation =
                                first->L0GenerationSeq();
                            uint32_t expected_slot =
                                first->L0GenerationSlot();
                            const size_t limit = config_.k_l0 -
                                std::min<uint32_t>(config_.k_l0,
                                                   expected_slot);
                            size_t eligible = 0;
                            for (const auto& item : coflush_pending_) {
                                const MemtableSet* set = item.first;
                                if (set == nullptr || eligible >= limit ||
                                    set->L0GenerationSeq() != generation ||
                                    set->L0GenerationSlot() != expected_slot)
                                    break;
                                ++eligible;
                                ++expected_slot;
                            }

                            // The cohort size is state-derived, not timed: two
                            // consecutive completed sets are enough to co-flush,
                            // and every additional set already present joins the
                            // same physical run. ForceFlush is the explicit end
                            // boundary and drains a last singleton.
                            const bool force = force_flush_active_.load(
                                std::memory_order_acquire) ||
                                batch_write_active_.load(std::memory_order_acquire) ||
                                generation < sealed_l0_before_.load(std::memory_order_acquire) ||
                                first->RequiresImmediateFlush() ||
                                cache_idle_write_drain_.load(std::memory_order_acquire);
                            const bool pipeline_can_form_pair =
                                config_.max_immutable_memtable_sets >= 2;
                            // A generation boundary is also an explicit
                            // cohort boundary. In particular, odd K_l0 leaves
                            // one final logical slot that can never acquire a
                            // same-generation partner; publish that singleton
                            // immediately instead of blocking the next
                            // generation behind it.
                            const bool cohort_boundary = eligible >= 1 &&
                                (eligible == limit ||
                                 eligible < coflush_pending_.size());
                            if (eligible >= 2 ||
                                (eligible >= 1 &&
                                 (force || cohort_boundary ||
                                  !pipeline_can_form_pair))) {
                                flush_batch.reserve(eligible);
                                for (size_t i = 0; i < eligible; ++i) {
                                    flush_batch.push_back(
                                        std::move(coflush_pending_.front()));
                                    coflush_pending_.pop_front();
                                }
                            }
                        }
                    } else {
                        MemtableSet* set = flush_queue_.front().first;
                        if (set == nullptr) std::abort();
                        flush_batch.push_back(std::move(flush_queue_.front()));
                        flush_queue_.pop_front();
                        flushing_sets_.push_back(set);
                        in_flight_flushes_.fetch_add(
                            1, std::memory_order_relaxed);
                    }
                    flush_queue_len_.store(flush_queue_.size(),
                                           std::memory_order_relaxed);
                }
            } else if (config_.coalesced_l0_flush &&
                       !config_.fused_l0_promotion &&
                       (force_flush_active_.load(std::memory_order_acquire) ||
                        batch_write_active_.load(std::memory_order_acquire) ||
                        (!coflush_pending_.empty() && coflush_pending_.front().first->L0GenerationSeq() <
                            sealed_l0_before_.load(std::memory_order_acquire)) ||
                        (!coflush_pending_.empty() &&
                         coflush_pending_.front().first->RequiresImmediateFlush()) ||
                        cache_idle_write_drain_.load(std::memory_order_acquire)) &&
                       !coflush_pending_.empty()) {
                // ForceFlush may set the boundary after the queue was already
                // drained into the rendezvous. Consume the oldest generation
                // prefix without waiting for another rotation.
                MemtableSet* first = coflush_pending_.front().first;
                const uint64_t generation = first->L0GenerationSeq();
                uint32_t expected_slot = first->L0GenerationSlot();
                const size_t limit = config_.k_l0 -
                    std::min<uint32_t>(config_.k_l0, expected_slot);
                while (!coflush_pending_.empty() &&
                       flush_batch.size() < limit) {
                    MemtableSet* set = coflush_pending_.front().first;
                    if (set == nullptr ||
                        set->L0GenerationSeq() != generation ||
                        set->L0GenerationSlot() != expected_slot)
                        break;
                    flush_batch.push_back(
                        std::move(coflush_pending_.front()));
                    coflush_pending_.pop_front();
                    ++expected_slot;
                }
            }
        }
        if (!flush_batch.empty())
            flush_backlog_cv_.notify_all();  // backlog shrank: release stop-stalled writers

        // If we got one or more sets, flush them without holding the queue.
        if (!flush_batch.empty()) {
            const size_t batch_size = flush_batch.size();
            try { FlushMemtableSets(std::move(flush_batch)); }
            catch (const IoShutdownError&) {
                NotifyShutdownIoFailure();
                return;
            }
            
            // Decrement in-flight counter and notify waiters
            {
                std::lock_guard<std::mutex> lock(flush_complete_mutex_);
                const size_t old = in_flight_flushes_.fetch_sub(
                    batch_size, std::memory_order_relaxed);
                if (old < batch_size) std::abort();
                flush_complete_cv_.notify_all();
            }
        } else if (held_for_fused_l0) {  // FUSED-L0-DISABLED: unreachable
            // Queue-nonempty is intentionally not a wake predicate here: it
            // is the state being held. Compaction or another rotation will
            // change the generation state within this short bounded wait.
            std::unique_lock<std::mutex> lk(flush_queue_mutex_);
            flush_backlog_cv_.wait_for(lk, std::chrono::milliseconds(1));
        } else {
            // No work: wait for rotation's queue-push notify, with the old 10ms
            // poll as the timeout fallback. The predicate re-checks under the
            // queue mutex, so a wakeup between the pop above and this wait is
            // never lost.
            std::unique_lock<std::mutex> lk(flush_queue_mutex_);
            flush_backlog_cv_.wait_for(lk, std::chrono::milliseconds(10), [&] {
                return !flush_queue_.empty() ||
                       ((force_flush_active_.load(std::memory_order_acquire) ||
                         batch_write_active_.load(std::memory_order_acquire) ||
                         (!coflush_pending_.empty() && coflush_pending_.front().first->L0GenerationSeq() <
                             sealed_l0_before_.load(std::memory_order_acquire)) ||
                         cache_idle_write_drain_.load(std::memory_order_acquire)) &&
                        !coflush_pending_.empty()) ||
                       shutdown_flag_.load(std::memory_order_acquire);
            });
        }
    }
}

void Database::CompactionWorkerThread() {
    IoRetryScope retry_scope(&shutdown_io_);
    // Named so perf can attribute cycles PER THREAD CLASS: every thread shares
    // the "axiom-cpp" comm otherwise, which makes "where does flush spend its
    // 1.62 cores" unanswerable without call-graph unwinding (broken through libc
    // here -- no frame pointers). With names, perf --sort comm,sym separates them.
    pthread_setname_np(pthread_self(), "axiom-cmpct");
    NameCurrentThreadStack();
    while (!shutdown_flag_.load(std::memory_order_acquire)) {
        bool worked = false;
        try {
            worked = TryCompactOneTier();
            shutdown_io_.ThrowIfFailed();
        } catch (const IoShutdownError&) {
            NotifyShutdownIoFailure();
            return;
        } catch (const CompactionStopped&) {
            return;
        }
        if (!worked) {
            // Wait for a flush publish or merge commit to change the picture;
            // the old poll interval remains as the timeout fallback (the
            // pressure publication in TryCompactOneTier must keep running even
            // if a notify is missed, so this must never wait unboundedly).
            std::unique_lock<std::mutex> lk(compaction_cv_mutex_);
            compaction_cv_.wait_for(
                lk, std::chrono::milliseconds(config_.compaction_poll_ms));
        }
    }
}

bool Database::TryCompactOneTier(int manual_tier, bool rewrite_cohort) {
    IoRetryScope retry_scope(&shutdown_io_);
    shutdown_io_.ThrowIfCompactionStopped();
    if (manual_tier < 0 && manual_compaction_active_.load(std::memory_order_acquire)) return false;
    // Candidate tiers at/above trigger, ordered by ID-range occupancy
    // (descending). A tier whose range is nearly exhausted is exactly the tier
    // BLOCKING its feeder (merges into it fail with no-free-ID), so it must
    // drain first. This ordering plus continue-on-failure is structurally
    // livelock-free: if tier t's merge fails because t+1's range is full, then
    // t+1's occupancy sorts it above t and it was already attempted this pass;
    // the deepest tier can always merge because its output tier is created on
    // demand. (The previous shallowest-first + return-on-failure scheduler
    // livelocked during the drain: tier 0 stayed at trigger, bounced off tier
    // 1's full range every pass, and tier 1 was never scanned — observed at
    // 10M scale as flush backpressure exhausting its deadline.)
    struct Cand {
        double occupancy;
        size_t tier;
        uint32_t k;
        bool fused_ready, fold, exact_carry, young_progress;
        ScanFoldPolicy::Target target;
        bool close_l0 = false, grow_resident = false, l0_growth = false;
        uint32_t first_source_tier = UINT32_MAX;
        bool same_tier = false;
        bool manual = false, rewrite = false;
        bool runway = false;   // required only by anticipated demand (RequiredMergeRunwayRuns)
    };
    const bool fold_ok = manual_tier < 0 && shutdown_io_.background_error() == 0 && IdleFoldEligible();
    std::vector<Cand> cands;
    uint32_t max_runs_pct = 0;   // published for write admission control below
    // A live deepest-fold candidate publishes the rendezvous only while
    // holding compacting_mutex_ (at the claim boundary below). Once published,
    // no worker may claim more work: one of them instead completes the depth
    // mutation as soon as the claims that predate the rendezvous have drained.
    if (geometric_deepening_pending_.load(std::memory_order_acquire)) {
        const uint64_t pending_epoch =
            tier_geometry_epoch_.load(std::memory_order_acquire);
        if (DeepenBeforeBottom(pending_epoch)) return true;
        if (tier_geometry_epoch_.load(std::memory_order_acquire) !=
            pending_epoch)
            return true;
        return false;
    }
    // Capture the epoch before the tier count. If a deepening starts after
    // this load, the claim-side check under compacting_mutex_ rejects every
    // derived tier index. Loading in the opposite order could pair an old
    // tier count with the new epoch and make a stale snapshot look current.
    uint64_t geometry_epoch =
        tier_geometry_epoch_.load(std::memory_order_acquire);
    const size_t num_tiers = bucket_id_allocator_->NumTiers();
    const auto fold_plans = fold_ok ? SnapshotScanFoldTopology(num_tiers) : std::vector<ScanFoldPlan>{};
    std::optional<IdleL0ClosePlan> close_plan;
    if (fold_ok) {
        IdleL0ClosePlan planned;
        SharedActiveSetLock lock(shutdown_io_, active_set_mutex_);
        if (PlanIdleL0CloseLocked(&planned) && planned.geometry_epoch == geometry_epoch)
            close_plan = planned;
    }
    ScanFoldPolicy policy_snapshot;
    {
        std::lock_guard<std::mutex> lock(scan_fold_mutex_);
        policy_snapshot = scan_fold_policy_;
    }
    const char* carry_env = std::getenv("AXIOM_EXACT_COHORT_CARRY");
    const char* carry_stream = std::getenv("AXIOM_ROUTE_STREAMING");
    const bool exact_carry_enabled = carry_env != nullptr && std::strcmp(carry_env, "1") == 0 &&
        carry_stream != nullptr && std::strcmp(carry_stream, "1") == 0 &&
        (geometric_front_insertion_enabled_ || config_.rolling_bottom) && trl_map_ != nullptr &&
        compaction_executor_ != nullptr && compaction_executor_->route_pipeline() != nullptr;
    const char* preterminal_env = std::getenv("AXIOM_PRETERMINAL_FOLD");
    const bool preterminal_fold_enabled =
        preterminal_env != nullptr && std::strcmp(preterminal_env, "1") == 0 &&
        carry_stream != nullptr && std::strcmp(carry_stream, "1") == 0 &&
        (geometric_front_insertion_enabled_ || config_.rolling_bottom) && trl_map_ != nullptr &&
        compaction_executor_ != nullptr && compaction_executor_->route_pipeline() != nullptr;
    for (size_t t = 0; t < num_tiers; ++t) {
        const uint32_t k = RunsPerMergeForTier(static_cast<uint32_t>(t));
        if (k == 0) continue;
        const size_t physical_runs = t == 0
            ? bucket_id_allocator_->GetPhysicalRunCountInTier(0)
            : bucket_id_allocator_->GetCompleteRunsInTier(
                  static_cast<uint32_t>(t)).size();
        const size_t runs = t == 0
            ? bucket_id_allocator_->GetLogicalRunCountInTier(0)
            : physical_runs;
        const bool fused_ready = t == 0 && FusedL0GenerationReady();
        // An optional close already paid for this resident in the topology
        // comparison. Grow it only from a complete disk generation; memory
        // fusion can still take the ordinary path without waiting for a flush.
        bool l0_growth = false;
        if (t == 0 && config_.rolling_bottom && L0GenerationReadyOnDisk() &&
            scan_optional_l0_resident_pages_.load(std::memory_order_relaxed) != 0) {
            const auto l0 = bucket_id_allocator_->GetCompleteRunsInTier(0);
            l0_growth = !l0.empty() && l0.front().generation_seq &&
                *l0.front().generation_seq != UINT64_MAX &&
                scan_optional_l0_generation_.load(std::memory_order_acquire) ==
                    *l0.front().generation_seq + 1 && CanGrowYoungResident(0, true);
        }
        // Publish run-count pressure for write backpressure BEFORE the under-trigger
        // skip: a tier below its trigger still contributes (its pct is just < 100), and
        // computing the max only over candidates would report zero pressure exactly when
        // compaction has caught up -- which is correct -- but would also miss a tier
        // sitting at 99% of trigger, and more importantly would leave the value stale
        // whenever no tier qualifies.
        //
        // Publish this tier's pressure ALREADY NORMALISED to the 100==pace / 200==stop
        // scale, computed from the tier's OWN k and id-space cap. Publishing a raw
        // percent-of-k and dividing later cannot express these two thresholds, because
        // they come from different quantities: k (mergeable, pace) and TierHardCap (id
        // space, stop). The pacing signal and the hard gate therefore measure the same
        // thing by construction -- an earlier version paced on one and gated on the
        // other, releasing writers straight into a gate that refused them.
        {
            const uint32_t cap = TierHardCap(static_cast<uint32_t>(t));
            uint32_t p;
            if (t == 0) {
                // Extra physical generations are elastic debt, not equally
                // spaced slowdown thresholds. Keep F generations (and the
                // first excess generation implied by 1/(x-F)) at full speed,
                // then request pacing at the separately published inverse
                // divisor. The last slot remains an unambiguous hard stop.
                ObserveL0LogicalRuns();
                if (runs >= cap) {
                    p = 200;
                } else if (l0_admission_divisor_milli_.load(
                               std::memory_order_relaxed) > 1000) {
                    p = 100;
                } else {
                    p = static_cast<uint32_t>(std::min<uint64_t>(
                        99, 99ull * runs /
                            std::max<uint32_t>(1, cap)));
                }
            } else if (runs >= cap) {
                // NO TIER HARD-STOPS WRITERS ANY MORE -- not even tier 0. Graded K_t
                // made cap == k, so the old pace-to-stop ramp above k collapsed and a
                // full tier 0 went straight from unthrottled to p=200: writers ran
                // 1.1-1.6M w/s and then sat in DEAD 10-second windows at t0:8/8 with
                // the device 46% utilised (graded_8w_dev.csv). A full tier 0 does not
                // actually block PUTS -- it blocks FLUSHES, which park on the id gate --
                // so puts may keep filling memtable sets while the L0 merge clears.
                // The memory bound moved with the stop: the flush-queue term of
                // WritePressurePct paces at flush_backlog_slowdown_sets queued sets
                // and STOPS at 2x that (default 4 sets = one bounded write buffer),
                // which is the correct quantity to bound -- it is the thing that grows.
                //
                // Deep tiers: full-but-UNDEMANDED is the accumulator's normal resting
                // state under demand-driven merging, so it must publish NO actionable
                // pressure. The old unconditional 199 paced every writer to the 32MB/s
                // floor whenever any deep tier rested at cap -- throttling for a state
                // that is not a problem. Pressure from a deep tier is real only when
                // TierWantsMerge(t): its upstream is full too, i.e. the chain is
                // actually backing up toward tier 0.
                p = TierWantsMerge(static_cast<uint32_t>(t)) ? 199u : 99u;
            } else {
                p = static_cast<uint32_t>(100ull * runs / k);   // below trigger: no action
            }
            if (p > max_runs_pct) max_runs_pct = p;
        }
        bool fold = false;
        // Compose the last incoming run with K-1 existing lower runs, never
        // the old full+full K+1 cohort. Downstream must already have room; a
        // rejected carry falls through to ordinary upstream admission below.
        // This moves that SAME nominal K-record cohort earlier, not a larger
        // cohort or an extra value ID. All source/destination claims and
        // immutable cohort identities are revalidated before any mutation.
        bool exact_carry = exact_carry_enabled && t >= 1 &&
            t + (config_.rolling_bottom ? 1u : 2u) < num_tiers &&
            k >= 2 && runs == k - 1u && TierHasRoomFor(static_cast<uint32_t>(t + 1)) &&
            (t == 1 ? L0GenerationReadyOnDisk() :
                bucket_id_allocator_->GetCompleteRunsInTier(static_cast<uint32_t>(t - 1)).size() ==
                    RunsPerMergeForTier(static_cast<uint32_t>(t - 1)));
        if (exact_carry && config_.rolling_bottom &&
            ((t + 2 == num_tiers && RollingPreterminalNeedsMass()) ||
             (t + 3 == num_tiers && CanGrowYoungPreterminal(static_cast<uint32_t>(t)))))
            exact_carry = false;
        if (exact_carry) {
            // Avoid metadata/file snapshot work for an already-owned chain.
            // This is only an inexpensive prefilter; the actual claim below
            // repeats all ownership checks under the same mutex.
            std::lock_guard<std::mutex> lock(compacting_mutex_);
            exact_carry = merging_tiers_.count(static_cast<uint32_t>(t - 1)) == 0 &&
                merging_tiers_.count(static_cast<uint32_t>(t)) == 0 &&
                merging_tiers_.count(static_cast<uint32_t>(t + 1)) == 0;
        }
        const bool below_trigger = (runs < k && !fused_ready);
        const bool young_progress = t >= 1 &&
            (t + 3 == num_tiers || (config_.rolling_bottom && t + 2 == num_tiers)) &&
            runs + 1 >= k && UpstreamNeedsRoom(static_cast<uint32_t>(t)) &&
            CanGrowYoungPreterminal(static_cast<uint32_t>(t));
        // DEMAND-DRIVEN, NOT FILL-DRIVEN. Being full is necessary but NOT sufficient: a
        // tier spills only when something upstream actually needs room in it.
        //
        // Fill-triggered merging empties a level the instant it fills. The output goes to
        // t+1 (created on demand), so the moment the deepest tier reaches K_t it dumps
        // everything into a brand-new tier that is then nearly empty -- and repeats. There
        // is no terminal level and nothing ever accumulates, so every level runs
        // perpetually part-full and depth grows to compensate. MEASURED at anchor=3 on 50M
        // keys: five tiers for data that fits in three, two of them EMPTY, chunk tables
        // (sized by slot count, not entries) 2.21 -> 6.02 bits/entry. It also inverts the
        // premise the graded schedule rests on: the deepest tier ends up the emptiest, so
        // the narrowest value field lands where the fewest entries are.
        //
        // Demand for space originates at the head and propagates down:
        //   tier 0     -- driven by flushes, which need a tier-0 id to make any progress,
        //                 so a full tier 0 is always under demand.
        //   tier t > 0 -- under demand only if tier t-1 is ALSO full and therefore trying
        //                 to promote into it.
        // A full tier with a non-full tier above it simply STAYS FULL, which is the point:
        // levels hold their data instead of flushing it downward on a timer, so the
        // deepest tier becomes the accumulator the capacity model assumes.
        //
        // This composes with the deepest-occupancy-first ordering below rather than
        // replacing it: when the chain is full end to end, every tier qualifies and the
        // deepest is served first, freeing space from the bottom up. The recursion
        // terminates at the stable bottom; when its ownership trigger fires, one
        // new graded destination is established before the fold proceeds.
        //
        // Demand is anticipated by the merge's own duration: a full tier whose upstream
        // will fill before its merge could finish is due now (RequiredMergeRunwayRuns).
        // Its inputs are the same K runs either way; only the stall disappears.
        const bool demanded = fused_ready || TierWantsMerge(static_cast<uint32_t>(t));
        const bool runway = !below_trigger && !demanded &&
            TierWantsMerge(static_cast<uint32_t>(t),
                           RequiredMergeRunwayRuns(static_cast<uint32_t>(t)));
        if (!young_progress && !exact_carry && (below_trigger || (!demanded && !runway))) {
            // Not a capacity candidate. All optional edges, including an
            // amortized full penultimate cohort, compete on the topology's
            // complete rewrite cost. L0 retains its separate generation-close
            // plan. Execution keeps the normal bottom/deepening protocol.
            if (!(fold_ok && t >= 1 && t + 1 < num_tiers && physical_runs != 0))
                continue;
            fold = true;
        }
        const auto [lo, hi] = bucket_id_allocator_->TierRange(static_cast<uint32_t>(t));
        const double range = static_cast<double>(hi - lo + 1);
        ScanFoldPolicy::Target target;
        bool grow_resident = false;
        if (fold) {
            // Every optional choice comes from the same topology snapshot,
            // including destination capacity and any resident rewrite. Do not
            // rank an impossible cheap job, or price only half of a real one.
            for (const auto& plan : fold_plans) {
                if (plan.source_tier != t || !policy_snapshot.CanStart(plan.target)) continue;
                cands.push_back({static_cast<double>(physical_runs) / range,
                    t, k, fused_ready, true, exact_carry, young_progress, plan.target,
                    false, plan.grow_resident, l0_growth, plan.first_source_tier, plan.same_tier});
            }
            continue;
        }
        cands.push_back({static_cast<double>(physical_runs) / range,
                         t, k, fused_ready, fold, exact_carry, young_progress,
                         target, false, grow_resident, l0_growth});
        cands.back().runway = runway;
    }
    // Closing an open L0 generation is an optional topology change, not a
    // privileged first action. Include its flush AND promotion in this same
    // comparison. Required progress always precedes every optional choice.
    if (close_plan && policy_snapshot.CanStart(close_plan->target))
        cands.push_back({0, 0, config_.k_l0, false, true, false, false,
                         close_plan->target, true});
    if (manual_tier >= 0) {
        cands.clear();
        const auto runs = bucket_id_allocator_->GetCompleteRunsInTier(static_cast<uint32_t>(manual_tier));
        if (!runs.empty()) {
            Cand manual{};
            manual.tier = static_cast<size_t>(manual_tier);
            manual.k = manual_tier == 0 ? config_.k_l0 : static_cast<uint32_t>(runs.size());
            manual.manual = true;
            manual.rewrite = rewrite_cohort;
            cands.push_back(manual);
        }
    }
    // Publish unconditionally, then wake stop-stalled writers only when pressure FELL.
    // Shares flush_backlog_cv_ with the flush-queue term deliberately: one gate, one
    // wait queue -- writers block on "the pipeline is behind", not on which stage it was.
    {
        const uint32_t prev = tier_runs_pct_.exchange(max_runs_pct, std::memory_order_relaxed);
        // Feed the same normalized pipeline pressure used for write admission
        // into the device admission controller. It decides whether additional
        // compaction concurrency is useful from measured service time; pressure
        // requests capacity but never hard-codes a workload-specific queue depth.
        pressure_pipeline_.SetPipelinePressure(
            max_runs_pct, FlushPressurePct());
        if (max_runs_pct < prev) {
            std::lock_guard<std::mutex> lk(flush_queue_mutex_);
            flush_backlog_cv_.notify_all();
        }
    }
    std::sort(cands.begin(), cands.end(),
              [&policy_snapshot](const Cand& a, const Cand& b) {
                  if (a.fold != b.fold) return !a.fold;
                  if (a.fold) {
                      if (policy_snapshot.Prefer(a.target, b.target)) return true;
                      if (policy_snapshot.Prefer(b.target, a.target)) return false;
                  }
                  if (a.young_progress != b.young_progress) return a.young_progress;
                  // Claim a ready exact-K composition before its ordinary
                  // upstream merge writes the very intermediate run we skip.
                  if (a.exact_carry != b.exact_carry) return a.exact_carry;
                  if (a.occupancy != b.occupancy) return a.occupancy > b.occupancy;
                  // Deepest-ready-first frees destination capacity before an
                  // upstream producer claims its batch. The L0 generation ring
                  // supplies headroom; prioritising L0 here would recreate the
                  // downstream blockage that the ring is meant to absorb.
                  return a.tier > b.tier;
              });

    for (const Cand& c : cands) {
        shutdown_io_.ThrowIfCompactionStopped();
        // Required capacity work and already-owned jobs still drain. A new
        // optional rewrite waits for the operator to clear the error latch.
        if (c.fold && shutdown_io_.background_error() != 0) continue;
        if (c.close_l0) {
            if (TryCloseL0GenerationIdle(*close_plan)) return true;
            continue;
        }
        uint64_t optional_l0_generation = 0;
        const size_t t = c.tier;
        const uint32_t destination_tier = static_cast<uint32_t>(t + (c.same_tier || c.rewrite ? 0u : 1u));
        if (!c.rewrite && config_.rolling_bottom && t + 1u == num_tiers) {
            // No run/route mutation before its destination exists. Appending
            // changes no existing tier index, and excludes only old-bottom
            // claims; non-adjacent merge bodies continue through publication.
            if (AppendRollingBottom(geometry_epoch)) return true;
            continue;
        }
        // Ordinarily the deepest graded tier folds into the stable bottom.
        // Once that bottom owns 3/4 of durable routes, the SAME structural
        // boundary instead inserts a new graded tier and promotes into it.
        // No data or stable-bottom route moves merely to change geometry.
        const bool combined_bottom = !c.rewrite && !c.same_tier && !config_.rolling_bottom && (t + 2 == num_tiers);

        // A merge consumes the tier's FULL capacity K_t and writes one run into t+1 --
        // standard size-tiered behaviour. Note the consequence, which is real and measured:
        // run(t+1) = K_t * run(t), so when a tier's capacity re-grades (2 -> 4 -> 8 as the
        // tree deepens) the runs it emits DOUBLE. Chronologically at tier 2:
        //   bucket-17 keys=684,553 inputs=2 | bucket-16 keys=1,369,123 inputs=4
        //   bucket-16 keys=2,739,262 inputs=8
        // A level therefore holds a mix of run sizes reflecting when each was written.
        // Claim the K oldest complete runs of this tier not already being merged.
        std::vector<std::string> input_ids;
        std::vector<uint32_t> claimed;
        // FUSED-L0-DISABLED (2026-11-03): always empty. Every branch below that tests,
        // requeues, merges (memory_inputs) or retires fused_sets is unreachable.
        std::vector<std::pair<MemtableSet*, std::string>> fused_sets;
        uint64_t fused_memory_entries = 0;
        size_t logical_claimed = 0;
        size_t source_physical_runs = 0;
        bool bottom_claimed = false;
        std::optional<uint16_t> resident_bottom_value;
        // Merge-transition bookkeeping (masks + dedup-ratio update): input
        // level(s), output level, its pre-merge count, and the output tier.
        // Marked after the claim finalizes, unmarked in unclaim (every exit
        // path), ratio recorded at commit.
        uint64_t merge_inputs_n = 0;
        int merge_out_li = -1;
        uint64_t merge_out_prev_n = 0;
        uint32_t merge_out_tier = 0;
        bool transition_marked = false;
        bool output_tier_reserved = false;
        uint32_t bottom_regeneration_keff = 0;
        bool prepare_active_incoming = false;
        uint64_t active_incoming_bound = 0;
        uint32_t active_incoming_keff = 0;
        uint64_t active_incoming_drain_hold = 0;
        uint64_t carry_bypassed_records_bound = 0;
        uint32_t source_routing_level = RoutingLevelForTier(static_cast<uint32_t>(t));
        std::vector<uint32_t> fused_upstream_tiers;
        const bool grouped = c.first_source_tier != UINT32_MAX;
        std::vector<std::vector<BucketIdAllocator::TierRun>> grouped_snapshots;
        uint32_t grouped_populated_tiers = 0;
        size_t grouped_lower_count = 0;
        bool grouped_snapshot_ready = false;
        std::vector<std::shared_ptr<const BucketMetadata>> grouped_images;
        std::optional<CompactionSourceFusion> source_fusion;
        std::optional<CompactionDestinationFold> destination_fold;
        bool oversized_bottom_fold = false;
        uint64_t destination_fold_resident_pages = 0;
        uint64_t destination_fold_incoming_pages = 0;
        uint64_t destination_fold_bottom_pages = 0;
        std::vector<BucketIdAllocator::TierRun> fold_source_snapshot;
        std::vector<BucketIdAllocator::TierRun> fold_resident_snapshot;
        std::vector<BucketIdAllocator::TierRun> fold_bottom_snapshot;
        std::vector<BucketIdAllocator::TierRun> optional_bottom_snapshot;
        std::vector<std::shared_ptr<const BucketMetadata>> fold_images;
        bool fold_snapshot_ready = false;
        const bool bottom_resident_growth = config_.rolling_bottom &&
            t + 2u == num_tiers && (c.young_progress ||
                (c.fold && c.grow_resident &&
                 CanGrowYoungResident(static_cast<uint32_t>(t), true)));
        std::vector<uint32_t> merge_source_levels;

        // Snapshot optional upstream inputs OUTSIDE compacting_mutex_. Exact
        // file sizes are metadata-only I/O, but thousands of stats must never
        // serialize foreground admission or unrelated merge claims. Revalidate
        // every immutable metadata identity and complete cohort under the claim.
        std::vector<BucketIdAllocator::TierRun> fusion_lower_runs;
        std::vector<BucketIdAllocator::TierRun> fusion_upper_runs;
        std::vector<std::shared_ptr<const BucketMetadata>> fusion_images;
        uint64_t fusion_lower_bytes = 0;
        uint64_t fusion_upper_bytes = 0;
        std::optional<uint64_t> fusion_l0_generation;
        uint32_t fusion_upstream_level = 0;
        auto snapshot_fusion_upstream = [&]() {
            auto upstream = bucket_id_allocator_->GetCompleteRunsInTier(
                static_cast<uint32_t>(t - 1));
            if (t != 1) return upstream;

            // Disk-only means the SAME final ownership boundary as normal L0
            // promotion: NotifyL0Complete follows destruction of the source
            // MemtableSet and release of its reservation. Never consult or pin
            // a queued/active set to manufacture a complete generation.
            std::vector<BucketIdAllocator::TierRun> generation_runs;
            if (upstream.empty() || !upstream.front().generation_seq)
                return generation_runs;
            const uint64_t generation = *upstream.front().generation_seq;
            // A scan-triggered close admitted this generation's own promotion,
            // not a larger otherwise-optional downstream carry. Let its normal
            // L0 owner drain and clear the marker first. Otherwise fusion both
            // bypasses the pressure/cost check and strands the pending marker.
            if (generation != UINT64_MAX &&
                scan_optional_l0_generation_.load(std::memory_order_relaxed) == generation + 1)
                return generation_runs;
            const uint32_t level = L0RoutingLevelForBucket(upstream.front().id);
            const auto layout = trl_map_->GetLevelLayout();
            const uint32_t k = config_.k_l0;
            const uint64_t first_value = static_cast<uint64_t>(level) * k;
            if (level >= layout.size() || k == 0 ||
                first_value + k - 1u > UINT16_MAX ||
                layout[level].cfg.valueMin != first_value ||
                layout[level].cfg.valueMax != first_value + k - 1u)
                return generation_runs;
            std::vector<uint8_t> slots(k, 0), values(k, 0);
            for (const auto& run : upstream) {
                const bool same_level = run.id >= first_value && run.id < first_value + k;
                if (!run.generation_seq || *run.generation_seq != generation) {
                    if (same_level) return std::vector<BucketIdAllocator::TierRun>{};
                    continue;
                }
                if (!same_level || !run.generation_slot ||
                    *run.generation_slot >= k || run.generation_span != 1 ||
                    slots[*run.generation_slot] || values[run.id - first_value])
                    return std::vector<BucketIdAllocator::TierRun>{};
                slots[*run.generation_slot] = 1;
                values[run.id - first_value] = 1;
                generation_runs.push_back(run);
            }
            if (generation_runs.size() != k)
                return std::vector<BucketIdAllocator::TierRun>{};
            // Exactly K distinct completed physical IDs cover the level's
            // ENTIRE routable interval. The allocator cannot reserve any of
            // those occupied IDs for an incomplete/newer generation, including
            // a new generation requesting this physical slot. Consequently there
            // is no unclaimed physical value (and hence no foreign routed
            // value) in the level we will freeze/reset. Other L0 generations
            // have disjoint value intervals and remain entirely unowned.
            return generation_runs;
        };
        const char* fusion_env = std::getenv("AXIOM_FUSE_UPPER_COHORTS");
        const char* streaming_env = std::getenv("AXIOM_ROUTE_STREAMING");
        bool fusion_candidate = !c.manual && !c.young_progress && (c.exact_carry || (fusion_env != nullptr &&
            std::strcmp(fusion_env, "1") == 0)) && streaming_env != nullptr &&
            std::strcmp(streaming_env, "1") == 0 &&
            (geometric_front_insertion_enabled_ || config_.rolling_bottom) && trl_map_ != nullptr &&
            compaction_executor_ != nullptr && compaction_executor_->route_pipeline() != nullptr &&
            t >= 1 && t + (config_.rolling_bottom ? 1u : 2u) < num_tiers && !c.fold && !c.fused_ready &&
            TierHasRoomFor(static_cast<uint32_t>(t + 1));
        if (fusion_candidate) {
            fusion_lower_runs = bucket_id_allocator_->GetCompleteRunsInTier(
                static_cast<uint32_t>(t));
            fusion_upper_runs = snapshot_fusion_upstream();
            const uint32_t upstream_k = RunsPerMergeForTier(static_cast<uint32_t>(t - 1));
            fusion_candidate = fusion_lower_runs.size() == c.k - static_cast<uint32_t>(c.exact_carry) && upstream_k != 0 &&
                               fusion_upper_runs.size() == upstream_k;
            if (fusion_candidate) {
                if (t == 1) {
                    fusion_l0_generation = fusion_upper_runs.front().generation_seq;
                    fusion_upstream_level = L0RoutingLevelForBucket(fusion_upper_runs.front().id);
                } else {
                    fusion_upstream_level = RoutingLevelForTier(static_cast<uint32_t>(t - 1));
                }
            }
            if (fusion_candidate) {
                std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
                for (const auto* cohort : {&fusion_lower_runs, &fusion_upper_runs}) {
                    for (const auto& run : *cohort) {
                        const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
                        if (found == bucket_metadata_.end() || found->second == nullptr ||
                            found->second->sstable_ids.empty() ||
                            found->second->leading_partial ||
                            !found->second->published_key_ranges.empty()) {
                            fusion_candidate = false;
                            break;
                        }
                        fusion_images.push_back(found->second);
                    }
                    if (!fusion_candidate) break;
                }
            }
            if (fusion_candidate) {
                for (size_t i = 0; i < fusion_images.size(); ++i) {
                    const auto& meta = *fusion_images[i];
                    uint64_t& bytes = i < fusion_lower_runs.size()
                        ? fusion_lower_bytes : fusion_upper_bytes;
                    for (uint64_t sid : meta.sstable_ids) {
                        std::error_code size_error;
                        const uint64_t size = axiom::storage::fs::file_size(
                            SstablePath(config_.data_directory, meta.bucket_id, sid, meta.file_number),
                            size_error);
                        if (size_error || size == 0 || size > (64ULL << 20) ||
                            size % 4096 != 0 || size > UINT64_MAX - bytes) {
                            fusion_candidate = false;
                            break;
                        }
                        bytes += size;
                    }
                    if (!fusion_candidate) break;
                }
                // Full+full adds an extra nominal run and must bound its
                // size. Exact-K replaces the missing final run instead: the
                // ordinary next merge would contain this same cohort even
                // when regrading gives it a larger physical size. Reader and
                // route workspace caps remain independently enforced below.
                fusion_candidate = fusion_candidate && (c.exact_carry || UpperCompactionFusionFits(
                    fusion_upper_bytes, fusion_lower_bytes, c.k));
            }
        }
        if (c.exact_carry)
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[tiering] exact-carry-opportunity source-tier=" << t
                          << " lower-runs=" << fusion_lower_runs.size()
                          << " upper-runs=" << fusion_upper_runs.size()
                          << " upper-max-seq=" << (fusion_upper_runs.empty() ? 0 : fusion_upper_runs.back().max_seq)
                          << '\n';
            });
        if (c.exact_carry && !fusion_candidate) {
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[tiering] exact-carry-declined source-tier=" << t
                          << " reason=snapshot-or-byte-bound lower-runs=" << fusion_lower_runs.size()
                          << " upper-runs=" << fusion_upper_runs.size()
                          << " lower-bytes=" << fusion_lower_bytes << " upper-bytes=" << fusion_upper_bytes << '\n';
            });
            continue;
        }
        if (grouped && preterminal_fold_enabled && c.fold && !c.exact_carry &&
            !combined_bottom && c.first_source_tier >= 1 && c.first_source_tier < t &&
            t + 2u < num_tiers) {
            fold_source_snapshot = bucket_id_allocator_->GetCompleteRunsInTier(
                static_cast<uint32_t>(t));
            grouped_lower_count = fold_source_snapshot.size();
            grouped_snapshots.resize(t - c.first_source_tier);
            grouped_populated_tiers = !fold_source_snapshot.empty();
            for (uint32_t tier = c.first_source_tier; tier < t; ++tier) {
                auto& cohort = grouped_snapshots[tier - c.first_source_tier];
                cohort = bucket_id_allocator_->GetCompleteRunsInTier(tier);
                if (!cohort.empty()) ++grouped_populated_tiers;
                fold_source_snapshot.insert(fold_source_snapshot.end(), cohort.begin(), cohort.end());
            }
            grouped_snapshot_ready = grouped_lower_count != 0 && grouped_populated_tiers >= 2;
            if (grouped_snapshot_ready) {
                std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
                for (const auto& run : fold_source_snapshot) {
                    const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
                    if (found == bucket_metadata_.end() || !found->second ||
                        found->second->sstable_ids.empty() || found->second->leading_partial ||
                        !found->second->published_key_ranges.empty() || found->second->data_pages() == 0) {
                        grouped_snapshot_ready = false;
                        break;
                    }
                    grouped_images.push_back(found->second);
                }
            }
        }
        if (preterminal_fold_enabled && ((c.fold && c.grow_resident) || c.young_progress || c.l0_growth) &&
            !c.exact_carry && !combined_bottom &&
            (t + 2u < num_tiers || bottom_resident_growth) &&
            (config_.rolling_bottom || (t + 3u == num_tiers &&
             TierAddressableWindow(static_cast<uint32_t>(t + 1)) == 2))) {
            if (!grouped)
                fold_source_snapshot = bucket_id_allocator_->GetCompleteRunsInTier(
                    static_cast<uint32_t>(t));
            if (t == 0 && !fold_source_snapshot.empty()) {
                const auto generation = fold_source_snapshot.front().generation_seq;
                fold_source_snapshot.erase(std::remove_if(fold_source_snapshot.begin(),
                    fold_source_snapshot.end(), [&](const auto& run) {
                        return run.generation_seq != generation;
                    }), fold_source_snapshot.end());
            }
            fold_resident_snapshot = bucket_id_allocator_->GetCompleteRunsInTier(
                static_cast<uint32_t>(t + 1));
            if (!bottom_resident_growth)
                fold_bottom_snapshot = bucket_id_allocator_->GetCompleteRunsInTier(
                    static_cast<uint32_t>(t + 2));
            const uint32_t destination_fanout = TierAddressableWindow(static_cast<uint32_t>(t + 1));
            fold_snapshot_ready = !fold_source_snapshot.empty() && !fold_resident_snapshot.empty() &&
                fold_resident_snapshot.size() <= destination_fanout &&
                (bottom_resident_growth || !fold_bottom_snapshot.empty()) &&
                (config_.rolling_bottom || fold_bottom_snapshot.size() == 1);
            if (fold_snapshot_ready) {
                std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
                for (const auto* cohort : {&fold_source_snapshot, &fold_resident_snapshot,
                                          &fold_bottom_snapshot}) {
                    for (const auto& run : *cohort) {
                        const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
                        if (found == bucket_metadata_.end() || found->second == nullptr ||
                            found->second->sstable_ids.empty() || found->second->leading_partial ||
                            !found->second->published_key_ranges.empty()) {
                            fold_snapshot_ready = false;
                            break;
                        }
                        fold_images.push_back(found->second);
                    }
                    if (!fold_snapshot_ready) break;
                }
            }
            if (fold_snapshot_ready) {
                // num_pages() is a virtual address extent: short partition
                // SSTs leave 16K-page ordinal holes. It is not an I/O size.
                // Use the cached union of readable payload extents, excluding
                // ordinal holes, then revalidate immutable identities below.
                uint64_t resident_cohort_pages = 0;
                for (size_t i = 0; i < fold_images.size(); ++i) {
                    const size_t resident_end = fold_source_snapshot.size() + fold_resident_snapshot.size();
                    const uint64_t count = fold_images[i]->data_pages();
                    if (count == 0) { fold_snapshot_ready = false; break; }
                    if (i >= fold_source_snapshot.size() && i < resident_end) {
                        if (count > UINT64_MAX - resident_cohort_pages) { fold_snapshot_ready = false; break; }
                        resident_cohort_pages += count;
                        if (bottom_resident_growth && i + 1 < resident_end)
                            destination_fold_bottom_pages = std::max(destination_fold_bottom_pages, count);
                    }
                    // Only the youngest resident participates. The older
                    // sibling remains in the snapshot for claim revalidation.
                    if (i >= fold_source_snapshot.size() && i + 1 < resident_end) continue;
                    uint64_t& pages = i < fold_source_snapshot.size()
                        ? destination_fold_incoming_pages
                        : (i < resident_end
                            ? destination_fold_resident_pages : destination_fold_bottom_pages);
                    if (config_.rolling_bottom && i >= resident_end) pages = std::max(pages, count);
                    else if (count > UINT64_MAX - pages) fold_snapshot_ready = false;
                    else pages += count;
                    if (!fold_snapshot_ready) break;
                }
                const bool pressure_growth = c.fold && c.grow_resident &&
                    c.target.requires_pressure_funding && config_.rolling_bottom &&
                    fold_resident_snapshot.size() < destination_fanout &&
                    policy_snapshot.CanStart(c.target);
                fold_snapshot_ready = fold_snapshot_ready && (pressure_growth || (grouped
                    ? config_.rolling_bottom && fold_resident_snapshot.size() < destination_fanout &&
                      RollingGroupedGrowthAmortized(destination_fold_incoming_pages,
                          destination_fold_resident_pages, destination_fanout, grouped_populated_tiers)
                    : config_.rolling_bottom && !c.fold && c.young_progress &&
                      fold_resident_snapshot.size() < destination_fanout
                    ? ShouldGrowResidentByIncomingSize(destination_fold_incoming_pages,
                          static_cast<uint32_t>(fold_source_snapshot.size()),
                          RunsPerMergeForTier(static_cast<uint32_t>(t)),
                          destination_fold_resident_pages)
                    : bottom_resident_growth
                    ? ShouldGrowRollingBottomSibling(destination_fold_bottom_pages,
                          destination_fold_resident_pages, fold_resident_snapshot.size(),
                          destination_fanout) &&
                      (!c.fold || RollingGrowthScanBatchReady(destination_fold_incoming_pages,
                          destination_fold_resident_pages, destination_fanout,
                          static_cast<uint32_t>(fold_source_snapshot.size()),
                          RunsPerMergeForTier(static_cast<uint32_t>(t))))
                    : config_.rolling_bottom
                    ? ShouldGrowRollingPreterminal(destination_fold_bottom_pages,
                          resident_cohort_pages, destination_fold_resident_pages,
                          fold_resident_snapshot.size(), destination_fanout) &&
                      (!c.fold || RollingGrowthScanBatchReady(destination_fold_incoming_pages,
                          destination_fold_resident_pages, destination_fanout,
                          static_cast<uint32_t>(fold_source_snapshot.size()),
                          RunsPerMergeForTier(static_cast<uint32_t>(t))))
                    : !c.fold && c.young_progress
                    ? ShouldGrowPreterminalForProgress(destination_fold_bottom_pages,
                          destination_fold_incoming_pages, resident_cohort_pages,
                          destination_fold_resident_pages, destination_fanout)
                    : ShouldFoldPreterminalResident(destination_fold_bottom_pages,
                          destination_fold_incoming_pages, destination_fold_resident_pages, 2)));
                if (c.l0_growth)
                    fold_snapshot_ready = fold_snapshot_ready && destination_fold_resident_pages <=
                        scan_optional_l0_resident_pages_.load(std::memory_order_relaxed);
            }
        }
        auto requeue_fused_sets = [&]() {
            if (fused_sets.empty()) return;
            const size_t count = fused_sets.size();
            {
                std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
                for (const auto& item : fused_sets) {
                    flushing_sets_.erase(
                        std::remove(flushing_sets_.begin(), flushing_sets_.end(),
                                    item.first),
                        flushing_sets_.end());
                }
                for (auto it = fused_sets.rbegin(); it != fused_sets.rend(); ++it)
                    flush_queue_.push_front(std::move(*it));
                flush_queue_len_.store(flush_queue_.size(),
                                       std::memory_order_relaxed);
            }
            const size_t old = in_flight_flushes_.fetch_sub(
                count, std::memory_order_relaxed);
            if (old < count) std::abort();
            fused_sets.clear();
            flush_backlog_cv_.notify_all();
            flush_complete_cv_.notify_all();
        };
        shutdown_io_.NotifyForTesting("compaction-before-claim");
        {
            std::lock_guard<std::mutex> lock(compacting_mutex_);
            // Candidate construction can overlap another owner's terminal
            // failure. That owner publishes its error before releasing its
            // claim; recheck under the same mutex before claiming its inputs.
            // Recoverable failed-step retries still retain their own claims.
            shutdown_io_.ThrowIfCompactionStopped();
            if (!c.manual && manual_compaction_active_.load(std::memory_order_acquire)) return false;
            // Candidate construction runs without the claim lock. A worker
            // that observed the old shape while another worker deepened must
            // discard every derived tier index before reserving anything.
            if (tier_geometry_epoch_.load(std::memory_order_acquire) !=
                geometry_epoch)
                return true;
            // A structural transition owns the scheduler until every earlier
            // claim drains. This check is under the same mutex that publishes
            // claims, so once pending is visible no fresh merge can keep the
            // in-flight count artificially nonzero.
            if (geometric_deepening_pending_.load(std::memory_order_acquire))
                return false;
            // ONE MERGE PER SOURCE TIER (see merging_tiers_). With this held, tier t is
            // the sole producer into t+1 and has at most one unregistered output, so the
            // destination check below is exact.
            const bool source_busy =
                merging_tiers_.count(static_cast<uint32_t>(t)) != 0;
            const bool destination_busy = !c.rewrite && !combined_bottom &&
                merging_tiers_.count(destination_tier) != 0;
            if (source_busy || destination_busy)
                continue;
            // Eligibility was sampled without the claim lock. Another merge
            // can finish without changing the depth epoch, so recheck mass
            // here too. Otherwise a stale optional/carry candidate can slip a
            // newly tiny cohort past the scheduler's size guard.
            if (!c.same_tier && config_.rolling_bottom && t + 2 == num_tiers &&
                RollingPreterminalNeedsMass() && (c.fold || c.exact_carry) &&
                !(bottom_resident_growth && fold_snapshot_ready))
                continue;
            if (!c.manual && config_.rolling_bottom &&
                (t + 3 == num_tiers || t + 2 == num_tiers) &&
                !c.fold && !c.young_progress && CanGrowYoungPreterminal(static_cast<uint32_t>(t)))
                continue;
            // INVARIANT: the output lands in t+1, so t+1 must have room for one more
            // PHYSICAL run. Checked under compacting_mutex_, the same lock the claim
            // takes, so "there is room" and "I am taking it" cannot be separated.
            if (!c.rewrite && !combined_bottom && destination_tier < num_tiers &&
                !TierHasRoomFor(destination_tier) &&
                !(fold_snapshot_ready && fold_resident_snapshot.size() ==
                    TierAddressableWindow(static_cast<uint32_t>(t + 1))))
                continue;
            auto runs = bucket_id_allocator_->GetCompleteRunsInTier(
                static_cast<uint32_t>(t));
            if (runs.empty() ||
                (t != 0 && runs.size() < c.k - static_cast<uint32_t>(c.exact_carry) &&
                 !c.fused_ready && !c.fold && !c.young_progress))
                continue;
            if (t == 0 && runs.front().generation_seq) {
                const uint64_t generation = *runs.front().generation_seq;
                if (generation != UINT64_MAX &&
                    scan_optional_l0_generation_.load(std::memory_order_relaxed) == generation + 1) {
                    optional_l0_generation = generation + 1;
                }
                std::vector<uint8_t> present(c.k, 0);
                for (const auto& r : runs) {
                    if (!r.generation_seq || *r.generation_seq != generation) break;
                    if (compacting_ids_.count(r.id)) continue;
                    claimed.push_back(r.id);
                    const uint32_t span = std::max<uint32_t>(
                        1, r.generation_span);
                    if (r.generation_slot.has_value()) {
                        const uint32_t first = *r.generation_slot;
                        if (first < present.size()) {
                            const uint32_t bounded_span = std::min<uint32_t>(
                                span,
                                static_cast<uint32_t>(present.size()) - first);
                            const uint32_t last = first + bounded_span;
                            for (uint32_t slot = first; slot < last; ++slot)
                                present[slot] = 1;
                        }
                    }
                }
                logical_claimed = static_cast<size_t>(std::count(
                    present.begin(), present.end(), uint8_t{1}));
                source_routing_level = L0RoutingLevelForBucket(runs.front().id);
                // FUSED-L0-DISABLED (2026-11-03): queued sets are never claimed into a merge.
#if 0  // FUSED-L0-DISABLED
                if (logical_claimed < c.k && c.fused_ready) {
                    std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
                    std::vector<size_t> selected;
                    for (size_t i = 0; i < flush_queue_.size(); ++i) {
                        MemtableSet* set = flush_queue_[i].first;
                        if (set == nullptr ||
                            set->L0GenerationSeq() != generation ||
                            set->L0GenerationSlot() >= present.size() ||
                            present[set->L0GenerationSlot()])
                            continue;
                        present[set->L0GenerationSlot()] = 1;
                        selected.push_back(i);
                    }
                    const bool complete = !present.empty() &&
                        std::all_of(present.begin(), present.end(),
                                    [](uint8_t v) { return v != 0; });
                    if (complete) {
                        // Erase back-to-front so deque positions stay valid,
                        // then restore logical slot order for recency.
                        for (auto it = selected.rbegin(); it != selected.rend(); ++it) {
                            fused_sets.push_back(std::move(flush_queue_[*it]));
                            flush_queue_.erase(
                                flush_queue_.begin() + static_cast<ptrdiff_t>(*it));
                        }
                        std::sort(fused_sets.begin(), fused_sets.end(),
                                  [](const auto& a, const auto& b) {
                                      return a.first->L0GenerationSlot() <
                                             b.first->L0GenerationSlot();
                                  });
                        for (const auto& item : fused_sets) {
                            flushing_sets_.push_back(item.first);
                            for (Memtable* mt : item.first->GetMemtables())
                                fused_memory_entries += mt->GetEntryCount();
                        }
                        flush_queue_len_.store(flush_queue_.size(),
                                               std::memory_order_relaxed);
                        in_flight_flushes_.fetch_add(
                            fused_sets.size(), std::memory_order_relaxed);
                    }
                }
#endif  // FUSED-L0-DISABLED
            } else {
                for (const auto& r : runs) {
                    if (compacting_ids_.count(r.id)) continue;
                    claimed.push_back(r.id);
                    if (claimed.size() == c.k - static_cast<uint32_t>(c.exact_carry)) break;
                }
                logical_claimed = claimed.size();
            }
            if (c.same_tier && (!config_.rolling_bottom || !c.fold || c.grow_resident || grouped ||
                t == 0 || t + 1 >= num_tiers || !fused_sets.empty() || c.exact_carry ||
                claimed.size() != runs.size() || runs.size() < 2 ||
                runs.size() >= TierAddressableWindow(static_cast<uint32_t>(t)) ||
                bucket_id_allocator_->GetPhysicalRunCountInTier(static_cast<uint32_t>(t)) != runs.size()))
                continue;
            // A grouped scan job owns every intervening disk tier, including
            // empty ones. Validate the complete cohorts before changing any
            // scheduler ownership, route state or output IDs. L0 is excluded.
            if (grouped) {
                if (!grouped_snapshot_ready || (c.grow_resident && !fold_snapshot_ready) ||
                    c.first_source_tier < 1 || c.first_source_tier >= t || !c.fold ||
                    !fused_sets.empty() || claimed.size() != runs.size() ||
                    bucket_id_allocator_->GetPhysicalRunCountInTier(static_cast<uint32_t>(t)) != runs.size() ||
                    runs.size() != grouped_lower_count ||
                    !std::equal(runs.begin(), runs.end(), fold_source_snapshot.begin(),
                        [](const auto& a, const auto& b) {
                            return a.id == b.id && a.route_value == b.route_value &&
                                a.min_seq == b.min_seq && a.max_seq == b.max_seq;
                        }))
                    continue;
                bool valid = true;
                {
                    std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
                    for (const auto& image : grouped_images) {
                        const auto found = bucket_metadata_.find(
                            static_cast<uint16_t>(image->bucket_number));
                        valid = valid && found != bucket_metadata_.end() && found->second == image;
                    }
                }
                CompactionCohortOrder older;
                for (const auto& run : runs) older.Observe(run.min_seq, run.max_seq);
                if (!c.grow_resident) {
                    const auto destination = bucket_id_allocator_->GetCompleteRunsInTier(destination_tier);
                    valid = valid && TierHasRoomFor(destination_tier) &&
                        bucket_id_allocator_->GetPhysicalRunCountInTier(destination_tier) == destination.size();
                    CompactionCohortOrder resident_order;
                    for (const auto& run : destination)
                        resident_order.Observe(run.min_seq, run.max_seq);
                    valid = valid && (destination.empty() || resident_order.StrictlyBefore(older));
                }
                std::vector<uint32_t> extra_levels;
                for (uint32_t tier = static_cast<uint32_t>(t); tier-- > c.first_source_tier;) {
                    const auto cohort = bucket_id_allocator_->GetCompleteRunsInTier(tier);
                    const auto& before = grouped_snapshots[tier - c.first_source_tier];
                    if (merging_tiers_.count(tier) ||
                        bucket_id_allocator_->GetPhysicalRunCountInTier(tier) != cohort.size() ||
                        cohort.size() != before.size() || !std::equal(cohort.begin(), cohort.end(), before.begin(),
                            [](const auto& a, const auto& b) {
                                return a.id == b.id && a.route_value == b.route_value &&
                                    a.min_seq == b.min_seq && a.max_seq == b.max_seq;
                            })) { valid = false; break; }
                    CompactionCohortOrder newer;
                    for (const auto& run : cohort) {
                        valid = valid && compacting_ids_.count(run.id) == 0;
                        newer.Observe(run.min_seq, run.max_seq);
                    }
                    if (!cohort.empty()) {
                        valid = valid && older.StrictlyBefore(newer);
                        older = newer;
                        extra_levels.push_back(RoutingLevelForTier(tier));
                    }
                }
                if (!valid || extra_levels.empty()) continue;
                // Keep the ordinary lower merge's cursor allowance, including
                // at most the one intermediate input this grouping bypasses.
                const size_t ordinary_inputs = std::min<size_t>(c.k, runs.size() + 1);
                if (UpperCompactionFusionReadChunkBytes(ordinary_inputs,
                        fold_source_snapshot.size() + static_cast<size_t>(c.grow_resident),
                        SortedRunReader::ResidentBufferBytes(false)) == 0)
                    continue;
                source_fusion = CompactionSourceFusion{extra_levels.front(), ordinary_inputs,
                    runs.size(), {extra_levels.begin() + 1, extra_levels.end()}, true};
                for (uint32_t tier = c.first_source_tier; tier < t; ++tier) {
                    fused_upstream_tiers.push_back(tier); // reservations published below, only after all checks
                    for (const auto& run : grouped_snapshots[tier - c.first_source_tier])
                        claimed.push_back(run.id);
                }
                logical_claimed = claimed.size();
            }
            if (logical_claimed + fused_sets.size() != c.k - static_cast<uint32_t>(c.exact_carry) &&
                !(c.fold && ScanFoldHasEnoughInputs(logical_claimed,
                    c.grow_resident, config_.fold_min_runs)) &&
                !(c.young_progress && logical_claimed + 1 >= c.k) &&
                !(c.manual && logical_claimed != 0)) {
                claimed.clear();
                continue;
            }
            // Absorb arrivals into an undersized young resident at any edge.
            // Fresh output uses an existing free logical slot; full windows
            // require physical generation headroom without new route bits.
            std::vector<BucketIdAllocator::TierRun> fold_claim_runs;
            if (fold_snapshot_ready) fold_claim_runs = runs;
            if (grouped && fold_snapshot_ready)
                for (const auto& cohort : grouped_snapshots)
                    fold_claim_runs.insert(fold_claim_runs.end(), cohort.begin(), cohort.end());
            if (t == 0 && !fold_claim_runs.empty()) {
                const auto generation = fold_claim_runs.front().generation_seq;
                fold_claim_runs.erase(std::remove_if(fold_claim_runs.begin(), fold_claim_runs.end(),
                    [&](const auto& run) { return run.generation_seq != generation; }),
                    fold_claim_runs.end());
            }
            if (fold_snapshot_ready && (c.fold || c.young_progress || c.l0_growth) && !c.exact_carry &&
                !combined_bottom && (t + 2u < num_tiers || bottom_resident_growth) &&
                claimed.size() == fold_claim_runs.size() && fused_sets.empty() &&
                (config_.rolling_bottom || (t + 3u == num_tiers &&
                 TierAddressableWindow(static_cast<uint32_t>(t + 1)) == 2))) {
                const auto resident = bucket_id_allocator_->GetCompleteRunsInTier(
                    static_cast<uint32_t>(t + 1));
                const auto bottom = bottom_resident_growth ? std::vector<BucketIdAllocator::TierRun>{}
                    : bucket_id_allocator_->GetCompleteRunsInTier(static_cast<uint32_t>(t + 2));
                const uint32_t fanout = TierAddressableWindow(static_cast<uint32_t>(t + 1));
                const auto destination_range = bucket_id_allocator_->TierRange(static_cast<uint32_t>(t + 1));
                bool eligible = !resident.empty() && resident.size() <= fanout &&
                    (bottom_resident_growth || !bottom.empty()) &&
                    (!grouped || resident.size() < fanout) &&
                    (config_.rolling_bottom || bottom.size() == 1) &&
                    (resident.size() < fanout ||
                     fanout < destination_range.second - destination_range.first + 1u) &&
                    bucket_id_allocator_->GetPhysicalRunCountInTier(
                        static_cast<uint32_t>(t + 1)) == resident.size() &&
                    (bottom_resident_growth || bucket_id_allocator_->GetPhysicalRunCountInTier(
                        static_cast<uint32_t>(t + 2)) == bottom.size()) &&
                    (t == 0 ? L0GenerationReadyOnDisk() && logical_claimed == c.k :
                     bucket_id_allocator_->GetPhysicalRunCountInTier(
                        static_cast<uint32_t>(t)) == runs.size());
                auto same_cohort = [](const auto& before, const auto& now) {
                    return before.size() == now.size() && std::equal(
                        before.begin(), before.end(), now.begin(), [](const auto& a, const auto& b) {
                            return a.id == b.id && a.min_seq == b.min_seq && a.max_seq == b.max_seq;
                        });
                };
                eligible = eligible && same_cohort(fold_source_snapshot, fold_claim_runs) &&
                    same_cohort(fold_resident_snapshot, resident) &&
                    same_cohort(fold_bottom_snapshot, bottom);
                if (c.l0_growth)
                    eligible = eligible && optional_l0_generation != 0 &&
                        destination_fold_resident_pages <=
                            scan_optional_l0_resident_pages_.load(std::memory_order_relaxed);
                if (eligible) {
                    eligible = compacting_ids_.count(resident.back().id) == 0;
                    CompactionCohortOrder resident_order, incoming_order;
                    resident_order.Observe(resident.back().min_seq,
                                           resident.back().max_seq);
                    for (const auto& run : fold_claim_runs)
                        incoming_order.Observe(run.min_seq, run.max_seq);
                    eligible = eligible && resident_order.StrictlyBefore(incoming_order);
                    std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
                    for (const auto& image : fold_images) {
                        const auto found = bucket_metadata_.find(
                            static_cast<uint16_t>(image->bucket_number));
                        eligible = eligible && found != bucket_metadata_.end() &&
                            found->second == image;
                    }
                }
                if (eligible) {
                    destination_fold = CompactionDestinationFold{
                        static_cast<uint16_t>(resident.back().id), claimed.size(),
                        resident.size() == fanout
                            ? std::optional<uint16_t>(static_cast<uint16_t>(resident.back().route_value))
                            : std::nullopt};
                    claimed.push_back(resident.back().id);
                }
            }
            // A required growth candidate must not silently turn into a
            // plain promotion after a stale snapshot. Re-snapshot, releasing
            // no data and reserving no IDs, instead of consuming the last slot.
            if (c.young_progress && !destination_fold) continue;
            if (c.fold && c.grow_resident && !bottom_resident_growth && config_.rolling_bottom &&
                t + 2u == num_tiers) {
                if (grouped || c.same_tier || c.exact_carry || combined_bottom ||
                    destination_fold || !fused_sets.empty() ||
                    claimed.size() != runs.size() ||
                    bucket_id_allocator_->GetPhysicalRunCountInTier(
                        static_cast<uint32_t>(t)) != runs.size())
                    continue;
                const auto selected = SelectOversizedRollingResident(
                    static_cast<uint32_t>(t), claimed);
                if (!selected || UpperCompactionFusionReadChunkBytes(
                        claimed.size(), claimed.size() + 1u,
                        SortedRunReader::ResidentBufferBytes(false)) == 0)
                    continue;
                destination_fold = CompactionDestinationFold{
                    selected->resident, claimed.size(), std::nullopt};
                destination_fold_resident_pages = selected->resident_pages;
                destination_fold_incoming_pages = selected->incoming_pages;
                claimed.push_back(selected->resident);
                oversized_bottom_fold = true;
            }
            // A full destination is legal only for the validated selected-
            // value replacement. A stale/failed preflight cannot fall through
            // to ordinary allocation and manufacture a third logical value.
            if (!c.rewrite && !combined_bottom && !TierHasRoomFor(destination_tier) &&
                !(destination_fold && destination_fold->stable_route_value)) {
                claimed.clear();
                continue;
            }
            if (c.fold) {
                // Recheck under the claim lock: no simultaneous optional jobs,
                // and no stale demand snapshot may reserve sources or geometry.
                if (!IdleFoldEligible()) continue;
                if (combined_bottom) {
                    optional_bottom_snapshot = bucket_id_allocator_->GetCompleteRunsInTier(
                        static_cast<uint32_t>(num_tiers - 1));
                    if (c.k != 2 || runs.size() != 2 || claimed.size() != 2 ||
                        bucket_id_allocator_->GetPhysicalRunCountInTier(static_cast<uint32_t>(t)) != 2 ||
                        optional_bottom_snapshot.size() != 1 ||
                        bucket_id_allocator_->GetPhysicalRunCountInTier(
                            static_cast<uint32_t>(num_tiers - 1)) != 1 ||
                        merging_tiers_.count(static_cast<uint32_t>(num_tiers - 1)) != 0 ||
                        compacting_ids_.count(optional_bottom_snapshot.front().id) != 0) continue;
                    CompactionCohortOrder resident_order, incoming_order;
                    resident_order.Observe(optional_bottom_snapshot.front().min_seq,
                                           optional_bottom_snapshot.front().max_seq);
                    for (const auto& run : runs) incoming_order.Observe(run.min_seq, run.max_seq);
                    if (!resident_order.StrictlyBefore(incoming_order)) continue;
                }
                uint64_t input_pages = 0;
                uint64_t bottom_pages = 0;
                uint64_t largest_input_pages = 0;
                bool complete_images = true;
                {
                    std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
                    const size_t priced_inputs = claimed.size() + optional_bottom_snapshot.size();
                    for (size_t index = 0; index < priced_inputs; ++index) {
                        const uint32_t id = index < claimed.size() ? claimed[index]
                            : optional_bottom_snapshot[index - claimed.size()].id;
                        const auto found = bucket_metadata_.find(static_cast<uint16_t>(id));
                        if (found == bucket_metadata_.end() || !found->second ||
                            found->second->leading_partial ||
                            !found->second->published_key_ranges.empty() ||
                            found->second->data_pages() == 0 ||
                            found->second->data_pages() > UINT64_MAX / 2 - input_pages) {
                            complete_images = false;
                            break;
                        }
                        input_pages += found->second->data_pages();
                        // The bottom resident is not a source sibling. Price
                        // it in total work, but never let its mass stand in
                        // for the incoming cohort's independently grown runs.
                        if (index < claimed.size())
                            largest_input_pages = std::max(largest_input_pages, found->second->data_pages());
                        if (index >= claimed.size()) bottom_pages += found->second->data_pages();
                    }
                }
                if (!complete_images) continue;
                if (c.same_tier && !ScanSiblingBatchAmortized(input_pages, largest_input_pages,
                        TierAddressableWindow(static_cast<uint32_t>(t)))) continue;
                if (combined_bottom && !ScanBottomFoldAmortized(bottom_pages, input_pages - bottom_pages,
                        largest_input_pages, TierAddressableWindow(static_cast<uint32_t>(t))))
                    continue;
                const uint64_t estimated_work_pages = 2 * input_pages; // read + output upper bound
                const uint32_t removed_runs = static_cast<uint32_t>(
                    claimed.size() + optional_bottom_snapshot.size() - 1);
                const ScanFoldPolicy::Target actual{estimated_work_pages, removed_runs,
                    c.same_tier ? input_pages - largest_input_pages :
                        destination_fold ? destination_fold_incoming_pages :
                        combined_bottom && config_.optional_compaction_mode == OptionalCompactionMode::kPaced
                            ? input_pages - bottom_pages : 0,
                    c.target.requires_pressure_funding};
                // A changed cohort or resident cannot inherit another job's
                // rank. Nothing is owned yet: resnapshot the whole topology on
                // the next scheduler pass instead of claiming a stale choice.
                if (actual.work_pages != c.target.work_pages ||
                    actual.removed_runs != c.target.removed_runs ||
                    actual.incoming_pages != c.target.incoming_pages ||
                    destination_fold.has_value() != c.grow_resident) return false;
                {
                    std::lock_guard<std::mutex> policy_lock(scan_fold_mutex_);
                    if (!scan_fold_policy_.CanStart(actual)) continue;
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << "[scan-fold-policy] source-tier=" << t
                                  << " first-source-tier=" << (grouped ? c.first_source_tier : t)
                                  << " estimated-work-pages=" << estimated_work_pages
                                  << " removed-runs=" << removed_runs
                                  << " bottom-fold=" << combined_bottom
                                  << " same-tier=" << c.same_tier
                                  << " scan-rate=" << scan_fold_policy_.ScanRate()
                                  << " get-rate=" << scan_fold_policy_.GetRate()
                                  << " scan-read-bytes-per-sec=" << scan_fold_policy_.ScanReadBytesPerSecond()
                                  << " avoidable-scan-bytes-per-sec=" << scan_fold_policy_.AvoidableScanBytesPerSecond()
                                  << " point-read-bytes-per-sec=" << scan_fold_policy_.PointPressure()
                                  << " write-ops-per-sec=" << scan_fold_policy_.WriteRate()
                                  << " write-bytes-per-sec=" << scan_fold_policy_.WriteBytesPerSecond()
                                  << " repeated-rewrite-bytes-per-sec=" << scan_fold_policy_.RepeatedRewriteBytesPerSecond(actual)
                                  << " pressure-funded=" << actual.requires_pressure_funding
                                  << " funded-relief-bytes-per-sec=" << scan_fold_policy_.FundedReliefBytesPerSecond(actual)
                                  << " foreground-scan-byte-share=" << scan_fold_policy_.ScanPressureShare()
                                  << " relief-per-work-page=" << scan_fold_policy_.ReliefPerWorkPage(actual)
                                  << " topology-targets=" << fold_plans.size() + close_plan.has_value() << '\n';
                    });
                }
                stat_idle_folds_.fetch_add(1, std::memory_order_relaxed);
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << "[tiering] idle-fold tier=" << t << " inputs="
                              << logical_claimed << " k=" << c.k << std::endl;
                });
            }
            if (destination_fold && !oversized_bottom_fold)
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << (bottom_resident_growth ? "[tiering] bottom-resident-fold-claim source-tier=" :
                                  t + 3u == num_tiers ? "[tiering] preterminal-fold-claim source-tier=" :
                                  "[tiering] upper-resident-fold-claim source-tier=") << t
                              << " destination-tier=" << t + 1
                              << " resident=" << destination_fold->resident_value
                              << " incoming-runs=" << destination_fold->upstream_disk_input_count
                              << " resident-pages=" << destination_fold_resident_pages
                              << " incoming-pages=" << destination_fold_incoming_pages
                              << (t + 3u == num_tiers ? " bottom-pages=" : " reference-pages=")
                              << destination_fold_bottom_pages
                              << " reference-tier=" << t + (bottom_resident_growth ? 1 : 2)
                              << " stable-value=" << destination_fold->stable_route_value.has_value()
                              << " optional=" << (c.fold || c.l0_growth)
                              << " existing-id-window=" << TierAddressableWindow(static_cast<uint32_t>(t + 1))
                              << " rolling=" << config_.rolling_bottom
                              << (bottom_resident_growth ? " older-sibling-untouched=1\n" : " bottom-untouched=1\n");
                });
            if (oversized_bottom_fold)
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << "[tiering] rolling-oversized-fold-claim source-tier=" << t
                              << " destination-tier=" << t + 1
                              << " resident=" << destination_fold->resident_value
                              << " incoming-runs=" << destination_fold->upstream_disk_input_count
                              << " resident-pages=" << destination_fold_resident_pages
                              << " incoming-pages=" << destination_fold_incoming_pages
                              << " exact-carry=0 optional=1 existing-id-window=2 incoming-intermediate=0\n";
                });
            // This is the first point at which the snapshot is proven to name
            // a live, unclaimed, complete deepest cohort. Publishing earlier
            // can strand `pending` if another worker consumes the stale
            // candidate before the depth mutation runs. Publish under the same
            // mutex as claims, leave this cohort untouched, and let the
            // rendezvous at the top of the next scheduler pass deepen once all
            // older claims drain.
            if (!c.manual && combined_bottom &&
                (geometric_front_insertion_enabled_
                     ? BottomFoldGuaranteesDeepen()
                     : BottomShouldDeepen())) {
                geometric_deepening_pending_.store(true,
                                                    std::memory_order_release);
                return false;
            }
            // Consume an extra cohort only when it is already complete and
            // still has the exact incarnation measured above. Failure merely
            // chooses the ordinary merge; it never waits for fusion to become
            // possible or changes the existing demand/deepening policy.
            if (fusion_candidate &&
                merging_tiers_.count(static_cast<uint32_t>(t - 1)) == 0) {
                const auto upstream = snapshot_fusion_upstream();
                auto same_cohort = [](const auto& before, const auto& now) {
                    return before.size() == now.size() &&
                        std::equal(before.begin(), before.end(), now.begin(),
                            [](const auto& a, const auto& b) {
                                return a.id == b.id && a.min_seq == b.min_seq &&
                                       a.max_seq == b.max_seq &&
                                       a.generation_seq == b.generation_seq &&
                                       a.generation_slot == b.generation_slot &&
                                       a.generation_span == b.generation_span;
                            });
                };
                bool same = same_cohort(fusion_lower_runs, runs) &&
                            same_cohort(fusion_upper_runs, upstream) &&
                            claimed.size() == fusion_lower_runs.size();
                for (const auto& run : upstream)
                    same = same && compacting_ids_.count(run.id) == 0;
                // Disk records use RUN rank, not individual operation sequence
                // numbers. Adjacent run envelopes normally overlap by a few
                // in-flight operations. Preserve separation in BOTH actual
                // orderings: min_seq-derived caller rank for ordinary disk
                // merges, max_seq for point/scan reads (also disk cursor rank
                // when memory inputs participate). Do not require the stronger
                // and false condition of disjoint operation envelopes.
                CompactionCohortOrder lower_order, upstream_order, destination_order;
                for (const auto& run : runs)
                    lower_order.Observe(run.min_seq, run.max_seq);
                for (const auto& run : upstream)
                    upstream_order.Observe(run.min_seq, run.max_seq);
                for (const auto& run : bucket_id_allocator_->GetCompleteRunsInTier(
                         static_cast<uint32_t>(t + 1)))
                    destination_order.Observe(run.min_seq, run.max_seq);
                same = same && CompactionFusionPreservesRecency(
                    lower_order, upstream_order, destination_order);
                {
                    std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
                    for (const auto& image : fusion_images) {
                        const auto found = bucket_metadata_.find(
                            static_cast<uint16_t>(image->bucket_number));
                        same = same && found != bucket_metadata_.end() &&
                               found->second == image;
                    }
                }
                const uint64_t lower_entries = trl_map_->GetLevelPackedEntryCount(source_routing_level);
                const uint64_t destination_entries = trl_map_->GetLevelPackedEntryCount(
                    RoutingLevelForTier(static_cast<uint32_t>(t + 1)));
                const uint64_t upstream_entries = c.exact_carry
                    ? trl_map_->GetLevelPackedEntryCount(fusion_upstream_level) : 0;
                const unsigned __int128 ordinary_entries =
                    static_cast<unsigned __int128>(lower_entries) + destination_entries +
                    upstream_entries;
                const unsigned __int128 ordinary_route_bytes = (ordinary_entries + 7u) / 8u;
                // Sufficient condition for the ordinary lower merge to use
                // the external representation too. Do not invent an 8 MiB
                // fixed floor for a merge that would have stayed in memory.
                // Exact-K's union budget includes its missing run while that
                // run still resides in the exclusively claimed upper level.
                // Retaining the lower-only record witness is conservative for
                // extremely imbalanced cohorts, but matches runtime admission.
                const size_t ordinary_stride = 8u + (c.k + 7u) / 8u;
                same = same && lower_entries > ordinary_route_bytes / (2u * ordinary_stride);
                // Keep the ordinary range concurrency. Additional cursors
                // divide the same aggregate aligned read-buffer allowance;
                // reject fusion if even one page per cursor cannot fit.
                same = same && UpperCompactionFusionReadChunkBytes(
                    c.k, claimed.size() + upstream.size(),
                    SortedRunReader::ResidentBufferBytes(false)) != 0;
                // A greedy small carry can consume the last free slot below
                // it before that level ever sees a full upstream cohort. One
                // ORDINARY promotion instead fills our missing Kth slot and
                // enables the larger existing two-source carry on the next
                // scheduler pass. Prefer that only when the promotion is
                // already runnable; this decision owns/reserves/waits for
                // nothing, and every later claim revalidates normal guards.
                bool prefer_larger_carry = same && c.exact_carry &&
                    t + 3 < num_tiers && fusion_upper_bytes != 0 &&
                    fusion_lower_bytes >= fusion_upper_bytes &&
                    TierHasRoomFor(static_cast<uint32_t>(t)) &&
                    TierHasRoomFor(static_cast<uint32_t>(t + 2)) &&
                    merging_tiers_.count(static_cast<uint32_t>(t + 2)) == 0 &&
                    std::any_of(cands.begin(), cands.end(), [&](const Cand& next) {
                        return next.tier == t - 1 && !next.exact_carry &&
                               !next.fold && !next.fused_ready;
                    });
                if (prefer_larger_carry) {
                    const uint32_t larger_tier = static_cast<uint32_t>(t + 1);
                    const uint32_t larger_k = RunsPerMergeForTier(larger_tier);
                    const auto larger_runs = bucket_id_allocator_->GetCompleteRunsInTier(larger_tier);
                    const auto larger_destination = bucket_id_allocator_->GetCompleteRunsInTier(
                        static_cast<uint32_t>(t + 2));
                    prefer_larger_carry = larger_k >= 2 &&
                        larger_runs.size() == larger_k - 1u &&
                        bucket_id_allocator_->GetPhysicalRunCountInTier(larger_tier) == larger_runs.size() &&
                        bucket_id_allocator_->GetPhysicalRunCountInTier(static_cast<uint32_t>(t)) == runs.size();
                    CompactionCohortOrder larger_lower_order, larger_destination_order;
                    for (const auto& run : larger_runs) {
                        larger_lower_order.Observe(run.min_seq, run.max_seq);
                        prefer_larger_carry = prefer_larger_carry && compacting_ids_.count(run.id) == 0;
                    }
                    for (const auto& run : larger_destination) {
                        larger_destination_order.Observe(run.min_seq, run.max_seq);
                        prefer_larger_carry = prefer_larger_carry && compacting_ids_.count(run.id) == 0;
                    }
                    // The ordinary promotion creates precisely this aggregate
                    // run envelope; existing min/max rank separation was
                    // established for its older siblings by `same` above.
                    CompactionCohortOrder future_upper_order = lower_order;
                    future_upper_order.Observe(upstream_order.oldest_min, upstream_order.newest_max);
                    prefer_larger_carry = prefer_larger_carry &&
                        CompactionFusionPreservesRecency(larger_lower_order,
                            future_upper_order, larger_destination_order);
                    {
                        std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
                        // Metadata identities are inspected while all relevant
                        // tier claims are excluded by compacting_mutex_. No
                        // filesystem work or source mutation occurs here.
                        for (const auto* cohort : {&larger_runs, &larger_destination}) {
                            for (const auto& run : *cohort) {
                                const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
                                prefer_larger_carry = prefer_larger_carry &&
                                    found != bucket_metadata_.end() && found->second != nullptr &&
                                    !found->second->sstable_ids.empty() && !found->second->leading_partial &&
                                    found->second->published_key_ranges.empty();
                            }
                        }
                    }
                    // Use the current upper population as a conservative
                    // bound: ordinary promotion may deduplicate it, never add
                    // routes. The later carry uses its actual unique-level
                    // union and the unchanged one-bit budget, not this estimate.
                    const uint64_t larger_destination_entries = trl_map_->GetLevelPackedEntryCount(
                        RoutingLevelForTier(static_cast<uint32_t>(t + 2)));
                    const unsigned __int128 future_entries =
                        ordinary_entries + larger_destination_entries;
                    const unsigned __int128 future_route_bytes = (future_entries + 7u) / 8u;
                    const size_t larger_stride = 8u + (larger_k + 7u) / 8u;
                    prefer_larger_carry = prefer_larger_carry &&
                        destination_entries > future_route_bytes / (2u * larger_stride) &&
                        UpperCompactionFusionReadChunkBytes(larger_k,
                            static_cast<size_t>(larger_k - 1u) + c.k,
                            SortedRunReader::ResidentBufferBytes(false)) != 0;
                    if (prefer_larger_carry) {
                        exact_carry_lookahead_decisions_.fetch_add(1, std::memory_order_relaxed);
                        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                            log << "[tiering] exact-carry-lookahead source-tier=" << t
                                      << " prefer-source-tier=" << larger_tier
                                      << " ordinary-promotion-tier=" << t - 1
                                      << " smaller-input-sst-bytes=" << fusion_upper_bytes
                                      << " retained-input-sst-bytes=" << fusion_lower_bytes
                                      << " estimated-work-at-least-double=1 decision-only=1\n";
                        });
                        continue;
                    }
                }
                if (same) {
                    fused_upstream_tiers.push_back(static_cast<uint32_t>(t - 1));
                    source_fusion = CompactionSourceFusion{
                        fusion_upstream_level, c.k, c.exact_carry ? c.k - 1u : 0u, {}, false};
                    for (const auto& run : upstream) claimed.push_back(run.id);
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << (c.exact_carry ? "[tiering] exact-carry-claim source-tier=" :
                                                    "[tiering] upper-fusion-claim source-tier=") << t
                                  << " upstream-tier=" << fused_upstream_tiers.back()
                                  << " lower-runs=" << c.k - static_cast<uint32_t>(c.exact_carry)
                                  << " nominal-output-runs=" << c.k
                                  << " upstream-runs=" << upstream.size()
                                  << " lower-bytes=" << fusion_lower_bytes
                                  << " upstream-bytes=" << fusion_upper_bytes
                                  << " upstream-level=" << fusion_upstream_level
                                  << " l0-generation=";
                        if (fusion_l0_generation) log << *fusion_l0_generation;
                        else log << "none";
                        log << '\n';
                    });
                    if (c.exact_carry)
                        carry_bypassed_records_bound = trl_map_->GetLevelPackedEntryCount(fusion_upstream_level);
                    if (c.exact_carry)
                        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                            log << "[tiering] exact-carry-bypass source-tier=" << t
                                      << " intermediate-input-records="
                                      << carry_bypassed_records_bound
                                      << " input-sst-bytes=" << fusion_upper_bytes
                                      << " records-are-upper-bound-with-overwrites=1\n";
                        });
                }
            }
            if (c.exact_carry && !source_fusion) {
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << "[tiering] exact-carry-declined source-tier=" << t
                              << " reason=claim-recency-or-workspace-bound\n";
                });
                continue;
            }
            // Correct an undersized legacy bottom directly in the already
            // admitted incoming merge, including an exact carry. Do not first
            // write a sibling, add a third value, or change rollover grading.
            if (!c.manual && !c.fold && !combined_bottom && !destination_fold && fused_sets.empty() &&
                (!source_fusion || c.exact_carry)) {
                const auto selected = SelectOversizedRollingResident(
                    static_cast<uint32_t>(t), claimed);
                const size_t ordinary_inputs = source_fusion
                    ? source_fusion->unfused_disk_input_count : claimed.size();
                if (selected && UpperCompactionFusionReadChunkBytes(
                        ordinary_inputs, claimed.size() + 1u,
                        SortedRunReader::ResidentBufferBytes(false)) != 0) {
                    destination_fold = CompactionDestinationFold{
                        selected->resident, claimed.size(), std::nullopt};
                    claimed.push_back(selected->resident);
                    oversized_bottom_fold = true;
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << "[tiering] rolling-oversized-fold-claim source-tier=" << t
                                  << " destination-tier=" << t + 1 << " resident=" << selected->resident
                                  << " incoming-runs=" << destination_fold->upstream_disk_input_count
                                  << " resident-pages=" << selected->resident_pages
                                  << " incoming-pages=" << selected->incoming_pages
                                  << " exact-carry=" << c.exact_carry
                                  << " existing-id-window=2 incoming-intermediate=0\n";
                    });
                }
            }
            if (c.rewrite) {
                if (t == 0 || claimed.size() != runs.size() ||
                    bucket_id_allocator_->GetPhysicalRunCountInTier(static_cast<uint32_t>(t)) != runs.size())
                    continue;
                destination_fold = CompactionDestinationFold{static_cast<uint16_t>(runs.front().id), 0,
                    static_cast<uint16_t>(runs.front().route_value)};
            }
            merge_source_levels = {source_routing_level};
            if (source_fusion) {
                merge_source_levels.push_back(source_fusion->upstream_source_level);
                merge_source_levels.insert(merge_source_levels.end(),
                    source_fusion->additional_source_levels.begin(), source_fusion->additional_source_levels.end());
            }
            source_physical_runs = claimed.size();
            for (uint32_t tier : fused_upstream_tiers) merging_tiers_.insert(tier);
            merging_tiers_.insert(static_cast<uint32_t>(t));  // released in unclaim
            if (!c.rewrite && !combined_bottom && !c.same_tier) {
                // Whole-level fingerprint transfer requires the destination
                // level to remain stable until every source chunk commits.
                // Reserve the adjacent output tier under the same claim lock;
                // non-adjacent merges remain concurrent.
                merging_tiers_.insert(static_cast<uint32_t>(t + 1));
                output_tier_reserved = true;
            }
            // The deepest graded tier folds the single growing-bottom run in.
            // Both old and replacement routes occupy the same physical TRL
            // level; CompactRuns removes only the claimed values, never the
            // level, so concurrent/new routes cannot be swept away.
            if (combined_bottom) {
                const uint32_t bt = static_cast<uint32_t>(num_tiers - 1);
                // The optional bottom snapshot was validated and fully priced
                // above under this SAME claim lock, before any mutation. A
                // required birth/recovery fold keeps its original 0..2 inputs.
                auto bruns = c.fold ? optional_bottom_snapshot
                    : bucket_id_allocator_->GetCompleteRunsInTier(bt);
                for (const auto& r : bruns) {
                    if (compacting_ids_.count(r.id)) continue;
                    claimed.push_back(r.id);
                }
                if (bruns.size() == 1)
                    resident_bottom_value = static_cast<uint16_t>(bruns.front().id);
                else
                    resident_bottom_value.reset();  // interrupted-fragment recovery
                // An empty bottom is the normal first-birth state, not a
                // missing input. The old guard rejected it forever once every
                // graded tier filled, leaving admission control at its hard
                // throttle with no legal drain. Zero, one, and two physical
                // bottom inputs mean birth, ordinary fold, and interrupted
                // fragment recovery respectively.
                if (bruns.size() > 2 ||
                    claimed.size() != source_physical_runs + bruns.size()) {
                    merging_tiers_.erase(static_cast<uint32_t>(t));
                    claimed.clear();
                    requeue_fused_sets();
                    continue;
                }
                merging_tiers_.insert(bt);
                bottom_claimed = true;
            }
            // Empty-destination birth separates two bounds. Claimed source
            // entries exactly bound the first output population. Front-v2 also
            // knows the level's geometric lifetime capacity from the measured
            // leaf cohort and intervening fanouts. Establishing slot geometry
            // for that lifetime while the level is empty avoids serial O(N)
            // quotient-table doublings as its second..Kth runs arrive.
            if (trl_map_ != nullptr && !c.rewrite) {
                const uint32_t src_li = source_routing_level;
                const uint32_t dst_li = RoutingLevelForTier(destination_tier);
                const uint64_t resident_entries =
                    trl_map_->GetLevelPackedEntryCount(dst_li);
                uint64_t source_entries = 0;
                for (uint32_t source_level : merge_source_levels) {
                    const uint64_t count = trl_map_->GetLevelPackedEntryCount(source_level);
                    if (count > UINT64_MAX - source_entries) std::abort();
                    source_entries += count;
                }
                const uint64_t incoming_entries =
                    source_entries > UINT64_MAX - fused_memory_entries
                        ? UINT64_MAX
                        : source_entries + fused_memory_entries;
                if (resident_entries == 0) {
                    const uint64_t n_bound =
                        std::max<uint64_t>(1, incoming_entries);
                    // The output replaces the consumed source in one unified
                    // quotient-maplet hash space. Compute the contract from
                    // the map's distinct-hash sketch: every nonempty level
                    // uses the same global K. Physical version fanout affects
                    // mean candidates and memory, not query-hit probability.
                    uint32_t contract_keff = trl_map_->ContractKeffForLevel(
                        dst_li, n_bound, merge_source_levels);
                    const uint32_t keff = contract_keff;
                    // Size only for physical routes owned by this output.  A
                    // future fanout cohort is not resident data and must not
                    // reserve a live quotient table.  The full-hash output
                    // stream can establish the byte-minimal bsp/la split in
                    // this same regeneration pass.
                    const uint8_t bsp =
                        TRLMap::MemoryOptimalBitSpacePower(n_bound, keff);
                    const uint8_t la = static_cast<uint8_t>(
                        std::clamp<uint32_t>(keff > bsp ? keff - bsp : 1, 1, 56));
                    if (std::getenv("AXIOM_TRANSFER_TRACE") != nullptr) {
                        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                            log << "[empty-destination-birth] src=" << src_li
                                      << " dst=" << dst_li << " n=" << n_bound
                                      << " contract-k=" << contract_keff
                                      << " bsp=" << static_cast<unsigned>(bsp)
                                      << " la=" << static_cast<unsigned>(la)
                                      << std::endl;
                        });
                    }
                    // Same birth primitive as the L0 generation birth: a live
                    // lazy migration on another level (or a sweep's shared
                    // freeze) does not own this empty level, so a recycled slot
                    // that is not undersized is born encoding-only (bsp kept,
                    // K preserved, no base moves). Measured 2026-09-30: the old
                    // ResizeEmptyLevel refused every L0 -> tier-1 claim for the
                    // whole of a 1099 s optional tier-3 fold, because shrinking
                    // tier 1's recycled slot would move the fold's migrating
                    // level; L0 filled to its 32-run cap and writes stopped.
                    // Never block on the freeze here: compacting_mutex_ is held.
                    const TRLMap::EmptyLevelBirth birth = trl_map_->BirthEmptyLevel(
                        dst_li, bsp, la, /*wait_for_shared_freeze=*/false);
                    if (!TRLMap::EmptyLevelBirthSettled(birth)) {
                        // A deferred birth changes no routing state. Release
                        // both claims before retrying this level's publication.
                        merging_tiers_.erase(static_cast<uint32_t>(t));
                        // The claim reserved both source and destination
                        // tiers above. This pre-unclaim retry path must roll
                        // both back; leaking t+1 permanently suppresses every
                        // later merge through that tier while inflight==0.
                        if (output_tier_reserved)
                            merging_tiers_.erase(static_cast<uint32_t>(t + 1));
                        for (uint32_t tier : fused_upstream_tiers) merging_tiers_.erase(tier);
                        claimed.clear();
                        requeue_fused_sets();
                        continue;
                    }
                } else if (!combined_bottom && !c.same_tier) {
                    // This is not lifetime preallocation. These routes already
                    // exist either in the resident destination or in the
                    // source cohort owned by this claim. Prepare the exact
                    // active upper bound only after the fresh output value has
                    // been replenished; its lazy split then runs inside the
                    // compaction which is adding those routes.
                    active_incoming_bound =
                        resident_entries > UINT64_MAX - incoming_entries
                            ? UINT64_MAX
                            : resident_entries + incoming_entries;
                    active_incoming_keff = trl_map_->ContractKeffForLevel(
                        dst_li, active_incoming_bound, merge_source_levels);
                    prepare_active_incoming = true;
                }
                // A resident-bottom fold freezes both participating levels
                // below. Capacity growth is part of establishing that
                // transition, so it must happen before MarkMergeTransition;
                // attempting it later from CompactRuns is correctly rejected
                // by the action-freeze mask. Size only for the resident
                // population here. Genuine newcomers are installed while old
                // source routes retire, so projecting resident+source would
                // turn on-disk version inflation into routing RAM inflation.
                if (combined_bottom && resident_bottom_value.has_value()) {
                    const uint64_t resident_routes = std::max<uint64_t>(
                        1, trl_map_->GetLevelPackedEntryCount(dst_li));
                    const uint64_t source_routes =
                        trl_map_->GetLevelPackedEntryCount(src_li);
                    const uint64_t contract_routes =
                        source_routes > UINT64_MAX - resident_routes
                            ? UINT64_MAX : resident_routes + source_routes;
                    const uint32_t desired_keff = std::max<uint32_t>(
                        geometric_front_insertion_enabled_
                            ? front_regeneration_keff_floor_ : 0u,
                        trl_map_->ContractKeffForLevel(
                            dst_li, contract_routes, {src_li}, false));
                    const auto capacity =
                        trl_map_->PrepareLevelCapacityForRegeneration(
                            dst_li, resident_routes, desired_keff,
                            &bottom_regeneration_keff);
                    if (capacity ==
                        TRLMap::RegenerationCapacityResult::kDeferred) {
                        // This level's publication could not proceed. Its
                        // cohort is wholly live: release the unchanged claim
                        // and retry without promoting unrelated optional I/O.
                        merging_tiers_.erase(static_cast<uint32_t>(t));
                        if (bottom_claimed) {
                            merging_tiers_.erase(
                                static_cast<uint32_t>(num_tiers - 1));
                            bottom_claimed = false;
                        }
                        claimed.clear();
                        requeue_fused_sets();
                        continue;
                    }
                    if (capacity ==
                        TRLMap::RegenerationCapacityResult::kImpossible) {
                        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                            log << "[tiering] FATAL: cannot establish resident-bottom "
                                         "capacity at full-hash regeneration boundary: level="
                                      << dst_li << " routes=" << resident_routes
                                      << " desired-keff=" << desired_keff
                                      << std::endl;
                        });
                        std::abort();
                    }
                }
            }
            // MERGE ORDER MUST REMAIN AGE ORDER regardless of selection order:
            // the k-way merge's dedup is last-cursor-wins (= newest wins), so
            // inputs are re-sorted by run min_seq before becoming cursors —
            // width-ordered inputs would resurrect old versions.
            std::sort(claimed.begin(), claimed.end(), [this](uint32_t a, uint32_t b) {
                const auto ra = bucket_id_allocator_->GetRunSeqRange(a);
                const auto rb = bucket_id_allocator_->GetRunSeqRange(b);
                const uint64_t sa = ra ? ra->first : 0;
                const uint64_t sb = rb ? rb->first : 0;
                if (sa != sb) return sa < sb;
                return a < b;
            });
            for (uint32_t id : claimed) {
                compacting_ids_.insert(id);
                input_ids.push_back(BucketIdAllocator::BucketIdToString(id));
            }
            // Merge-transition marking: the output level's mid-window count
            // is a transient COPY of still-live inputs (insert-before-remove)
            // -- zero it in the governor's contract view and freeze geometry
            // actions on every in-transition level, else the governor
            // re-lifts floor births from the doubled overlap population.
            // Unmarked in unclaim on every exit path.
            merge_out_tier = destination_tier;
            merge_out_li = static_cast<int>(RoutingLevelForTier(merge_out_tier));
            if (trl_map_ != nullptr && merge_out_li >= 0) {
                merge_inputs_n = 0;
                for (uint32_t source_level : merge_source_levels) {
                    const uint64_t count = trl_map_->GetLevelPackedEntryCount(source_level);
                    if (count > UINT64_MAX - merge_inputs_n) std::abort();
                    merge_inputs_n += count;
                }
                merge_inputs_n = merge_inputs_n > UINT64_MAX - fused_memory_entries
                    ? UINT64_MAX : merge_inputs_n + fused_memory_entries;
                if (combined_bottom || (destination_fold.has_value() && !c.rewrite)) {
                    const uint64_t bottom_entries =
                        trl_map_->GetLevelPackedEntryCount(
                            static_cast<uint32_t>(merge_out_li));
                    merge_inputs_n = merge_inputs_n > UINT64_MAX - bottom_entries
                        ? UINT64_MAX : merge_inputs_n + bottom_entries;
                }
                merge_out_prev_n = trl_map_->GetLevelPackedEntryCount(
                    static_cast<uint32_t>(merge_out_li));
                std::vector<uint32_t> fz = merge_source_levels;
                fz.push_back(static_cast<uint32_t>(merge_out_li));
                // Same-tier output replaces this level's own entries. Its
                // existing population remains in the global contract; only
                // geometry is frozen. No fictitious second cohort is added.
                trl_map_->MarkMergeTransition(c.same_tier || c.rewrite ? std::vector<uint32_t>{} :
                    std::vector<uint32_t>{static_cast<uint32_t>(merge_out_li)}, fz);
                transition_marked = true;
            }
            in_flight_compactions_.fetch_add(1, std::memory_order_relaxed);
        }
        // The claim now protects the incarnations. Do not pin the original
        // full metadata images through progressive suffix publication.
        fusion_images.clear();
        fold_images.clear();
        grouped_images.clear();

        // f3 encodes routing-level+1 so zero remains the no-level sentinel.
        RecordDatabaseEvent(DebugFlightKind::kDbMergeClaim,
            {static_cast<uint64_t>(t), destination_tier,
             source_routing_level, static_cast<uint64_t>(merge_out_li + 1),
             combined_bottom ? 1u : 0u, claimed.size(), fused_sets.size(),
             merge_inputs_n, merge_out_prev_n});

        // Pending-output redirection registration: filled by on_output_allocated
        // (the output id is minted inside CompactRuns), erased in unclaim on
        // every exit path. While present, readers redirect routes that already
        // point at the unregistered output to these still-published inputs.
        auto pending_output_num = std::make_shared<std::optional<uint16_t>>();
        const std::optional<uint16_t> stable_young_value = destination_fold
            ? destination_fold->stable_route_value : std::nullopt;
        auto on_output_allocated = [&, pending_output_num](
                                       const std::string& out_id) -> bool {
            const uint16_t out_num =
                static_cast<uint16_t>(bucket_id_allocator_->ParseBucketId(out_id));
            if (trl_map_ != nullptr && !combined_bottom) {
                // This runs before CompactRuns writes or publishes any output
                // route. Replenish the newly allocated value first so a lazy
                // multi-bit split can give it the successor's complete width.
                if (!stable_young_value) trl_map_->NotifyBucketCreated(out_num);
                if (prepare_active_incoming) {
                    const auto prepared =
                        trl_map_->PrepareLevelForActiveIncoming(
                            static_cast<uint32_t>(merge_out_li),
                            active_incoming_bound, active_incoming_keff,
                            &active_incoming_drain_hold,
                            stable_young_value ? std::nullopt
                                               : std::optional<uint16_t>(out_num));
                    if (prepared ==
                        TRLMap::RegenerationCapacityResult::kImpossible) {
                        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                            log
                                << "[tiering] FATAL: active incoming routes cannot "
                                   "be represented by destination geometry: level="
                                << merge_out_li << " bound=" << active_incoming_bound
                                << " k=" << active_incoming_keff << std::endl;
                        });
                        std::abort();
                    }
                    if (prepared !=
                        TRLMap::RegenerationCapacityResult::kReady) {
                        // Retry this destination's geometry boundary; another
                        // level's migration keeps its ordinary dynamic pacing.
                        return false;
                    }
                    // A selected-value refresh needs the packed geometry split
                    // settled first. Keep this claim and its geometry freeze:
                    // dropping them lets the governor shrink back to the old
                    // resident population before these arrivals are absorbed,
                    // repeating the same expansion indefinitely. Settlement
                    // uses the existing parallel, byte-bounded migration path;
                    // no scheduler, metadata, or reader lock spans the drain.
                    if (stable_young_value && active_incoming_drain_hold != 0) {
                        if (!trl_map_->ReleaseActiveIncomingMigration(
                                static_cast<uint32_t>(merge_out_li),
                                active_incoming_drain_hold))
                            throw std::logic_error("selected-value migration ownership changed");
                        active_incoming_drain_hold = 0;
                        if (!trl_map_->SettleReleasedMigrationForSource(
                                static_cast<uint32_t>(merge_out_li)))
                            return false;
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lock(compacting_mutex_);
                auto& inputs = pending_merge_outputs_[out_num];
                inputs.clear();
                inputs.reserve(claimed.size());
                for (uint32_t id : claimed) inputs.push_back(static_cast<uint16_t>(id));
                *pending_output_num = out_num;
                MetadataWriteGuard metadata(*this);
                read_pending_merge_.insert(out_num);
            }
            if (combined_bottom && resident_bottom_value.has_value()) {
                MetadataWriteGuard lock(*this);
                bottom_transition_.active = true;
                bottom_transition_.output_complete = false;
                bottom_transition_.route_value = bottom_route_value_;
                bottom_transition_.old_bucket = resident_bottom_value;
                bottom_transition_.new_bucket = out_num;
                bottom_transition_.ranges.clear();
            }
            if (stable_young_value) {
                MetadataWriteGuard lock(*this);
                if (!young_transitions_.emplace(*stable_young_value, BottomTransition{
                        true, false, *stable_young_value, destination_fold->resident_value,
                        out_num, {}}).second)
                    throw std::logic_error("selected-value transition already owned");
            }
            RecordDatabaseEvent(DebugFlightKind::kDbMergeOutputAllocated,
                {static_cast<uint64_t>(t), out_num,
                 combined_bottom ? 1u : 0u, claimed.size(),
                 resident_bottom_value.has_value()
                     ? static_cast<uint64_t>(*resident_bottom_value) + 1u : 0u});
            return true;
        };

        bool claim_owned = true;
        auto unclaim = [&, pending_output_num](bool notify_progress = true) {
            if (!claim_owned) return;
            if (active_incoming_drain_hold != 0) {
                if (trl_map_ == nullptr || merge_out_li < 0 ||
                    !trl_map_->ReleaseActiveIncomingMigration(
                        static_cast<uint32_t>(merge_out_li),
                        active_incoming_drain_hold)) {
                    LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                        log
                            << "[tiering] FATAL: stale or mismatched active-incoming "
                               "migration release: level="
                            << merge_out_li << " owner="
                            << active_incoming_drain_hold << std::endl;
                    });
                    std::abort();
                }
                active_incoming_drain_hold = 0;
            }
            {
                std::lock_guard<std::mutex> lock(compacting_mutex_);
                if (transition_marked && trl_map_ != nullptr && merge_out_li >= 0) {
                    std::vector<uint32_t> fz = merge_source_levels;
                    fz.push_back(static_cast<uint32_t>(merge_out_li));
                    trl_map_->UnmarkMergeTransition(c.same_tier || c.rewrite ? std::vector<uint32_t>{} :
                        std::vector<uint32_t>{static_cast<uint32_t>(merge_out_li)}, fz);
                    transition_marked = false;
                }
                // Finish this owner's metadata cleanup BEFORE releasing its
                // tiers. Otherwise a new selected-value fold can allocate
                // the same physical ID while stale cleanup is still pending,
                // or observe an old transition in the per-value registry.
                // Lock order is the normal claim -> metadata order. There is
                // no I/O or reader grace-period wait inside this section.
                if (pending_output_num->has_value()) {
                    MetadataWriteGuard metadata_lock(*this);
                    read_pending_merge_.erase(pending_output_num->value());
                    ClearCompactionScanCoverageLocked(pending_output_num->value());
                    if (combined_bottom && bottom_transition_.active &&
                        bottom_transition_.new_bucket == pending_output_num->value()) {
                        bottom_transition_.active = false;
                        bottom_transition_.output_complete = false;
                        bottom_transition_.old_bucket.reset();
                        bottom_transition_.ranges.clear();
                    }
                    if (stable_young_value) {
                        const auto young = young_transitions_.find(*stable_young_value);
                        if (young != young_transitions_.end() &&
                            young->second.new_bucket == pending_output_num->value())
                            young_transitions_.erase(young);
                    }
                }
                for (uint32_t id : claimed) compacting_ids_.erase(id);
                if (pending_output_num->has_value())
                    pending_merge_outputs_.erase(pending_output_num->value());
                merging_tiers_.erase(static_cast<uint32_t>(t));
                if (output_tier_reserved)
                    merging_tiers_.erase(static_cast<uint32_t>(t + 1));
                for (uint32_t tier : fused_upstream_tiers) merging_tiers_.erase(tier);
                if (bottom_claimed)
                    merging_tiers_.erase(static_cast<uint32_t>(num_tiers - 1));
                in_flight_compactions_.fetch_sub(1, std::memory_order_relaxed);
            }
            requeue_fused_sets();
            RecordDatabaseEvent(DebugFlightKind::kDbMergeUnclaim,
                {static_cast<uint64_t>(t),
                 pending_output_num->has_value()
                     ? static_cast<uint64_t>(pending_output_num->value()) + 1u
                     : 0u,
                 combined_bottom ? 1u : 0u});
            claim_owned = false;
            if (notify_progress) compaction_cv_.notify_all();
        };
        // Setup failures must release the same ownership as a declined plan.
        // This also covers exceptions before CompactRuns starts its producers.
        struct ClaimGuard {
            decltype(unclaim)& release;
            ~ClaimGuard() { release(); }
        } claim_guard{unclaim};

        // The claim freezes geometry on both participating levels. Finish a
        // released destination widen before this level becomes a destructively
        // retired source; otherwise a fast cascade can outrun the background
        // poll and reach source-domain retirement with mixed authority.
        bool sources_settled = true;
        if (trl_map_ != nullptr)
            for (uint32_t source_level : merge_source_levels)
                sources_settled = sources_settled &&
                    trl_map_->SettleReleasedMigrationForSource(source_level);
        if (!sources_settled) {
            unclaim(false);
            continue;
        }

        // Required promotion still goes to the next tier. An optional
        // sibling job uses an already-free value in its unchanged source tier.
        const int output_tier = static_cast<int>(destination_tier);
        if (!EnsureTierExists(static_cast<uint32_t>(output_tier))) {
            unclaim();
            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                log << "Compaction of tier " << t << " aborted: could not create tier "
                          << output_tier << std::endl;
            });
            continue;
        }

        if (config_.verbose_tiering) {
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[tiering] merge start: tier " << t << " inputs";
                for (const std::string& bid : input_ids) log << " " << bid;
                log << " -> tier " << output_tier << std::endl;
            });
        }

        // The claim preflight freezes an exact regeneration contract.  Do not
        // recompute it after more foreground writes have advanced the global
        // estimate: an already-published lazy intent is immutable, and the
        // next fold is responsible for the next K epoch.
        struct RouteRetirementWindow {
            uint16_t output_route_num = 0;
            bool begun = false;
        };
        auto route_retirement = std::make_shared<RouteRetirementWindow>();
        struct TerminalRouteWindowGuard {
            Database* db;
            const std::shared_ptr<RouteRetirementWindow>& window;
            ~TerminalRouteWindowGuard() {
                if (window->begun && db->shutdown_io_.terminal_routing_stop()) {
                    db->routing_state_requires_reopen_.store(true, std::memory_order_release);
                    window->begun = false;
                    if (db->active_compaction_work_.fetch_sub(1, std::memory_order_relaxed) == 0)
                        std::abort();
                }
            }
        } terminal_route_window_guard{this, route_retirement};

        std::vector<CompactionMemtableInput> memory_inputs;
        memory_inputs.reserve(fused_sets.size());
        for (const auto& item : fused_sets) {
            const auto range = item.first->GetSequenceRange();
            if (!range.has_value()) {
                LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                    log << "[tiering] FATAL: fused memtable generation has no "
                                 "sequence range" << std::endl;
                });
                std::abort();
            }
            CompactionMemtableInput input;
            input.memtables = item.first->GetMemtables();
            input.min_seq = range->first;
            input.max_seq = range->second;
            memory_inputs.push_back(std::move(input));
        }
        if (!memory_inputs.empty()) {
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[tiering] fused-l0 generation disk-runs="
                          << input_ids.size() << " memory-sets="
                          << memory_inputs.size() << " -> tier " << output_tier
                          << std::endl;
            });
        }

        std::vector<uint16_t> scan_source_buckets;
        scan_source_buckets.reserve(input_ids.size());
        for (const std::string& input_id : input_ids)
            scan_source_buckets.push_back(static_cast<uint16_t>(
                bucket_id_allocator_->ParseBucketId(input_id)));

        // Pressure mode exposes ready work to the shared I/O selector.
        // Applying the older per-merge delays first would hide requests from
        // it: an idle-time estimate can fall to zero without a full device.
        // Other scheduler modes retain the existing merge pacing below.
        const bool pressure_selection =
            IoScheduler::Instance().mode() == IoScheduler::Mode::kPressure;
        // MERGE PACING (merge_pace.h), outside pressure mode:
        //  - bytes: the deadline rate (remaining work by the time slack more
        //    bytes are ingested) plus the idle callers' share s/(1-s) of the
        //    foreground's device read rate -- unless the merge's relief (the
        //    foreground read bytes/s its completion frees, counting the
        //    upstream queue it blocks) exceeds that headroom, in which case
        //    it is unlimited (MergeByteRate);
        //  - key ranges: one always runs; more run concurrently in proportion
        //    to that rate's share of device reads (MergeRateShare,
        //    MergeRangeAllowance), adding at most one range per recheck so a
        //    short merge cannot burst; and whenever the ingest-driven schedule
        //    requires it (all remaining ranges started before MergeSlackBytes
        //    of foreground ingest arrive).
        // Saturated foreground -> relieving work unlimited, the rest at its
        // deadline; idle foreground -> every range, unlimited. Shutdown and
        // forced flush admit everything. Disjoint routing migrations do not
        // promote unrelated optional work past these dynamic controls.
        struct MergePace {
            std::mutex mutex;
            uint64_t ingest0 = 0, last_ramp_ns = 0;
            size_t peak_running = 0, serial_admits = 0, schedule_admits = 0;
            size_t share_admits = 0, close_admits = 0, staging_admits = 0;
            size_t ready_admits = 0;
            uint64_t first_slack = UINT64_MAX, rate_samples = 0, unlimited_samples = 0;
            double min_rate = 0, max_rate = 0, idle_sum = 0, relief_sum = 0;
            uint32_t max_relief_runs = 0;
        };
        auto pace_now_ns = [] {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        };
        auto merge_pace = std::make_shared<MergePace>();
        merge_pace->ingest0 = ForegroundWriteBytes();
        // A grouped claim consumes every tier from its first source down, so
        // the tier feeding it -- whose room bounds the merge's slack and whose
        // queue it blocks -- is the one above the FIRST source, not above t.
        const uint32_t pace_source_tier = grouped ? c.first_source_tier : static_cast<uint32_t>(t);
        uint64_t upstream_run_bytes = 0, merge_input_bytes = 0;
        {
            std::vector<BucketIdAllocator::TierRun> upstream_runs;
            if (pace_source_tier >= 2)
                upstream_runs = bucket_id_allocator_->GetCompleteRunsInTier(pace_source_tier - 1);
            uint64_t source_bytes = 0, source_runs = 0, upstream_bytes = 0;
            std::shared_lock<std::shared_mutex> metadata_lock(bucket_metadata_mutex_);
            for (const auto& run : upstream_runs) {
                const auto found = bucket_metadata_.find(static_cast<uint16_t>(run.id));
                if (found != bucket_metadata_.end() && found->second)
                    upstream_bytes += found->second->data_pages() * 4096ull;
            }
            for (const std::string& input_id : input_ids) {
                const uint32_t id = bucket_id_allocator_->ParseBucketId(input_id);
                const auto found = bucket_metadata_.find(static_cast<uint16_t>(id));
                if (found == bucket_metadata_.end() || !found->second) continue;
                const uint64_t bytes = found->second->data_pages() * 4096ull;
                merge_input_bytes += bytes;
                if (bucket_id_allocator_->TierOfBucket(id) == static_cast<int>(pace_source_tier)) {
                    source_bytes += bytes;
                    ++source_runs;
                }
            }
            if (!upstream_runs.empty()) {
                upstream_run_bytes = upstream_bytes / upstream_runs.size();
            } else if (pace_source_tier >= 2 && source_runs != 0) {
                // An empty upstream tier: one of its runs is one source run's
                // worth of data split by the upstream merge fan-in.
                const uint64_t fan_in = std::max<uint64_t>(1,
                    RunsPerMergeForTier(pace_source_tier - 1));
                upstream_run_bytes = source_bytes / source_runs / fan_in;
            }
        }
        // Read + write payload of the whole merge.
        const uint64_t merge_work_bytes =
            merge_input_bytes > UINT64_MAX / 2 ? UINT64_MAX : 2 * merge_input_bytes;
        // Disk runs the output replaces: every input collapses into one run.
        const uint32_t pace_removed_runs = input_ids.empty() ? 0u
            : static_cast<uint32_t>(std::min<size_t>(input_ids.size() - 1, UINT32_MAX));
        const size_t pace_workers = compaction_executor_ ? compaction_executor_->thread_count() : 1;
        OptionalCompactionIo* pace_io = nullptr;
        // One measurement feeds both gates: the byte gate takes the rate, the
        // range gate the rate's share of device reads (merge_pace.h).
        struct PaceSample { MergePaceInputs in; uint32_t relief_runs = 0; std::optional<double> rate; };
        auto pace_sample = [this, merge_work_bytes, pace_source_tier, pace_removed_runs,
                            upstream_run_bytes, &pace_io]() {
            PaceSample sample;
            const ForegroundLoad load = SampleForegroundLoad();
            sample.in.idle_share = load.idle_share;
            sample.in.foreground_read_bps = load.foreground_read_bps;
            sample.in.ingest_bps = load.ingest_bps;
            const uint64_t admitted = pace_io ? pace_io->GetStats().admitted_bytes : 0;
            sample.in.remaining_work_bytes = merge_work_bytes > admitted ? merge_work_bytes - admitted : 0;
            sample.in.slack_bytes = MergeSlackBytes(pace_source_tier, upstream_run_bytes);
            sample.in.relief_bps = MergeReliefBytesPerSecond(pace_source_tier, pace_removed_runs,
                                                             &sample.relief_runs);
            sample.rate = MergeByteRate(sample.in);
            return sample;
        };
        const std::function<bool(size_t, size_t, size_t)> range_gate =
            [this, merge_pace, pace_now_ns, pace_source_tier, upstream_run_bytes, pace_workers,
             pace_sample, pressure_selection](size_t submitted, size_t running, size_t total) -> bool {
                MergePace& p = *merge_pace;
                {
                    std::lock_guard<std::mutex> lock(p.mutex);
                    p.peak_running = std::max(p.peak_running, running);
                    if (pressure_selection) {
                        // Dispatch through the same bounded executor. Its
                        // workers may prepare independent requests together;
                        // IoScheduler orders those requests when they are ready.
                        ++p.ready_admits;
                        return true;
                    }
                    if (shutdown_flag_.load(std::memory_order_relaxed) ||
                        force_flush_active_.load(std::memory_order_relaxed)) {
                        ++p.close_admits;
                        return true;
                    }
                    if (running == 0) { ++p.serial_admits; return true; }
                    const uint64_t ingested = ForegroundWriteBytes() - p.ingest0;
                    const uint64_t slack = MergeSlackBytes(pace_source_tier, upstream_run_bytes);
                    if (p.first_slack == UINT64_MAX) p.first_slack = slack;
                    // All remaining ranges started by the time `slack` more bytes
                    // arrive: ingested * remaining >= started * slack.
                    if (static_cast<unsigned __int128>(ingested) * (total - submitted) >=
                        static_cast<unsigned __int128>(submitted) * slack) {
                        ++p.schedule_admits;
                        return true;
                    }
                }
                // Measured outside the pace lock: relief samples the scan
                // policy under its own mutex.
                const PaceSample sample = pace_sample();
                const double share = MergeRateShare(sample.rate, sample.in.foreground_read_bps);
                const uint64_t now = pace_now_ns();
                std::lock_guard<std::mutex> lock(p.mutex);
                if (running < MergeRangeAllowance(share, std::min(total, pace_workers)) &&
                    now - p.last_ramp_ns >= CompactionExecutor::kGateRecheckNs) {
                    p.last_ramp_ns = now;
                    ++p.share_admits;
                    return true;
                }
                return false;
            };
        const auto pace_started_ns = pace_now_ns();

        uint64_t optional_close_samples = 0, optional_dependency_samples = 0;
        uint64_t optional_geometry_samples = 0, optional_legacy_samples = 0;
        uint64_t required_staging_samples = 0;
        // The merge's byte gate. Optional folds keep the scan-fold policy's
        // in-flight share; every merge takes its byte rate from the pace law.
        // The rate replaces the old load-proportional optional rate and the
        // feeder/geometry full-speed escapes: an upstream queued behind the
        // merge raises its relief (past the headroom, the merge runs
        // unlimited), and a pending deepening shrinks MergeSlackBytes, which
        // raises the deadline term continuously.
        // Claims own disjoint input runs. Count their direct run reduction,
        // never another job's upstream benefit, for the life of each merge.
        // Sampling during execution updates its scan/Get contribution.
        struct ScanReliefScope {
            Database* database;
            uint32_t removed;
            ScanReliefScope(Database* db, uint32_t count) : database(db), removed(count) {
                if (database) database->ChangeScanCompactionRuns(removed);
            }
            ~ScanReliefScope() {
                if (database) database->ChangeScanCompactionRuns(-int64_t{removed});
            }
        } scan_relief_scope(pressure_selection ? this : nullptr, pace_removed_runs);
        std::unique_ptr<OptionalCompactionIo> optional_io;
        {
            const uint32_t first_source = grouped ? c.first_source_tier : static_cast<uint32_t>(t);
            const bool fold = c.fold;
            optional_io = std::make_unique<OptionalCompactionIo>([this, first_source, fold,
                merge_pace, pace_sample,
                &optional_close_samples, &optional_dependency_samples,
                &optional_geometry_samples, &optional_legacy_samples,
                &required_staging_samples]() -> OptionalCompactionIo::Control {
                const bool closing = shutdown_flag_.load(std::memory_order_relaxed) ||
                    force_flush_active_.load(std::memory_order_relaxed);
                double share = 1;
                if (fold) {
                    const auto escape = OptionalCompactionProgressEscape(
                        config_.optional_compaction_mode, closing,
                        geometric_deepening_pending_.load(std::memory_order_acquire),
                        UpstreamNeedsRoom(first_source),
                        in_flight_compactions_.load(std::memory_order_relaxed) > 1,
                        WritePressurePct() >= 200 &&
                            immutable_memtable_sets_.load(std::memory_order_relaxed) != 0);
                    switch (escape) {
                    case OptionalCompactionEscape::kClose: ++optional_close_samples; return 1.0;
                    case OptionalCompactionEscape::kLegacyMaintenance: ++optional_legacy_samples; return 1.0;
                    case OptionalCompactionEscape::kFeeder: ++optional_dependency_samples; break;
                    case OptionalCompactionEscape::kGeometry: ++optional_geometry_samples; break;
                    case OptionalCompactionEscape::kNone: break;
                    }
                    const uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<
                        std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
                    ObserveScanFoldPolicy(now);
                    std::lock_guard<std::mutex> lock(scan_fold_mutex_);
                    share = scan_fold_policy_.OptionalIoShare();
                    if (config_.optional_compaction_mode == OptionalCompactionMode::kLegacy)
                        return {share, scan_fold_policy_.OptionalIoByteRate()};
                } else if (closing) {
                    return 1.0;
                }
                const PaceSample sample = pace_sample();
                {
                    MergePace& p = *merge_pace;
                    std::lock_guard<std::mutex> lock(p.mutex);
                    ++p.rate_samples;
                    p.idle_sum += sample.in.idle_share;
                    p.relief_sum += sample.in.relief_bps;
                    p.max_relief_runs = std::max(p.max_relief_runs, sample.relief_runs);
                    if (!sample.rate) ++p.unlimited_samples;
                    else {
                        p.min_rate = p.rate_samples - p.unlimited_samples == 1 ? *sample.rate
                                                                                : std::min(p.min_rate, *sample.rate);
                        p.max_rate = std::max(p.max_rate, *sample.rate);
                    }
                }
                return {share, sample.rate};
            }, pressure_selection ? OptionalCompactionIo::Scheduling::kReadyPriority
                                  : OptionalCompactionIo::Scheduling::kRateAndShare,
                pressure_selection ? &scan_compaction_pressure_ : nullptr,
                storage_mount_->max_transfer_bytes(),
                [this, pace_now_ns] { ObserveScanFoldPolicy(pace_now_ns()); });
            pace_io = optional_io.get();
        }
        std::error_code error;
        std::shared_lock<std::shared_mutex> filter_publication;
        const CompactionFilterRegistry* filters = nullptr;
        if (config_.compaction_filters && config_.compaction_filters->Any()) {
            filter_publication = snapshot_mutations_.TryCompaction();
            if (filter_publication.owns_lock() && snapshots_.LiveCount() == 0)
                filters = config_.compaction_filters.get();
            else if (filter_publication.owns_lock()) filter_publication.unlock();
        }
        const auto retention = snapshots_.Capture(write_sequences_, next_sequence_number_,
            config_.disable_wal && !wal_replaying_.load(std::memory_order_acquire) ? UINT64_MAX :
            wal_covered_before_.load(std::memory_order_acquire));
        IoRetryJob retry_job(shutdown_io_);
        IoRetryScope retry_job_scope(&shutdown_io_, &retry_job);
        auto metadata_opt = CompactRuns(
            config_.data_directory, input_ids, bucket_id_allocator_.get(),
            config_.pages_before_flush, config_.chunk_num_pages,
            config_.zstd_compression_level, config_.align_small_records,
            trl_map_.get(), error, output_tier,
            // Keep the output id inside what tier output_tier can currently NAME (its
            // level's span), which only widens when the map's layout actually widens.
            combined_bottom ? 3u
                            : TierAddressableWindow(static_cast<uint32_t>(output_tier)),
            [this, &input_ids, combined_bottom, route_retirement, stable_young_value](
                const BucketMetadata& out_meta) {
                // Publish the output run before CompactRuns resets the consumed
                // slot, so readers never observe a window with neither visible.
                MetadataWriteGuard lock(*this);
                PublishBucketMetadataLocked(out_meta.bucket_id, out_meta);
                if (combined_bottom) {
                    bottom_transition_.active = true;
                    bottom_transition_.new_bucket = static_cast<uint16_t>(
                        out_meta.bucket_number);
                    bottom_transition_.ranges = out_meta.published_key_ranges;
                    bottom_transition_.output_complete = true;
                }
                if (stable_young_value) {
                    young_transitions_.at(*stable_young_value).output_complete = true;
                    run_generation_bindings_[*stable_young_value] =
                        static_cast<uint16_t>(out_meta.bucket_number);
                }
                const uint16_t out_num = static_cast<uint16_t>(out_meta.bucket_number);
                route_retirement->output_route_num =
                    combined_bottom ? bottom_route_value_ : stable_young_value.value_or(out_num);
                for (const std::string& input_id : input_ids) {
                    const uint16_t in_num = static_cast<uint16_t>(
                        bucket_id_allocator_->ParseBucketId(input_id));
                    if (!combined_bottom && in_num != out_num)
                        bucket_route_redirects_[in_num] = out_num;
                }
            },
            c.rewrite ? -1 : static_cast<int>(source_routing_level),
            combined_bottom
                ? static_cast<int>(RoutingLevelForTier(
                      static_cast<uint32_t>(output_tier)))
                : -1,
            on_output_allocated,
            config_.merge_partitions,
            // Seal-frontier route transfer: each sealed-output snapshot replaces the
            // output's metadata entry so reads resolve new-generation routes
            // BEFORE the merge removes the corresponding old routes. Same
            // publish mechanism as on_output_registered above; the commit-time
            // registration later replaces the last snapshot with the final,
            // complete metadata through the identical path.
            [this, combined_bottom, &scan_source_buckets](BucketMetadata seal_meta) {
                // SEAL-SNAPSHOT AUTOPSY LINE + structural check: every published
                // snapshot's shape, so a traced miss can be matched to the exact
                // snapshot the reader saw. Chunks must tile contiguously except
                // at sstable boundaries (non-final sstables pad to 16384).
                if (const char* trace = std::getenv("AXIOM_EAGER_TRACE");
                    trace != nullptr && trace[0] == '1') {
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        struct timespec ts_pub{};
                        clock_gettime(CLOCK_MONOTONIC, &ts_pub);
                        log << "[seal-pub] mono="
                           << (ts_pub.tv_sec + ts_pub.tv_nsec / 1e9)
                           << " bkt=" << seal_meta.bucket_id
                           << " num=" << seal_meta.bucket_number
                           << " ch=" << seal_meta.chunks.size()
                           << " sep=" << seal_meta.chunk_separators.size()
                           << " ids=[";
                        for (uint64_t id : seal_meta.sstable_ids) log << " " << id;
                        log << " ] vpB=" << seal_meta.valid_pages_bitmap.size();
                        size_t bad = 0;
                        for (size_t ci = 0; ci + 1 < seal_meta.chunks.size(); ci++) {
                            const auto& a = seal_meta.chunks[ci];
                            const auto& b = seal_meta.chunks[ci + 1];
                            if (a.end_page_index != b.start_page_index &&
                                b.start_page_index % 16384 != 0) {
                                if (bad < 3)
                                    log << " TILE-VIOLATION ci=" << ci << " ["
                                       << a.start_page_index << "," << a.end_page_index
                                       << ")->[" << b.start_page_index << ","
                                       << b.end_page_index << ")";
                                bad++;
                            }
                        }
                        if (!seal_meta.chunks.empty())
                            log << " span=[" << seal_meta.chunks.front().start_page_index
                               << "," << seal_meta.chunks.back().end_page_index << ")";
                        if (seal_meta.chunk_separators.size() + 1 !=
                            seal_meta.chunks.size())
                            log << " SEP-COUNT-VIOLATION";
                        if (bad) log << " tile_bad=" << bad;
                        log << "\n";
                    });
                }
                MetadataWriteGuard lock(*this);
                PublishCompactionSealLocked(
                    std::move(seal_meta), scan_source_buckets, combined_bottom);
            },
            combined_bottom ? std::optional<uint16_t>(bottom_route_value_)
                            : std::nullopt,
            resident_bottom_value,
            [this, route_retirement](
                const std::vector<std::string>& retired_inputs) {
                if (!route_retirement->begun) {
                    LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                        log << "[tiering] FATAL: route retirement ended without begin"
                                  << std::endl;
                    });
                    std::abort();
                }
                // Suppress retired route identities before publishing their
                // metadata removal. Readers validate the immutable publication
                // after routing and retain physical leases before clearing
                // their hazard. Only the old verification oracle needs the
                // shared/exclusive resolver boundary below.
                const auto visibility_wait_start =
                    std::chrono::steady_clock::now();
                std::chrono::steady_clock::time_point visibility_acquired;
                std::vector<RetiredRunCaches> retired_caches;
                retired_caches.reserve(retired_inputs.size());
                {
#if AXIOM_MERGE_LOCALIZE_VERIFY
                    // Only the old verification oracle needs this boundary.
                    std::unique_lock<std::shared_mutex> lifetime_lock(
                        routed_resolver_lifetime_mutex_);
#endif
                    visibility_acquired = std::chrono::steady_clock::now();
                    // TRLMap is approximate: transferring/removing every live
                    // fingerprint can still leave an alias that decodes to a
                    // retired value.  Make value retirement an exact routing
                    // boundary before its physical metadata disappears.  A
                    // subsequently reused bucket is explicitly suppressed and
                    // then unsuppressed by the fresh-output publication path.
                    // The stable destination identity of a bottom fold may
                    // also be one of its physical inputs, so never suppress it.
                    for (const std::string& id : retired_inputs) {
                        const uint32_t physical = bucket_id_allocator_->ParseBucketId(id);
                        const uint16_t logical = static_cast<uint16_t>(bucket_id_allocator_->RouteValue(physical));
                        if (logical != route_retirement->output_route_num)
                            trl_map_->SetValueReadSuppressed(logical, true);
                    }
                    MetadataWriteGuard metadata_lock(*this);
                    for (const std::string& id : retired_inputs) {
                        RetireBucketMetadataLocked(id, &retired_caches);
                        const uint16_t in_num = static_cast<uint16_t>(
                            bucket_id_allocator_->ParseBucketId(id));
                        bucket_route_redirects_.erase(in_num);
                        bucket_route_range_redirects_.erase(in_num);
                    }
                }
                const auto visibility_released =
                    std::chrono::steady_clock::now();
                for (const auto& caches : retired_caches)
                    DropRetiredRunCaches(caches);
                route_visibility_transitions_.fetch_add(
                    1, std::memory_order_relaxed);
                route_visibility_wait_ns_.fetch_add(
                    static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            visibility_acquired - visibility_wait_start).count()),
                    std::memory_order_relaxed);
                route_visibility_hold_ns_.fetch_add(
                    static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            visibility_released - visibility_acquired).count()),
                    std::memory_order_relaxed);
                // Old immutable metadata owns the physical files. The
                // compactor withdraws recovery authority and schedules their
                // deletion after this visibility boundary, without a wait.
                route_retirement->begun = false;
                RecordDatabaseEvent(
                    DebugFlightKind::kDbRouteRetirementComplete,
                    {route_retirement->output_route_num,
                     retired_inputs.size()});
                const uint64_t active = active_compaction_work_.fetch_sub(
                    1, std::memory_order_relaxed);
                if (active == 0) std::abort();
            },
            [this, route_retirement]() {
                // Protocol marker only. TRLMap mutations are internally
                // synchronized; final retirement supplies the short external
                // visibility boundary.
                if (route_retirement->begun) std::abort();
                route_retirement->begun = true;
                RecordDatabaseEvent(DebugFlightKind::kDbRouteRetirementBegin,
                                    {route_retirement->output_route_num});
                const uint64_t active = active_compaction_work_.fetch_add(
                    1, std::memory_order_relaxed) + 1;
                uint64_t peak = peak_compaction_work_.load(
                    std::memory_order_relaxed);
                while (active > peak &&
                       !peak_compaction_work_.compare_exchange_weak(
                           peak, active, std::memory_order_relaxed)) {}
            },
            bottom_regeneration_keff,
            memory_inputs.empty()
                ? std::function<bool()>([this]() {
                      return shutdown_flag_.load(std::memory_order_acquire);
                  })
                : std::function<bool()>(),
            [this, &input_ids, combined_bottom, route_retirement](
                const BucketMetadata& out_meta) {
                // CompactRuns only invokes this after a complete exact-transfer
                // domain and only for terminal shutdown.  The source metadata
                // and source files never left visibility, so withdrawing the
                // speculative output restores the durable pre-merge topology.
                // The partially changed in-memory TRLMap is intentionally not
                // replayed here: Shutdown is terminal, and Open reconstructs it
                // from the retained per-source .trl witnesses.
                routing_state_requires_reopen_.store(true, std::memory_order_release);
                {
#if AXIOM_MERGE_LOCALIZE_VERIFY
                    // Only the old verification oracle needs this boundary.
                    std::unique_lock<std::shared_mutex> lifetime_lock(
                        routed_resolver_lifetime_mutex_);
#endif
                    MetadataWriteGuard metadata_lock(*this);
                    RetireBucketMetadataLocked(out_meta.bucket_id);
                    const uint16_t out_num = static_cast<uint16_t>(
                        out_meta.bucket_number);
                    for (const std::string& input_id : input_ids) {
                        const uint16_t in_num = static_cast<uint16_t>(
                            bucket_id_allocator_->ParseBucketId(input_id));
                        auto redirect = bucket_route_redirects_.find(in_num);
                        if (redirect != bucket_route_redirects_.end() &&
                            redirect->second == out_num)
                            bucket_route_redirects_.erase(redirect);
                        auto range_redirect = bucket_route_range_redirects_.find(in_num);
                        if (range_redirect != bucket_route_range_redirects_.end() &&
                            range_redirect->second.output == out_num)
                            bucket_route_range_redirects_.erase(range_redirect);
                    }
                    if (combined_bottom && bottom_transition_.active &&
                        bottom_transition_.new_bucket == out_num) {
                        bottom_transition_.active = false;
                        bottom_transition_.output_complete = false;
                        bottom_transition_.old_bucket.reset();
                        bottom_transition_.ranges.clear();
                    }
                }
                route_retirement->begun = false;
                const uint64_t active = active_compaction_work_.fetch_sub(
                    1, std::memory_order_relaxed);
                if (active == 0) std::abort();
            },
            [this, &input_ids, combined_bottom](
                CompactionFragmentCommit&& commit) {
                // Publish destination/source metadata as one immutable view.
                // Concurrent readers retain their selected physical leases.
                // A physical source-prefix
                // retirement then drains preleased readers before CompactRuns
                // unlinks it. View-only whole-level epochs retain those files
                // as recovery inputs, so old snapshots decay by shared ownership
                // without a synchronous reader barrier.
                const auto visibility_wait_start =
                    std::chrono::steady_clock::now();
                std::chrono::steady_clock::time_point visibility_acquired;
                {
#if AXIOM_MERGE_LOCALIZE_VERIFY
                    // Only the old verification oracle needs this boundary.
                    std::unique_lock<std::shared_mutex> lifetime_lock(
                        routed_resolver_lifetime_mutex_);
#endif
                    visibility_acquired = std::chrono::steady_clock::now();
                    MetadataWriteGuard metadata_lock(*this);
                    const uint16_t out_num = static_cast<uint16_t>(
                        commit.output.bucket_number);
                    if (combined_bottom) {
                        bottom_transition_.active = true;
                        bottom_transition_.output_complete = false;
                        bottom_transition_.new_bucket = out_num;
                        bottom_transition_.ranges =
                            commit.output.published_key_ranges;
                    }
                    for (const std::string& input_id : input_ids) {
                        const uint16_t in_num = static_cast<uint16_t>(
                            bucket_id_allocator_->ParseBucketId(input_id));
                        // The stable bottom identity is resolved by
                        // bottom_transition_ above. Ordinary upper-tier input
                        // values still need the same covered-range redirect as
                        // any other progressive compaction after their source
                        // prefixes are physically retired.
                        const bool physical_bottom = combined_bottom &&
                            in_num >= bottom_route_value_ &&
                            in_num <= static_cast<uint16_t>(bottom_route_value_ + 2);
                        if (!physical_bottom) {
                            bucket_route_range_redirects_[in_num] =
                                BucketRangeRedirect{
                                    out_num, commit.output.published_key_ranges};
                        }
                    }
                    // All redirect/range copies above are configuration-sized.
                    // The run-sized images cross their sole ownership boundary
                    // here and move directly into immutable shared publication.
                    PublishBucketMetadataLocked(out_num,
                                                std::move(commit.output));
                    for (auto& source : commit.sources) {
                        const uint16_t source_num = static_cast<uint16_t>(
                            source->bucket_number);
                        PublishBucketMetadataLocked(source_num,
                                                    std::move(source));
                    }
                }
                const auto visibility_released =
                    std::chrono::steady_clock::now();
                route_visibility_transitions_.fetch_add(
                    1, std::memory_order_relaxed);
                route_visibility_wait_ns_.fetch_add(
                    static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            visibility_acquired - visibility_wait_start).count()),
                    std::memory_order_relaxed);
                route_visibility_hold_ns_.fetch_add(
                    static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            visibility_released - visibility_acquired).count()),
                    std::memory_order_relaxed);
            },
            memory_inputs.empty() ? nullptr : &memory_inputs,
            flush_sort_executor_.get(),
            compaction_executor_.get(),
            [this](const std::string& bucket_id)
                -> std::shared_ptr<const BucketMetadata> {
                const uint16_t bucket_num = static_cast<uint16_t>(
                    bucket_id_allocator_->ParseBucketId(bucket_id));
                std::shared_lock<std::shared_mutex> lock(
                    bucket_metadata_mutex_);
                const auto it = bucket_metadata_.find(bucket_num);
                return it == bucket_metadata_.end()
                    ? std::shared_ptr<const BucketMetadata>{}
                    : it->second;
            },
            config_.resident_pipeline_budget_bytes >
                    config_.memtable_pipeline_budget_bytes
                ? memtable_budget_.get() : nullptr,
            source_fusion ? &*source_fusion : nullptr,
            destination_fold && !c.rewrite ? &*destination_fold : nullptr, optional_io.get(), c.same_tier,
            &range_gate, /*io_gate_required_work=*/!c.fold,
            output_tier + 1 == static_cast<int>(bucket_id_allocator_->NumTiers())
                ? TombstoneGcBefore(input_ids) : 0, file_numbers_.get(), &retention,
            config_.merge_operators.get(), filters, c.rewrite,
            [this](MemtableBudgetController::WorkspaceReservation&& reservation) noexcept {
                std::lock_guard<std::mutex> lock(terminal_compaction_memory_mutex_);
                if (terminal_compaction_memory_.size() == terminal_compaction_memory_.capacity())
                    std::abort();
                terminal_compaction_memory_.push_back(std::move(reservation));
            });
        if (filter_publication.owns_lock()) filter_publication.unlock();
        {
            const auto io = optional_io->GetStats();
            MergePace& p = *merge_pace;
            std::lock_guard<std::mutex> lock(p.mutex);
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[merge-pace] source-tier=" << t << " first-source-tier=" << pace_source_tier
                     << " out-tier=" << output_tier
                     << " optional=" << (c.fold ? 1 : 0)
                     << " runway=" << (c.runway ? 1 : 0)
                     << " seconds=" << static_cast<double>(pace_now_ns() - pace_started_ns) / 1e9
                     << " work-bytes=" << merge_work_bytes
                     << " admitted-bytes=" << io.admitted_bytes
                     << " ingested-bytes=" << (ForegroundWriteBytes() - p.ingest0)
                     << " first-slack-bytes=" << (p.first_slack == UINT64_MAX ? 0 : p.first_slack)
                     << " upstream-run-bytes=" << upstream_run_bytes
                     << " peak-running=" << p.peak_running
                     << " serial-admits=" << p.serial_admits
                     << " schedule-admits=" << p.schedule_admits
                     << " share-admits=" << p.share_admits
                     << " close-admits=" << p.close_admits
                     << " ready-admits=" << p.ready_admits
                     << " required-staging-admits=" << p.staging_admits
                     << " rate-samples=" << p.rate_samples
                     << " unlimited-samples=" << p.unlimited_samples
                     << " mean-idle-share=" << (p.rate_samples ? p.idle_sum / p.rate_samples : 1.0)
                     << " removed-runs=" << pace_removed_runs
                     << " max-relief-runs=" << p.max_relief_runs
                     << " mean-relief-bps=" << (p.rate_samples ? p.relief_sum / p.rate_samples : 0.0)
                     << " min-rate=" << p.min_rate << " max-rate=" << p.max_rate
                     << " rate-waits=" << io.rate_waits << " wait-ns=" << io.wait_ns << '\n';
            });
            // Required deep work measures the rate its successors anticipate with.
            const uint64_t elapsed_ns = pace_now_ns() - pace_started_ns;
            if (metadata_opt && !c.fold && t >= 2 && elapsed_ns != 0)
                required_merge_work_bps_.store(static_cast<uint64_t>(
                    static_cast<double>(merge_work_bytes) * 1e9 / static_cast<double>(elapsed_ns)),
                    std::memory_order_relaxed);
        }
        if (optional_io && optional_io->GetStats().capacity != 0) std::abort();
        if (optional_io && optional_io->GetStats().inflight != 0) std::abort();
        if (c.fold) {
            const auto io = optional_io->GetStats();
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[optional-compaction-io] source-tier=" << t
                          << " admitted-payload-bytes=" << io.admitted_bytes
                          << " peak-outstanding-bytes=" << io.peak_inflight
                          << " waits=" << io.waits << " wait-ns=" << io.wait_ns
                          << " required-progress-samples=" << optional_close_samples +
                              optional_dependency_samples + optional_geometry_samples + optional_legacy_samples +
                              required_staging_samples
                          << " close-samples=" << optional_close_samples
                          << " feeder-dependency-samples=" << optional_dependency_samples
                          << " geometry-dependency-samples=" << optional_geometry_samples
                          << " staging-dependency-samples=" << required_staging_samples
                          << " legacy-maintenance-samples=" << optional_legacy_samples
                          << " terminal-share=" << io.share
                          << " rate-waits=" << io.rate_waits
                          << " rate-limited=" << io.byte_rate.has_value()
                          << " terminal-bytes-per-sec=" << io.byte_rate.value_or(0) << '\n';
            });
        }

        // Input metadata and redirects retire atomically inside the reader
        // epoch barrier above. Keeping a second, post-return redirect cleanup
        // created a resolve->probe gap in which an old ID lost its redirect.

        if (!error && metadata_opt.has_value()) {
            if (optional_l0_generation != 0)
                if (scan_optional_l0_generation_.compare_exchange_strong(
                        optional_l0_generation, 0, std::memory_order_relaxed))
                    scan_optional_l0_resident_pages_.store(0, std::memory_order_relaxed);
            if (destination_fold) {
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << (oversized_bottom_fold
                                  ? "[tiering] rolling-oversized-fold-commit source-tier="
                                  : t + 3u == num_tiers ? "[tiering] preterminal-fold-commit source-tier="
                                  : "[tiering] upper-resident-fold-commit source-tier=") << t
                              << " out=" << metadata_opt->bucket_id
                              << " retired-resident=" << destination_fold->resident_value
                              << " bottom-untouched=" << !oversized_bottom_fold << '\n';
                });
            }
            if (source_fusion)
                upper_cohort_fusions_.fetch_add(1, std::memory_order_relaxed);
            if (c.exact_carry) {
                exact_cohort_carries_.fetch_add(1, std::memory_order_relaxed);
                uint32_t previous_tier = exact_carry_largest_committed_source_tier_.load(
                    std::memory_order_relaxed);
                while (previous_tier < t && !exact_carry_largest_committed_source_tier_.compare_exchange_weak(
                    previous_tier, static_cast<uint32_t>(t), std::memory_order_relaxed)) {}
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << "[tiering] exact-carry-commit source-tier=" << t
                              << " out=" << metadata_opt->bucket_id
                              << " bypassed-intermediate-records-upper-bound=" << carry_bypassed_records_bound
                              << " bypassed-input-sst-bytes=" << fusion_upper_bytes << '\n';
                });
            }
            {
                MetadataWriteGuard lock(*this);
                if (combined_bottom) {
                    bottom_resident_bucket_ = static_cast<uint16_t>(
                        metadata_opt->bucket_number);
                    bottom_transition_.active = false;
                    bottom_transition_.output_complete = false;
                    bottom_transition_.old_bucket.reset();
                    bottom_transition_.ranges.clear();
                }
                if (stable_young_value) young_transitions_.erase(*stable_young_value);
                // Inputs already left visibility before CompactRuns freed
                // their IDs. A second ID-only retirement could erase a new
                // flush which has since reused one of those slots.
            }
            // This timestamp guards closing the open L0 generation. An upper
            // disk merge changes no L0 state and must not postpone that close.
            if (t == 0 || fusion_l0_generation) NoteWriteActivity();
            RecordDatabaseEvent(DebugFlightKind::kDbMergeCommit,
                {static_cast<uint64_t>(t), static_cast<uint64_t>(output_tier),
                 metadata_opt->bucket_number, combined_bottom ? 1u : 0u,
                 input_ids.size()});
            if (config_.verbose_tiering) {
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << "[tiering] merge commit: tier " << t << " -> "
                              << metadata_opt->bucket_id << std::endl;
                });
            }
            if (!fused_sets.empty()) {
                const size_t fused_count = fused_sets.size();
                std::vector<MemtableSet*> retired_sets;
                retired_sets.reserve(fused_count);
                for (const auto& item : fused_sets) retired_sets.push_back(item.first);
                {
                    std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
                    auto readable = PrepareReadableMemoryLocked(nullptr, retired_sets.data(), retired_sets.size());
                    for (const auto& item : fused_sets) {
                        flushing_sets_.erase(
                            std::remove(flushing_sets_.begin(),
                                        flushing_sets_.end(), item.first),
                            flushing_sets_.end());
                    }
                    readable.Commit();
                }
                // Output metadata and routes are authoritative now. Only at
                // this point may readers lose the in-memory fallback and WALs
                // become unnecessary for recovery.
                for (const auto& item : fused_sets) {
                    WaitForMemtableSetUsers(item.first);
                    delete item.first;
                    const size_t old_immutable =
                        immutable_memtable_sets_.fetch_sub(
                            1, std::memory_order_acq_rel);
                    if (old_immutable == 0) std::abort();
                }
                const size_t old_flushes = in_flight_flushes_.fetch_sub(
                    fused_count, std::memory_order_relaxed);
                if (old_flushes < fused_count) std::abort();
                fused_l0_promotions_.fetch_add(1, std::memory_order_relaxed);
                fused_sets.clear();
                AdvanceWalCoverage();
                flush_backlog_cv_.notify_all();
                flush_complete_cv_.notify_all();
                shutdown_io_.NotifyAdmissionWaiters();
            }
            // No eager supersede pass (removed by design, 2026-07-22): a stale
            // deeper copy and its route live and die together under plain
            // compaction — when the older run is eventually merged, Compact's
            // old_values removes the route whether the copy wins or loses the
            // dedup, standard LSM duplicate reclamation. Leaving them alone
            // bounds entries/key by the LSM's space amplification (~1.03-1.1),
            // which the K governor absorbs (it sizes off real entry counts),
            // and makes entries==disk-KVs exact BY CONSTRUCTION. The eager
            // sweep bought only that few-percent entry inflation and cost
            // .trl segment loads + decompression + removal storms per merge.
            // Record the realized dedup ratio for the next birth into this
            // tier (see tier_dedup_ratio_). Output gain = count delta on the
            // output level (it may hold prior outputs).
            if (merge_inputs_n > 0 && merge_out_li >= 0 && trl_map_ != nullptr) {
                const uint64_t out_now = trl_map_->GetLevelPackedEntryCount(
                    static_cast<uint32_t>(merge_out_li));
                const uint64_t gained = (destination_fold || c.same_tier)
                    ? out_now
                    : (out_now > merge_out_prev_n ? out_now - merge_out_prev_n : 0);
                if (gained > 0) {
                    double r = static_cast<double>(gained) /
                               static_cast<double>(merge_inputs_n);
                    if (r < 0.1) r = 0.1;
                    if (r > 1.0) r = 1.0;
                    tier_dedup_ratio_[merge_out_tier < 16 ? merge_out_tier : 15]
                        .store(r, std::memory_order_relaxed);
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << "[gb-ratio] tier=" << merge_out_tier
                                  << " gained=" << gained << " inputs="
                                  << merge_inputs_n << " r=" << r << std::endl;
                    });
                }
            }
            // The successful whole-tier retirement leaves the source routing
            // level empty while its source/destination tier reservations are
            // still held. Widen it now, before unclaim lets an upstream merge
            // publish a new run into the just-emptied tier. This is the
            // Tail-v1 must finish its staged 2->4 / 4->8 regrade. Front-v2
            // never changes an occupied tier's identity or value width.
            if (!geometric_front_insertion_enabled_ && !c.same_tier && !c.rewrite)
                RegradeEmptiedTier(static_cast<uint32_t>(t));
            if (config_.rolling_bottom)
                for (uint32_t tier : fused_upstream_tiers) RegradeEmptiedTier(tier);
            unclaim();
            // Event-driven joints: this commit freed the input tier's ids
            // (unblocks the flush gate / L0 id waiters when t == 0) and may
            // have made the next cascade step eligible (a full t+1 with a
            // full t above it). Notify both waiters; their timeout fallbacks
            // cover the pre-commit races.
            tier_ids_cv_.notify_all();
            compaction_cv_.notify_all();
            // AdvanceWalCoverage records a sticky error rather than throwing.
            // Do not label this recovery owner successful after that refusal.
            if (!wal_error_.load(std::memory_order_acquire) && !shutdown_io_.error())
                retry_job.Complete();
            return true;
        }

        // EAGAIN is the explicit untouched-admission result (output ID,
        // staging migration or value-width refresh). Try the next candidate
        // this pass; a deeper drain can release that dependency.
        if (error == std::errc::resource_unavailable_try_again) {
            // No output was admitted: an ID, staging migration or value-width
            // refresh is still owned elsewhere. Releasing this untouched claim
            // changes none of those dependencies. Broadcasting here makes idle
            // coordinators wake and refuse one another indefinitely. Continue
            // to other candidates; real publication/retirement notifications
            // and the unchanged worker poll interval retry this dependency.
            static std::atomic<uint64_t> id_waits{0};
            const uint64_t n = id_waits.fetch_add(1, std::memory_order_relaxed);
            if (n % 200 == 0) {
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << "[tiering] tier " << t << " output admission wait (event "
                              << n << "; ID or routing dependency pending)" << std::endl;
                });
            }
            unclaim(false);
            continue;
        }
        if (error == std::errc::operation_canceled &&
            shutdown_flag_.load(std::memory_order_acquire)) {
            unclaim();
            return false;
        }
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "Compaction of tier " << t << " failed: " << error.message()
                      << " inputs=[";
            for (const auto& bid : input_ids) log << " " << bid;
            log << " ] output_tier=" << output_tier << std::endl;
        });
        // Failed-step environmental retries remain inside CompactRuns, where
        // the exact buffers and publication state are retained. An error that
        // escaped that owner must never restart the whole job: earlier output
        // fragments or route changes may already be authoritative.
        if (error == std::errc::no_space_on_device) {
            // Forensics at the failing instant (this instrumentation convicted
            // the host: f_bavail=391.62 GiB at a refused write, 2026-07-23).
            struct statvfs vfs {};
            if (axiom::storage::statvfs(config_.data_directory.c_str(), &vfs) == 0) {
                const double gib = static_cast<double>(vfs.f_frsize) / (1ull << 30);
                LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                    log << "ENOSPC-forensics: statvfs at failure: f_bavail="
                              << static_cast<double>(vfs.f_bavail) * gib << " GiB, f_bfree="
                              << static_cast<double>(vfs.f_bfree) * gib << " GiB, f_files free="
                              << vfs.f_ffree << std::endl;
                });
            }
        }
        // The claim guard releases input/tier ownership only after the owner
        // is terminal. Post-producer errors latch inside CompactRuns before
        // its route/workspace guards run; this also handles preflight errors.
        if (!error || IoErrnoIsBug(error.value()))
            FailInvariant("compaction-returned-error", &shutdown_io_);
        FailIoTerminal(error.value(), "compaction-returned-error", &shutdown_io_);
    }
    return false;
}

bool Database::EnsureTierExists(uint32_t tier) {
    const size_t allocated_tiers = bucket_id_allocator_->NumTiers();
    if (tier < allocated_tiers) return true;
    LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
        log << "[tiering] FATAL: output tier was not established at its "
                     "geometric boundary: requested="
                  << tier << " allocator=" << allocated_tiers << std::endl;
    });
    return false;
}

std::error_code Database::PersistTierLayout(uint32_t active_graded_tiers) const {
    const std::string path = config_.data_directory + "/layout.meta";
    const std::string temp = path + ".tmp";
    const std::string record = config_.rolling_bottom
        ? "format=graded-bottom-v1 k_l0=" + std::to_string(config_.k_l0) +
              " k_general=" + std::to_string(config_.k_general) +
              " l0gens=" + std::to_string(config_.l0_max_generations) +
              " active_tiers=" + std::to_string(active_graded_tiers) + "\n"
        :
        std::string(geometric_front_insertion_enabled_
                        ? "format=geometric-front-v2 k_l0="
                        : "format=geometric-v1 k_l0=") +
        std::to_string(config_.k_l0) +
        " k_general=" + std::to_string(config_.k_general) +
        " l0gens=" + std::to_string(config_.l0_max_generations) +
        " active_graded=" + std::to_string(active_graded_tiers) +
        " bottom_target=3/4" +
        (geometric_front_insertion_enabled_
             ? " guard_source_max_seq=" +
                   (front_deepening_source_max_seq_
                        ? std::to_string(*front_deepening_source_max_seq_)
                        : std::string("none")) +
                   " horizon_keff=" +
                   std::to_string(front_regeneration_keff_floor_) +
                   " leaf_capacity=" +
                   std::to_string(front_leaf_capacity_entries_)
             : std::string()) +
        "\n";
    const auto saved_error = [] { return std::error_code(errno ? errno : EIO, std::system_category()); };
    const int fd = storage::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return saved_error();
    size_t done = 0;
    std::error_code error;
    while (done < record.size()) {
        const ssize_t n = storage::write(fd, record.data() + done, record.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            error = n < 0 ? saved_error() : std::error_code(EIO, std::system_category());
            break;
        }
        done += static_cast<size_t>(n);
    }
    if (!error && storage::fsync(fd) != 0) error = saved_error();
    if (storage::close(fd) != 0 && !error) error = saved_error();
    if (error) return error;
    if (storage::rename(temp.c_str(), path.c_str()) != 0) return saved_error();
    const int directory = storage::open(config_.data_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0) return saved_error();
    if (storage::fsync(directory) != 0) error = saved_error();
    if (storage::close(directory) != 0 && !error) error = saved_error();
    // No in-place barrier retry can prove recovery from consumed writeback
    // errors. Callers retain the first errno and require terminal reopen.
    return error;
}

bool Database::DeepenBeforeBottom(uint64_t expected_geometry_epoch) try {
    if (!geometric_deepening_enabled_) return false;
    std::lock_guard<std::mutex> grow(tier_grow_mutex_);
    std::lock_guard<std::mutex> compacting(compacting_mutex_);
    if (tier_geometry_epoch_.load(std::memory_order_acquire) !=
            expected_geometry_epoch ||
        in_flight_compactions_.load(std::memory_order_acquire) != 0 ||
        !merging_tiers_.empty() ||
        (geometric_front_insertion_enabled_
             ? !geometric_deepening_pending_.load(std::memory_order_acquire)
             : !BottomShouldDeepen()))
        return false;

    const size_t old_num_tiers = bucket_id_allocator_->NumTiers();
    const uint32_t new_tier = geometric_front_insertion_enabled_
        ? 1u : static_cast<uint32_t>(old_num_tiers - 1);
    std::optional<uint64_t> source_max_seq;
    if (geometric_front_insertion_enabled_) {
        const uint32_t source_tier = static_cast<uint32_t>(old_num_tiers - 2u);
        const auto source_runs =
            bucket_id_allocator_->GetCompleteRunsInTier(source_tier);
        for (const auto& run : source_runs) {
            if (!source_max_seq || run.max_seq > *source_max_seq)
                source_max_seq = run.max_seq;
        }
        if (!source_max_seq ||
            (front_deepening_source_max_seq_ &&
             *front_deepening_source_max_seq_ == *source_max_seq)) {
            geometric_deepening_pending_.store(false,
                                                std::memory_order_release);
            return false;
        }
    }
    const auto layout = trl_map_->GetLevelLayout();
    if (layout.size() >= kTrlMaxLevels) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[tiering] FATAL: geometric depth exhausted TRL level "
                         "capacity at bottom deepening boundary" << std::endl;
        });
        FailIoTerminal(EOVERFLOW, "geometric-depth-capacity", &shutdown_io_);
    }

    uint32_t max_id = 0;
    for (uint32_t tier = 0; tier < old_num_tiers; ++tier)
        max_id = std::max(max_id, bucket_id_allocator_->TierRange(tier).second);
    if (max_id >= UINT16_MAX ||
        config_.k_general > static_cast<uint32_t>(UINT16_MAX) - max_id) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[tiering] FATAL: geometric depth exhausted uint16 route "
                         "value space at bottom deepening boundary" << std::endl;
        });
        FailIoTerminal(EOVERFLOW, "geometric-value-capacity", &shutdown_io_);
    }
    const uint32_t value_base = max_id + 1u;
    // A front insertion changes physical fanout, not database cardinality.
    // Persist the K contract already justified by the observed population so
    // crash recovery cannot regress it, but never manufacture the next K bit
    // merely because the tier tree gained a level.  Advancing this value by
    // one made a 1B database behave like its population had doubled: the
    // cardinality governor required K35 while geometric birth forced K36 and
    // turned an otherwise ordinary bottom fold into a full-route refresh.
    uint32_t prospective_horizon = front_regeneration_keff_floor_;
    if (geometric_front_insertion_enabled_) {
        const uint64_t bottom_entries = std::max<uint64_t>(
            1, trl_map_->GetLevelPackedEntryCount(bottom_routing_level_));
        const uint32_t current_contract = trl_map_->ContractKeffForLevel(
            bottom_routing_level_, bottom_entries, {}, false);
        prospective_horizon = std::min<uint32_t>(
            64u, std::max(front_regeneration_keff_floor_, current_contract));

        // The displaced tier immediately below L0 contains the same class of
        // runs the new front will receive. Scale its measured full-cohort
        // population by the fanout ratio instead of guessing from bytes or a
        // benchmark target. Deeper lifetime capacities follow mechanically
        // from their run fanouts (leaf, leaf*K2, leaf*K2*K3, ...).
        const uint32_t displaced_li = RoutingLevelForTier(1u);
        const uint64_t displaced_entries = std::max<uint64_t>(
            1, trl_map_->GetLevelPackedEntryCount(displaced_li));
        const uint64_t displaced_fanout = std::max<uint32_t>(
            1u, RunsPerMergeForTier(1u));
        uint64_t scaled_leaf = UINT64_MAX;
        if (displaced_entries <=
            (UINT64_MAX - (displaced_fanout - 1u)) / config_.k_general) {
            scaled_leaf =
                (displaced_entries * config_.k_general +
                 displaced_fanout - 1u) / displaced_fanout;
        }
        front_leaf_capacity_entries_ = std::max(
            front_leaf_capacity_entries_, scaled_leaf);
    }

    TRLMap::LevelConfig cfg;
    uint32_t birth_bsp = static_cast<uint32_t>(
        std::clamp(config_.trlmap_bit_space_power, 10, 63));
    if (geometric_front_insertion_enabled_ &&
        front_leaf_capacity_entries_ != 0) {
        // Born at the split the governor would choose for the level's
        // lifetime capacity at the prospective K.
        birth_bsp = TRLMap::MemoryOptimalBitSpacePower(
            front_leaf_capacity_entries_, prospective_horizon);
    }
    cfg.bitSpacePower = static_cast<uint8_t>(birth_bsp);
    const uint32_t seed_la = static_cast<uint32_t>(
        std::clamp(config_.trlmap_lookahead_bits, 1, 255));
    const uint32_t horizon_la = prospective_horizon > cfg.bitSpacePower
        ? prospective_horizon - cfg.bitSpacePower : 1u;
    cfg.lookaheadBits = static_cast<uint8_t>(std::clamp<uint32_t>(
        geometric_front_insertion_enabled_ ? horizon_la : seed_la,
        1u, std::min<uint32_t>(255u, 64u - cfg.bitSpacePower)));
    const uint32_t routable_runs = geometric_front_insertion_enabled_
        ? config_.k_general : 2u;
    cfg.valueBits = BitsForRange(routable_runs);
    cfg.valueMin = static_cast<uint16_t>(value_base);
    cfg.valueMax = static_cast<uint16_t>(value_base + routable_runs - 1u);

    // Durability order: fsync then publish the empty TRL range, then expose
    // its allocator range, then atomically advance layout.meta. A crash before
    // the last step recovers depth from trlmap_layout.log; a crash after it has
    // both structures. No output may allocate from the tier before all three.
    std::error_code expansion_error;
    auto expansion = bucket_id_allocator_->PrepareTierExpansion(
        new_tier, config_.k_general, expansion_error);
    if (!expansion)
        FailIoTerminal(expansion_error.value(), "geometric-range-reservation", &shutdown_io_);
    expansion.MayBeDurable();
    if (!trl_map_->AddLevel(cfg)) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[tiering] FATAL: could not durably append geometric TRL "
                         "level" << std::endl;
        });
        FailInvariant("geometric-invalid-level", &shutdown_io_);
    }
    const uint32_t appended_level = static_cast<uint32_t>(layout.size());
    if (geometric_front_insertion_enabled_) {
        front_regeneration_keff_floor_ = prospective_horizon;
        trl_map_->SetRegenerationKeffFloor(
            front_regeneration_keff_floor_);
    }
    const uint32_t inserted = expansion.Commit();
    if (inserted != new_tier) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[tiering] FATAL: allocator inserted geometric tier at "
                      << inserted << " expected " << new_tier << std::endl;
        });
        FailIoTerminal(EOVERFLOW, "geometric-allocator-refusal", &shutdown_io_);
    }
    const uint32_t active_graded = static_cast<uint32_t>(
        bucket_id_allocator_->NumTiers() - 1);
    if (geometric_front_insertion_enabled_)
        front_deepening_source_max_seq_ = source_max_seq;
    if (const auto error = PersistTierLayout(active_graded))
        FailIoTerminal(error.value(), "geometric-layout-publication", &shutdown_io_);
    tier_geometry_epoch_.fetch_add(1, std::memory_order_release);
    geometric_deepenings_.fetch_add(1, std::memory_order_relaxed);
    geometric_deepening_pending_.store(false, std::memory_order_release);
    RecordDatabaseEvent(DebugFlightKind::kDbGeometricLevelBirth,
        {new_tier, appended_level, cfg.valueMin, cfg.valueMax,
         cfg.bitSpacePower, cfg.lookaheadBits,
         bucket_id_allocator_->NumTiers()});
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[tiering] "
                  << (geometric_front_insertion_enabled_
                          ? "geometric-front-deepen" : "geometric-deepen")
                  << " active-graded=" << active_graded << " shape=";
        for (uint32_t tier = 0; tier < active_graded; ++tier) {
            if (tier) log << ',';
            log << RunsPerMergeForTier(tier);
        }
        log << ",1";
        if (!geometric_front_insertion_enabled_) {
            log << " target-shape=";
            for (uint32_t tier = 0; tier < active_graded; ++tier) {
                if (tier) log << ',';
                log << RunsPerMergeForTierOf(tier, active_graded);
            }
            log << ",1";
        }
        log << " bottom-share-target=3/4"
                  << (geometric_front_insertion_enabled_
                          ? " trigger=guaranteed-post-fold horizon-keff=" +
                                std::to_string(front_regeneration_keff_floor_) +
                                " leaf-capacity=" +
                                std::to_string(front_leaf_capacity_entries_) +
                                " front-bsp=" +
                                std::to_string(static_cast<unsigned>(
                                    cfg.bitSpacePower))
                          : "")
                  << std::endl;
    });
    return true;
} catch (const std::bad_alloc&) {
    FailIoTerminal(ENOMEM, "geometric-layout-allocation", &shutdown_io_);
}

void Database::RegradeEmptiedTier(uint32_t tier) {
    if (!geometric_deepening_enabled_ || tier == 0) return;
    std::lock_guard<std::mutex> grow(tier_grow_mutex_);
    const uint32_t active_graded = static_cast<uint32_t>(
        bucket_id_allocator_->NumTiers() - (config_.rolling_bottom ? 0u : 1u));
    if (tier >= active_graded) return;
    const uint32_t current = TierAddressableWindow(tier);
    const uint32_t desired = RunsPerMergeForTierOf(tier, active_graded);
    if (desired <= current) return;
    const uint32_t level = RoutingLevelForTier(tier);
    if (trl_map_->GetLevelPackedEntryCount(level) != 0) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "[tiering] FATAL: attempted to regrade nonempty tier="
                      << tier << " routes="
                      << trl_map_->GetLevelPackedEntryCount(level) << std::endl;
        });
        std::abort();
    }
    if (!trl_map_->WidenLevelValueSpace(level, desired)) {
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[tiering] geometric-regrade deferred tier=" << tier
                      << " runs=" << current << "->" << desired << std::endl;
        });
        return;
    }
    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
        log << "[tiering] geometric-regrade tier=" << tier
                  << " runs=" << current << "->" << desired << std::endl;
    });
}

Database::MetadataWriteGuard::MetadataWriteGuard(Database& db)
    : db_(db), exceptions_(std::uncaught_exceptions()), lock_(db.bucket_metadata_mutex_) {}

Database::MetadataWriteGuard::~MetadataWriteGuard() noexcept(false) {
    // Failed mutations retain the preceding reader image. Successful writer
    // scopes publish all bindings, redirects, range images and physical leases
    // together. Never expose a half-written metadata transaction to readers.
    if (std::uncaught_exceptions() == exceptions_)
        retired_ = db_.PublishReadMetadataLocked();
    lock_.unlock();
    // retired_ is destroyed after unlocking; releasing files/cache owners must
    // not extend the global metadata publication critical section.
}

Database::ReadMetadataDomain::Retired Database::PublishReadMetadataLocked() {
    auto view = std::make_unique<PublishedReadMetadata>();
    view->buckets = bucket_metadata_;
    view->ranges = range_tombstone_runs_;
    view->redirects = bucket_route_redirects_;
    view->range_redirects = bucket_route_range_redirects_;
    view->scan_redirects = bucket_scan_range_redirects_;
    view->young = young_transitions_;
    view->bindings = run_generation_bindings_;
    view->bottom = bottom_transition_;
    view->resident = bottom_resident_bucket_;
    view->pending_flush = read_pending_flush_;
    view->pending_merge = read_pending_merge_;
    return read_metadata_.Publish(std::move(view));
}

void Database::PublishBucketMetadataLocked(const std::string& bucket_id, BucketMetadata md) {
    // The metadata already carries its own number, so no parse and no dependency
    // on bucket_id_allocator_ -- which matters because LoadBucketMetadata()
    // publishes during construction and must not assume the allocator exists yet.
    (void)bucket_id;
    const auto num = static_cast<uint16_t>(md.bucket_number);
    PublishBucketMetadataLocked(num, std::move(md));
}

void Database::PublishBucketMetadataLocked(uint16_t bucket_num, BucketMetadata md) {
    // Charge the immutable object and its shared-owner control block to the
    // same exact ledger as every dynamic field it owns.  Using make_shared
    // here left the BucketMetadata object itself in the residual malloc pool.
    auto shared = std::allocate_shared<BucketMetadata>(
        BucketMetadataAllocator<BucketMetadata>{}, std::move(md));
    PublishBucketMetadataLocked(bucket_num, std::move(shared));
}

void Database::PublishBucketMetadataLocked(
    uint16_t bucket_num, std::shared_ptr<BucketMetadata> md) {
    if (md == nullptr || md->bucket_number != bucket_num) {
        LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
            log << "FATAL: invalid shared BucketMetadata publication"
                      << std::endl;
        });
        std::abort();
    }
    md->CacheNumPagesForPublication();
    const auto sequence = bucket_id_allocator_
        ? bucket_id_allocator_->GetRunSeqRange(bucket_num) : std::nullopt;
    md->published_max_seq = md->pending_compaction_max_seq.value_or(
        sequence ? sequence->second : md->record_max_seq);
    const uint64_t new_pages = static_cast<uint64_t>(md->num_pages());
    const size_t new_chunks = md->chunks.size();
    const size_t new_sstables = md->sstable_ids.size();
    const size_t new_ranges = md->published_key_ranges.size();
    auto it = bucket_metadata_.find(bucket_num);
    const bool replacing = it != bucket_metadata_.end();
    if (replacing) {
        if (md->file_number != it->second->file_number)
            throw std::logic_error("physical run replaced without metadata retirement");
        md->fd_cache_incarnation = it->second->fd_cache_incarnation;
        md->physical_files = it->second->physical_files;
    } else {
        if (next_fd_cache_incarnation_ == 0) {
            LogDiagnostic(LogLevel::Error, "database", [&](std::ostream& log) {
                log << "FD-cache bucket incarnation exhausted; reopen required"
                          << std::endl;
            });
            // Zero is the exhausted sentinel after the last valid identity.
            // Never reuse an old cache identity or install a physical owner
            // without one. The metadata writer guard retains the preceding
            // reader image; joined producer cleanup preserves disk authority.
            FailIoTerminal(EOVERFLOW, "metadata-incarnation-exhausted", &shutdown_io_);
        }
        md->fd_cache_incarnation = next_fd_cache_incarnation_++;
        md->physical_files.reset();
    }
    if (!md->physical_files) {
        const auto incarnation = md->fd_cache_incarnation;
        md->physical_files = std::allocate_shared<PhysicalRunFiles>(
            TrackedHeapAllocator<PhysicalRunFiles, TrackedHeapTag::kPhysicalFiles>{},
            config_.data_directory, md->bucket_id, md->file_number, physical_file_stats_,
            [fds = std::weak_ptr<FdCache>(fd_cache_),
             mount = storage_mount_, incarnation](uint64_t sstable) {
                // Mount ownership keeps pool names valid through the last
                // physical reader. The callback borrows nothing from Database.
                // The page cache is deliberately not told: an unlinked file's
                // (incarnation, sstable) identity is never reused, so its pages
                // can never hit and CLOCK evicts them (see page_cache.h).
                (void)mount;
                if (auto cache = fds.lock()) cache->DropFile({incarnation, sstable});
            });
    }
    // A trimmed source must get its own suffix bound, not perpetuate the
    // predecessor's full-run lease. Retire is called only after publication.
    const size_t readable_files = md->sstable_ids.empty()
        ? (new_pages == 0 ? 0 : (new_pages - 1) / BucketMetadata::PAGES_PER_SSTABLE + 1)
        : md->sstable_ids.size();
    try {
        md->physical_view = md->physical_files->PinOpened(
            md->sstable_ids.empty() ? nullptr : md->sstable_ids.data(), readable_files);
    } catch (const std::system_error& error) {
        // Publication has not changed the visible image. Its failed view has
        // already returned every new descriptor; retain durable sources and
        // notify the ordinary database failure owner before producer unwind.
        FailIoTerminal(error.code().value(), "metadata-open-published-files", &shutdown_io_);
    } catch (const std::bad_alloc&) {
        FailIoTerminal(ENOMEM, "metadata-open-published-files", &shutdown_io_);
    }
    std::shared_ptr<const BucketMetadata> shared = std::move(md);
    const auto range_image = shared->range_tombstones;
    // Allocate both map slots before changing either visible image. If one
    // allocation fails, readers must retain the complete preceding version.
    bool inserted = false;
    if (!replacing) {
        auto slot = bucket_metadata_.try_emplace(bucket_num, BucketMetadataPtr{});
        it = slot.first; inserted = slot.second;
    }
    try {
        if (range_image) range_tombstone_runs_.try_emplace(bucket_num, RangeTombstoneImage::Ptr{});
    } catch (...) {
        if (inserted) bucket_metadata_.erase(bucket_num);
        throw;
    }
    if (replacing) {
        // Re-publish of a live id (recovery/reload): discount the old extent
        // first. Readers already holding the old pointer keep a valid object —
        // it is immutable and outlives them by refcount, not by this lock.
        disk_pages_total_.fetch_sub(static_cast<uint64_t>(it->second->num_pages()),
                                    std::memory_order_relaxed);
    }
    // Publication is serialized by bucket_metadata_mutex_. Include the source
    // envelope as well as physical records so range-only/progressive outputs
    // and legacy runs remain conservative. A failed or retired publication may
    // leave a high bound, which only forfeits the conflict-check shortcut.
    published_record_max_seq_.store(std::max(
        published_record_max_seq_.load(std::memory_order_relaxed),
        std::max(shared->record_max_seq, shared->published_max_seq)),
        std::memory_order_release);
    it->second = std::move(shared);
    disk_pages_total_.fetch_add(new_pages, std::memory_order_relaxed);
    if (range_image) range_tombstone_runs_[bucket_num] = range_image;
    else range_tombstone_runs_.erase(bucket_num);
    RecordDatabaseEvent(DebugFlightKind::kDbMetadataPublish,
        {bucket_num, replacing ? 1u : 0u, new_pages, new_chunks,
         new_sstables, new_ranges});
}

void Database::PublishCompactionSealLocked(
    BucketMetadata seal_meta,
    const std::vector<uint16_t>& input_buckets, bool combined_bottom) {
    // The caller holds bucket_metadata_mutex_ exclusively. CompactRuns has
    // drained/fsynced the represented SST bytes before reaching this callback;
    // each published interval contains the merged prefix of ALL its inputs.
    // Publish coverage and its immutable destination in the same scan snapshot.
    // No input is unlinked, no lease is drained and no point route is changed.
    const uint16_t output = static_cast<uint16_t>(seal_meta.bucket_number);
    // The seal callback transfers its completed image: copying it here kept
    // another full set of metadata arrays alive under both publication locks.
    PublishBucketMetadataLocked(output, std::move(seal_meta));
    if (combined_bottom) {
        bottom_transition_.active = true;
        bottom_transition_.new_bucket = output;
        bottom_transition_.ranges =
            bucket_metadata_.at(output)->published_key_ranges;
    }
    for (auto& [value, transition] : young_transitions_)
        if (transition.new_bucket == output)
            transition.ranges = bucket_metadata_.at(output)->published_key_ranges;
    for (uint16_t source : input_buckets) {
        const bool physical_bottom = combined_bottom &&
            source >= bottom_route_value_ &&
            source <= static_cast<uint16_t>(bottom_route_value_ + 2);
        if (source != output && !physical_bottom)
            bucket_scan_range_redirects_[source] = output;
    }
}

void Database::ClearCompactionScanCoverageLocked(uint16_t output_bucket) {
    for (auto it = bucket_scan_range_redirects_.begin();
         it != bucket_scan_range_redirects_.end();) {
        if (it->second == output_bucket)
            bucket_scan_range_redirects_.erase(it++);
        else
            ++it;
    }
}

void Database::RetireBucketMetadataLocked(const std::string& bucket_id,
                                          std::vector<RetiredRunCaches>* deferred) {
    RetireBucketMetadataLocked(
        static_cast<uint16_t>(bucket_id_allocator_->ParseBucketId(bucket_id)),
        deferred);
}

void Database::DropRetiredRunCaches(const RetiredRunCaches& run) {
    // Only descriptors are released here. A retired incarnation is never
    // reissued, so its cached pages can never hit; CLOCK evicts them.
    fd_cache_->DropIncarnation(run.incarnation);
}

void Database::RetireBucketMetadataLocked(uint16_t bucket_num,
                                          std::vector<RetiredRunCaches>* deferred) {
    range_tombstone_runs_.erase(bucket_num);
    for (auto it = run_generation_bindings_.begin(); it != run_generation_bindings_.end();) {
        if (it->second == bucket_num) run_generation_bindings_.erase(it++);
        else ++it;
    }
    // Remove both outgoing and incoming scan-only bindings, even when an
    // idempotent rollback finds the metadata already absent. A reused numeric
    // bucket id must never inherit coverage from the previous incarnation.
    bucket_scan_range_redirects_.erase(bucket_num);
    ClearCompactionScanCoverageLocked(bucket_num);
    auto it = bucket_metadata_.find(bucket_num);
    if (it == bucket_metadata_.end()) return;  // already retired; counter untouched
    const uint64_t retired_pages = static_cast<uint64_t>(it->second->num_pages());
    disk_pages_total_.fetch_sub(static_cast<uint64_t>(it->second->num_pages()),
                                std::memory_order_relaxed);
    // Drop the run's cached fds before its files are unlinked: they keep the
    // files' blocks allocated otherwise. Pinned fds are doomed and closed by
    // their last releaser, so in-flight preads still complete safely. Neither
    // drop depends on the resolver locks, so a caller holding them defers it.
    const RetiredRunCaches caches{it->second->bucket_number,
                                  it->second->fd_cache_incarnation};
    if (deferred != nullptr) deferred->push_back(caches);
    else DropRetiredRunCaches(caches);
    // Erasing drops this map's reference only: a reader mid-probe on the retired
    // run holds its own, so its in-flight page reads stay valid to completion.
    bucket_metadata_.erase(it);
    RecordDatabaseEvent(DebugFlightKind::kDbMetadataRetire,
                        {bucket_num, retired_pages});
}

size_t Database::AdaptiveSetBytes() const {
    // ONE relaxed load. This runs inside the rotation critical section (under the
    // global active_set_mutex_), so it must never touch bucket_metadata_mutex_ —
    // readers hold that shared across O_DIRECT page reads, which turned rotation
    // into a disk-latency-bound stall for every writer. See disk_pages_total_.
    const double base = static_cast<double>(config_.num_memtables) *
                        static_cast<double>(config_.max_memtable_size);
    // Under a hard physical pipeline budget this is the preferred per-set
    // reservation, not an equal share. NewMemtableSet grants up to this logical
    // set target from current byte headroom and may shrink the physical cap to
    // preserve overlap. Keeping the target stationary prevents database size
    // from inflating the preferred reservation; each granted cap still sizes
    // that generation's fixed slot and record geometry independently.
    if (config_.memtable_pipeline_budget_bytes != 0)
        return static_cast<size_t>(base);
    // Fixed: run sizes stay stationary so the level geometry holds (see fixed_run_size).
    if (config_.fixed_run_size) return static_cast<size_t>(base);
    const uint64_t disk_bytes =
        disk_pages_total_.load(std::memory_order_relaxed) * 4096ull;
    // LINEAR, not sqrt (2026-08-04). The growing bottom's fold cost is
    // N_resident/B_batch, and B is proportional to the set size -- so sqrt
    // growth left fold WA growing as sqrt(N): MEASURED, the sqrt formula's
    // 395MB set at 500M (1.54x the 256MB floor) moved n_batch only
    // 41.5M -> 56.8M and churn p50 not at all (179,890 vs 179,559). Only
    // set ∝ disk keeps every ratio fixed, which is what this function's
    // caller comment always promised ("the tree NEVER DEEPENS: scale is
    // absorbed by memtable growth ... keeping every ratio fixed").
    //
    // kRatio = 66 is calibrated to the measured-healthy 100M operating point
    // (17GB disk / 66 = 258MB ~= the 8x32MB floor it grew up with), so
    // behavior below ~17GB is unchanged and every scale above behaves like
    // 100M does: fold ratio ~2.3, structural WA ~6.5, flat in N. The price
    // is memtable RAM ∝ 1.5% of on-disk data -- 2.4GB at 1B keys.
    constexpr double kRatio = 66.0;
    constexpr double kDefaultMax = 4096.0 * 1024 * 1024;
    const double kMax = config_.max_adaptive_memtable_size == 0
        ? kDefaultMax
        : static_cast<double>(config_.num_memtables) *
              static_cast<double>(config_.max_adaptive_memtable_size);
    const double adaptive = static_cast<double>(disk_bytes) / kRatio;
    return static_cast<size_t>(std::min(kMax, std::max(base, adaptive)));
}

size_t Database::SuccessorMemtableShardCount(
    const MemtableSet* completed_set) {
    const size_t current = completed_set->GetCount();
    const size_t writers = completed_set->ObservedWriterCount();
    const size_t misses = completed_set->LeaseMissCount();
    const auto decision = memtable_shard_policy_->Next(current, writers);
    if (decision.action != MemtableShardPolicy::Action::kHold) {
        const bool grow =
            decision.action == MemtableShardPolicy::Action::kGrow;
        (grow ? memtable_shard_grows_ : memtable_shard_shrinks_)
            .fetch_add(1, std::memory_order_relaxed);
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[memtable-shards] action="
                      << (grow ? "grow" : "shrink")
                      << " completed_shards=" << current
                      << " observed_writers=" << writers
                      << " leased_shards=" << completed_set->LeasedShardCount()
                      << " lease_misses=" << misses
                      << " next_shards=" << decision.shards << std::endl;
        });
    }
    return decision.shards;
}

MemtableSet* Database::AllocateMemtableSet(size_t set_bytes,
                                           size_t shard_count) {
    if (shard_count == 0 || shard_count > memtable_shard_limit_)
        throw std::invalid_argument("invalid adaptive memtable shard count");
    size_t resident_bytes_per_shard = 0;
    size_t logical_set_bytes = set_bytes;
    size_t flush_workspace_bytes = 0;
    MemtableBudgetController::Reservation reservation;
    if (config_.memtable_pipeline_budget_bytes != 0) {
        reservation = memtable_budget_->Reserve(set_bytes, [this] { return shutdown_io_.terminal_routing_stop(); });
        if (!reservation) shutdown_io_.ThrowIfCompactionStopped();
        // Fixed lookup geometry is a function of the generation actually
        // granted, not of the larger preferred target. Otherwise a shrunken
        // set retains the preferred set's slot and record directories and
        // defeats the RSS reduction before accepting its first row.
        logical_set_bytes = std::min(logical_set_bytes, reservation.bytes());
        flush_workspace_bytes = AdditionalFlushWorkspaceBytes(reservation.bytes());
        resident_bytes_per_shard =
            (reservation.bytes() - flush_workspace_bytes) / shard_count;
    }
    if (config_.memtable_pipeline_budget_bytes == 0)
        memtable_recyclers_->tables.SetCapCount(shard_count);
    return new MemtableSet(shard_count,
                           logical_set_bytes / shard_count,
                           config_.memtable_expected_entry_bytes,
                           resident_bytes_per_shard,
                           std::move(reservation), flush_workspace_bytes, memtable_recyclers_);
}

void Database::ActivateMemtableSet(MemtableSet* set, const MemtableSet* reuse_empty) {
    if (set == nullptr) throw std::invalid_argument("null memtable set activation");
    cache_idle_write_drain_.store(false, std::memory_order_release);
    cache_idle_retained_tail_bytes_.store(0, std::memory_order_relaxed);
    const size_t shard_count = set->GetCount();
    current_memtable_shards_.store(shard_count, std::memory_order_relaxed);
    memtable_shard_generations_.fetch_add(1, std::memory_order_relaxed);
    size_t peak = peak_memtable_shards_.load(std::memory_order_relaxed);
    while (shard_count > peak &&
           !peak_memtable_shards_.compare_exchange_weak(
               peak, shard_count, std::memory_order_relaxed)) {}
    if (reuse_empty) {
        set->AssignL0Position(reuse_empty->L0GenerationSeq(),
                             reuse_empty->L0GenerationSlot());
    } else {
        const uint64_t ordinal = next_l0_set_ordinal_.fetch_add(
            1, std::memory_order_relaxed);
        const uint32_t runs = std::max<uint32_t>(1, config_.k_l0);
        set->AssignL0Position(ordinal / runs, static_cast<uint32_t>(ordinal % runs));
    }
}

MemtableSet* Database::NewMemtableSet(size_t set_bytes,
                                      size_t shard_count) {
    std::unique_ptr<MemtableSet> set(
        AllocateMemtableSet(set_bytes, shard_count));
    ActivateMemtableSet(set.get());
    return set.release();
}

MemtableSet* Database::AcquirePreparedMemtableSet(size_t set_bytes,
                                                  size_t shard_count, bool no_wait,
                                                  bool cancellable) {
    std::unique_ptr<MemtableSet> set(TakePreparedMemtableSet(set_bytes, shard_count, no_wait, cancellable));
    if (!set) return nullptr;
    ActivateMemtableSet(set.get());
    return set.release();
}

MemtableSet* Database::TakePreparedMemtableSet(size_t set_bytes,
                                             size_t shard_count, bool no_wait,
                                             bool cancellable) {
    if (cancellable) ThrowIfWriteAdmissionRejected();
    if (config_.memtable_pipeline_budget_bytes == 0 ||
        !memtable_prepare_thread_.joinable()) {
        return AllocateMemtableSet(set_bytes, shard_count);
    }

    std::unique_ptr<MemtableSet> set;
    {
        IoAdmissionLock<std::unique_lock<std::mutex>> lock(shutdown_io_, memtable_prepare_mutex_, std::defer_lock);
        if (no_wait) {
            if (!lock.try_lock()) return nullptr;
        } else if (cancellable) {
            IoRetryContext::AdmissionWait waiter(shutdown_io_);
            for (;;) {
                const auto epoch = waiter.epoch();
                ThrowIfWriteAdmissionRejected();
                if (lock.try_lock()) break;
                shutdown_io_.NotifyForTesting("background-prepared-lock-wait");
                waiter.Wait(epoch);
            }
        } else {
            lock.lock();
        }
        requested_memtable_set_bytes_ = set_bytes;
        requested_memtable_shards_ = shard_count;
        memtable_prepare_requested_ = true;
        memtable_prepare_error_ = nullptr;
        memtable_prepare_cv_.notify_all();
        const auto ready = [&] {
            return shutdown_io_.error() != 0 || memtable_prepare_error_ ||
                   (prepared_memtable_set_ &&
                    prepared_memtable_set_bytes_ == set_bytes &&
                    prepared_memtable_shards_ == shard_count);
        };
        if (no_wait && !ready()) return nullptr;
        if (cancellable) {
            IoRetryContext::AdmissionWait waiter(shutdown_io_);
            for (;;) {
                const auto epoch = waiter.epoch();
                ThrowIfWriteAdmissionRejected();
                if (ready()) break;
                // This caller retains exclusive active-set ownership, so no
                // other admission caller can be waiting for the preparer
                // mutex. Releasing it to await production changes no native
                // predicate; notifying our own event here would busy-loop.
                static_cast<std::unique_lock<std::mutex>&>(lock).unlock();
                waiter.Wait(epoch);
                for (;;) {
                    const auto lock_epoch = waiter.epoch();
                    ThrowIfWriteAdmissionRejected();
                    if (lock.try_lock()) break;
                    waiter.Wait(lock_epoch);
                }
            }
        } else memtable_prepare_cv_.wait(lock, ready);
        shutdown_io_.ThrowIfFailed();
        if (memtable_prepare_error_)
            std::rethrow_exception(memtable_prepare_error_);
        set = std::move(prepared_memtable_set_);
        prepared_memtable_set_bytes_ = 0;
        prepared_memtable_shards_ = 0;
        // The request that produced this object may already have been
        // consumed (geometry-change miss). Re-arm it before releasing the
        // mutex so every activated set has a successor in flight.
        memtable_prepare_requested_ = true;
        memtable_prepare_cv_.notify_all();
    }
    shutdown_io_.NotifyAdmissionWaiters();
    return set.release();
}

void Database::MemtablePrepareThreadMain() {
    pthread_setname_np(pthread_self(), "axiom-mtprep");
    NameCurrentThreadStack();
    IoAdmissionLock<std::unique_lock<std::mutex>> lock(shutdown_io_, memtable_prepare_mutex_);
    for (;;) {
        memtable_prepare_cv_.wait(lock, [&] {
            return memtable_prepare_stop_ || memtable_prepare_requested_;
        });
        if (memtable_prepare_stop_) return;

        const size_t set_bytes = requested_memtable_set_bytes_;
        const size_t shard_count = requested_memtable_shards_;
        memtable_prepare_requested_ = false;
        if (prepared_memtable_set_ &&
            prepared_memtable_set_bytes_ == set_bytes &&
            prepared_memtable_shards_ == shard_count) {
            memtable_prepare_cv_.notify_all();
            continue;
        }

        // Keep this mutex while replacing the object. Memory samplers either
        // see the complete old owner or the complete new owner, never omit the
        // resident construction interval from MemtableMemoryStats.
        prepared_memtable_set_.reset();
        prepared_memtable_set_bytes_ = 0;
        prepared_memtable_shards_ = 0;
        try {
            prepared_memtable_set_.reset(
                AllocateMemtableSet(set_bytes, shard_count));
            prepared_memtable_set_bytes_ = set_bytes;
            prepared_memtable_shards_ = shard_count;
        } catch (...) {
            memtable_prepare_error_ = std::current_exception();
        }
        memtable_prepare_cv_.notify_all();
        shutdown_io_.NotifyAdmissionWaiters();
    }
}

void Database::StartMemtablePrepareThread() {
    if (config_.memtable_pipeline_budget_bytes == 0) return;
    MemtableSet* active = active_memtable_set_.load(std::memory_order_acquire);
    if (active == nullptr) throw std::logic_error("missing initial memtable set");
    {
        IoAdmissionLock<std::unique_lock<std::mutex>> lock(shutdown_io_, memtable_prepare_mutex_);
        requested_memtable_set_bytes_ = AdaptiveSetBytes();
        requested_memtable_shards_ = active->GetCount();
        memtable_prepare_requested_ = true;
    }
    memtable_prepare_thread_ = std::thread(
        &Database::MemtablePrepareThreadMain, this);
    memtable_prepare_cv_.notify_all();
}

void Database::StopMemtablePrepareThread() {
    if (!memtable_prepare_thread_.joinable()) return;
    {
        IoAdmissionLock<std::unique_lock<std::mutex>> lock(shutdown_io_, memtable_prepare_mutex_);
        memtable_prepare_stop_ = true;
        memtable_prepare_cv_.notify_all();
    }
    memtable_prepare_thread_.join();
    IoAdmissionLock<std::unique_lock<std::mutex>> lock(shutdown_io_, memtable_prepare_mutex_);
    prepared_memtable_set_.reset();
    prepared_memtable_set_bytes_ = 0;
    prepared_memtable_shards_ = 0;
}

void Database::ObserveL0LogicalRuns() {
    if (!bucket_id_allocator_) return;
    const size_t current =
        bucket_id_allocator_->GetLogicalRunCountInTier(0);
    size_t peak = peak_l0_logical_runs_.load(std::memory_order_relaxed);
    while (current > peak &&
           !peak_l0_logical_runs_.compare_exchange_weak(
               peak, current, std::memory_order_relaxed)) {}
    const uint64_t divisor = L0AdmissionDivisorMilli(
        current, config_.k_l0, config_.l0_full_speed_generations);
    l0_admission_divisor_milli_.store(divisor, std::memory_order_relaxed);
    uint64_t peak_divisor =
        peak_l0_admission_divisor_milli_.load(std::memory_order_relaxed);
    while (divisor > peak_divisor &&
           !peak_l0_admission_divisor_milli_.compare_exchange_weak(
               peak_divisor, divisor, std::memory_order_relaxed)) {}
}

std::string Database::CompactionStateString() const {
    std::ostringstream os;
    // Device free space rides along on every drain tick: host-side storage
    // sickness (thin-pool exhaustion measured 2026-07-23 — ENOSPC while df
    // showed 393G free) must be visible in-band, not discovered post-mortem.
    std::error_code se;
    const auto space = axiom::storage::fs::space(config_.data_directory, se);
    if (!se) {
        os << "diskFreeGB=" << std::fixed << std::setprecision(1)
           << static_cast<double>(space.available) / (1u << 30) << " ";
    }
    os << "inflight=" << in_flight_compactions_.load(std::memory_order_relaxed)
       << " deepen-pending="
       << (geometric_deepening_pending_.load(std::memory_order_relaxed) ? 1 : 0)
       << " tiers=[";
    const size_t num_tiers = bucket_id_allocator_->NumTiers();
    {
        // "tN:backlog+merging/k". BACKLOG is what the invariant bounds (runs awaiting
        // compaction); the +merging part is claimed by an in-flight merge and is work in
        // progress, not debt. Printing only the total made the invariant unverifiable:
        // one merge per tier claims k runs, so a total of up to 2k is legal and a
        // violation is indistinguishable from healthy overlap.
        std::lock_guard<std::mutex> lock(compacting_mutex_);
        for (size_t t = 0; t < num_tiers; ++t) {
            const uint32_t k = RunsPerMergeForTier(static_cast<uint32_t>(t));
            const size_t total =
                bucket_id_allocator_->GetCompleteRunsInTier(static_cast<uint32_t>(t)).size();
            const size_t backlog = TierBacklogLocked(static_cast<uint32_t>(t));
            os << (t ? " " : "") << "t" << t << ":" << backlog;
            if (total > backlog) os << "+" << (total - backlog);
            os << "/" << k;
        }
    }
    os << "]";
    return os.str();
}

std::string Database::EffectiveKDiagString() const {
    // ENTRY-WEIGHTED effective K, and the false-candidate rate it implies.
    //
    // Why this is not just DrainDiagString's fc: that computes n/2^(bsp+la) at the FIELD
    // width, i.e. what the level WOULD deliver if every entry carried the full lookahead.
    // Entries actually carry the width they were written with, and K_target grows with
    // n_total, so an old entry keeps the smaller K it was born with until compaction
    // rewrites it. At 100M that gap was 4x: field-width fc said 0.018-0.040 while the
    // read path measured 0.157, and 0.157 back-solves to an effective K of 30.0 -- exactly
    // K_target from when the database was ~50M entries. This makes that visible directly.
    //
    // The weight is each RUN's payload size. Resolve its physical generation to
    // the logical value before looking up the known-width ledger. That lets
    // the whole thing be computed from existing accessors -- GetValueWidth(v) and the run's
    // page count -- with no scan of TRLMap chunks and no chunk locks taken.
    //
    // Keys-per-page is derived globally (total entries / total pages) rather than assumed:
    // record size varies with the workload, and a wrong constant here would silently
    // rescale every level's contribution.
    std::ostringstream os;
    const auto levels = trl_map_->GetLevelLayout();
    if (levels.empty()) return os.str();

    struct RunInfo { uint64_t pages; uint32_t level; uint16_t value; };
    std::vector<RunInfo> runs;
    uint64_t total_pages = 0;
    {
        std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
        runs.reserve(bucket_metadata_.size());
        for (const auto& [bid, md] : bucket_metadata_) {
            const uint32_t id = bid;   // map is keyed by bucket number
            uint16_t value = static_cast<uint16_t>(bucket_id_allocator_->RouteValue(id));
            if (config_.size_tiered && !config_.rolling_bottom && id >= bottom_route_value_ &&
                id <= static_cast<uint32_t>(bottom_route_value_) + 2u)
                value = bottom_route_value_;
            for (const auto& [route, transition] : young_transitions_)
                if (transition.new_bucket == id) value = route;
            uint32_t level = static_cast<uint32_t>(levels.size());
            for (const auto& layout : levels) {
                if (value >= layout.cfg.valueMin && value <= layout.cfg.valueMax) {
                    level = layout.levelIdx;
                    break;
                }
            }
            const uint64_t p = md->data_pages();
            runs.push_back({p, level, value});
            total_pages += p;
        }
    }
    if (runs.empty() || total_pages == 0) return os.str();

    uint64_t total_entries = 0;
    for (const auto& ll : levels)
        total_entries += trl_map_->GetLevelPackedEntryCount(ll.levelIdx);
    if (total_entries == 0) return os.str();
    const double keys_per_page = static_cast<double>(total_entries) / static_cast<double>(total_pages);

    double fc_real = 0.0, weighted_k = 0.0, counted = 0.0;
    for (const auto& r : runs) {
        if (r.level >= levels.size()) continue;
        const auto& ll = levels[r.level];
        const double n_r = static_cast<double>(r.pages) * keys_per_page;
        const uint32_t k_r = ll.cfg.bitSpacePower + trl_map_->GetValueWidth(r.value);
        fc_real += n_r / std::pow(2.0, static_cast<double>(k_r));
        weighted_k += n_r * static_cast<double>(k_r);
        counted += n_r;
    }
    if (counted <= 0.0) return os.str();
    os << "keff_weighted=" << std::fixed << std::setprecision(2) << (weighted_k / counted)
       << " fc_real=" << std::setprecision(4) << fc_real
       << " entries=" << total_entries;
    return os.str();
}

std::string Database::WriteStallDiagString() const {
    // Per-site MAX in ms plus the number of times the site blocked at all.
    // Reported cumulatively (not per-interval) because the acceptance metric is
    // the worst put over the whole run — a max that resets would hide it.
    std::ostringstream os;
    auto emit_values = [&os](const char* name, uint64_t n, uint64_t max_ns, uint64_t total_ns) {
        os << name << "=" << std::fixed << std::setprecision(1)
           << static_cast<double>(max_ns) / 1e6 << "ms/" << n;
        if (n) {
            os << "(avg" << std::setprecision(2)
               << static_cast<double>(total_ns) / n / 1e6 << ")";
        }
        os << " ";
    };
    auto emit = [&](const char* name, const StallSite& s) {
        emit_values(name, s.count.load(std::memory_order_relaxed),
                    s.max_ns.load(std::memory_order_relaxed),
                    s.total_ns.load(std::memory_order_relaxed));
    };
    const auto bp = write_pacer_.Snapshot();
    emit_values("bp", bp.count, bp.max_ns, bp.total_ns);
    emit("set", stall_setmutex_);
    emit("rot", stall_rotation_);
    emit("immut", stall_immutslot_);
    // Flush-side: writers are paced against the flush drain rate, so a flush
    // parked here IS the cause of bp, not a separate symptom.
    emit("fgate", stall_flushgate_);
    emit("fid", stall_flushid_);
    os << "bpsrc=[q=" << bp.queue << " t=" << bp.tier << "] ";
    // Rotation step maxima (ms), summing to the rot figure above.
    static const char* kRotNames[kRotStepCount] = {
        "lock", "walpath", "qpush", "bytes", "slab", "alloc", "walrot"};
    os << "rotsub=[";
    for (int i = 0; i < kRotStepCount; ++i) {
        os << (i ? " " : "") << kRotNames[i] << " " << std::setprecision(1)
           << static_cast<double>(rot_steps_[i].max_ns.load(std::memory_order_relaxed)) / 1e6;
    }
    os << "]ms";
    return os.str();
}

bool Database::CompactionQuiescent() const {
    if (in_flight_compactions_.load(std::memory_order_relaxed) != 0) return false;
    if (geometric_deepening_pending_.load(std::memory_order_acquire)) return false;
    const size_t num_tiers = bucket_id_allocator_->NumTiers();
    // "No merge the scheduler would actually run", not "no tier is full". Under
    // demand-driven merging a full tier with a non-full tier above it is the normal
    // resting state and must not be read as outstanding work -- see TierWantsMerge.
    for (size_t t = 0; t < num_tiers; ++t)
        if (TierWantsMerge(static_cast<uint32_t>(t))) return false;
    return true;
}

uint64_t Database::BeginFlushService() {
    std::lock_guard<std::mutex> lock(flush_service_mutex_);
    // Read time after taking the control lock so concurrent callbacks cannot
    // arrive with reordered timestamps. No I/O or ownership wait is inside it.
    const uint64_t now_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    return flush_service_rate_.Begin(now_ns);
}

void Database::FinishFlushService(uint64_t token,
                                  uint64_t successful_retired_bytes) {
    uint64_t now_ns = 0;
    uint64_t active_jobs = 0;
    const auto sample = [&] {
        std::lock_guard<std::mutex> lock(flush_service_mutex_);
        now_ns = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        const auto current = flush_service_rate_.Finish(
            token, now_ns, successful_retired_bytes);
        active_jobs = flush_service_rate_.active_jobs();
        // Publish under the same control lock: a delayed older completion must
        // not overwrite a newer estimate. Put still uses only relaxed loads.
        observed_flush_bps_.store(current.bps, std::memory_order_relaxed);
        observed_flush_job_bps_.store(current.job_bps, std::memory_order_relaxed);
        flush_bps_period_ns_.store(current.decay_period_ns,
                                   std::memory_order_relaxed);
        flush_bps_stamp_ns_.store(current.last_success_ns,
                                  std::memory_order_relaxed);
        return current;
    }();
    static const bool trace = [] {
        const char* value = std::getenv("AXIOM_PHASE_TRACE");
        return value != nullptr && value[0] == '1';
    }();
    if (trace) {
        // One cold completion record, outside the estimator lock. No per-Put
        // logging or counter contention is introduced for this observation.
        LogDiagnostic(LogLevel::Info, "flush", [&](std::ostream& log) {
            log << "[axiom-flush-service] end_mono_ns=" << now_ns
                << " retired_bytes=" << successful_retired_bytes
                << " active_jobs=" << active_jobs
                << " aggregate_bps=" << sample.bps
                << " decay_period_ns=" << sample.decay_period_ns
                << " last_success_ns=" << sample.last_success_ns << '\n';
        });
    }
}

void Database::FlushMemtableSets(
    std::vector<std::pair<MemtableSet*, std::string>> flush_batch) {
    if (flush_batch.empty()) return;
    IoRetryJob retry_job(shutdown_io_);
    IoRetryScope retry_job_scope(&shutdown_io_, &retry_job);
    MemtableSet* first_set = flush_batch.front().first;
    if (first_set == nullptr) std::abort();
    const uint64_t generation = first_set->L0GenerationSeq();
    const uint32_t first_slot = first_set->L0GenerationSlot();
    for (size_t i = 0; i < flush_batch.size(); ++i) {
        MemtableSet* set = flush_batch[i].first;
        if (set == nullptr || set->L0GenerationSeq() != generation ||
            set->L0GenerationSlot() != first_slot + i)
            std::abort();
    }
    // A rotated set remains a complete memory owner after a worker pops it
    // from flush_queue_. Keep it charged to write backpressure until every
    // success/failure/early-return path has destroyed it. This is deliberately
    // independent of in_flight_flushes_: workers can block at the tier/id gate
    // for an arbitrary duration while the set and its arenas remain resident.
    struct ImmutableSetGuard {
        Database* db;
        size_t count;
        std::optional<uint64_t> service_token;
        uint64_t successful_retired_bytes = 0;
        void BeginService() {
            if (service_token.has_value()) std::abort();
            service_token = db->BeginFlushService();
        }
        void Release() {
            if (count == 0) return;
            const size_t old = db->immutable_memtable_sets_.fetch_sub(
                count, std::memory_order_acq_rel);
            if (old < count) std::abort();
            count = 0;
            // Empty/shutdown paths before eligibility own immutable memory,
            // but have never begun a flush service interval to finish.
            if (service_token.has_value())
                db->FinishFlushService(*service_token, successful_retired_bytes);
            db->flush_backlog_cv_.notify_all();
            db->shutdown_io_.NotifyAdmissionWaiters();
        }
        ~ImmutableSetGuard() { Release(); }
    } immutable_guard{this, flush_batch.size(), std::nullopt};
    // Unregister from the in-flight readable set (under flush_queue_mutex_)
    // strictly BEFORE deletion; called only after the run's metadata is
    // published (or when there is nothing to publish), so Get always finds a
    // key either here or in a bucket — never neither.
    auto destroy_batch = [this, &flush_batch]() {
        std::vector<MemtableSet*> sets;
        sets.reserve(flush_batch.size());
        for (const auto& item : flush_batch) sets.push_back(item.first);
        {
            std::lock_guard<std::mutex> lock(flush_queue_mutex_);
            auto readable = PrepareReadableMemoryLocked(nullptr, sets.data(), sets.size());
            for (const auto& item : flush_batch) {
                if (config_.page_cache_share_pipeline) {
                    cache_retired_memtable_bytes_ += CacheMemtableBytes(item.first);
                }
                flushing_sets_.erase(
                    std::remove(flushing_sets_.begin(), flushing_sets_.end(),
                                item.first),
                    flushing_sets_.end());
            }
            readable.Commit();
        }
        // No new reader can discover these sets after the erase. Existing
        // probes are drained outside the queue lock below.
        for (MemtableSet* set : sets) {
            WaitForMemtableSetUsers(set);
            delete set;
        }
    };

    // One serializer merge over every shard in every claimed set. Sequence
    // numbers, not input order, choose the winner for duplicate keys.
    std::vector<Memtable*> memtables;
    size_t flush_workspace_bytes = 0;
    for (const auto& item : flush_batch) {
        const auto& set_memtables = item.first->GetMemtables();
        memtables.insert(memtables.end(), set_memtables.begin(), set_memtables.end());
        // Every contributing set still owns its reservation. Coalescing may
        // borrow their sum, never the capacity of another concurrent flush.
        if (item.first->FlushWorkspaceBytes() >
            std::numeric_limits<size_t>::max() - flush_workspace_bytes)
            std::abort();
        flush_workspace_bytes += item.first->FlushWorkspaceBytes();
    }

    // A set without records owns no run; FlushMemtableSet deleted such a set
    // before the batch form (08d2ee5), and the batch keeps that per set. A
    // forced seal can queue one: ForceFlush seals an empty active set when the
    // WAL writer still buffers records the ring drained after the previous
    // rotation (2026-11-04, Shutdown aborted here in 15 of 40 TSan
    // coalesced_l0_flush runs on cfcb190).
    std::optional<std::pair<uint64_t, uint64_t>> op_range;
    for (const auto& item : flush_batch) {
        const auto range = item.first->GetSequenceRange();
        if (!range) continue;
        if (!op_range) {
            op_range = range;
        } else {
            op_range->first = std::min(op_range->first, range->first);
            op_range->second = std::max(op_range->second, range->second);
        }
    }
    if (memtables.empty() || !op_range) {
        destroy_batch();
        immutable_guard.Release();
        MaybeCloseSealedL0Generation(generation);
        return;
    }

    // Allocate bucket ID and seq from allocator (creates marker; seq used for recency).
    // Tier 0's ID pool is bounded; under sustained write pressure it can be transiently
    // exhausted until the compaction worker merges runs and frees IDs. Backpressure here
    // (retry) instead of dropping the memtable set — a silent drop is data loss.
    std::error_code alloc_ec;
    const uint64_t file_number = file_numbers_->Allocate(alloc_ec);
    if (alloc_ec) {
        // Keep the only readable memtable image and fail closed, just as for
        // a refused flush commit. No reusable routing ID has been consumed.
        // The allocator's failed reservation is sticky until reopen; retrying
        // this flush cannot establish a new physical identity safely.
        FailIoDurability(alloc_ec.value(), "flush-file-number-reservation");
    }
    std::string bucket_id;
    uint64_t seq = op_range->second;
    {
        // WAIT, NEVER DROP. This previously gave up after 120s and discarded the
        // whole memtable set -- silent data loss, reproduced twice under
        // sustained arbitrary-write load (150M churn ops, ~190s in, both before
        // and after the index-CPU work that merely lowered the pressure).
        //
        // The drop was protecting against nothing. Unbounded memtable growth is
        // already prevented by flush_backlog_stop_sets bounding this queue, so a
        // waiting queue head simply stops rotations, which blocks writers through
        // the existing backpressure path -- the correct failure mode for a write
        // burst outrunning compaction. Memory stays bounded either way; the only
        // difference is whether the user's data survives.
        //
        // Cannot deadlock in the ordinary cascade: L0 IDs are freed by tier-0
        // merges, and TryCompactOneTier orders candidates by range occupancy
        // precisely so a full tier drains before its feeder, with the deepest
        // tier able to rewrite the stable bottom or establish its geometric
        // predecessor. If this ever does stall
        // indefinitely it is a loud, diagnosable scheduler bug rather than a
        // silent loss of a user's writes.
        // INVARIANT GATE (author: no tier may exceed its k): this flush is about to
        // create a run in tier 0, so wait until tier 0 has room for it. Waiting here
        // stops the flush queue draining, which stops rotations, which blocks writers
        // through the existing backpressure path -- the correct cascade, and the reason
        // pacing alone was never enough (it slows arrivals but bounds nothing).
        // Termination is the same argument as the allocation wait below: tier-0 merges
        // free tier-0 capacity, TryCompactOneTier drains a full output tier before its
        // feeder, and the deepest tier always has a legal structural output.
        {
            auto gate_t0 = std::chrono::steady_clock::now();
            auto gate_gripe = gate_t0 + std::chrono::seconds(10);
            bool gate_waited = false;
            while (!TierHasRoomFor(0)) {
                gate_waited = true;
                if (shutdown_flag_.load(std::memory_order_acquire)) break;
                const auto now = std::chrono::steady_clock::now();
                if (now >= gate_gripe) {
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << "[flush] tier-0 at cap ("
                                  << bucket_id_allocator_->GetPhysicalRunCountInTier(0)
                                  << " physical, "
                                  << bucket_id_allocator_->GetLogicalRunCountInTier(0)
                                  << " logical/" << config_.k_l0 << "), waiting "
                                  << std::chrono::duration_cast<std::chrono::seconds>(now - gate_t0).count()
                                  << "s for a merge" << std::endl;
                    });
                    gate_gripe = now + std::chrono::seconds(10);
                }
                // Event-driven: the L0 merge's commit notifies tier_ids_cv_ the
                // instant it frees ids; the old 1ms poll survives as the timeout.
                std::unique_lock<std::mutex> lk(tier_ids_mutex_);
                tier_ids_cv_.wait_for(lk, std::chrono::milliseconds(1));
            }
            // Charged only when the gate actually blocked, so an unobstructed
            // flush pays nothing -- not even the closing clock read.
            if (gate_waited) {
                stall_flushgate_.Record(static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - gate_t0).count()));
            }
        }
        {
            auto t0 = std::chrono::steady_clock::now();
            auto next_gripe = t0 + std::chrono::seconds(10);
            bool id_waited = false;
            for (;;) {
                // An idle L0 close seals a set whose flush must cover the rest
                // of its generation (MemtableSet::L0SpanOverride).
                uint32_t span = static_cast<uint32_t>(flush_batch.size());
                if (first_set->L0SpanOverride() > span) span = first_set->L0SpanOverride();
                if (first_slot < config_.k_l0 && span > config_.k_l0 - first_slot)
                    span = static_cast<uint32_t>(config_.k_l0) - first_slot;
                bucket_id = bucket_id_allocator_->AllocateForL0(
                    op_range->first, op_range->second,
                    generation, first_slot,
                    span, config_.k_l0,
                    config_.l0_max_generations, alloc_ec, file_number);
                if (!alloc_ec && !bucket_id.empty()) break;
                id_waited = true;
                if (shutdown_flag_.load(std::memory_order_acquire)) {
                    // Shutdown is the ONLY path that abandons the set, and the
                    // caller is tearing the DB down.
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << "[flush] shutdown while awaiting an L0 bucket ID; "
                                  << "abandoning memtable set" << std::endl;
                    });
                    destroy_batch();
                    return;
                }
                const auto now = std::chrono::steady_clock::now();
                if (now >= next_gripe) {
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << "[flush] STALLED awaiting a free L0 bucket ID for "
                                  << std::chrono::duration_cast<std::chrono::seconds>(now - t0).count()
                                  << "s (" << alloc_ec.message()
                                  << ") -- writers are being backpressured, no data dropped"
                                  << std::endl;
                    });
                    next_gripe = now + std::chrono::seconds(10);
                }
                std::unique_lock<std::mutex> lk(tier_ids_mutex_);
                tier_ids_cv_.wait_for(lk, std::chrono::milliseconds(10));
            }
            if (id_waited) {
                stall_flushid_.Record(static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t0).count()));
            }
        }
    }
    ObserveL0LogicalRuns();
    if (config_.verbose_tiering) {
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            log << "[tiering] flush start: " << bucket_id << " seq " << seq << std::endl;
        });
    }
    // When L0 is empty, establish geometry from the memtable set that is
    // actually being flushed. Do not multiply it by a run cap or reserve for
    // future generations: K is the one map-wide target for the DISTINCT hashes
    // witnessed so far and evolves with the map. A later compaction
    // re-witnesses full hashes and repays any small regeneration debt.
    {
    std::lock_guard<std::mutex> generation_birth_lock(trl_generation_birth_mutex_);
    const uint32_t l0_li = L0RoutingLevelForBucket(bucket_id_allocator_->ParseBucketId(bucket_id));
    if (trl_map_->GetLevelPackedEntryCount(l0_li) == 0) {
        // Packed==0 alone is not a generation boundary: the bounded insert
        // delta may already contain the first routes of the live generation.
        // Fold only in this ambiguous case, then grade exclusively if both
        // representations were empty.  This avoids repeatedly rebirthing K
        // underneath delta-resident routes whose narrower width is permanent.
        trl_map_->DrainInsertDelta();
    }
    if (trl_map_->GetLevelPackedEntryCount(l0_li) == 0) {
        uint64_t one_set_entries = 0;
        for (Memtable* mt : memtables) one_set_entries += mt->GetEntryCount();
        const uint64_t generation_entries = one_set_entries;
        const uint32_t keff = trl_map_->ContractKeffForLevel(
            l0_li, std::max<uint64_t>(1, generation_entries));
        if (std::getenv("AXIOM_TRANSFER_TRACE") != nullptr) {
            LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                log << "[generation-birth] entries=" << generation_entries
                          << " observed-distinct="
                          << trl_map_->GetDistinctHashEstimate()
                          << " global-k=" << keff << std::endl;
            });
        }
        if (keff != 0) {
            // Empty L0 slots are recycled physical layouts. Keeping the old
            // slot's bsp while only increasing lookahead leaves a small slot
            // (observed bsp17) to receive a complete ~3M-entry generation;
            // its K can be nominally adequate while n/2^K and run lengths
            // explode during the fill. Establish both capacity and K from the
            // bounded generation before the first route is written.
            const uint8_t bsp0 = TRLMap::MemoryOptimalBitSpacePower(
                std::max<uint64_t>(1, generation_entries), keff);
            const uint8_t la0 = static_cast<uint8_t>(std::clamp<uint32_t>(
                keff > bsp0 ? keff - bsp0 : 1u, 1u, 56u));
            // A try-lock refusal is not permission to write with stale spare
            // geometry: either this birth contract is established, or an
            // earlier flush worker has populated the already-contracted
            // generation. Measured 2026-09-15 (773 ms reservation episode and
            // four 40 s low-band captures): the old ResizeEmptyLevel retry
            // loop parked here for the whole duration of an unrelated merge,
            // because route sweeps hold the map-wide width freeze shared and
            // the merge's destination lazy-widen forbids moving its slot base.
            // Every other flush coordinator then queued on
            // trl_generation_birth_mutex_ and the foreground stalled at set
            // reservation. BirthEmptyLevel answers those two refusals with an
            // encoding-only birth (slot count kept, K preserved); only a
            // genuinely undersized recycled slot still needs the exclusive
            // resize, and only that case retries. Outcome and retries go to
            // the saved-log phase trace for exact attribution.
            PhaseTrace birth_trace(bucket_id);
            const auto birth_t0 = std::chrono::steady_clock::now();
            uint64_t birth_retries = 0;
            TRLMap::EmptyLevelBirth birth =
                trl_map_->BirthEmptyLevel(l0_li, bsp0, la0);
            while (!TRLMap::EmptyLevelBirthSettled(birth)) {
                ++birth_retries;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                birth = trl_map_->BirthEmptyLevel(l0_li, bsp0, la0);
            }
            {
                std::string phase = "flush.birth.";
                phase += TRLMap::EmptyLevelBirthName(birth);
                birth_trace.Mark(phase.c_str(), birth_retries);
            }
            const auto birth_wait = std::chrono::steady_clock::now() - birth_t0;
            if (birth_wait >= std::chrono::milliseconds(100)) {
                static std::atomic<int64_t> next_gripe_ns{0};
                const int64_t now_ns = std::chrono::duration_cast<
                    std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                int64_t expected = next_gripe_ns.load(std::memory_order_relaxed);
                if (now_ns >= expected &&
                    next_gripe_ns.compare_exchange_strong(
                        expected, now_ns + 10'000'000'000LL,
                        std::memory_order_relaxed)) {
                    LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
                        log << "[flush] generation birth of " << bucket_id
                                  << " level " << l0_li << " waited "
                                  << std::chrono::duration_cast<
                                         std::chrono::milliseconds>(birth_wait).count()
                                  << "ms retries=" << birth_retries << " outcome="
                                  << TRLMap::EmptyLevelBirthName(birth)
                                  << " bsp0=" << static_cast<unsigned>(bsp0)
                                  << " la0=" << static_cast<unsigned>(la0)
                                  << std::endl;
                    });
                }
            }
        }
    }
    // Fresh bucket: replenish its TRLMap lookahead width before the flush
    // inserts entries under it (docs/trlmap_lookahead_registry.md).
    trl_map_->NotifyBucketCreated(bucket_id_allocator_->ParseBucketId(bucket_id));
    }

    // Routes appear during FlushMemtables; metadata publishes after. Mark the
    // bucket pending so candidate resolution skips it (keys stay memtable-
    // resident until publish). Cleared on every exit below.
    const uint16_t flush_bucket_num =
        static_cast<uint16_t>(bucket_id_allocator_->ParseBucketId(bucket_id));
    {
        std::lock_guard<std::mutex> lock(compacting_mutex_);
        pending_flush_buckets_.insert(flush_bucket_num);
        MetadataWriteGuard metadata(*this);
        read_pending_flush_.insert(flush_bucket_num);
    }

    // No need to swap buffers - the MemtableSet is locked and no new writes
    // will occur, so we can flush directly from the secondary buffer
    
    // Call FlushMemtables with bucket_id, data_directory, pages_before_flush, and chunk_num_pages
    // Size this set so the drain rate can be measured from real work.
    uint64_t set_bytes = 0;
    for (Memtable* mt : memtables) set_bytes += mt->GetSize();
    std::error_code error;
    std::optional<BucketMetadata> metadata_opt;
    // Measure capacity once this job is eligible to flush, not while it is
    // queued behind L0 IDs or generation geometry. Those downstream constraints
    // already apply through the L0 divisor and the unchanged physical gates.
    // Counting their wait again as slow flush service depresses admission even
    // after compaction releases them. Immutable ownership stays charged from
    // queue removal above; successful service still ends only after publication,
    // reader drainage, source destruction and reservation release below.
    immutable_guard.BeginService();
    {
        // Charges this flush's ON-CPU time and wall time. With flu-wr's io time
        // already accounted, wall - cpu - io is the flush's blocked time, which
        // is what distinguishes "flush is CPU-bound" from "flush is waiting".
        CpuScope cpu(CpuAccount::kFlushWork);
        const auto retention = snapshots_.Capture(write_sequences_, next_sequence_number_,
            config_.disable_wal && !wal_replaying_.load(std::memory_order_acquire) ? UINT64_MAX :
            wal_covered_before_.load(std::memory_order_acquire));
        metadata_opt = FlushMemtables(
            memtables, bucket_id, config_.data_directory,
            config_.pages_before_flush, config_.chunk_num_pages,
            config_.zstd_compression_level, trl_map_.get(), error,
            flush_sort_executor_.get(), config_.align_small_records,
            flush_workspace_bytes, config_.record_format_version, file_number,
            retention.NeedsHistoryForRun(seq) ? &retention : nullptr);
    }

    // Publish the durable run first, but do not make it compaction-eligible
    // yet. The source MemtableSets still own an equivalent resident image and
    // their sorted snapshots. Advertising the run before destroying those
    // sets allowed a newly-triggered fold to fault its complete reader/writer
    // workspace while up to the whole immutable pipeline remained resident.
    const bool published = !error && metadata_opt.has_value();
    if (!published) {
        // Never recycle the only readable in-memory image after a refused
        // flush. In particular a parallel producer/metadata error must not
        // look like successful retirement to readers or admission. Fail
        // closed with WALs still present; recovery retains their authority.
        LogDiagnostic(LogLevel::Error, "flush", [&](std::ostream& log) {
            log << "[flush] unpublished output bucket=" << bucket_id
                << " category=" << error.category().name()
                << " error=" << error.value() << " message=" << error.message() << '\n';
        });
        // FlushMemtables has drained every local writer/executor borrower.
        // Keep the pending read fence and source sets until terminal Shutdown
        // joins all owners; neither publication nor WAL coverage may advance.
        // Its custom category describes an impossible native flush geometry,
        // not an errno with the same small numeric value.
        if (!error || IoErrnoIsBug(error.value()) ||
            (&error.category() != &std::system_category() &&
             &error.category() != &std::generic_category()))
            FailInvariant("flush-unpublished-output", &shutdown_io_);
        FailIoTerminal(error.value(), "flush-unpublished-output", &shutdown_io_);
    }
    if (published) {
        {
            MetadataWriteGuard lock(*this);
            PublishBucketMetadataLocked(bucket_id, std::move(*metadata_opt));
        }
        // Bucket-ID reuse becomes readable only after its new physical
        // metadata is published. This clears the exact retirement fence for
        // packed and delta candidates together.
        trl_map_->SetValueReadSuppressed(flush_bucket_num, false);
        {
            // Published: candidates to this bucket now resolve normally.
            std::lock_guard<std::mutex> lock(compacting_mutex_);
            pending_flush_buckets_.erase(flush_bucket_num);
            MetadataWriteGuard metadata(*this);
            read_pending_flush_.erase(flush_bucket_num);
        }

        // WAL retirement follows the durable prefix across all memory owners.
        if (flush_batch.size() > 1) {
            coalesced_l0_flushes_.fetch_add(1, std::memory_order_relaxed);
            coalesced_l0_input_sets_.fetch_add(
                flush_batch.size(), std::memory_order_relaxed);
            uint64_t peak = coalesced_l0_max_batch_.load(
                std::memory_order_relaxed);
            while (flush_batch.size() > peak &&
                   !coalesced_l0_max_batch_.compare_exchange_weak(
                       peak, flush_batch.size(), std::memory_order_relaxed)) {}
        }
    }
    
    // Explicitly delete the MemtableSet after flush completes (metadata for the
    // new run was published above, so the keys are bucket-visible before the
    // in-memory copy disappears)
    {
        // Failure path parity: never leave a bucket marked pending forever
        // (its stale routes then skip cheaply instead of raising transitions).
        std::lock_guard<std::mutex> lock(compacting_mutex_);
        pending_flush_buckets_.erase(flush_bucket_num);
    }
    // Unregister all inputs together. No new reader can find them after this;
    // destroy_batch drains probes before returning their memtables to the pool.
    destroy_batch();
    // The reservation is a member of MemtableSet and was released last in its
    // destructor. Retire the logical immutable charge at the same ownership
    // boundary rather than leaving it live until this function returns.
    immutable_guard.successful_retired_bytes = published ? set_bytes : 0;
    immutable_guard.Release();
    if (published) AdvanceWalCoverage();

    if (published) {
        // Eligibility is the final ownership transfer: a run can become a
        // compaction input only after no source MemtableSet or registered
        // reader can still retain its in-memory representation. Metadata and
        // routes were made readable above, so removing the fallback before
        // this transition never creates a read-visibility gap.
        NoteWriteActivity();
        bucket_id_allocator_->NotifyL0Complete(
            bucket_id_allocator_->ParseBucketId(bucket_id));
        MaybeCloseSealedL0Generation(generation);
        // A newly completed L0 generation may now be mergeable. Wake the
        // workers only after every contributing memory owner has retired.
        compaction_cv_.notify_all();
        if (!wal_error_.load(std::memory_order_acquire) && !shutdown_io_.error())
            retry_job.Complete();
    }
    
}

bool Database::TryWalRingEnqueue(uint8_t kind, const uint8_t* key, size_t key_len,
                                 const uint8_t* value, size_t value_len, uint64_t op_seq) {
    if (wal_error_.load(std::memory_order_acquire)) return false;
    uint64_t pos = wal_ring_enq_.position.load(std::memory_order_relaxed);
    WalRingCell& cell = wal_ring_[pos & (kWalRingCells - 1)];
    // Never reserve a position whose cell is still owned by the drainer or
    // another producer. Failed admission leaves no hole in the ring.
    if (cell.seq.load(std::memory_order_acquire) != pos ||
        !wal_ring_enq_.position.compare_exchange_strong(
            pos, pos + 1, std::memory_order_relaxed)) return false;
    cell.kind = kind;
    cell.op_seq = op_seq;
    cell.key_len = static_cast<uint16_t>(key_len);
    cell.value_len = static_cast<uint16_t>(value_len);
    if (key_len) std::memcpy(cell.payload, key, key_len);
    if (value_len) std::memcpy(cell.payload + key_len, value, value_len);
    cell.seq.store(pos + 1, std::memory_order_release);
    return true;
}

void Database::WalRingEnqueue(uint8_t kind, const uint8_t* key, size_t key_len,
                              const uint8_t* value, size_t value_len, uint64_t op_seq) {
    const uint64_t mask = kWalRingCells - 1;
    const uint64_t pos =
        wal_ring_enq_.position.fetch_add(1, std::memory_order_relaxed);
    WalRingCell& c = wal_ring_[pos & mask];
    // Cell free when its sequence equals our position. Waiting here means the
    // ring is FULL (drainer more than 32K entries behind) — deliberate bounded
    // backpressure, the ring never grows.
    //
    // Waiting strategy matters enormously: this used to be a bare
    // this_thread::yield() loop, which at 1.4M puts/s across 8 writers produced
    // a MEASURED 5.09 million sched_yield syscalls/sec (vs 369k futex and 4.6k
    // write in the same window). Each yield is a syscall that takes the kernel
    // runqueue spinlock, so the spinning writers were burning the very CPU the
    // drainer needed to catch up — and showed up in the profile as ~10% of load
    // CPU in _raw_spin_lock/__schedule/pv_queued_spin_*. Now: a short PAUSE
    // spin (covers the common case where the drainer frees a cell within
    // microseconds) and then an actual sleep, which gets out of the drainer's
    // way for a fixed cost instead of hammering the scheduler.
    if (__builtin_expect(c.seq.load(std::memory_order_acquire) != pos, 0)) {
        // TIMED: this wait was invisible to every stall counter, yet it is the
        // one place a Put blocks on the WAL DRAINER rather than on a lock. At
        // 1.5M puts/s a 32K-cell ring is ~21ms of slack, so a single drainer
        // fsync stall can empty it and put every writer into 20us sleeps.
        const auto wal_wait_t0 = std::chrono::steady_clock::now();
        for (unsigned spins = 0; c.seq.load(std::memory_order_acquire) != pos; ++spins) {
            if (spins < 512) {
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#endif
            } else {
                std::this_thread::sleep_for(std::chrono::microseconds(20));
            }
        }
        stall_walring_.Record(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - wal_wait_t0).count()));
    }
    c.kind = kind;
    c.op_seq = op_seq;
    c.key_len = static_cast<uint16_t>(key_len);
    c.value_len = static_cast<uint16_t>(value_len);
    if (key_len) std::memcpy(c.payload, key, key_len);
    if (value_len) std::memcpy(c.payload + key_len, value, value_len);
    c.seq.store(pos + 1, std::memory_order_release);
}

void Database::MallocTrimThreadMain() {
    NameCurrentThreadStack();
    // Return glibc's free bins to the OS on a coarse timer. Sleeps in short
    // slices so shutdown is prompt without making the trim itself frequent.
    const auto interval =
        std::chrono::milliseconds(config_.malloc_trim_interval_ms);
    auto next = std::chrono::steady_clock::now() + interval;
    while (!shutdown_flag_.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (std::chrono::steady_clock::now() < next) continue;
        ::malloc_trim(0);
        next = std::chrono::steady_clock::now() + interval;
    }
}

void Database::SmoothingSampleThreadMain() {
    NameCurrentThreadStack();
    pthread_setname_np(pthread_self(), "axiom-smooth");
    // Measurement only. One line per second: the period is the reporting
    // resolution of this diagnostic, not a control constant.
    using clock = std::chrono::steady_clock;
    const auto opened = clock::now();
    auto ns_since = [](clock::time_point a, clock::time_point b) {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
    };
    auto write_bytes = [this] {
        uint64_t bytes = 0;
        for (const auto& counter : foreground_write_counters_)
            bytes += counter.bytes.load(std::memory_order_relaxed);
        return bytes;
    };
    const auto io0 = IoAccount::Instance().Snapshot();
    auto io_prev = io0;
    uint64_t writes0 = write_bytes(), writes_prev = writes0;
    auto callers_prev = caller_slack_.Sum();
    auto prev = opened;
    std::unique_lock<std::mutex> lock(smoothing_sample_mutex_);
    while (!shutdown_flag_.load(std::memory_order_acquire)) {
        smoothing_sample_cv_.wait_for(lock, std::chrono::seconds(1));
        if (shutdown_flag_.load(std::memory_order_acquire)) break;
        const auto now = clock::now();
        const uint64_t dt = ns_since(prev, now);
        if (dt < 500000000ull) continue;   // spurious wake
        const auto io = IoAccount::Instance().Snapshot();
        const uint64_t writes = write_bytes();
        const auto callers = caller_slack_.Sum();
        pressure_pipeline_.SetCallersInside(callers.active);
        LogDiagnostic(LogLevel::Info, "database", [&](std::ostream& log) {
            const double secs = static_cast<double>(dt) / 1e9;
            auto rate = [&](int c) {
                return static_cast<double>(io.bytes[c] - io_prev.bytes[c]) / secs;
            };
            const double cmp_rd = rate(IoAccount::kCompactRead);
            const double cmp_wr = rate(IoAccount::kCompactWrite);
            const double flush = rate(IoAccount::kFlushWrite);
            const double ingest = static_cast<double>(writes - writes_prev) / secs;
            // Background bytes per user byte written since this database opened.
            const uint64_t bg_total =
                (io.bytes[IoAccount::kCompactRead] - io0.bytes[IoAccount::kCompactRead]) +
                (io.bytes[IoAccount::kCompactWrite] - io0.bytes[IoAccount::kCompactWrite]);
            const uint64_t user_total = writes - writes0;
            const double amp = user_total ? static_cast<double>(bg_total) / user_total : 0.0;
            const double floor = ingest * amp;
            const double ns = static_cast<double>(dt);
            const double inside = (callers.inside_ns - callers_prev.inside_ns) / ns;
            const double outside = (callers.outside_ns - callers_prev.outside_ns) / ns;
            const double outside_cpu = (callers.outside_cpu_ns - callers_prev.outside_cpu_ns) / ns;
            const double calls = (callers.calls - callers_prev.calls) / secs;
            // Bottom-hold inputs, read without changing any decision.
            const uint32_t tiers = static_cast<uint32_t>(bucket_id_allocator_->NumTiers());
            int settled = -1, can_grow = -1, needs_mass = -1;
            uint64_t reference = 0, cohort = 0;
            if (config_.rolling_bottom && tiers >= 4) {
                const uint32_t feeder = tiers - 3;
                settled = RollingTiersSettled(feeder) ? 1 : 0;
                can_grow = CanGrowYoungPreterminal(feeder) ? 1 : 0;
                if (RollingPreterminalMass(&reference, &cohort))
                    needs_mass = axiom::RollingPreterminalNeedsMass(reference, cohort) ? 1 : 0;
            }
            // Publish the complete sample as one record across database sinks.
            log << "[merge-smoothing] elapsed_ms=" << ns_since(opened, now) / 1000000
                 << " ingest_Bps=" << static_cast<uint64_t>(ingest)
                 << " flush_Bps=" << static_cast<uint64_t>(flush)
                 << " cmp_rd_Bps=" << static_cast<uint64_t>(cmp_rd)
                 << " cmp_wr_Bps=" << static_cast<uint64_t>(cmp_wr)
                 << " amp_cum=" << amp
                 << " floor_Bps=" << static_cast<uint64_t>(floor)
                 << " calls_ps=" << static_cast<uint64_t>(calls)
                 << " callers_active=" << callers.active
                 << " caller_timing=" << (caller_slack_.MeasuresTime() ? 1 : 0);
            if (caller_slack_.MeasuresTime()) {
                log << " callers_inside=" << inside
                     << " callers_outside_cpu=" << outside_cpu
                     << " callers_idle=" << (outside - outside_cpu);
            }
            log << " tiers=" << tiers
                 << " hold_settled=" << settled
                 << " needs_mass=" << needs_mass
                 << " reference_pages=" << reference
                 << " cohort_pages=" << cohort
                 << " can_grow=" << can_grow << '\n';
            if (IoScheduler::Instance().mode() == IoScheduler::Mode::kPressure) {
                // Per-class feedback state: weight, outstanding/in-flight requests,
                // last step's latency (us), cumulative scheduler wait (ms).
                const auto io = IoScheduler::Instance().GetStats();
                log << "[io-pressure] elapsed_ms=" << ns_since(opened, now) / 1000000
                     << " callers=" << io.pr_steps;
                for (size_t c = 0; c < IoAccount::kNumClasses; ++c)
                    log << ' ' << IoAccount::Name(static_cast<IoAccount::Class>(c))
                         << "=w" << io.pr_weight[c] << "/o" << io.pr_outstanding[c]
                         << "/i" << io.pr_inflight[c] << "/l" << io.pr_latency_us[c]
                         << "/q" << io.classes[c].queue_ns / 1000000;
                log << '\n';
                const auto scan_pressure = scan_compaction_pressure_.GetStats();
                log << "[scan-compaction-pressure] elapsed_ms="
                     << ns_since(opened, now) / 1000000
                     << " pressure=" << scan_pressure.pressure
                     << " scans_outstanding=" << scan_pressure.scans_outstanding
                     << " read_outstanding=" << scan_pressure.compaction_outstanding[0]
                     << " write_outstanding=" << scan_pressure.compaction_outstanding[1]
                     << " read_lead=" << scan_pressure.scan_lead[0]
                     << " write_lead=" << scan_pressure.scan_lead[1]
                     << " read_allowance=" << scan_pressure.allowance[0]
                     << " write_allowance=" << scan_pressure.allowance[1]
                     << " waiters=" << scan_pressure.waiters
                     << " waits=" << scan_pressure.waits
                     << " wait_ms=" << scan_pressure.wait_ns / 1000000 << '\n';
                log << "[io-pressure-ready] elapsed_ms="
                     << ns_since(opened, now) / 1000000;
                for (size_t c = 0; c < IoAccount::kNumClasses; ++c) {
                    log << ' ' << IoAccount::Name(static_cast<IoAccount::Class>(c))
                         << "=grants:" << io.classes[c].grants
                         << ",contended:" << io.pr_contended[c]
                         << ",competing:" << io.pr_competing[c]
                         << ",sleeping:" << io.classes[c].queued;
                }
                log << '\n';
            }
            if (ns_since(opened, now) / 1000000000 % 10 == 0) {
                // Memtable cursor sources and order-index merges (cumulative).
                log << "[scan-memtable] elapsed_ms=" << ns_since(opened, now) / 1000000
                     << " scans=" << scan_stat_scans_.load(std::memory_order_relaxed)
                     << " sets=" << scan_stat_mem_sets_.load(std::memory_order_relaxed)
                     << " active_runs=" << scan_stat_mem_active_runs_.load(std::memory_order_relaxed)
                     << " active_tails=" << scan_stat_mem_active_tails_.load(std::memory_order_relaxed)
                     << " sealed_merged=" << scan_stat_mem_sealed_merged_.load(std::memory_order_relaxed)
                     << " sealed_runs=" << scan_stat_mem_sealed_runs_.load(std::memory_order_relaxed)
                     << " sealed_tails=" << scan_stat_mem_sealed_tails_.load(std::memory_order_relaxed)
                     << " order_merges=" << Memtable::OrderIndexMerges()
                     << " order_merge_refusals=" << Memtable::OrderIndexMergeRefusals() << '\n';
            }
        });
        io_prev = io;
        writes_prev = writes;
        callers_prev = callers;
        prev = now;
    }
}

void Database::StopSmoothingSampleThread() {
    if (!smoothing_sample_thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(smoothing_sample_mutex_);
    }
    smoothing_sample_cv_.notify_all();
    smoothing_sample_thread_.join();
}

bool Database::PrepareWalSync(int& sync_fd, uint64_t& mark, uint64_t& append_end,
                              std::shared_ptr<WalWritePipeline>& pipeline, uint64_t& before,
                              std::string& retired_path) {
    int prepared_fd = -1;
    std::error_code error;
    uint64_t prepared_mark = 0;
    uint64_t prepared_end = 0;
    try {
        const auto publish_t0 = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> wal_lock(wal_mutex_);
        if (wal_error_.load(std::memory_order_acquire)) return false;
        // Another preparation already captured this complete-frame prefix.
        // In particular, the drainer need not queue it again after the worker
        // extends the pending request immediately before claiming it.
        if (wal_drained_before_ <= wal_published_before_) return true;
        // Allocate the dependency name before taking a duplicate descriptor.
        // A failed preparation must not leak an fd or partially replace the
        // currently active request's borrowed pipeline/descriptor tuple.
        std::string prepared_retired_path = wal_last_retired_path_;
        if (wal_) {
            error = wal_->PublishForBarrier(&prepared_mark, &prepared_end);
            if (!error) prepared_fd = wal_->DuplicateFileDescriptorNoDrain();
        }
        if (!error && prepared_fd >= 0) {
            sync_fd = prepared_fd;
            mark = prepared_mark;
            append_end = prepared_end;
            pipeline = wal_->SharedPipeline();
            before = wal_drained_before_;
            retired_path = std::move(prepared_retired_path);
            wal_published_before_ = before;
        }
        wal_barrier_publish_ns_.fetch_add(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - publish_t0).count()), std::memory_order_relaxed);
    } catch (const std::system_error& failure) { error = failure.code(); }
      catch (const std::bad_alloc&) { error = std::error_code(ENOMEM, std::system_category()); }
    if (error || prepared_fd < 0) {
        const int failure = error ? error.value() : (errno ? errno : EIO);
        wal_sync_errors_.fetch_add(1, std::memory_order_relaxed);
        LogDiagnostic(LogLevel::Error, "wal", [&](std::ostream& log) {
            log << "[wal-sync] prepare failed: " << std::strerror(failure) << '\n';
        });
        RememberWalError(failure);
        return false;
    }
    return true;
}

bool Database::TryScheduleWalSync() {
    {
        std::lock_guard<std::mutex> lock(wal_sync_mutex_);
        // The first successor is submitted while the active sync runs. Later
        // full buffers still issue from Append, but its short tail stays in
        // the existing packing buffer until this request is actually claimed.
        if (wal_sync_pending_) return false;
    }
    int sync_fd = -1;
    uint64_t mark = 0, before = 0, append_end = 0;
    std::shared_ptr<WalWritePipeline> pipeline;
    std::string retired_path;
    if (!PrepareWalSync(sync_fd, mark, append_end, pipeline, before, retired_path)) return false;
    if (sync_fd < 0) return true; // the active worker already captured it
    {
        std::lock_guard<std::mutex> lock(wal_sync_mutex_);
        // Only the drainer creates a new pending request. The worker keeps
        // its slot occupied while refreshing it, then takes an immutable copy.
        if (wal_sync_pending_ || wal_sync_fd_ >= 0) std::abort();
        wal_sync_fd_ = sync_fd;
        wal_sync_mark_ = mark;
        wal_sync_append_end_ = append_end;
        wal_sync_pipeline_ = pipeline;
        wal_sync_before_ = before;
        wal_sync_retired_path_ = std::move(retired_path);
        wal_sync_pending_ = true;
        wal_sync_busy_.store(true, std::memory_order_release);
        wal_sync_requests_.fetch_add(1, std::memory_order_relaxed);
    }
    wal_sync_cv_.notify_one();
    return true;
}

void Database::WalSyncThreadMain() {
    pthread_setname_np(pthread_self(), "axiom-walsync");
    NameCurrentThreadStack();
    for (;;) {
        int sync_fd = -1;
        uint64_t mark = 0, before = 0, append_end = 0;
        std::shared_ptr<WalWritePipeline> pipeline;
        std::string retired_path;
        {
            std::unique_lock<std::mutex> lock(wal_sync_mutex_);
            wal_sync_cv_.wait(lock, [this] {
                return wal_sync_pending_ || wal_sync_stop_;
            });
            if (!wal_sync_pending_ && wal_sync_stop_) break;
            sync_fd = wal_sync_fd_;
            mark = wal_sync_mark_;
            append_end = wal_sync_append_end_;
            before = wal_sync_before_;
            pipeline = wal_sync_pipeline_;
            retired_path = std::move(wal_sync_retired_path_);
        }
        // Keep the pending slot occupied while sealing its remaining tail.
        // The drainer continues serializing frames and issuing full buffers.
        // wal_mutex_ spans complete frames and the rotation/retirement handoff,
        // so this captures one consistent prefix without rewriting any page
        // belonging to an executing or completed durability barrier.
        const int prepared_fd = sync_fd;
        PrepareWalSync(sync_fd, mark, append_end, pipeline, before, retired_path);
        if (sync_fd != prepared_fd && storage::close(prepared_fd) != 0) {
            const int failure = errno ? errno : EIO;
            wal_sync_errors_.fetch_add(1, std::memory_order_relaxed);
            RememberWalError(failure);
        }
        {
            std::lock_guard<std::mutex> lock(wal_sync_mutex_);
            if (!wal_sync_pending_ || wal_sync_fd_ != prepared_fd) std::abort();
            wal_sync_fd_ = -1;
            wal_sync_pending_ = false;
            wal_sync_pipeline_.reset(); // local request pins accepted jobs
        }
        // Slot release permits the next data submission immediately. No WAL
        // or publication mutex is held during the current durability barrier.
        { std::lock_guard<std::mutex> wake(wal_drain_mutex_); wal_drain_cv_.notify_one(); }

        int rc = 0;
        int sync_errno = 0;
        {
            // Retirement can itself need the catalog commit guard. Settle it
            // before beginning the current catalog transaction, never from
            // the completion callback while that guard is held.
            if (!retired_path.empty()) WaitWalRetired(retired_path);
            // Preserve the test hook's existing position outside storage's
            // catalog guard. Tests deliberately pause it across rotations.
            if (wal_before_sync_test_hook_) {
                if (pipeline && mark) if (const auto error = pipeline->WaitCompleted(mark)) {
                    rc = -1; sync_errno = error.value();
                }
                if (rc == 0) wal_before_sync_test_hook_();
            }
            struct Completion {
                Database* database;
                WalWritePipeline* pipeline;
                uint64_t mark;
            } completion{this, pipeline.get(), mark};
            const auto ready = +[](void* opaque) noexcept -> int {
                auto& c = *static_cast<Completion*>(opaque);
                if (c.pipeline && c.mark) if (const auto error = c.pipeline->WaitCompleted(c.mark)) {
                    return error.value(); // storage completion contract: errno, not POSIX -1
                }
                return 0;
            };
            IoScope io(IoAccount::kWalFsync, 0);
            if (rc == 0 && append_end) {
                // The exact prefix was sealed under wal_mutex_; no later
                // append rewrites these pages. Prepare the catalog body while
                // data jobs finish, then preserve both durability barriers.
                rc = storage::fsync_after_append(sync_fd, append_end, ready, &completion);
            } else if (rc == 0) {
                if (const int error = ready(&completion)) { rc = -1; sync_errno = error; }
                else rc = storage::fsync(sync_fd);
            }
            if (rc != 0 && !sync_errno) sync_errno = errno ? errno : EIO;
            io.Settle(0);
        }
        // A file's contents and directory entry are separate persistence
        // obligations. Pool Sync commits both in its catalog transaction.
        if (rc == 0 && !storage::IsPoolFd(sync_fd)) {
            const int directory = storage::open(config_.data_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (directory < 0) { rc = -1; sync_errno = errno; }
            else {
                if (storage::fsync(directory) != 0) { rc = -1; sync_errno = errno; }
                if (storage::close(directory) != 0 && rc == 0) { rc = -1; sync_errno = errno; }
            }
        }
        if (axiom::storage::close(sync_fd) != 0 && rc == 0) {
            rc = -1;
            sync_errno = errno;
        }
        if (rc != 0) {
            wal_sync_errors_.fetch_add(1, std::memory_order_relaxed);
            LogDiagnostic(LogLevel::Error, "wal", [&](std::ostream& log) {
                log << "[wal-sync] fsync failed: " << std::strerror(sync_errno) << '\n';
            });
            RememberWalError(sync_errno);
        }
        wal_sync_completions_.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(wal_sync_mutex_);
            if (rc == 0 && wal_error_.load(std::memory_order_acquire) == 0)
                wal_durable_before_.store(before, std::memory_order_release);
            wal_sync_busy_.store(wal_sync_pending_, std::memory_order_release);
        }
        wal_durable_cv_.notify_all();
        { std::lock_guard<std::mutex> wake(wal_drain_mutex_); wal_drain_cv_.notify_one(); }
    }
}

void Database::StopWalSyncThread() {
    if (!wal_sync_thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(wal_sync_mutex_);
        wal_sync_stop_ = true;
    }
    wal_sync_cv_.notify_one();
    wal_sync_thread_.join();
}

void Database::WalDrainThreadMain() {
    pthread_setname_np(pthread_self(), "axiom-wal");
    NameCurrentThreadStack();
    const uint64_t mask = kWalRingCells - 1;
    // Group fsync policy (docs/wal_design.md): entries append to the WAL's
    // flat buffer (size-triggered write() WITHOUT fsync); the drainer fsyncs
    // on this interval when anything is pending. Loss window on power failure
    // ~= the interval; process crash loses only the un-drained ring tail.
    //
    // DIAGNOSTIC KNOB, default 5 = unchanged behaviour. AXIOM_WAL_FSYNC_MS exists
    // to separate two indistinguishable explanations for the light-window read
    // deficit. Measured 2026-07-31 across 32 light (non-merge) 1s windows:
    //   corr(wal-wr, get-rd) = -0.852   corr(wal-wr, per-Get pread) = +0.819
    //   corr(flu-wr, get-rd) = +0.427   corr(flu-wr, per-Get pread) = -0.430
    //   corr(cores,  get-rd) = -0.799   corr(cores,  per-Get pread) = +0.707
    // Flush is exonerated (its correlation with reads is POSITIVE). But wal-wr is
    // also a proxy for "write rate is high", and per-Get pread time is device
    // service time PLUS the runqueue delay before the completing thread is
    // rescheduled -- so its inflation is equally consistent with an fsync cache
    // flush and with plain CPU contention. Correlation cannot separate them.
    // Raising ONLY this interval holds bytes written and CPU per Put constant and
    // changes just the cache-flush frequency, which is the discriminating
    // intervention. Reads recovering => fsync. Reads flat => CPU.
    //
    // NOT a candidate default: the loss window on power failure is ~= this
    // interval, so changing the shipped value is a durability decision for the
    // author, not a performance one.
    long fsync_ms = 5;
    if (const char* e = std::getenv("AXIOM_WAL_FSYNC_MS")) {
        char* end = nullptr;
        const long v = std::strtol(e, &end, 10);
        if (end != e && v >= 0) fsync_ms = v;
    }
    const auto kFsyncInterval = std::chrono::milliseconds(fsync_ms);
    auto last_fsync = std::chrono::steady_clock::now();
    bool dirty_since_fsync = false;
    bool frame_open = false;
    uint64_t frame_first = 0;
    auto maybe_fsync = [&](bool force) {
        try {
        if (!dirty_since_fsync || frame_open) return;
        if (wal_error_.load(std::memory_order_acquire)) return;
        const auto now = std::chrono::steady_clock::now();
        const bool requested = wal_sync_wanted_.load(std::memory_order_acquire) >
                               wal_durable_before_.load(std::memory_order_acquire);
        if (!force && !requested && now - last_fsync < kFsyncInterval) return;
        if (force) {
            // Shutdown is an explicit synchronous durability boundary. It is
            // rare and ring reclamation is already complete, so it remains on
            // this thread and cannot strand live producers.
            std::lock_guard<std::mutex> lock(wal_mutex_);
            if (wal_) RecordWalFailure(wal_->FlushRaw(/*fsync_now=*/true), "drainer final flush");
            last_fsync = now;
            dirty_since_fsync = false;
        } else if (TryScheduleWalSync()) {
            last_fsync = now;
            dirty_since_fsync = false;
        }
        } catch (const std::system_error& error) {
            RecordWalFailure(error.code(), "WAL sync preparation");
        } catch (const std::bad_alloc&) {
            RecordWalFailure(std::error_code(ENOMEM, std::system_category()), "WAL sync allocation");
        }
    };
    while (true) {
        WalRingCell& c = wal_ring_[wal_ring_deq_.position & mask];
        if (c.seq.load(std::memory_order_acquire) != wal_ring_deq_.position + 1) {
            maybe_fsync(/*force=*/false);
            if (wal_drain_stop_.load(std::memory_order_relaxed) &&
                wal_ring_enq_.position.load(std::memory_order_acquire) ==
                    wal_ring_deq_.position) {
                maybe_fsync(/*force=*/true);
                break;  // stopped and fully drained
            }
            std::unique_lock<std::mutex> idle(wal_drain_mutex_);
            wal_drain_cv_.wait_for(idle, std::chrono::microseconds(50), [&] {
                if (wal_drain_stop_.load(std::memory_order_relaxed) ||
                    c.seq.load(std::memory_order_acquire) == wal_ring_deq_.position + 1)
                    return true;
                if (wal_sync_wanted_.load(std::memory_order_acquire) <=
                    wal_durable_before_.load(std::memory_order_acquire) ||
                    wal_error_.load(std::memory_order_acquire) || !dirty_since_fsync)
                    return false;
                // New ring data always wakes the drainer. A short tail alone
                // needs another preparation only when the worker releases the
                // pending slot; the worker refreshes that tail before claiming.
                std::lock_guard<std::mutex> sync(wal_sync_mutex_);
                return !frame_open && !wal_sync_pending_;
            });
            continue;
        }
        if (wal_error_.load(std::memory_order_acquire)) {
            // A producer may own more positions than fit in the ring. Keep
            // releasing cells until every accepted producer can return; no
            // error-path queue locks, new I/O, rotation or durability advance.
            c.seq.store(wal_ring_deq_.position + kWalRingCells, std::memory_order_release);
            ++wal_ring_deq_.position;
            continue;
        }
        try {
        if (c.kind == 1) {
            // Rotate: close the old file (flushing its buffer) and open the
            // pre-generated path. Ring order guarantees all prior entries
            // already went to the old file.
            std::string path(reinterpret_cast<const char*>(c.payload), c.key_len);
            const auto rotate_t0 = std::chrono::steady_clock::now();
            std::unique_ptr<WAL> retiring;
            {
                std::lock_guard<std::mutex> lock(wal_mutex_);
                std::shared_ptr<WalWritePipeline> spare;
                if (wal_) {
                    // Measured 2026-09-16: the old synchronous Close() here did
                    // two device flushes, a footer write and a four-thread
                    // teardown, then the new WAL created four more threads,
                    // all on this one drainer thread while the 8 MiB ring
                    // holds ~6.6 ms of inserts at 5M/s. Every rotation parked
                    // all 16 writers. Now: append the footer, submit the stage
                    // tail as a short block, and hand the pipeline to the
                    // successor with this file's blocks still in flight; the
                    // retire helper waits for them, fsyncs and closes off the
                    // drain path.
                    std::error_code release_error;
                    spare = wal_->ReleasePipeline(&release_error);
                    if (RecordWalFailure(release_error, "release WAL pipeline for rotation")) continue;
                }
                if (wal_error_.load(std::memory_order_acquire)) continue;
                WALConfig wal_config;
                wal_config.framed = true;
                wal_config.max_bytes_threshold = config_.wal_max_bytes_threshold;
                wal_config.max_entries_threshold = config_.wal_max_entries_threshold;
                wal_config.num_memtables = config_.num_memtables;
                wal_config.wal_file_path = path;
                auto successor = std::make_unique<WAL>(wal_config, shutdown_io_.diagnostics());
                if (RecordWalFailure(successor->RememberError({}), "open successor WAL")) continue;
                if (spare) successor->SetSparePipeline(std::move(spare));
                retiring = std::move(wal_);
                wal_ = std::move(successor);
                if (retiring) {
                    try {
                        wal_last_retired_path_ = retiring->GetConfig().wal_file_path;
                        EnqueueWalRetire(retiring);
                    } catch (...) {
                        wal_failed_retire_ = std::move(retiring);
                        // No queued retirement owns this path; a failed sync
                        // must not wait for a queue item that does not exist.
                        wal_last_retired_path_.clear();
                        throw;
                    }
                }
                // Publish the new file, predecessor dependency and complete
                // ring prefix together for the sync worker's preparation.
                if (!wal_error_.load(std::memory_order_acquire))
                    wal_drained_before_ = wal_ring_deq_.position + 1;
            }
            wal_rotations_.fetch_add(1, std::memory_order_relaxed);
            wal_rotate_ns_.fetch_add(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - rotate_t0).count()), std::memory_order_relaxed);
            dirty_since_fsync = true; // a barrier also covers earlier rotated files
            // Free the rotation cell and advance. (The data-cell path below does
            // this inside its batch loop; the rotation cell is consumed alone,
            // so it must be released here — omitting it deadlocks the drainer on
            // this cell and, once the ring fills, every writer with it.)
            c.seq.store(wal_ring_deq_.position + kWalRingCells,
                        std::memory_order_release);
            wal_ring_deq_.position++;
        } else {
            // Drain a RUN of ready data cells under ONE wal_mutex_ acquisition.
            // This lock was previously taken and released per entry — 1.4M
            // lock/unlock pairs per second at f20 — while the drainer is the
            // one thread that must keep up with all 8 writers (when it falls
            // behind the ring fills and every writer stalls in
            // WalRingEnqueue). Batching cuts the drainer's per-entry overhead
            // by up to kWalDrainBatch-fold. Ring order — and therefore WAL
            // record order — is unchanged: cells are consumed strictly in
            // sequence, and a rotation cell (kind==1) breaks the batch so it
            // still swaps `wal_` on its own, after every prior entry has been
            // appended to the old file.
            constexpr unsigned kWalDrainBatch = 256;
            std::lock_guard<std::mutex> lock(wal_mutex_);
            // Hold the WAL's buffer lock for the whole run too: AppendRaw takes
            // it per entry, which cost another 1.4M lock/unlock pairs per second
            // even though this thread is the only appender. Scoped so it is
            // released before maybe_fsync() below (which re-takes it).
            std::unique_lock<std::mutex> wal_batch;
            if (wal_) wal_batch = wal_->BeginBatch();
            unsigned drained = 0;
            for (;;) {
                if (wal_error_.load(std::memory_order_acquire)) break;
                WalRingCell& cc = wal_ring_[wal_ring_deq_.position & mask];
                if (cc.seq.load(std::memory_order_acquire) != wal_ring_deq_.position + 1) {
                    if (!frame_open) break;
                    // A large frame can exceed the ring. Its producer needs
                    // only freed cells, never wal_mutex_, to finish streaming.
                    std::this_thread::yield(); continue;
                }
                if (cc.kind == 1) break;  // rotation: next outer pass handles it
                if (wal_) {
                    std::error_code append_error;
                    if (cc.kind == 2 || cc.kind == 3) {
                        if (cc.kind == 2) { frame_first = wal_frame::Load64(cc.payload + 16); frame_open = true; }
                        append_error = wal_->AppendFrameFragment(cc.payload, cc.key_len,
                            frame_first, cc.op_seq, cc.value_len != 0);
                        if (cc.value_len) frame_open = false;
                    } else append_error = wal_->AppendRawBatched(cc.payload, cc.key_len,
                                              cc.payload + cc.key_len,
                                              cc.value_len, cc.op_seq);
                    if (RecordWalFailure(append_error, "drain append")) break;
                    dirty_since_fsync = true;
                }
                // Free the cell (writers may reuse it immediately).
                cc.seq.store(wal_ring_deq_.position + kWalRingCells,
                             std::memory_order_release);
                wal_ring_deq_.position++;
                if (!frame_open && !wal_error_.load(std::memory_order_acquire))
                    wal_drained_before_ = wal_ring_deq_.position;
                if (++drained >= kWalDrainBatch && !frame_open) break;
            }
        }
        } catch (const std::system_error& error) {
            std::lock_guard<std::mutex> lock(wal_mutex_);
            if (wal_) wal_->RememberError(error.code());
            RecordWalFailure(error.code(), "WAL drain");
        } catch (const std::bad_alloc&) {
            const auto error = std::error_code(ENOMEM, std::system_category());
            std::lock_guard<std::mutex> lock(wal_mutex_);
            if (wal_) wal_->RememberError(error);
            RecordWalFailure(error, "WAL drain allocation");
        }
        maybe_fsync(/*force=*/false);
    }
}

void Database::EnqueueWalRetire(std::unique_ptr<WAL>& wal) {
    std::lock_guard<std::mutex> lock(wal_retire_mutex_);
    const auto inserted = wal_retiring_paths_.insert(wal->GetConfig().wal_file_path);
    try { wal_retire_queue_.push_back(std::move(wal)); }
    catch (...) { if (inserted.second) wal_retiring_paths_.erase(inserted.first); throw; }
    const uint64_t depth = wal_retire_queue_.size();
    uint64_t old = wal_retire_max_depth_.load(std::memory_order_relaxed);
    while (old < depth && !wal_retire_max_depth_.compare_exchange_weak(old, depth, std::memory_order_relaxed)) {}
    wal_retire_cv_.notify_all();
}

void Database::WaitWalRetired(const std::string& path) {
    std::unique_lock<std::mutex> lock(wal_retire_mutex_);
    wal_retire_cv_.wait(lock, [this, &path] {
        return wal_retiring_paths_.find(path) == wal_retiring_paths_.end();
    });
}

void Database::WalRetireThreadMain() {
    pthread_setname_np(pthread_self(), "axiom-walret");
    NameCurrentThreadStack();
    for (;;) {
        std::unique_ptr<WAL> wal;
        {
            std::unique_lock<std::mutex> lock(wal_retire_mutex_);
            wal_retire_cv_.wait(lock, [this] {
                return !wal_retire_queue_.empty() || wal_retire_stop_;
            });
            if (wal_retire_queue_.empty()) return;
            wal = std::move(wal_retire_queue_.front());
            wal_retire_queue_.pop_front();
        }
        const auto t0 = std::chrono::steady_clock::now();
        const auto& path = wal->GetConfig().wal_file_path;
        // Footer at the recorded end offset, fsync, close: the same durable
        // shape the synchronous rotation produced, one file behind it.
        wal->RememberError(std::error_code(wal_error_.load(std::memory_order_acquire), std::system_category()));
        if (!RecordWalFailure(wal->Close(), "retire rotated WAL")) {
            const auto range = wal->GetSequenceNumberRange();
            try { UpdateWALMetadata(path, range.first, range.second); }
            catch (const std::system_error& error) { RecordWalFailure(error.code(), "retired WAL metadata"); }
            catch (const std::bad_alloc&) {
                RecordWalFailure(std::error_code(ENOMEM, std::system_category()), "retired WAL metadata allocation");
            }
        }
        wal_retire_ns_.fetch_add(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - t0).count()), std::memory_order_relaxed);
        wal_retired_.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(wal_retire_mutex_);
            wal_retiring_paths_.erase(path);
        }
        wal_retire_cv_.notify_all();
        wal.reset();
    }
}

void Database::StopWalRetireThread() {
    if (!wal_retire_thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(wal_retire_mutex_);
        wal_retire_stop_ = true;
    }
    wal_retire_cv_.notify_all();
    wal_retire_thread_.join();
    LogDiagnostic(LogLevel::Info, "wal", [&](std::ostream& log) {
        log << "[axiom-wal-drain] rotations=" << wal_rotations_.load()
            << " retired=" << wal_retired_.load() << " rotate_ns=" << wal_rotate_ns_.load()
            << " barrier_publish_ns=" << wal_barrier_publish_ns_.load()
            << " retire_ns=" << wal_retire_ns_.load()
            << " retire_max_depth=" << wal_retire_max_depth_.load() << '\n';
    });
}

void Database::RotateWALAsync() {
    // WAL-disabled databases do not allocate wal_ring_.  Rotation still occurs
    // normally when a memtable set fills, so this guard must precede every
    // access to the ring (and path publication).  Without it, the first
    // memtable rotation dereferences a null wal_ring_.
    if (config_.disable_wal || wal_replaying_.load(std::memory_order_acquire)) return;
    if (wal_error_.load(std::memory_order_acquire)) return;

    if (!wal_ring_) {
        LogDiagnostic(LogLevel::Error, "wal", [&](std::ostream& log) {
            log << "[wal] FATAL: rotation requested before WAL ring initialization\n";
        });
        std::abort();
    }

    std::string new_path;
    {
        // wal_mutex_ makes id-mint + name + publish ONE atomic decision against
        // CreateNewWAL, which is the other writer of both fields. Removing it
        // raced the two: measured single-writer load 918k -> 593k puts/s, L0 bsp
        // stalled at 18-19 instead of 22, read amp 0.33 -> 1.0+.
        std::lock_guard<std::mutex> lock(wal_mutex_);
        const uint64_t wal_id = next_wal_id_.fetch_add(1, std::memory_order_relaxed);
        new_path = config_.data_directory + "/wal-" + std::to_string(wal_id) + ".wal";
        // A rotation marker has fixed storage. Keep the previous WAL identity
        // authoritative if this successor cannot be represented in the ring.
        if (new_path.size() <= kWalCellPayload)
            current_wal_file_path_ = new_path;
    }
    // Marker enqueued outside wal_mutex_ (the drainer needs that mutex to make
    // progress; enqueueing under it could deadlock on a full ring).
    if (new_path.size() > kWalCellPayload) {
        // Callers may already own a sealed set or a published batch. Latch
        // before their joins, but let those callers finish transferring their
        // known owners instead of throwing through a manual handoff. No marker
        // or successor path was published; the existing WAL remains recovery
        // authority. This capacity refusal is independent of invariant policy.
        shutdown_io_.BeginFailure(ENAMETOOLONG);
        RecordWalFailure(std::error_code(ENAMETOOLONG, std::system_category()),
                         "rotation marker path");
        return;
    }
    WalRingEnqueue(/*kind=*/1, reinterpret_cast<const uint8_t*>(new_path.data()),
                   new_path.size(), nullptr, 0, 0);
}

void Database::CreateNewWAL() {
    // Keep the disabled mode genuinely WAL-free.  EnsureActiveMemtableSet() is
    // shared by WAL and no-WAL construction, so the decision belongs here as
    // well as in Put() and RotateWALAsync().
    if (config_.disable_wal) return;

    std::lock_guard<std::mutex> lock(wal_mutex_);
    
    // Flush and close the old WAL if it exists
    if (wal_) {
        const auto error = wal_->Close();
        if (RecordWalFailure(error, "new WAL rotation")) throw std::system_error(error, "new WAL rotation");
        wal_.reset();
    }
    
    // Check if we should reuse an existing empty WAL file
    const std::string existing_path = current_wal_file_path_;
    if (!existing_path.empty() && axiom::storage::fs::exists(existing_path)) {
        if (storage::fs::file_size(existing_path) == 0) {
            // Reuse the empty WAL file
            WALConfig wal_config;
                wal_config.framed = true;
            wal_config.max_bytes_threshold = config_.wal_max_bytes_threshold;
            wal_config.max_entries_threshold = config_.wal_max_entries_threshold;
            wal_config.num_memtables = config_.num_memtables;
            wal_config.wal_file_path = existing_path;
            wal_ = std::make_unique<WAL>(wal_config, shutdown_io_.diagnostics());
            return;
        }
    }

    // Generate a new WAL file path with sequential ID
    uint64_t wal_id = next_wal_id_.fetch_add(1, std::memory_order_relaxed);
    const std::string fresh_path =
        config_.data_directory + "/wal-" + std::to_string(wal_id) + ".wal";
    current_wal_file_path_ = fresh_path;

    // Create new WAL
    WALConfig wal_config;
                wal_config.framed = true;
    wal_config.max_bytes_threshold = config_.wal_max_bytes_threshold;
    wal_config.max_entries_threshold = config_.wal_max_entries_threshold;
    wal_config.num_memtables = config_.num_memtables;
    wal_config.wal_file_path = fresh_path;
    wal_ = std::make_unique<WAL>(wal_config, shutdown_io_.diagnostics());
}

void Database::LoadWALMetadata() {
    // Never append to a retained stream: it may end in an incomplete frame.
    // Its complete prefix is replayed separately before Open returns.
    uint64_t next = 0;
    for (const auto& entry : storage::fs::directory_iterator(config_.data_directory)) {
        const std::string name = entry.path().filename().string();
        if (name.size() < 7 || name.compare(0, 4, "wal-") || entry.path().extension() != ".wal") continue;
        size_t used = 0;
        const std::string digits = name.substr(4, name.size() - 8);
        const uint64_t id = std::stoull(digits, &used);
        if (used != digits.size() || id == UINT64_MAX)
            throw std::runtime_error("invalid WAL segment identity");
        next = std::max(next, id + 1);
    }
    next_wal_id_.store(next, std::memory_order_relaxed);
}

void Database::UpdateWALMetadata(const std::string& wal_file_path, uint64_t first_seq, uint64_t last_seq) {
    std::lock_guard<std::mutex> lock(wal_metadata_mutex_);
    wal_metadata_[wal_file_path] = {first_seq, last_seq};
}

void Database::LoadBucketMetadata() {
    MetadataWriteGuard lock(*this);
    // Marker files, not stray metadata files, are the live-run namespace.
    // Incremental compaction checkpoints may intentionally have only rmeta;
    // conversely, a crash can leave an orphan bmeta behind. Iterating allocator
    // state handles both cases and matches TRL replay's publication rule.
    for (const std::string& bucket_id : bucket_id_allocator_->GetRecencyOrder()) {
        BucketMetadata metadata;
        std::error_code error = metadata.load_from_disk(
            config_.data_directory, bucket_id);
        if (!error) {
            PublishBucketMetadataLocked(bucket_id, std::move(metadata));
        } else {
            // A committed run may contain only range markers, with no point
            // routes to expose its absence. Skipping it could resurrect older
            // values, so recovery must reject the whole open before writers
            // and database background threads start.
            throw std::system_error(error,
                "cannot load committed run metadata: " + bucket_id);
        }
    }
}

void Database::PrintBucketStats() const {
    std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
    
    if (bucket_metadata_.empty()) {
        std::cout << "No buckets found in data directory." << std::endl;
        return;
    }
    
    std::cout << "\n=== Bucket Metadata Summary ===" << std::endl;
    std::cout << "Total buckets: " << bucket_metadata_.size() << std::endl;
    std::cout << std::endl;
    
    for (const auto& [bucket_id, metadata_ptr] : bucket_metadata_) {
        const BucketMetadata& metadata = *metadata_ptr;
        std::cout << "Bucket: " << bucket_id << std::endl;
        std::cout << "  Bucket number: " << metadata.bucket_number << std::endl;
        std::cout << "  Prefix length: " << metadata.prefix_length << " bytes" << std::endl;
        // num_pages() scans the chunk vector to include readable overflow
        // extents. Compute it once: calling it in the loop condition below
        // made this diagnostic quadratic for one-page-chunk test geometries
        // and could make a successful reopen look stuck in route replay.
        const size_t total_pages = metadata.num_pages();
        std::cout << "  Total pages: " << total_pages << std::endl;
        
        // Count valid pages
        size_t valid_pages = 0;
        for (size_t i = 0; i < total_pages; ++i) {
            if (metadata.is_page_valid(i)) {
                valid_pages++;
            }
        }
        std::cout << "  Valid pages: " << valid_pages << " / " << total_pages << std::endl;
        
        // Count SSTables
        std::cout << "  SSTables: " << metadata.sstable_ids.size() << std::endl;
        if (!metadata.sstable_ids.empty()) {
            std::cout << "    SSTable IDs: ";
            for (size_t i = 0; i < metadata.sstable_ids.size(); ++i) {
                std::cout << std::hex << metadata.sstable_ids[i];
                if (i < metadata.sstable_ids.size() - 1) {
                    std::cout << ", ";
                }
            }
            std::cout << std::dec << std::endl;
        }
        
        // Calculate memory usage
        size_t fence_pointers_size = metadata.fence_pointers_raw.size();
        size_t valid_pages_size = metadata.valid_pages_bitmap.size();
        size_t sstable_ids_size = metadata.sstable_ids.size() * sizeof(uint64_t);
        
        // Calculate chunk-related memory usage and statistics
        size_t chunks_size = 0;
        uint64_t total_separators = 0;
        uint64_t total_compressed_size = 0;
        uint64_t total_uncompressed_size = 0;
        for (const auto& chunk : metadata.chunks) {
            chunks_size += sizeof(ChunkEntry) + chunk.compressed_data.size();
            total_separators += static_cast<uint64_t>(chunk.num_separators);
            total_compressed_size += chunk.compressed_data.size();
            
            // Get uncompressed size using ZSTD
            unsigned long long uncompressed_size = ZSTD_getFrameContentSize(
                chunk.compressed_data.data(), 
                chunk.compressed_data.size()
            );
            if (uncompressed_size != ZSTD_CONTENTSIZE_ERROR && uncompressed_size != ZSTD_CONTENTSIZE_UNKNOWN) {
                total_uncompressed_size += uncompressed_size;
            }
        }
        size_t chunk_separators_size = 0;
        for (const auto& sep : metadata.chunk_separators) {
            chunk_separators_size += sep.size();
        }
        
        // Print chunk statistics
        std::cout << "  Chunks: " << metadata.chunks.size() << std::endl;
        if (!metadata.chunks.empty()) {
            std::cout << "    Total separators (across all chunks): " << total_separators << std::endl;
            std::cout << "    Inter-chunk separators: " << metadata.chunk_separators.size() << std::endl;
            std::cout << "    Compressed chunk data: " << total_compressed_size << " bytes (" 
                      << (total_compressed_size / 1024.0) << " KB)" << std::endl;
            if (total_uncompressed_size > 0) {
                std::cout << "    Uncompressed chunk data: " << total_uncompressed_size << " bytes (" 
                          << (total_uncompressed_size / 1024.0) << " KB)" << std::endl;
                double compression_ratio = (1.0 - static_cast<double>(total_compressed_size) / total_uncompressed_size) * 100.0;
                std::cout << "    Compression ratio: " << std::fixed << std::setprecision(2) 
                          << compression_ratio << "%" << std::endl;
            }
        }
        
        size_t total_size = fence_pointers_size + valid_pages_size + sstable_ids_size + 
                           chunks_size + chunk_separators_size;
        
        std::cout << "  Memory usage:" << std::endl;
        std::cout << "    Fence pointers: " << fence_pointers_size << " bytes (" 
                  << (fence_pointers_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    Valid pages bitmap: " << valid_pages_size << " bytes (" 
                  << (valid_pages_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    Chunks: " << chunks_size << " bytes (" 
                  << (chunks_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    Chunk separators: " << chunk_separators_size << " bytes (" 
                  << (chunk_separators_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    SSTable IDs: " << sstable_ids_size << " bytes (" 
                  << (sstable_ids_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    Total: " << total_size << " bytes (" 
                  << (total_size / 1024.0) << " KB, " 
                  << (total_size / (1024.0 * 1024.0)) << " MB)" << std::endl;
        
        std::cout << std::endl;
    }
}

std::vector<std::string> Database::GetBucketsByRecency() const {
    std::vector<std::string> order = bucket_id_allocator_->GetRecencyOrder();
    std::shared_lock<std::shared_mutex> lock(bucket_metadata_mutex_);
    std::vector<std::string> result;
    result.reserve(order.size());
    for (const std::string& bucket_id : order) {
        const auto num = static_cast<uint16_t>(bucket_id_allocator_->ParseBucketId(bucket_id));
        if (bucket_metadata_.find(num) != bucket_metadata_.end()) {
            result.push_back(bucket_id);
        }
    }
    return result;
}

} // namespace axiom
