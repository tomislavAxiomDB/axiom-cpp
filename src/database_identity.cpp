#include "database_identity.h"
#include "storage_io.h"
#include <array>
#include <fcntl.h>
#include <sys/random.h>

namespace axiom {
namespace {
Status Error() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
struct Fd {
    int fd;
    ~Fd() { if (fd >= 0) storage::close(fd); }
};
}
Status ReadDatabaseIdentity(const std::string& directory, std::string* identity) {
    Fd input{storage::open((directory + "/IDENTITY").c_str(), O_RDONLY | O_CLOEXEC)};
    if (input.fd < 0) return errno == ENOENT ? Status::NotFound("database identity") : Error();
    // A 128-bit identifier encoded as 32 hexadecimal digits and a newline.
    std::array<char, 34> bytes{};
    size_t used = 0;
    while (used < bytes.size()) {
        const auto count = storage::read(input.fd, bytes.data() + used, bytes.size() - used);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return Error();
        if (!count) break;
        used += static_cast<size_t>(count);
    }
    if (used != 33 || bytes[32] != '\n') return Status::Corruption("invalid database identity");
    for (size_t i = 0; i < 32; ++i)
        if (!((bytes[i] >= '0' && bytes[i] <= '9') || (bytes[i] >= 'a' && bytes[i] <= 'f')))
            return Status::Corruption("invalid database identity");
    *identity = std::string(bytes.data(), 32);
    return {};
}
Status EnsureDatabaseIdentity(const std::string& directory) {
    std::string identity;
    auto status = ReadDatabaseIdentity(directory, &identity);
    if (!status.IsNotFound()) return status;
    std::array<unsigned char, 16> random{};
    for (size_t at = 0; at < random.size();) {
        const auto count = ::getrandom(random.data() + at, random.size() - at, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return Error();
        at += static_cast<size_t>(count);
    }
    for (auto byte : random) {
        identity += "0123456789abcdef"[byte >> 4];
        identity += "0123456789abcdef"[byte & 15];
    }
    identity += '\n';
    const auto temporary = directory + "/IDENTITY.tmp";
    Fd output{storage::open(temporary.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644)};
    if (output.fd < 0) return Error();
    for (size_t at = 0; at < identity.size();) {
        const auto count = storage::write(output.fd, identity.data() + at, identity.size() - at);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return Error();
        at += static_cast<size_t>(count);
    }
    if (storage::fsync(output.fd) != 0 || storage::rename(temporary.c_str(), (directory + "/IDENTITY").c_str()) != 0)
        return Error();
    Fd parent{storage::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (parent.fd < 0 || storage::fsync(parent.fd) != 0) return Error();
    return {};
}
}
