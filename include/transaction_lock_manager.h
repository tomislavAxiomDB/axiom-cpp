#pragma once

#include "axiom/slice.h"
#include "axiom/status.h"
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>

namespace axiom {

// Entries exist only for live owners' locks and outstanding wait edges. No
// state is retained for database keys after their owner releases its locks.
class TransactionLockManager {
public:
    using OwnerId = uint64_t;
    struct Request { Slice first, end; bool range = false; };
    struct Stats { size_t owners = 0, keys = 0, ranges = 0, waiters = 0; };
private:
    friend struct TransactionLockManagerTestPeer;
    struct Range { std::string first, end; OwnerId owner; };
    // C++17 unordered_map has no heterogeneous find. A borrowed probe owns
    // no bytes; installed keys always Copy. No view points into owned_ itself,
    // so moving a short string cannot invalidate its key identity.
    class Key {
    public:
        static Key Borrow(Slice bytes) { Key key; key.borrowed_ = bytes; return key; }
        static Key Copy(Slice bytes) { Key key; key.owned_ = bytes.ToString(); return key; }
        Slice bytes() const { return borrowed_.data() ? borrowed_ : Slice(owned_); }
    private:
        std::string owned_;
        Slice borrowed_{nullptr, 0};
    };
    struct KeyHash {
        size_t operator()(const Key& key) const noexcept {
            return std::hash<std::string_view>{}(key.bytes().view());
        }
    };
    struct KeyEqual {
        bool operator()(const Key& a, const Key& b) const noexcept {
            return a.bytes().compare(b.bytes()) == 0;
        }
    };
    // Only currently owned keys are indexed. Hash slots are an implementation
    // detail, never a lock/conflict identity: equality compares the full key.
    using Keys = std::unordered_map<Key, OwnerId, KeyHash, KeyEqual>;
    using Ranges = std::list<Range>;
    struct HeldKey {
        const Keys::value_type* key;
        // Empty while indexed; Release extracts into this already allocated
        // descriptor so neither allocation nor destruction extends its lock.
        Keys::node_type retired;
    };
    struct Owner {
        // Node pointers survive unordered_map rehash; iterators do not.
        std::vector<HeldKey> keys;
        std::vector<Ranges::iterator> ranges;
        std::set<OwnerId> waiting_for;
    };
    using Owners = std::map<OwnerId, Owner>;
    struct Prepared {
        Keys keys;
        Ranges ranges;
        Owners::node_type owner;
    };
public:
    OwnerId Register() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_ || next_ == UINT64_MAX) return 0;
        const auto id = next_++;
        owners_.try_emplace(id);
        return id;
    }
    Status Acquire(OwnerId id, const Request* requests, size_t count,
                   std::chrono::milliseconds timeout, bool no_wait = false) {
        return AcquireImpl(id, false, requests, count, timeout, no_wait);
    }
    // Temporary point/batch owners need only one bookkeeping critical section
    // to register and acquire. Persistent pessimistic owners still Register.
    Status RegisterAndAcquire(OwnerId* id, const Request* requests, size_t count,
                              std::chrono::milliseconds timeout, bool no_wait = false) {
        if (!id) return Status::InvalidArgument("null transaction owner output");
        *id = 0;
        return AcquireImpl(*id, true, requests, count, timeout, no_wait);
    }
    void Release(OwnerId id) {
        Owners::node_type retired;
        Ranges ranges;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto owner = owners_.find(id);
            if (owner == owners_.end()) return;
            for (auto& held : owner->second.keys) held.retired = keys_.extract(held.key->first);
            for (auto range : owner->second.ranges) ranges.splice(ranges.end(), ranges_, range);
            retired = owners_.extract(owner);
        }
        changed_.notify_all();
        // Key strings, nodes, owner descriptors and range nodes are reclaimed
        // after independent owners can acquire the bookkeeping mutex again.
    }
    void Close() {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        for (auto& [id, owner] : owners_) {
            (void)id; owner.keys.clear(); owner.ranges.clear(); owner.waiting_for.clear();
        }
        keys_.clear(); ranges_.clear(); changed_.notify_all();
    }
    Stats GetStats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        Stats result{owners_.size(), keys_.size(), ranges_.size(), 0};
        for (const auto& [id, owner] : owners_) { (void)id; if (!owner.waiting_for.empty()) ++result.waiters; }
        return result;
    }
