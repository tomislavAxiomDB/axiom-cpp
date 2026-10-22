#pragma once

#include "version_retention.h"
#include "write_sequence_domain.h"

#include <memory>
#include <mutex>

namespace axiom {

// O(concurrent snapshots/readers), independent of key and route counts. Copies
// of a handle share one registration; the final copy releases it on any thread.
class SnapshotRegistry {
    struct Node;
    struct State {
        std::mutex mutex;
        Node* first = nullptr;
        size_t count = 0;
    };
    struct Node {
        Node(std::shared_ptr<State> owner, uint64_t bound)
            : state(std::move(owner)), read_before(bound) {}
        ~Node() {
            if (!registered) return;
            std::lock_guard<std::mutex> lock(state->mutex);
            if (previous) previous->next = next;
            else state->first = next;
            if (next) next->previous = previous;
            --state->count;
        }
        std::shared_ptr<State> state;
        const uint64_t read_before;
        Node* previous = nullptr;
        Node* next = nullptr;
        bool registered = false;
    };
public:
    class Handle {
    public:
        Handle() = default;
        explicit operator bool() const { return bool(node_); }
        uint64_t read_before() const { return node_->read_before; }
    private:
        friend class SnapshotRegistry;
        explicit Handle(std::shared_ptr<Node> node) : node_(std::move(node)) {}
        std::shared_ptr<Node> node_;
    };

    Handle Register(const WriteSequenceDomain::SnapshotBoundary& boundary) const {
        return RegisterBoundary(boundary.read_before());
    }
    Handle Register(const WriteSequenceDomain::ReadBoundary& boundary) const {
        return RegisterBoundary(boundary.read_before());
    }

private:
    Handle RegisterBoundary(uint64_t read_before) const {
        auto node = std::allocate_shared<Node>(
            TrackedHeapAllocator<Node, TrackedHeapTag::kSnapshotReaders>{},
            state_, read_before);
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            node->next = state_->first;
            if (node->next) node->next->previous = node.get();
            state_->first = node.get();
            ++state_->count;
            node->registered = true;
        }
        return Handle(std::move(node));
    }

public:
    VersionRetention Capture(const WriteSequenceDomain& writers,
                             const std::atomic<uint64_t>& clock,
                             uint64_t replay_before = UINT64_MAX) const {
        std::lock_guard<std::mutex> lock(state_->mutex);
        VersionRetention::Boundaries boundaries;
        boundaries.reserve(state_->count);
        for (auto* node = state_->first; node; node = node->next)
            boundaries.push_back(node->read_before);
        // Observe unfinished writes under the SAME lock as registrations. A
        // capture missing a new snapshot S must see completed_before <= S:
        // either it preceded capture, or the boundary's own slot still pins S.
        // Loading the clock after dropping this mutex would break that proof.
        const uint64_t completed_before = writers.CompletedBefore(clock);
        return VersionRetention(std::move(boundaries), std::min(completed_before, replay_before));
    }

    bool Owns(const Handle& handle) const {
        return handle.node_ && handle.node_->state.get() == state_.get();
    }
    size_t LiveCount() const {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->count;
    }
private:
    std::shared_ptr<State> state_ = std::allocate_shared<State>(
        TrackedHeapAllocator<State, TrackedHeapTag::kSnapshotReaders>{});
};

} // namespace axiom
