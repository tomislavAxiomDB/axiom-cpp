#pragma once

#include <grpc/grpc.h>

#include <thread>

namespace axiom::server {

// One main-thread owner per process. Construct before any application gRPC
// object, after installing the process signal mask, and destroy only after all
// channels, credentials, servers, builders, contexts and their users are gone.
// Do not nest these owners or construct new gRPC objects during teardown.
//
// gRPC 1.51 may finish its final shutdown on another thread. Its public
// initialized query takes the same mutex held through internal cleanup, so a
// zero observation waits for that reported cleanup boundary. Releasing our
// own init reference alone does not establish it. In particular, process exit
// must not immediately race OpenSSL's atexit cleanup against deferred gRPC work.
// This also requires the qualified gRPC Subchannel lifetime fix: its runtime
// reference must outlive every member destructor. The server build checks that
// dependency capability; a process guard alone cannot repair an early unref.
class GrpcProcessRuntime final {
public:
    GrpcProcessRuntime() noexcept { grpc_init(); }
    ~GrpcProcessRuntime() noexcept {
        grpc_shutdown();
        while (grpc_is_initialized()) std::this_thread::yield();
    }

    GrpcProcessRuntime(const GrpcProcessRuntime&) = delete;
    GrpcProcessRuntime& operator=(const GrpcProcessRuntime&) = delete;
    GrpcProcessRuntime(GrpcProcessRuntime&&) = delete;
    GrpcProcessRuntime& operator=(GrpcProcessRuntime&&) = delete;
};

} // namespace axiom::server