private:
    Status AcquireImpl(OwnerId& id, bool create, const Request* requests, size_t count,
                       std::chrono::milliseconds timeout, bool no_wait) {
        if (timeout.count() < 0 || (count != 0 && !requests))
            return Status::InvalidArgument("invalid transaction lock request");
        for (size_t i = 0; i < count; ++i)
            if (!requests[i].first.valid() || (requests[i].range &&
                (!requests[i].end.valid() || requests[i].first.compare(requests[i].end) >= 0)))
                return Status::InvalidArgument("invalid transaction lock range");
        const auto now = std::chrono::steady_clock::now();
        const auto room = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::time_point::max() - now);
        const auto deadline = timeout >= room ? std::chrono::steady_clock::time_point::max() : now + timeout;
        // Own all caller bytes and allocate transferable nodes before touching
        // shared ownership. Prepared outlives lock, including failure cleanup.
        Prepared prepared;
        try {
            for (size_t i = 0; i < count; ++i) {
                const auto& request = requests[i];
                if (request.range)
                    prepared.ranges.push_back({request.first.ToString(), request.end.ToString(), 0});
                else prepared.keys.try_emplace(Key::Copy(request.first), 0);
            }
            if (create) {
                Owners owner;
                const auto entry = owner.try_emplace(0).first;
                entry->second.keys.reserve(prepared.keys.size());
                entry->second.ranges.reserve(prepared.ranges.size());
                prepared.owner = owner.extract(entry);
            }
        } catch (const std::bad_alloc&) {
            return Status::Busy("transaction lock preparation failed");
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (create) {
            if (closed_ || next_ == UINT64_MAX)
                return Status::ShutdownInProgress("transaction lock owner unavailable");
            prepared.owner.key() = next_;
            owners_.insert(std::move(prepared.owner));
            id = next_++;
        }
        const auto acquire = [&]() -> Status {
            for (;;) {
                if (closed_) return Status::ShutdownInProgress("transaction locks are closed");
                const auto owner = owners_.find(id);
                if (owner == owners_.end()) return Status::Aborted("transaction lock owner ended");
                auto& state = owner->second;
                state.waiting_for.clear();
                try {
                    for (size_t i = 0; i < count; ++i) {
                        const auto& request = requests[i];
                        if (request.range) {
                            // Range acquisition inspects live owners only;
                            // ordinary point commits need no ordered key tree.
                            for (const auto& [key, owner_id] : keys_)
                                if (owner_id != id && key.bytes().compare(request.first) >= 0 &&
                                    key.bytes().compare(request.end) < 0)
                                    state.waiting_for.insert(owner_id);
                        } else {
                            const auto found = keys_.find(Key::Borrow(request.first));
                            if (found != keys_.end() && found->second != id) state.waiting_for.insert(found->second);
                        }
                        for (const auto& range : ranges_) {
                            const bool overlap = request.range ? request.first.compare(range.end) < 0 &&
                                request.end.compare(range.first) > 0 : request.first.compare(range.first) >= 0 &&
                                request.first.compare(range.end) < 0;
                            if (overlap && range.owner != id) state.waiting_for.insert(range.owner);
                        }
                    }
                    if (state.waiting_for.empty()) return Install(id, state, prepared);
                    if (no_wait) { state.waiting_for.clear(); return Status::Busy("transaction owns a conflicting lock"); }
                    if (Cycle(id)) { state.waiting_for.clear(); return Status::Aborted("transaction deadlock detected"); }
                    if (std::chrono::steady_clock::now() >= deadline) {
                        state.waiting_for.clear(); return Status::TimedOut("transaction lock timeout");
                    }
                    changed_.wait_until(lock, deadline);
                } catch (const std::bad_alloc&) {
                    state.waiting_for.clear(); return Status::Busy("transaction lock allocation failed");
                }
            }
        };
        const auto result = acquire();
        if (create && !result.ok()) {
            // A new owner had no earlier locks; Install rolls back partial
            // acquisition before returning failure. No failed owner escapes.
            prepared.owner = owners_.extract(id);
            id = 0;
        }
        return result;
    }
    bool Cycle(OwnerId origin) const {
        std::vector<OwnerId> pending(owners_.at(origin).waiting_for.begin(), owners_.at(origin).waiting_for.end());
        std::set<OwnerId> visited;
        while (!pending.empty()) {
            const auto id = pending.back(); pending.pop_back();
            if (id == origin) return true;
            if (!visited.insert(id).second) continue;
            const auto owner = owners_.find(id);
            if (owner != owners_.end()) pending.insert(pending.end(), owner->second.waiting_for.begin(), owner->second.waiting_for.end());
        }
        return false;
    }
    Status Install(OwnerId id, Owner& owner, Prepared& prepared) {
        const size_t old_keys = owner.keys.size(), old_ranges = owner.ranges.size();
        try {
            // Temporary owners already have descriptor capacity. Persistent
            // owners can grow here; global index rehash also remains protected.
            owner.keys.reserve(old_keys + prepared.keys.size());
            owner.ranges.reserve(old_ranges + prepared.ranges.size());
            for (auto it = prepared.keys.begin(); it != prepared.keys.end();) {
                if (keys_.find(it->first) != keys_.end()) { ++it; continue; } // Reentrant ownership.
                auto node = prepared.keys.extract(it++);
                node.mapped() = id;
                try {
                    const auto inserted = keys_.insert(std::move(node));
                    owner.keys.push_back({&*inserted.position, {}});
                } catch (const std::bad_alloc&) {
                    // The staging index retains its original buckets. Returning
                    // an extracted node cannot exceed its prepared load factor.
                    if (node) prepared.keys.insert(std::move(node));
                    throw;
                }
            }
            while (!prepared.ranges.empty()) {
                const auto range = prepared.ranges.begin();
                range->owner = id;
                ranges_.splice(ranges_.end(), prepared.ranges, range);
                owner.ranges.push_back(range);
            }
            return Status::OK();
        } catch (const std::bad_alloc&) {
            while (owner.keys.size() != old_keys) {
                prepared.keys.insert(keys_.extract(owner.keys.back().key->first));
                owner.keys.pop_back();
            }
            while (owner.ranges.size() != old_ranges) {
                prepared.ranges.splice(prepared.ranges.end(), ranges_, owner.ranges.back());
                owner.ranges.pop_back();
            }
            return Status::Busy("transaction lock allocation failed");
        }
    }
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    OwnerId next_ = 1;
    bool closed_ = false;
    Keys keys_;
    Ranges ranges_;
    Owners owners_;
};
} // namespace axiom
