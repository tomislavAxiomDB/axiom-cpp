#include "sorted_run_reader.h"
#include "compaction_read_pipeline.h"
#include "varint.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
std::atomic<bool> count_preads{false};
std::atomic<uint64_t> pread_bytes{0};
std::atomic<uint64_t> nonempty_preads{0};

// Fixed test-only bookkeeping: capture just the reader owner's Open() calls,
// not the ring's mappings or allocations on its independent worker thread.
struct BufferMappings {
    struct Mapping {
        void* address = nullptr;
        size_t bytes = 0;
        bool live = true;
    };
    std::array<Mapping, 2> maps{};
    size_t count = 0;
    size_t attempts = 0;
    size_t discards = 0;
    bool capture = false;
    bool fail_spare = false;
    bool error = false;
    axiom::CompactionReadPipeline* pipeline = nullptr;
};
thread_local BufferMappings* tracked_mappings = nullptr;
}  // namespace

// Link wrapping is confined to this test binary; production reader code gets
// no per-read counters. It works even when AXIOM_INSTRUMENT is compiled out.
extern "C" ssize_t __real_pread(int fd, void* buffer, size_t bytes, off_t offset);
extern "C" ssize_t __wrap_pread(int fd, void* buffer, size_t bytes, off_t offset) {
    const ssize_t result = __real_pread(fd, buffer, bytes, offset);
    if (count_preads.load(std::memory_order_relaxed) && result > 0) {
        pread_bytes.fetch_add(static_cast<uint64_t>(result), std::memory_order_relaxed);
        nonempty_preads.fetch_add(1, std::memory_order_relaxed);
    }
    return result;
}

extern "C" void* __real_mmap(void*, size_t, int, int, int, off_t);
extern "C" void* __wrap_mmap(void* address, size_t bytes, int prot, int flags,
                              int fd, off_t offset) {
    auto* const tracked = tracked_mappings;
    const bool capture = tracked != nullptr && tracked->capture &&
                         (flags & MAP_ANONYMOUS) != 0;
    if (capture && ++tracked->attempts == 2 && tracked->fail_spare) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    void* const result = __real_mmap(address, bytes, prot, flags, fd, offset);
    if (capture && result != MAP_FAILED) {
        if (tracked->count == tracked->maps.size()) {
            tracked->error = true;
        } else {
            tracked->maps[tracked->count++] = {result, bytes, true};
        }
    }
    return result;
}

extern "C" int __real_madvise(void*, size_t, int);
extern "C" int __wrap_madvise(void* address, size_t bytes, int advice) {
    if (tracked_mappings != nullptr && advice == MADV_DONTNEED) {
        const auto begin = reinterpret_cast<uintptr_t>(address);
        for (const auto& map : tracked_mappings->maps) {
            const auto mapped = reinterpret_cast<uintptr_t>(map.address);
            if (map.address != nullptr && begin < mapped + map.bytes &&
                mapped < begin + bytes) {
                ++tracked_mappings->discards;
                if (!map.live || begin < mapped || bytes > map.bytes ||
                    begin - mapped > map.bytes - bytes)
                    tracked_mappings->error = true;
            }
        }
    }
    return __real_madvise(address, bytes, advice);
}

extern "C" int __real_munmap(void*, size_t);
extern "C" int __wrap_munmap(void* address, size_t bytes) {
    BufferMappings::Mapping* tracked = nullptr;
    if (tracked_mappings != nullptr) {
        for (auto& map : tracked_mappings->maps) {
            if (map.address == address) {
                tracked = &map;
                if (!map.live || bytes != map.bytes ||
                    (tracked_mappings->pipeline != nullptr &&
                     tracked_mappings->pipeline->GetStats().active != 0))
                    tracked_mappings->error = true;
                break;
            }
        }
    }
    const int result = __real_munmap(address, bytes);
    const int saved_errno = errno;
    if (tracked != nullptr) {
        tracked->live = result != 0;
        // Check immediately, before a later allocation can reuse the address.
        // One-page probes prove EVERY page is gone, not just one hole in a
        // larger mincore range. This never dereferences an unmapped pointer.
        for (size_t offset = 0; offset < bytes; offset += 4096) {
            unsigned char resident = 0;
            void* const page = reinterpret_cast<void*>(
                reinterpret_cast<uintptr_t>(address) + offset);
            if (::mincore(page, 4096, &resident) == 0 || errno != ENOMEM)
                tracked_mappings->error = true;
        }
    }
    errno = saved_errno;
    return result;
}

