#include "storage_io.h"
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    namespace io = axiom::storage;
    try {
        if (argc == 4 && std::string(argv[1]) == "create-file") {
            size_t end = 0; const std::string value = argv[3];
            if (value.empty() || value.front() == '-') throw std::invalid_argument("invalid byte capacity");
            const uint64_t bytes = std::stoull(value, &end);
            if (end != value.size()) throw std::invalid_argument("capacity is an integer byte count");
            io::CreatePrewrittenFile(argv[2], bytes);
            std::cout << "Created and fully prewritten Axiom pool: " << argv[2] << " bytes=" << bytes << '\n';
            return 0;
        }
        if ((argc == 4 || argc == 5) && (std::string(argv[1]) == "format-file" || std::string(argv[1]) == "format-raw")) {
            const io::Options options{std::string(argv[1]) == "format-raw" ? io::Backend::RawDevice : io::Backend::PrewrittenFile, argv[2]};
            const std::string confirmation = argv[3], prefix = "--confirm-destroy=";
            if (confirmation.compare(0, prefix.size(), prefix) != 0) throw std::invalid_argument("missing destruction confirmation");
            uint64_t capacity = 0;
            if (argc == 5) {
                const std::string argument = argv[4], capacity_prefix = "--capacity-bytes=";
                if (options.backend != io::Backend::RawDevice || argument.compare(0, capacity_prefix.size(), capacity_prefix) != 0)
                    throw std::invalid_argument("optional --capacity-bytes is supported only by format-raw");
                const std::string value = argument.substr(capacity_prefix.size());
                if (value.empty() || value.front() == '-') throw std::invalid_argument("invalid raw byte capacity");
                size_t end = 0; capacity = std::stoull(value, &end);
                if (end != value.size() || capacity == 0) throw std::invalid_argument("capacity must be a positive integer byte count");
            }
            io::FormatExisting(options, confirmation.substr(prefix.size()), capacity);
            std::cout << "Formatted Axiom pool: " << argv[2] << '\n'; return 0;
        }
        std::cerr << "Usage:\n  axiom-storage create-file NEW_PATH CAPACITY_BYTES\n"
                     "  axiom-storage format-file PATH --confirm-destroy=CANONICAL_PATH\n"
                     "  axiom-storage format-raw DEVICE --confirm-destroy=CANONICAL_PATH [--capacity-bytes=BYTES]\n"
                     "Formatting destroys the target's previous contents. Raw devices must be unmounted and unused.\n";
        return 2;
    } catch (const std::exception& e) { std::cerr << "storage: " << e.what() << '\n'; return 1; }
}
