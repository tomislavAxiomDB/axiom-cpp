#include "axiom/write_batch.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace axiom {
namespace {
constexpr uint8_t kMagic[] = {'A', 'X', 'B', 'A', 'T', 'C', 'H', 1};
constexpr size_t kHeaderBytes = sizeof(kMagic) + sizeof(uint32_t);

void StoreCount(uint8_t* destination, uint32_t count) {
    for (unsigned i = 0; i < 4; ++i)
        destination[i] = static_cast<uint8_t>(count >> (i * 8));
}
size_t VarintBytes(uint32_t value) {
    size_t bytes = 1;
    while (value >= 128) { value >>= 7; ++bytes; }
    return bytes;
}
void AppendVarint(std::vector<uint8_t>& bytes, uint32_t value) {
    const size_t count = VarintBytes(value);
    for (size_t i = count; i != 0; --i)
        bytes.push_back(static_cast<uint8_t>(
            ((value >> ((i - 1) * 7)) & 127u) | (i == 1 ? 0u : 128u)));
}
bool ReadVarint(const uint8_t*& cursor, const uint8_t* end, uint32_t& value) {
    value = 0;
    unsigned count = 0;
    while (cursor != end && count++ < 5) {
        const uint8_t next = *cursor++;
        // Reject overflow and noncanonical leading zero groups.
        if ((count == 1 && next == 0x80) || value > (UINT32_MAX >> 7)) return false;
        value = (value << 7) | (next & 127u);
        if ((next & 128u) == 0) return true;
    }
    return false;
}
bool ReadSlice(const uint8_t*& cursor, const uint8_t* end, Slice& slice) {
    uint32_t size;
    if (!ReadVarint(cursor, end, size) || size > static_cast<size_t>(end - cursor)) return false;
    slice = {cursor, size};
    cursor += size;
    return true;
}
}  // namespace

WriteBatch::WriteBatch() { Clear(); }
WriteBatch::WriteBatch(WriteBatch&& other) : WriteBatch() {
    bytes_.swap(other.bytes_);
    std::swap(count_, other.count_);
    owner_.swap(other.owner_);
    std::swap(owner_bound_, other.owner_bound_);
}
WriteBatch& WriteBatch::operator=(WriteBatch&& other) {
    if (this != &other) {
        WriteBatch moved(std::move(other));
        bytes_.swap(moved.bytes_);
        std::swap(count_, moved.count_);
        owner_.swap(moved.owner_);
        std::swap(owner_bound_, moved.owner_bound_);
    }
    return *this;
}

void WriteBatch::Clear() {
    bytes_.assign(kMagic, kMagic + sizeof(kMagic));
    bytes_.resize(kHeaderBytes, 0);
    count_ = 0;
    owner_.reset();
    owner_bound_ = false;
}

Status WriteBatch::Put(Slice key, Slice value, uint32_t column_family) {
    return Append(Type::kPut, column_family, key, value);
}
Status WriteBatch::Delete(Slice key, uint32_t column_family) {
    return Append(Type::kDelete, column_family, key, {});
}
Status WriteBatch::DeleteRange(Slice begin, Slice end, uint32_t column_family) {
    if (!begin.valid() || !end.valid() || begin.compare(end) >= 0)
        return Status::InvalidArgument("DeleteRange requires begin < end");
    return Append(Type::kDeleteRange, column_family, begin, end);
}
Status WriteBatch::Merge(Slice key, Slice operand, uint32_t column_family) {
    return Append(Type::kMerge, column_family, key, operand);
}

Status WriteBatch::Put(const ColumnFamilyHandle& family, Slice key, Slice value) {
    return Append(Type::kPut, family, key, value);
}
Status WriteBatch::Delete(const ColumnFamilyHandle& family, Slice key) {
    return Append(Type::kDelete, family, key, {});
}
Status WriteBatch::DeleteRange(const ColumnFamilyHandle& family, Slice begin, Slice end) {
    if (!begin.valid() || !end.valid() || begin.compare(end) >= 0)
        return Status::InvalidArgument("DeleteRange requires begin < end");
    return Append(Type::kDeleteRange, family, begin, end);
}
Status WriteBatch::Merge(const ColumnFamilyHandle& family, Slice key, Slice operand) {
    return Append(Type::kMerge, family, key, operand);
}
Status WriteBatch::Append(Type type, const ColumnFamilyHandle& family, Slice key, Slice value) {
    const auto owner = family.owner_.lock();
    if (!owner || (owner_bound_ && owner_.lock() != owner))
        return Status::InvalidArgument("batch family handles have expired or belong to different databases");
    const auto status = Append(type, family.id(), key, value);
    if (status.ok()) { owner_ = owner; owner_bound_ = true; }
    return status;
}