namespace {

constexpr size_t kPageSize = 4096;
constexpr size_t kPayloadPerPage = kPageSize - 2;
constexpr size_t kReadChunkPages = 256;
constexpr size_t kChunkPayload = kReadChunkPages * kPayloadPerPage;

struct Record {
    std::vector<uint8_t> key;
    std::vector<uint8_t> value;
};

struct Fixture {
    std::vector<uint8_t> stream;
    std::vector<size_t> starts;
    std::vector<size_t> encoded_sizes;
    std::vector<Record> records;

    void Add(size_t key_size, size_t value_size, uint64_t ordinal) {
        Record record{std::vector<uint8_t>(key_size),
                      std::vector<uint8_t>(value_size)};
        for (size_t i = 0; i < key_size; ++i)
            record.key[i] = static_cast<uint8_t>(
                (ordinal >> (8 * (7 - i % 8))) ^ (i / 8));
        for (size_t i = 0; i < value_size; ++i)
            record.value[i] = static_cast<uint8_t>(ordinal * 131 + i * 17);
        starts.push_back(stream.size());
        auto append_varint = [&](size_t value) {
            uint8_t encoded[axiom::VARINT_MAX_BYTES]{};
            const size_t bytes = axiom::EncodeVarint(
                encoded, sizeof(encoded), static_cast<uint32_t>(value));
            stream.insert(stream.end(), encoded, encoded + bytes);
        };
        append_varint(key_size);
        stream.insert(stream.end(), record.key.begin(), record.key.end());
        append_varint(value_size);
        stream.insert(stream.end(), record.value.begin(), record.value.end());
        encoded_sizes.push_back(stream.size() - starts.back());
        records.push_back(std::move(record));
    }

    void PadPage() {
        stream.resize((stream.size() + kPayloadPerPage - 1) /
                          kPayloadPerPage * kPayloadPerPage, 0);
    }

    size_t Pages() const {
        return (stream.size() + kPayloadPerPage - 1) / kPayloadPerPage;
    }

    bool Write(const std::filesystem::path& path, size_t first_page = 0,
               size_t pages = 0) const {
        if (pages == 0) pages = Pages() - first_page;
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) return false;
        bool ok = true;
        for (size_t p = first_page; p < first_page + pages; ++p) {
            std::array<uint8_t, kPageSize> page{};
            const size_t begin = p * kPayloadPerPage;
            const size_t end = std::min(stream.size(), begin + kPayloadPerPage);
            const auto start = std::lower_bound(starts.begin(), starts.end(), begin);
            if (start != starts.end() && *start < end) {
                const size_t offset = *start - begin + 2;
                page[0] = static_cast<uint8_t>(offset >> 8);
                page[1] = static_cast<uint8_t>(offset);
            }
            std::copy(stream.begin() + begin, stream.begin() + end, page.begin() + 2);
            if (::write(fd, page.data(), page.size()) !=
                static_cast<ssize_t>(page.size())) {
                ok = false;
                break;
            }
        }
        return ::close(fd) == 0 && ok;
    }
};

bool Equal(const uint8_t* data, size_t size, const std::vector<uint8_t>& expected) {
    return size == expected.size() &&
           (size == 0 || std::memcmp(data, expected.data(), size) == 0);
}

bool Matches(const axiom::SortedRunReader::RecordView& view, const Record& record) {
    return Equal(view.key_data, view.key_size, record.key) &&
           Equal(view.value_data, view.value_size, record.value);
}

