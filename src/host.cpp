#include "host.h"

#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#endif

namespace host {

Config &config() {
    static Config c;
    return c;
}

Notices &notices() {
    static Notices n;
    return n;
}

void end(int code) {
    std::fflush(nullptr);
    // _Exit: other host threads may be blocked inside the kernel, so skip static destructors
    if (!notices().exited) std::_Exit(code);
    notices().exited(code);
    throw Ended{};
}

void fail(const char *message) {
    if (!notices().failed) std::_Exit(1);
    notices().failed(message);
    throw Ended{};
}

#ifdef _WIN32
namespace {
LONG WINAPI fault_filter(EXCEPTION_POINTERS *info) {
    if (notices().fault) notices().fault(info->ExceptionRecord);
    return EXCEPTION_CONTINUE_SEARCH;
}
}
void watch_faults() { SetUnhandledExceptionFilter(fault_filter); }
#else
void watch_faults() {}
#endif

} // namespace host
