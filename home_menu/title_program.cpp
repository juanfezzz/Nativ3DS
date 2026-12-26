// titles/<title id>.dll: an installed title (tools/install_cia.py), recompiled to C with Clockwork's
// recomp as the HOME Menu itself is (home_menu/install_title.ps1), run natively in HomeMenu3DS's window
// The same file for every title: TITLE_ID comes from CMake. As an application it has the
// runtime's own APT (hle/apt.cpp), the one a title run by itself has.
#include "plugins.h"
#include "program.h"

#include "hle/service.h"

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#ifndef TITLE_ID
#error "TITLE_ID: the title this module runs"
#endif

namespace frontend {
extern bool publish_screens; // for the HOME Menu's capture (prepare_runtime.py: published_screens)
}

namespace hle {
extern std::function<void()> apt_jump_home; // hle/apt.cpp (prepare_runtime.py: home_jump)
extern std::function<void(uint64_t)> apt_application_jump; // (prepare_runtime.py: application_jump)
extern std::vector<uint8_t> wireless_reboot_info;              // wireless_reboot.cpp
void register_ns_system();
extern std::function<bool(const LibraryApplet &)> apt_library_applet; // (prepare_runtime.py: library_applets)
void apt_library_result(const LibraryApplet *result);
extern std::function<void(const LibraryApplet &)> apt_library_message; // (application_library_messages)
void apt_library_message_in(const LibraryApplet *message);
void apt_home_button();
bool apt_back_from_home();
void apt_order_to_close();
} // namespace hle
namespace kernel {
void set_paused(bool paused);
}

namespace program {
const uint64_t ID = TITLE_ID;
const char *const NAME = "installed title";

void attach(const ModuleHost *host) {
    frontend::publish_screens = true;
    // HOME reaches the program first; when it is ready (JumpToHomeMenu) the host wakes the menu
    hle::apt_jump_home = [host] { host->application(ApplicationRequest::JumpHome); };
    // DoApplicationJump (the Download Play application, to its child): "jump:" tells the host to put
    // that title in this one's place
    // and the host's network details (ns:s SetWirelessRebootInfo) go with it, in hex
    hle::apt_application_jump = [host](uint64_t title) {
        std::string program = "jump:";
        for (uint8_t b : hle::wireless_reboot_info) {
            char two[3];
            std::snprintf(two, sizeof two, "%02x", b);
            program += two;
        }
        host->launch(title, program.c_str());
    };
    // started by such a jump: those details, for APT GetWirelessRebootInfo
    if (host->parameter && host->parameter_size) hle::wireless_reboot_info.assign(host->parameter, host->parameter + host->parameter_size);
    // the software keyboard and the error display run over it, in the host's third slot
    hle::apt_library_applet = [host](const LibraryApplet &start) { return host->library_applet(&start); };
    if (host->version >= 4 && host->library_message)
        hle::apt_library_message = [host](const LibraryApplet &m) { host->library_message(&m); };
}
// Salir: it is told to close and runs again to do it (the host stops it if it doesn't, after a while)
void notify(ModuleNotice what) {
    if (what == ModuleNotice::HomeButton) hle::apt_home_button();
    else if (what == ModuleNotice::ApplicationResumed) hle::apt_back_from_home();
    else if (what == ModuleNotice::OrderToClose) {
        kernel::set_paused(false);
        hle::apt_order_to_close();
        plugins::closing();
    }
}
void capture(const uint8_t *, const uint8_t *) {}
void library_result(const LibraryApplet *result) { hle::apt_library_result(result); }

void library_message(const LibraryApplet *message) { hle::apt_library_message_in(message); }
} // namespace program

namespace hle {
void register_application_apt();
void register_cia_install(); // am:net, am:u (cia_install.cpp)

void register_program_services() {
    register_application_apt();
    register_cia_install();
    register_ns_system(); // the Download Play application's hand-over to its child
}
} // namespace hle