bool CheckFixture(const Fixture& fixture, const std::vector<std::string>& paths,
                  const std::vector<bool>& expected_borrowed, bool prefetch,
                  size_t first_record = 0, bool skip_partial = false,
                  uint64_t start_page = 0, size_t read_chunk_bytes = 0,
                  axiom::CompactionReadPipeline* pipeline = nullptr) {
    axiom::SortedRunReader reader;
    axiom::SortedRunReader copying_reader;
    if (!reader.Open(paths, "unused.vpmeta", skip_partial, start_page, prefetch,
                     pipeline, read_chunk_bytes) ||
        !copying_reader.Open(paths, "unused.vpmeta", skip_partial, start_page,
                             false, nullptr, read_chunk_bytes))
        return false;
    reader.PrimePrefetch();
    std::vector<uint8_t> fallback_key{0xab, 0xcd};
    std::vector<uint8_t> fallback_value{0x12, 0x34};
    std::vector<uint8_t> copied_key;
    std::vector<uint8_t> copied_value;
    axiom::SortedRunReader::RecordView view;
    for (size_t i = first_record; i < fixture.records.size(); ++i) {
        const auto key_before = fallback_key;
        const auto value_before = fallback_value;
        const size_t key_capacity = fallback_key.capacity();
        const size_t value_capacity = fallback_value.capacity();
        if (!reader.NextView(view, fallback_key, fallback_value) ||
            !Matches(view, fixture.records[i]) ||
            view.IsBorrowed() != expected_borrowed[i]) {
            std::cerr << "view mismatch at record " << i << '\n';
            return false;
        }
        if (view.IsBorrowed()) {
            if (view.encoded_size != fixture.encoded_sizes[i] ||
                std::memcmp(view.encoded_data,
                            fixture.stream.data() + fixture.starts[i],
                            view.encoded_size) != 0 ||
                fallback_key != key_before || fallback_value != value_before ||
                fallback_key.capacity() != key_capacity ||
                fallback_value.capacity() != value_capacity) {
                std::cerr << "borrow copied/changed storage or encoding at " << i << '\n';
                return false;
            }
        } else if (view.key_data != fallback_key.data() ||
                   view.value_data != fallback_value.data() ||
                   view.encoded_data != nullptr || view.encoded_size != 0) {
            std::cerr << "fallback did not reuse caller storage at " << i << '\n';
            return false;
        }
        // Other-cursor activity and spare-buffer prefetch cannot change the
        // outstanding view. This also catches an end-of-NextView madvise at
        // any 256 KiB prefix crossed by the current record.
        reader.PrimePrefetch();
        if (!copying_reader.Next(copied_key, copied_value) ||
            copied_key != fixture.records[i].key ||
            copied_value != fixture.records[i].value ||
            !Matches(view, fixture.records[i]) ||
            reader.GetCurrentSstIndex() != copying_reader.GetCurrentSstIndex() ||
            reader.GetLastRecordSstIndex() != copying_reader.GetLastRecordSstIndex() ||
            reader.LastKeySpannedPages() != copying_reader.LastKeySpannedPages() ||
            reader.LastValueSpannedPages() != copying_reader.LastValueSpannedPages()) {
            std::cerr << "copy/view lifetime, progress, or refill mismatch at " << i << '\n';
            return false;
        }
    }
    if (reader.NextView(view, fallback_key, fallback_value) ||
        view.key_data != nullptr || view.value_data != nullptr ||
        view.encoded_data != nullptr || view.key_size != 0 ||
        view.value_size != 0 || view.encoded_size != 0 ||
        copying_reader.Next(copied_key, copied_value)) {
        std::cerr << "view end-of-run did not reset the result\n";
        return false;
    }
    reader.Close();
    return !reader.NextView(view, fallback_key, fallback_value);
}

bool CheckResidency(const BufferMappings& tracked, bool expected) {
    std::array<unsigned char, kReadChunkPages> resident{};
    for (size_t i = 0; i < tracked.count; ++i) {
        const auto& map = tracked.maps[i];
        if (!map.live || map.bytes / kPageSize > resident.size() ||
            ::mincore(map.address, map.bytes, resident.data()) != 0)
            return false;
        for (size_t page = 0; page < map.bytes / kPageSize; ++page) {
            if (((resident[page] & 1) != 0) != expected) {
                std::cerr << "reader residency mismatch: buffer=" << i
                          << " page=" << page << " expected=" << expected << '\n';
                return false;
            }
        }
    }
    return true;
}

