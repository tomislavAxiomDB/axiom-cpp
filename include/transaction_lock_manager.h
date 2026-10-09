#pragma once

#include "axiom/slice.h"
#include "axiom/status.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <vector>

namespace axiom {

// Only live owners and their exact key/range locks are retained. Index-chain
// guards protect bookkeeping, never the transaction's database access.
class TransactionLockManager {
public:
    using OwnerId = uint64_t;
    struct Request { Slice first, end; bool range = false; };
    struct Stats { size_t owners = 0, keys = 0, ranges = 0, waiters = 0; };
private:
    friend struct TransactionLockManagerTestPeer;
    struct Key {
        std::string bytes;
        size_t hash;
        static Key Copy(Slice bytes) {
            return {bytes.ToString(), std::hash<std::string_view>{}(bytes.view())};
        }
        bool Equals(const Key& other) const {
            return hash == other.hash && bytes == other.bytes;
        }
    };
    struct KeyEntry { Key key; OwnerId owner = 0; };
    using Keys = std::list<KeyEntry>;
    struct Chain { std::mutex mutex; Keys keys; };
    struct Range { std::string first, end; OwnerId owner; };
    using Ranges = std::list<Range>;
    struct Owner {
        // Release marks the owner ended and wakes its pending acquisition
        // before draining this local mutex. No registry lock waits for it.
        std::mutex mutex;
        std::atomic<bool> ended{false};
        std::vector<Keys::iterator> keys;
        std::vector<Ranges::iterator> ranges;
        std::set<OwnerId> waiting_for; // Protected by the registry mutex.
    };
    using Owners = std::map<OwnerId, std::shared_ptr<Owner>>;
    struct Prepared {
        Keys keys;
        std::vector<Keys::iterator> order;
        Ranges ranges;
    };
public:
    OwnerId Register() {
        Owners staged;
        staged.emplace(0, std::make_shared<Owner>());
        auto node = staged.extract(staged.begin());
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_.load(std::memory_order_relaxed) || next_ == UINT64_MAX) return 0;
        const auto id = next_++;
        node.key() = id;
        owners_.insert(std::move(node));
        return id;
    }
    Status Acquire(OwnerId id, const Request* requests, size_t count,
                   std::chrono::milliseconds timeout, bool no_wait = false) {
        return AcquireImpl(id, false, requests, count, timeout, no_wait);
    }
    Status RegisterAndAcquire(OwnerId* id, const Request* requests, size_t count,
                              std::chrono::milliseconds timeout, bool no_wait = false) {
        if (!id) return Status::InvalidArgument("null transaction owner output");
        *id = 0;
        return AcquireImpl(*id, true, requests, count, timeout, no_wait);
    }
    void Release(OwnerId id) {
        Owners::node_type retired;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto found = owners_.find(id);
            if (found == owners_.end()) return;
            found->second->ended.store(true, std::memory_order_release);
            retired = owners_.extract(found);
            ++generation_;
        }
        changed_.notify_all();
        Keys keys;
        Ranges ranges;
        auto& owner = *retired.mapped();
        {
            std::lock_guard<std::mutex> local(owner.mutex);
            if (owner.ranges.empty()) {
                std::shared_lock<std::shared_mutex> layout(layout_mutex_);
                if (!closed_.load(std::memory_order_acquire)) {
                    for (auto key : owner.keys) {
                        auto& chain = chains_[Index(key->key.hash)];
                        std::lock_guard<std::mutex> guard(chain.mutex);
                        keys.splice(keys.end(), chain.keys, key);
                    }
                    indexed_keys_.fetch_sub(owner.keys.size(), std::memory_order_relaxed);
                }
            } else {
                std::unique_lock<std::shared_mutex> layout(layout_mutex_);
                if (!closed_.load(std::memory_order_acquire)) {
                    for (auto key : owner.keys) {
                        auto& chain = chains_[Index(key->key.hash)];
                        keys.splice(keys.end(), chain.keys, key);
                    }
                    indexed_keys_.fetch_sub(owner.keys.size(), std::memory_order_relaxed);
                    for (auto range : owner.ranges) ranges.splice(ranges.end(), ranges_, range);
                }
            }
        }
        // Wake after the index no longer contains this owner. The earlier wake
        // also lets its own pending acquisition leave the local mutex safely.
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++generation_;
        }
        changed_.notify_all();
        // Owned bytes and descriptors are destroyed outside shared guards.
    }
    void Close() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_.store(true, std::memory_order_release);
            ++generation_;
        }
        changed_.notify_all();
        std::unique_lock<std::shared_mutex> layout(layout_mutex_);
        for (size_t i = 0; i < chain_count_; ++i) chains_[i].keys.clear();
        ranges_.clear();
        indexed_keys_.store(0, std::memory_order_relaxed);
        // Awakened acquisitions may still borrow owner descriptors. Release
        // checks closed_ under layout ownership before following old iterators.
    }
    Stats GetStats() const {
        Stats result;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            result.owners = owners_.size();
            for (const auto& [id, owner] : owners_) {
                (void)id; if (!owner->waiting_for.empty()) ++result.waiters;
            }
        }
        std::shared_lock<std::shared_mutex> layout(layout_mutex_);
        result.keys = indexed_keys_.load(std::memory_order_relaxed);
        result.ranges = ranges_.size();
        return result;
    }
