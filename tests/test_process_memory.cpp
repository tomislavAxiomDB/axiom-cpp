#include "process_memory.h"
#include "vma_name.h"

#include <cstdint>
#include <iostream>
#include <sys/mman.h>

int main() {
    const auto before = axiom::ReadProcessMemorySnapshot();
    if (!before.valid ||
        before.Classified().rss_kib != before.total.rss_kib) {
        std::cerr << "initial smaps ledger is incomplete\n";
        return 1;
    }

    constexpr std::size_t bytes = 2u << 20;
    void* mapping = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) {
        std::cerr << "test mmap failed\n";
        return 1;
    }
    NameAnonymousVma(mapping, bytes, "axiom-reader-buffer");
    auto* pages = static_cast<volatile std::uint8_t*>(mapping);
    for (std::size_t offset = 0; offset < bytes; offset += 4096)
        pages[offset] = 1;

    const auto after = axiom::ReadProcessMemorySnapshot();
    const uint64_t reader_growth =
        after.axiom_reader_buffers.rss_kib >=
                before.axiom_reader_buffers.rss_kib
            ? after.axiom_reader_buffers.rss_kib -
                  before.axiom_reader_buffers.rss_kib
            : 0;
    ::munmap(mapping, bytes);

    if (!after.valid || after.Classified().rss_kib != after.total.rss_kib) {
        std::cerr << "post-mmap smaps ledger is incomplete\n";
        return 1;
    }
    if (reader_growth < 1536) {
        std::cerr << "named VMA residency was not attributed: growth_kib="
                  << reader_growth << '\n';
        return 1;
    }
    std::cout << "Process memory ledger test passed\n";
    return 0;
}