bool CheckBufferLifetime(const Fixture& fixture,
                         const std::vector<std::string>& paths,
                         axiom::CompactionReadPipeline* pipeline,
                         bool prefetch, size_t chunk_bytes,
                         bool early_close = false, bool fail_spare = false,
                         uint64_t expected_async_reads = 0) {
    BufferMappings tracked;
    tracked.pipeline = pipeline;
    tracked.fail_spare = fail_spare;
    tracked_mappings = &tracked;
    struct ResetTracker {
        ~ResetTracker() { tracked_mappings = nullptr; }
    } reset_tracker;
    // Reader destruction precedes tracker destruction on every failure path.
    axiom::SortedRunReader reader;
    tracked.capture = true;
    const bool opened = reader.Open(paths, "unused", false, 0, prefetch,
                                    pipeline, chunk_bytes);
    tracked.capture = false;
    const size_t buffers = prefetch && !fail_spare ? 2 : 1;
    if (!opened || tracked.error || tracked.count != buffers ||
        tracked.attempts != (prefetch ? 2u : 1u)) {
        std::cerr << "reader mapping count/open mismatch\n";
        return false;
    }
    size_t mapped_bytes = 0;
    for (size_t i = 0; i < tracked.count; ++i) {
        if (tracked.maps[i].bytes != chunk_bytes) return false;
        mapped_bytes += tracked.maps[i].bytes;
    }
    if (mapped_bytes != buffers * chunk_bytes ||
        mapped_bytes > axiom::SortedRunReader::ResidentBufferBytes(
                           prefetch, chunk_bytes) ||
        !CheckResidency(tracked, pipeline != nullptr))
        return false;

    const auto before = pipeline == nullptr
        ? axiom::CompactionReadPipeline::Stats{} : pipeline->GetStats();
    reader.PrimePrefetch();
    if (!early_close) {
        std::vector<uint8_t> key, value;
        axiom::SortedRunReader::RecordView view;
        for (size_t i = 0; i < fixture.records.size(); ++i) {
            if (!reader.NextView(view, key, value) ||
                !Matches(view, fixture.records[i])) return false;
            if (view.IsBorrowed()) {
                const auto begin = reinterpret_cast<uintptr_t>(view.encoded_data);
                bool inside_live_buffer = false;
                for (size_t m = 0; m < tracked.count; ++m) {
                    const auto& map = tracked.maps[m];
                    const auto mapped = reinterpret_cast<uintptr_t>(map.address);
                    if (map.live && begin >= mapped && view.encoded_size <= map.bytes &&
                        begin - mapped <= map.bytes - view.encoded_size)
                        inside_live_buffer = true;
                }
                if (!inside_live_buffer) return false;
            }
            reader.PrimePrefetch();
            if (!Matches(view, fixture.records[i])) return false;
            if (pipeline != nullptr && i % 256 == 0 &&
                !CheckResidency(tracked, true)) return false;
        }
        if (reader.NextView(view, key, value)) return false;
    }
    if (pipeline != nullptr &&
        (tracked.discards != 0 || !CheckResidency(tracked, true))) {
        std::cerr << "cooperative reader discarded an admitted buffer\n";
        return false;
    }
    if (pipeline == nullptr && !early_close && tracked.discards == 0) {
        std::cerr << "legacy reader lost progressive buffer discard\n";
        return false;
    }
    reader.Close();
    if (reader.IsOpen() || tracked.error) return false;
    for (size_t i = 0; i < tracked.count; ++i)
        if (tracked.maps[i].live) return false;
    if (pipeline != nullptr) {
        const auto after = pipeline->GetStats();
        if (after.active != 0 || after.kernel_inflight != 0 ||
            after.submitted - before.submitted != after.completed - before.completed ||
            (expected_async_reads != 0 &&
             after.submitted - before.submitted != expected_async_reads) ||
            ((!prefetch || fail_spare) && after.submitted != before.submitted)) {
            std::cerr << "reader Close did not settle exact async ownership: submitted="
                      << after.submitted - before.submitted << " completed="
                      << after.completed - before.completed << '\n';
            return false;
        }
    }
    return true;
}

}  // namespace

