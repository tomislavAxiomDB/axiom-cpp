#include "memtable.h"
#include "varint.h"
#include <cstring>

namespace axiom {

Memtable::Memtable(size_t max_size) : total_on_disk_size_(0), max_memtable_size_(max_size) {
}

Memtable::~Memtable() {
}

void Memtable::Put(const uint8_t* key, size_t key_len,
                   const uint8_t* value, size_t value_len,
                   uint64_t sequence_number) {
    // Lock to protect concurrent modifications
    std::unique_lock<std::shared_mutex> lock(rw_lock_);
    
    // Create key vector
    std::vector<uint8_t> key_vec(key, key + key_len);
    
    // Check if key already exists
    auto primary_it = primary_buffer_.find(key_vec);
    bool is_update = (primary_it != primary_buffer_.end());
    
    // Calculate on-disk size: varint key_len + key + varint value_len + value
    size_t key_varint_size = VarintSize(static_cast<uint32_t>(key_len));
    size_t value_varint_size = VarintSize(static_cast<uint32_t>(value_len));
    
    size_t new_entry_size = key_varint_size + key_len + value_varint_size + value_len;
    
    // Create value vector
    std::vector<uint8_t> value_vec(value, value + value_len);
    
    // Create entry with value and sequence number (provided by Database)
    MemtableEntry entry(value_vec, sequence_number);
    
    if (is_update) {
        // Update existing entry: subtract old size, add new size
        size_t old_key_varint_size = VarintSize(static_cast<uint32_t>(primary_it->first.size()));
        size_t old_value_varint_size = VarintSize(static_cast<uint32_t>(primary_it->second.value.size()));
        size_t old_entry_size = old_key_varint_size + primary_it->first.size() + 
                                old_value_varint_size + primary_it->second.value.size();
        
        total_on_disk_size_ = total_on_disk_size_ - old_entry_size + new_entry_size;
        
        // Update both buffers
        primary_it->second = entry;
        secondary_buffer_[key_vec] = entry;
    } else {
        // New entry: add to both buffers and update total size
        primary_buffer_[key_vec] = entry;
        secondary_buffer_[key_vec] = entry;
        total_on_disk_size_ += new_entry_size;
    }
}

bool Memtable::Get(const uint8_t* key, size_t key_len,
                   std::vector<uint8_t>& value_out) const {
    // Create key vector for lookup
    std::vector<uint8_t> key_vec(key, key + key_len);

    // Shared lock: a concurrent Put may rehash the table.
    std::shared_lock<std::shared_mutex> lock(rw_lock_);

    // Look up in primary buffer (fast O(1) lookup)
    auto it = primary_buffer_.find(key_vec);
    if (it == primary_buffer_.end()) {
        return false;
    }
    
    // Copy value to output (ignore sequence number for Get)
    value_out = it->second.value;
    return true;
}

const absl::btree_map<std::vector<uint8_t>, MemtableEntry>& Memtable::GetSecondaryBuffer() const {
    return secondary_buffer_;
}


size_t Memtable::GetSize() const {
    return total_on_disk_size_;
}

size_t Memtable::GetMaxSize() const {
    return max_memtable_size_;
}

bool Memtable::IsFull() const {
    return total_on_disk_size_ >= max_memtable_size_;
}

// MemtableSet implementation

MemtableSet::MemtableSet(size_t num_memtables, size_t max_size)
    : round_robin_counter_(0),
      is_locked_(false),
      num_memtables_(num_memtables) {
    
    memtables_.reserve(num_memtables);
    for (size_t i = 0; i < num_memtables; ++i) {
        memtables_.push_back(new Memtable(max_size));
    }
}

MemtableSet::~MemtableSet() {
    // Explicitly delete all memtables
    for (Memtable* memtable : memtables_) {
        delete memtable;
    }
    memtables_.clear();
}

Memtable* MemtableSet::SelectMemtable() {
    // Return nullptr immediately if set is locked
    if (is_locked_.load(std::memory_order_acquire)) {
        return nullptr;
    }
    
    size_t start_idx = round_robin_counter_.fetch_add(1, std::memory_order_relaxed) % num_memtables_;
    size_t idx = start_idx;
    
    // Try all memtables starting from round-robin position
    do {
        Memtable* memtable = memtables_[idx];
        
        // Skip if full
        if (!memtable->IsFull()) {
            return memtable;
        }
        
        idx = (idx + 1) % num_memtables_;
    } while (idx != start_idx);
    
    // All memtables are full
    return nullptr;
}

bool MemtableSet::AreAllFull() const {
    for (const auto& memtable : memtables_) {
        if (!memtable->IsFull()) {
            return false;
        }
    }
    return true;
}

std::vector<Memtable*> MemtableSet::GetMemtables() const {
    std::vector<Memtable*> result;
    result.reserve(num_memtables_);
    for (Memtable* memtable : memtables_) {
        result.push_back(memtable);
    }
    return result;
}

void MemtableSet::Lock() {
    is_locked_.store(true, std::memory_order_release);
}

bool MemtableSet::IsLocked() const {
    return is_locked_.load(std::memory_order_acquire);
}

size_t MemtableSet::GetCount() const {
    return num_memtables_;
}

} // namespace axiom