private:
    size_t Index(size_t hash) const { return hash & (chain_count_ - 1); }
    static Keys::iterator Find(Chain& chain, const Key& key) {
        return std::find_if(chain.keys.begin(), chain.keys.end(),
                            [&](const KeyEntry& entry) { return entry.key.Equals(key); });
    }
    // Grow from actual concurrent live-key demand. The singleton and geometric
    // growth are index representation, not a fixed stripe count or admission
    // limit. Migration preserves every owner's node iterator without allocation.
    Status Grow(size_t incoming) {
        size_t target;
        {
            std::shared_lock<std::shared_mutex> layout(layout_mutex_);
            const size_t live = indexed_keys_.load(std::memory_order_relaxed);
            if (incoming > SIZE_MAX - live) return Status::Busy("transaction index capacity overflow");
            const size_t demand = live + incoming;
            if (demand <= chain_count_) return Status::OK();
            target = chain_count_;
            while (target < demand) {
                if (target > SIZE_MAX / 2) return Status::Busy("transaction index capacity overflow");
                target *= 2;
            }
        }
        std::unique_ptr<Chain[]> replacement(new Chain[target]);
        std::unique_lock<std::shared_mutex> layout(layout_mutex_);
        if (target <= chain_count_) return Status::OK();
        for (size_t i = 0; i < chain_count_; ++i) {
            auto& keys = chains_[i].keys;
            while (!keys.empty()) {
                auto key = keys.begin();
                auto& destination = replacement[key->key.hash & (target - 1)].keys;
                destination.splice(destination.end(), keys, key);
            }
        }
        chains_.swap(replacement);
        chain_count_ = target;
        layout.unlock(); // Destroy the old empty directory outside exclusion.
        return Status::OK();
    }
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
        Prepared prepared;
        std::shared_ptr<Owner> owner;
        try {
            std::vector<Key> keys;
            keys.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                const auto& request = requests[i];
                if (request.range)
                    prepared.ranges.push_back({request.first.ToString(), request.end.ToString(), 0});
                else keys.push_back(Key::Copy(request.first));
            }
            std::sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) {
                return a.hash != b.hash ? a.hash < b.hash : a.bytes < b.bytes;
            });
            keys.erase(std::unique(keys.begin(), keys.end(),
                [](const Key& a, const Key& b) { return a.Equals(b); }), keys.end());
            prepared.order.reserve(keys.size());
            for (auto& key : keys) {
                prepared.keys.push_back({std::move(key), 0});
                prepared.order.push_back(std::prev(prepared.keys.end()));
            }
            if (create) {
                Owners staged;
                owner = std::make_shared<Owner>();
                owner->keys.reserve(keys.size());
                owner->ranges.reserve(prepared.ranges.size());
                staged.emplace(0, owner);
                auto node = staged.extract(staged.begin());
                std::lock_guard<std::mutex> lock(mutex_);
                if (closed_.load(std::memory_order_relaxed) || next_ == UINT64_MAX)
                    return Status::ShutdownInProgress("transaction lock owner unavailable");
                node.key() = next_;
                owners_.insert(std::move(node));
                id = next_++;
            } else {
                std::lock_guard<std::mutex> lock(mutex_);
                const auto found = owners_.find(id);
                if (found == owners_.end()) return Status::Aborted("transaction lock owner ended");
                owner = found->second;
            }
        } catch (const std::bad_alloc&) {
            return Status::Busy("transaction lock preparation failed");
        }
        Status result;
        bool waited = false;
        {
            std::unique_lock<std::mutex> local(owner->mutex);
            try {
                if (prepared.keys.size() > owner->keys.max_size() - owner->keys.size() ||
                    prepared.ranges.size() > owner->ranges.max_size() - owner->ranges.size())
                    throw std::bad_alloc();
                owner->keys.reserve(owner->keys.size() + prepared.keys.size());
                owner->ranges.reserve(owner->ranges.size() + prepared.ranges.size());
                std::vector<std::unique_lock<std::mutex>> guards;
                guards.reserve(prepared.order.size());
                result = Grow(prepared.keys.size());
                if (result.ok()) result = AcquirePrepared(id, *owner, prepared, guards, deadline, no_wait, waited);
            } catch (const std::bad_alloc&) {
                result = Status::Busy("transaction lock allocation failed");
            }
            if (waited) {
                std::lock_guard<std::mutex> lock(mutex_);
                owner->waiting_for.clear();
            }
        }
        if (create && !result.ok()) { Release(id); id = 0; }
        return result;
    }
    Status AcquirePrepared(OwnerId id, Owner& owner, Prepared& prepared,
                           std::vector<std::unique_lock<std::mutex>>& guards,
                           std::chrono::steady_clock::time_point deadline, bool no_wait, bool& waited) {
        for (;;) {
            if (waited) {
                std::lock_guard<std::mutex> lock(mutex_);
                owner.waiting_for.clear();
            }
            const uint64_t generation = generation_.load(std::memory_order_acquire);
            std::set<OwnerId> conflicts;
            {
                std::shared_lock<std::shared_mutex> shared;
                std::unique_lock<std::shared_mutex> exclusive;
                if (prepared.ranges.empty()) shared = std::shared_lock<std::shared_mutex>(layout_mutex_);
                else exclusive = std::unique_lock<std::shared_mutex>(layout_mutex_);
                // Also release chains before layout during exception unwinding.
                struct UnlockChains {
                    std::vector<std::unique_lock<std::mutex>>& guards;
                    ~UnlockChains() { guards.clear(); }
                } unlock{guards};
                if (closed_.load(std::memory_order_acquire))
                    return Status::ShutdownInProgress("transaction locks are closed");
                if (owner.ended.load(std::memory_order_acquire))
                    return Status::Aborted("transaction lock owner ended");
                if (prepared.ranges.empty()) {
                    std::sort(prepared.order.begin(), prepared.order.end(), [&](auto a, auto b) {
                        return Index(a->key.hash) < Index(b->key.hash);
                    });
                    size_t previous = SIZE_MAX;
                    for (auto key : prepared.order) {
                        const size_t index = Index(key->key.hash);
                        if (index != previous) guards.emplace_back(chains_[index].mutex);
                        previous = index;
                    }
                }
                // Chains are guarded in directory order; ranges exclude point
                // mutations through layout ownership. The entire request is
                // checked before any installation, with no allocation after it.
                for (const auto& key : prepared.keys) {
                    auto& chain = chains_[Index(key.key.hash)];
                    const auto found = Find(chain, key.key);
                    if (found != chain.keys.end() && found->owner != id) conflicts.insert(found->owner);
                    for (const auto& range : ranges_)
                        if (range.owner != id && key.key.bytes >= range.first && key.key.bytes < range.end)
                            conflicts.insert(range.owner);
                }
                for (const auto& request : prepared.ranges) {
                    for (size_t i = 0; i < chain_count_; ++i)
                        for (const auto& key : chains_[i].keys)
                            if (key.owner != id && key.key.bytes >= request.first && key.key.bytes < request.end)
                                conflicts.insert(key.owner);
                    for (const auto& range : ranges_)
                        if (range.owner != id && request.first < range.end && request.end > range.first)
                            conflicts.insert(range.owner);
                }
                if (conflicts.empty()) {
                    size_t installed = 0;
                    for (auto key : prepared.order) {
                        auto& chain = chains_[Index(key->key.hash)];
                        if (Find(chain, key->key) != chain.keys.end()) continue; // Reentrant.
                        key->owner = id;
                        chain.keys.splice(chain.keys.end(), prepared.keys, key);
                        owner.keys.push_back(key);
                        ++installed;
                    }
                    indexed_keys_.fetch_add(installed, std::memory_order_relaxed);
                    while (!prepared.ranges.empty()) {
                        const auto range = prepared.ranges.begin();
                        range->owner = id;
                        ranges_.splice(ranges_.end(), prepared.ranges, range);
                        owner.ranges.push_back(range);
                    }
                    return Status::OK();
                }
            }
            std::unique_lock<std::mutex> lock(mutex_);
            if (closed_.load(std::memory_order_relaxed))
                return Status::ShutdownInProgress("transaction locks are closed");
            if (owner.ended.load(std::memory_order_acquire))
                return Status::Aborted("transaction lock owner ended");
            if (generation != generation_) continue; // A release raced the check.
            owner.waiting_for.swap(conflicts);
            waited = true;
            if (no_wait) return Status::Busy("transaction owns a conflicting lock");
            if (Cycle(id)) return Status::Aborted("transaction deadlock detected");
            if (std::chrono::steady_clock::now() >= deadline)
                return Status::TimedOut("transaction lock timeout");
            changed_.wait_until(lock, deadline);
        }
    }
    bool Cycle(OwnerId origin) const {
        const auto& origin_waits = owners_.at(origin)->waiting_for;
        std::vector<OwnerId> pending(origin_waits.begin(), origin_waits.end());
        std::set<OwnerId> visited;
        while (!pending.empty()) {
            const auto id = pending.back(); pending.pop_back();
            if (id == origin) return true;
            if (!visited.insert(id).second) continue;
            const auto owner = owners_.find(id);
            if (owner != owners_.end()) pending.insert(pending.end(),
                owner->second->waiting_for.begin(), owner->second->waiting_for.end());
        }
        return false;
    }
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    OwnerId next_ = 1;
    std::atomic<uint64_t> generation_{0};
    std::atomic<bool> closed_{false};
    Owners owners_;
    mutable std::shared_mutex layout_mutex_;
    size_t chain_count_ = 1;
    std::unique_ptr<Chain[]> chains_{new Chain[chain_count_]};
    std::atomic<size_t> indexed_keys_{0};
    Ranges ranges_;
};
} // namespace axiom
