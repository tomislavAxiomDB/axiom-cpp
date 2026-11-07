// Dependency-specific structural regression. Compile against the exact gRPC
// source headers and NDEBUG configuration matching the linked libgrpc. No
// engine, service, credentials, connection attempt or interposer is involved.
#include <grpc/grpc.h>

#include "src/core/ext/filters/client_channel/subchannel.h"
#include "src/core/lib/channel/channel_args.h"
#include "src/core/lib/gprpp/ref_counted_ptr.h"
#include "src/core/lib/iomgr/exec_ctx.h"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <thread>

namespace {
struct Probe {
    std::mutex mutex;
    std::condition_variable changed;
    bool begin_destroy = false;
    bool hold_enabled = false;
    bool member_entered = false;
    bool release_member = false;
    bool member_completed = false;
};

class HeldMember final {
public:
    explicit HeldMember(std::shared_ptr<Probe> probe) : probe_(std::move(probe)) {}
    ~HeldMember() {
        std::unique_lock<std::mutex> lock(probe_->mutex);
        probe_->member_entered = true;
        probe_->changed.notify_all();
        if (probe_->hold_enabled)
            probe_->changed.wait(lock, [&] { return probe_->release_member; });
        probe_->member_completed = true;
        probe_->changed.notify_all();
    }
private:
    std::shared_ptr<Probe> probe_;
};

class SetupRuntime final {
public:
    SetupRuntime() { grpc_init(); }
    ~SetupRuntime() { Release(); }
    void Release() {
        if (!held_) return;
        held_ = false;
        grpc_shutdown();
    }
private:
    bool held_ = true;
};
} // namespace

int main() {
    if (grpc_is_initialized()) {
        std::cerr << "FAIL structural fixture started with an unrelated runtime reference\n";
        return 2;
    }
    try {
        SetupRuntime setup;
        const auto probe = std::make_shared<Probe>();
        // The constructor reads the EventEngine shared_ptr wrapper even when
        // never connecting. Supply an explicit empty wrapper, not an absent
        // argument. This idle fixture needs no EventEngine and deliberately
        // excludes its independent runtime reference from the ownership proof.
        using EventEngine = grpc_event_engine::experimental::EventEngine;
        grpc_core::ChannelArgs args = grpc_core::ChannelArgs()
            .SetObject<EventEngine>(std::shared_ptr<EventEngine>{})
            .Set(GRPC_ARG_ENABLE_CHANNELZ, 0)
            .Set("axiom.test.held_member", std::make_shared<HeldMember>(probe));
        // This is only a well-formed key. No socket connection is requested.
        sockaddr_in socket_address{};
        socket_address.sin_family = AF_INET;
        socket_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socket_address.sin_port = htons(1);
        grpc_resolved_address address{};
        address.len = sizeof(socket_address);
        std::memcpy(address.addr, &socket_address, sizeof(socket_address));
        grpc_core::RefCountedPtr<grpc_core::Subchannel> subchannel;
        {
            // Construction updates per-CPU gRPC statistics through ExecCtx.
            // End this scope before releasing setup ownership or destroying
            // the Subchannel; it must not defer the shutdown under test.
            grpc_core::ExecCtx construction_context;
            subchannel = grpc_core::MakeRefCounted<grpc_core::Subchannel>(
                grpc_core::SubchannelKey(address, args),
                grpc_core::OrphanablePtr<grpc_core::SubchannelConnector>{}, args);
        }
        // The real Subchannel's args_ and key_ now own the argument. No local
        // copy may retain it past the member-destructor checkpoint.
        args = grpc_core::ChannelArgs();
        std::thread destroyer([probe, subchannel = std::move(subchannel)]() mutable {
            {
                std::unique_lock<std::mutex> lock(probe->mutex);
                probe->changed.wait(lock, [&] { return probe->begin_destroy; });
            }
            // Exercise the normal Orphan/WeakUnref -> actual destructor path.
            // No ExecCtx is installed: the old destructor's final shutdown is
            // synchronous, so zero-before-member is a deterministic outcome.
            subchannel.reset();
        });
        setup.Release();
        const bool initialized_before_destruction = grpc_is_initialized() != 0;
        {
            std::lock_guard<std::mutex> lock(probe->mutex);
            probe->hold_enabled = true;
            probe->begin_destroy = true;
            probe->changed.notify_all();
        }
        bool member_entered;
        {
            std::unique_lock<std::mutex> lock(probe->mutex);
            // Timeout diagnoses a broken fixture. It can never count as proof
            // that the runtime reference covers the held member destructor.
            member_entered = probe->changed.wait_for(lock, std::chrono::seconds(10),
                                                    [&] { return probe->member_entered; });
        }
        const bool initialized_while_held = member_entered && grpc_is_initialized() != 0;
        {
            std::lock_guard<std::mutex> lock(probe->mutex);
            probe->release_member = true;
            probe->changed.notify_all();
        }
        destroyer.join();
        const bool initialized_after_destruction = grpc_is_initialized() != 0;
        std::cout << "before=" << initialized_before_destruction
                  << " held=" << initialized_while_held
                  << " after=" << initialized_after_destruction << '\n';
        if (!initialized_before_destruction || !member_entered ||
            !probe->member_completed || initialized_after_destruction) {
            std::cerr << "FAIL structural fixture did not establish isolated member-destruction checkpoints\n";
            return 2;
        }
        if (!initialized_while_held) {
            std::cerr << "FAIL gRPC runtime reached zero before Subchannel member destruction completed\n";
            return 1;
        }
        std::cout << "PASS Subchannel runtime reference covers member destruction\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL structural fixture setup: " << error.what() << '\n';
        return 2;
    }
}