int main() {
    // Set before the reader's process-local default is first evaluated.
    ::setenv("AXIOM_CMP_READ_PAGES", "256", 1);
    std::string directory_template =
        (std::filesystem::temp_directory_path() / "axiom-reader-view-XXXXXX").string();
    std::vector<char> directory_name(directory_template.begin(), directory_template.end());
    directory_name.push_back('\0');
    if (::mkdtemp(directory_name.data()) == nullptr) return 1;
    const std::filesystem::path directory(directory_name.data());
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{directory};

    // Every nominal-sized record fits its physical page. A 300-page fixture
    // crosses every prefix-discard quantum and a 1 MiB prefetch/refill boundary.
    Fixture aligned;
    for (size_t page = 0; page < 300; ++page) {
        for (size_t n = 0; n < 28; ++n) aligned.Add(8, 134, page * 28 + n);
        aligned.PadPage();
    }
    bool crosses_discard_quantum = false;
    for (size_t i = 0; i < aligned.starts.size(); ++i) {
        const size_t start = aligned.starts[i] % kChunkPayload;
        if (start / (256u << 10) !=
            (start + aligned.encoded_sizes[i] - 1) / (256u << 10))
            crosses_discard_quantum = true;
    }
    const auto aligned_path = directory / "aligned.sst";
    if (!crosses_discard_quantum || !aligned.Write(aligned_path)) return 1;
    const std::vector<bool> all_borrowed(aligned.records.size(), true);
    for (bool prefetch : {false, true}) {
        if (!CheckFixture(aligned, {aligned_path.string()}, all_borrowed, prefetch))
            return 1;
    }
    // The fused-compaction caller may budget smaller reader chunks. Retain
    // exact page-aligned sizes, including non-powers-of-two; never silently
    // round up a 341 KiB-ish reservation to the original 1 MiB allocation.
    for (size_t chunk_pages : {size_t{1}, size_t{3}, size_t{85}}) {
        const size_t bytes = chunk_pages * kPageSize;
        if (axiom::SortedRunReader::ResidentBufferBytes(false, bytes) != bytes ||
            axiom::SortedRunReader::ResidentBufferBytes(true, bytes) != 2 * bytes)
            return 1;
        for (bool prefetch : {false, true}) {
            if (!CheckFixture(aligned, {aligned_path.string()}, all_borrowed,
                              prefetch, 0, false, 0, bytes)) return 1;
        }
    }

    // A key varint crosses a physical page; another value crosses several
    // pages. Page headers are already stripped inside the current read buffer,
    // so both cases can still borrow without allocating record storage.
    Fixture pages;
    pages.Add(8, 4082, 1);  // 4093 bytes: next two-byte key varint straddles page
    pages.Add(130, 8192, 2);
    pages.Add(8, 0, 3);     // empty values remain valid records
    const auto pages_path = directory / "physical-page-spans.sst";
    if (!pages.Write(pages_path) ||
        !CheckFixture(pages, {pages_path.string()}, {true, true, true}, true) ||
        !CheckFixture(pages, {pages_path.string()}, {true, false, true}, true,
                      0, false, 0, kPageSize))
        return 1;

    // The old copying decoder accepts redundant leading varint groups.
    // Borrowing their raw encoding into a new SST would change compaction's
    // historical canonicalization, so keep these records on the owned path.
    for (bool redundant_key : {false, true}) {
        Fixture redundant;
        redundant.Add(8, 134, 7);
        const size_t position = redundant_key ? 0 : 9;
        redundant.stream.insert(redundant.stream.begin() + position, 0x80);
        ++redundant.encoded_sizes[0];
        const auto path = directory /
            (redundant_key ? "redundant-key.sst" : "redundant-value.sst");
        if (!redundant.Write(path) ||
            !CheckFixture(redundant, {path.string()}, {false}, false)) return 1;
    }

    // Each individual component may trigger the existing owned-vector fallback.
    for (int kind = 0; kind < 4; ++kind) {
        Fixture refill;
        std::vector<bool> borrowed;
        if (kind == 0) {
            refill.Add(kChunkPayload - 4, 130, 1); // value varint crosses refill
            borrowed.push_back(false);
        } else if (kind == 1) {
            refill.Add(kChunkPayload + 9, 17, 1);  // key payload crosses refill
            borrowed.push_back(false);
        } else if (kind == 2) {
            refill.Add(8, kChunkPayload + 200, 1); // value payload crosses refill
            borrowed.push_back(false);
        } else {
            refill.Add(8, kChunkPayload - 13, 1);  // leave one byte in first chunk
            refill.Add(130, 17, 2);               // key varint crosses refill
            borrowed = {true, false};
        }
        refill.Add(8, 5, 3);
        borrowed.push_back(true);
        const auto path = directory / ("refill-" + std::to_string(kind) + ".sst");
        if (!refill.Write(path)) return 1;
        for (bool prefetch : {false, true}) {
            if (!CheckFixture(refill, {path.string()}, borrowed, prefetch)) return 1;
        }
        std::vector<bool> one_page_borrowed;
        for (size_t i = 0; i < refill.records.size(); ++i) {
            one_page_borrowed.push_back(
                refill.starts[i] / kPayloadPerPage ==
                (refill.starts[i] + refill.encoded_sizes[i] - 1) / kPayloadPerPage);
        }
        if (!CheckFixture(refill, {path.string()}, one_page_borrowed, true,
                          0, false, 0, kPageSize)) return 1;
    }

    // A record crosses a short physical SST boundary. Its source frontier is
    // the first SST even after fallback has fetched the tail from the second.
    Fixture split;
    split.Add(8, 8192, 1);
    split.Add(8, 134, 2);
    const auto first_path = directory / "split-0000.sst";
    const auto second_path = directory / "split-0001.sst";
    if (!split.Write(first_path, 0, 1) ||
        !split.Write(second_path, 1, split.Pages() - 1)) return 1;
    const std::vector<std::string> split_paths{first_path.string(), second_path.string()};
    if (!CheckFixture(split, split_paths, {false, true}, true) ||
        !CheckFixture(split, {second_path.string()}, {false, true}, false, 1, true) ||
        !CheckFixture(split, split_paths, {false, true}, true, 1, false, 16384) ||
        !CheckFixture(split, split_paths, {false, true}, true, 0, false, 0, kPageSize) ||
        !CheckFixture(split, split_paths, {false, true}, true, 1, false, 16384, kPageSize))
        return 1;

    // Copying and viewing advances may alternate on the same reader. Logging
    // deliberately uses the original copying decoder and its existing output.
    axiom::SortedRunReader reader;
    std::vector<uint8_t> key;
    std::vector<uint8_t> value;
    axiom::SortedRunReader::RecordView view;
    if (!reader.Open({pages_path.string()}, "unused", false, 0, false) ||
        !reader.NextView(view, key, value) || !Matches(view, pages.records[0]) ||
        !reader.Next(key, value) || key != pages.records[1].key ||
        value != pages.records[1].value) return 1;
    reader.SetEntryLogging(true);
    if (!reader.NextView(view, key, value) || view.IsBorrowed() ||
        !Matches(view, pages.records[2])) return 1;
    reader.Close();
    if (!reader.Open({pages_path.string()}, "unused", false, 0, false)) return 1;
    reader.SetEntryLogging(false);
    if (!reader.NextView(view, key, value) || !view.IsBorrowed() ||
        !Matches(view, pages.records[0])) return 1;
    // Reopening changes allocation/unmap length only after closing the prior
    // view and both of its buffers. An invalid explicit budget must fail.
    for (size_t invalid : {size_t{1}, kPageSize - 1, kPageSize + 1}) {
        if (axiom::SortedRunReader::ResidentBufferBytes(false, invalid) != 0 ||
            axiom::SortedRunReader::ResidentBufferBytes(true, invalid) != 0 ||
            reader.Open({pages_path.string()}, "unused", false, 0, true, nullptr,
                        invalid) || reader.IsOpen()) return 1;
    }
    if (!reader.Open({pages_path.string()}, "unused", false, 0, true, nullptr,
                     3 * kPageSize) ||
        !reader.NextView(view, key, value) || !view.IsBorrowed() ||
        !Matches(view, pages.records[0])) return 1;
    reader.Close();

    // With three-page reads and a four-page first SST, its last page is
    // prefetched separately. The old refill requested three pages at that
    // point (counting the second SST), discarded the one-page prefetch, and
    // read that page again. Assert actual returned pread bytes, not timings.
    Fixture tail;
    for (size_t page = 0; page < 6; ++page) {
        tail.Add(8, 134, page);
        tail.PadPage();
    }
    const auto tail_first = directory / "tail-0000.sst";
    const auto tail_second = directory / "tail-0001.sst";
    if (!tail.Write(tail_first, 0, 4) || !tail.Write(tail_second, 4, 2) ||
        !reader.Open({tail_first.string(), tail_second.string()}, "unused", false,
                     0, true, nullptr, 3 * kPageSize)) return 1;
    pread_bytes.store(0, std::memory_order_relaxed);
    nonempty_preads.store(0, std::memory_order_relaxed);
    count_preads.store(true, std::memory_order_relaxed);
    reader.PrimePrefetch();
    bool tail_ok = true;
    for (const auto& record : tail.records) {
        if (!reader.Next(key, value) || key != record.key || value != record.value) {
            tail_ok = false;
            break;
        }
    }
    tail_ok = tail_ok && !reader.Next(key, value);
    reader.Close();  // joins every prefetch before the counter snapshot
    count_preads.store(false, std::memory_order_relaxed);
    if (!tail_ok || pread_bytes.load(std::memory_order_relaxed) != 6 * kPageSize ||
        nonempty_preads.load(std::memory_order_relaxed) != 3) {
        std::cerr << "prefetched SST tail reread: bytes=" << pread_bytes.load()
                  << " nonempty-reads=" << nonempty_preads.load() << '\n';
        return 1;
    }

    // The legacy path still starts with lazy mappings and discards consumed
    // prefixes/full chunks. The cooperative path instead prefaults only its
    // EXISTING exact allocation and retains both buffers through every swap.
    for (bool prefetch : {false, true}) {
        if (!CheckBufferLifetime(aligned, {aligned_path.string()}, nullptr,
                                 prefetch, kReadChunkPages * kPageSize))
            return 1;
    }
    axiom::CompactionReadPipeline pipeline(/*max_inflight=*/2);
    if (!pipeline.available()) {
        std::cerr << "SKIP cooperative-only reader cases: io_uring unavailable; "
                     "legacy borrowed-view cases passed\n";
    } else {
        for (size_t chunk_pages : {size_t{1}, size_t{3}, size_t{85}, size_t{256}}) {
            if (!CheckBufferLifetime(aligned, {aligned_path.string()}, &pipeline,
                                     true, chunk_pages * kPageSize)) return 1;
        }
        // A caller that cannot fund prefetch, and a tolerated spare mmap
        // failure, must retain exactly ONE buffer and perform no async read.
        if (!CheckBufferLifetime(aligned, {aligned_path.string()}, &pipeline,
                                 false, 3 * kPageSize) ||
            !CheckBufferLifetime(aligned, {aligned_path.string()}, &pipeline,
                                 true, 3 * kPageSize, false, true) ||
            // Close without consuming a submitted token must collect before
            // either buffer is unmapped; the wrapper checks at EACH unmap.
            !CheckBufferLifetime(aligned, {aligned_path.string()}, &pipeline,
                                 true, 85 * kPageSize, true, false, 1)) return 1;

        // The same borrowed-view/copy oracle covers physical page spanning,
        // cross-refill fallback, short-SST rollover, and fixed-slot seeking
        // while the actual cooperative pipeline owns the spare buffer.
        if (!CheckFixture(pages, {pages_path.string()}, {true, true, true}, true,
                          0, false, 0, 0, &pipeline) ||
            !CheckFixture(pages, {pages_path.string()}, {true, false, true}, true,
                          0, false, 0, kPageSize, &pipeline) ||
            !CheckFixture(split, split_paths, {false, true}, true,
                          0, false, 0, kPageSize, &pipeline) ||
            !CheckFixture(split, split_paths, {false, true}, true,
                          1, false, 16384, kPageSize, &pipeline)) return 1;

        // Exactly two ring reads (3+1 pages) and the existing two-page sync
        // first read after SST rollover prove the clipped final prefetch was
        // consumed, not reread. A zero-byte EOF probe is not a payload read.
        pread_bytes.store(0, std::memory_order_relaxed);
        nonempty_preads.store(0, std::memory_order_relaxed);
        count_preads.store(true, std::memory_order_relaxed);
        const bool async_tail_ok = CheckBufferLifetime(
            tail, {tail_first.string(), tail_second.string()}, &pipeline,
            true, 3 * kPageSize, false, false, 2);
        count_preads.store(false, std::memory_order_relaxed);
        if (!async_tail_ok || pread_bytes.load(std::memory_order_relaxed) != 2 * kPageSize ||
            nonempty_preads.load(std::memory_order_relaxed) != 1) {
            std::cerr << "cooperative short-SST tail reread or ownership mismatch\n";
            return 1;
        }
        std::cout << "cooperative prefault/reuse, exact buffers, and Close lifetime passed\n";
    }

    std::cout << "sorted-run borrowed-view test passed\n";
    return 0;
}
