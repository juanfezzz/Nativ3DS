#pragma once
// Runs f (a wait on the network) for a guest thread while the program's other threads go on, as on the
// console, where another process does the waiting: without the kernel's lock and without its CPU.
// f must not touch what those threads can reach without a lock of its own.
#include "hle/service.h"
#include "kernel/kernel.h"

namespace hle {

template <typename F> auto wait_outside(Request &req, F f) {
    kernel::Thread *self = kernel::current_thread();
    kernel::release_cpu();
    req.lock->unlock();
    auto result = f();
    req.lock->lock();
    kernel::reacquire_cpu(*req.lock, self);
    return result;
}

} // namespace hle
