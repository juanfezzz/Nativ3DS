#include "streetpass.h"
#include "launch.h"
#include "console_clock.h"

#include "host.h"
#include "log.h"
#include "module_api.h"
#include "titles.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <atomic>
#include <string>

namespace launch {
namespace {
const ModuleHost *host_program = nullptr;
std::atomic<bool> running{false}, stopped{false};
std::atomic<uint64_t> running_title{0};
}

void set_host(const ModuleHost *host) { host_program = host; }

void resume_state(uint64_t title) {
    running = true, stopped = true, running_title = title;
    LOG("home: %08x%08x stands still under the menu", uint32_t(title >> 32), uint32_t(title));
}

void request(uint64_t id) {
    running = true, stopped = false, running_title = id;
    host_program->launch(id, "");
}

void wakeup() { host_program->application(ApplicationRequest::Wakeup); }

void resume() {
    stopped = false;
    host_program->application(ApplicationRequest::Resume);
}

void close() { host_program->application(ApplicationRequest::Close); }

bool active() { return running; }
uint64_t title() { return running ? running_title.load() : 0; }
bool is_suspended() { return running && stopped; }

void closed() {
    running = false, stopped = false, running_title = 0;
    hle::home_application_exited();
}

void suspended() {
    stopped = true;
    hle::home_application_suspended();
}

void system_applet(uint32_t app, const uint8_t *parameter, size_t size) {
    // the page the Browser shares pictures with, closed: NetPass's change to the ns module, if it is installed
    static const std::string closed_page = "https://i.nintendo.net", open_page = "http://i.netpass.cafe";
    if (app == 0x114 && size > closed_page.size() && !std::memcmp(parameter, closed_page.data(), closed_page.size()) &&
        streetpass::netpass_patch(0x8002)) {
        std::vector<uint8_t> changed(parameter, parameter + size);
        std::memcpy(changed.data(), open_page.c_str(), open_page.size() + 1);
        host_program->applet(app, changed.data(), size);
        return;
    }
    host_program->applet(app, parameter, size);
}

bool library_applet(const LibraryApplet &start) {
    return host_program->library_applet && host_program->library_applet(&start);
}

void reboot() {
    console_clock::restart_after_format();
    // whatever ran under the menu ends with the system; then the menu itself starts again, as after
    // a system applet (the host loads the program asked for when this module has ended)
    if (running) close();
    host_program->applet(0x101, nullptr, 0);
    host::end(0);
}

} // namespace launch
