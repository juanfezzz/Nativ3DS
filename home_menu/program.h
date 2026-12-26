#pragma once
// What tells one module of HomeMenu3DS apart from another (module.cpp is the same in all of them): the
// title it runs, its own services and what the host's notices mean to it.
#include "module_api.h"

#include <cstdint>

namespace program {

extern const uint64_t ID;   // the title it runs
extern const char *const NAME;

// before the program starts
void attach(const ModuleHost *host);
// a notice from the host (any thread)
void notify(ModuleNotice what);
// the suspended application's picture (src/module_api.h; the host's window thread)
void capture(const uint8_t *top, const uint8_t *bottom);
// the library applet it started has ended (src/module_api.h; the host's window thread)
void library_result(const LibraryApplet *result);
// an APT message from the library applet it started, or to it from its caller (ModuleHost::library_message)
void library_message(const LibraryApplet *message);

} // namespace program

namespace hle {
// its services besides the runtime's (called while the runtime registers its own)
void register_program_services();
}