Status WriteBatch::Append(Type type, uint32_t column_family, Slice key, Slice value) {
    if (!key.valid() || !value.valid() || key.size() > UINT32_MAX || value.size() > UINT32_MAX)
        return Status::InvalidArgument("batch field is invalid or exceeds uint32 length");
    if (count_ == UINT32_MAX) return Status::InvalidArgument("too many batch operations");
    // Data() is a public borrowed view. Preserve self-referential arguments
    // before reserve can invalidate them (or the count header is replaced).
    const auto aliases = [&](Slice part) {
        const auto pointer = reinterpret_cast<uintptr_t>(part.data());
        const auto base = reinterpret_cast<uintptr_t>(bytes_.data());
        return !part.empty() && pointer >= base && pointer - base < bytes_.size();
    };
    std::string owned_key, owned_value;
    if (aliases(key)) { owned_key = key.ToString(); key = owned_key; }
    if (aliases(value)) { owned_value = value.ToString(); value = owned_value; }
    const size_t extra = size_t{1} + VarintBytes(column_family) +
        VarintBytes(static_cast<uint32_t>(key.size())) + key.size() +
        VarintBytes(static_cast<uint32_t>(value.size())) + value.size();
    if (extra > bytes_.max_size() - bytes_.size())
        return Status::InvalidArgument("batch encoding is too large");
    // Reserve before changing any byte, so allocation failure cannot leave a
    // partially appended operation. Grow geometrically for incremental use.
    const size_t needed = bytes_.size() + extra;
    if (needed > bytes_.capacity()) {
        const size_t grown = bytes_.capacity() <= bytes_.max_size() / 2
            ? bytes_.capacity() * 2 : bytes_.max_size();
        bytes_.reserve(std::max(needed, grown));
    }
    bytes_.push_back(static_cast<uint8_t>(type));
    AppendVarint(bytes_, column_family);
    AppendVarint(bytes_, static_cast<uint32_t>(key.size()));
    if (!key.empty()) bytes_.insert(bytes_.end(), key.data(), key.data() + key.size());
    AppendVarint(bytes_, static_cast<uint32_t>(value.size()));
    if (!value.empty()) bytes_.insert(bytes_.end(), value.data(), value.data() + value.size());
    StoreCount(bytes_.data() + sizeof(kMagic), ++count_);
    return {};
}

Status WriteBatch::Decode(Slice encoded, Handler* handler, uint32_t* count) {
    if (!encoded.valid() || encoded.size() < kHeaderBytes)
        return Status::Corruption("truncated batch header");
    const auto* begin = reinterpret_cast<const uint8_t*>(encoded.data());
    if (std::memcmp(begin, kMagic, sizeof(kMagic)) != 0)
        return Status::Corruption("unknown batch format");
    uint32_t declared = 0;
    for (unsigned i = 0; i < 4; ++i)
        declared |= uint32_t(begin[sizeof(kMagic) + i]) << (8 * i);
    const uint8_t* cursor = begin + kHeaderBytes;
    const uint8_t* end = begin + encoded.size();
    for (uint32_t i = 0; i < declared; ++i) {
        if (cursor == end) return Status::Corruption("batch count exceeds its payload");
        const auto type = static_cast<Type>(*cursor++);
        if (type < Type::kPut || type > Type::kMerge)
            return Status::Corruption("unknown batch operation");
        uint32_t family;
        Slice key, value;
        if (!ReadVarint(cursor, end, family) || !ReadSlice(cursor, end, key) ||
            !ReadSlice(cursor, end, value))
            return Status::Corruption("truncated or overflowing batch field");
        if (type == Type::kDelete && !value.empty())
            return Status::Corruption("point Delete has a value");
        if (type == Type::kDeleteRange && key.compare(value) >= 0)
            return Status::Corruption("invalid batch range bounds");
        if (handler) {
            const Status status = handler->Record(type, family, key, value);
            if (!status.ok()) return status;
        }
    }
    if (cursor != end) return Status::Corruption("trailing batch bytes");
    if (count) *count = declared;
    return {};
}

Status WriteBatch::Iterate(Handler& handler) const {
    return Decode(Data(), &handler, nullptr);
}

Status WriteBatch::SetContents(Slice encoded) {
    uint32_t count;
    const Status status = Decode(encoded, nullptr, &count);
    if (!status.ok()) return status;
    const auto* begin = reinterpret_cast<const uint8_t*>(encoded.data());
    std::vector<uint8_t> replacement(begin, begin + encoded.size());
    bytes_.swap(replacement);
    count_ = count;
    owner_.reset();
    owner_bound_ = false;
    return {};
}

}  // namespace axiom
