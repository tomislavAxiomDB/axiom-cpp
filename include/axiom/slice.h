#pragma once

#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>

namespace axiom {

// Borrowed bytes. The caller owns the storage for the duration of the call.
class Slice {
public:
    Slice() = default;
    Slice(const void* data, size_t size)
        : data_(static_cast<const char*>(data)), size_(size) {}
    Slice(const char* text) : data_(text), size_(text ? std::strlen(text) : 0) {}
    Slice(const std::string& text) : data_(text.data()), size_(text.size()) {}
    Slice(std::string_view text) : data_(text.data()), size_(text.size()) {}

    const char* data() const { return data_; }
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    bool valid() const { return data_ != nullptr || size_ == 0; }
    std::string ToString() const { return empty() ? std::string{} : std::string(data_, size_); }
    std::string_view view() const { return {empty() ? "" : data_, size_}; }
    int compare(Slice other) const { return view().compare(other.view()); }

private:
    const char* data_ = "";
    size_t size_ = 0;
};

}  // namespace axiom
