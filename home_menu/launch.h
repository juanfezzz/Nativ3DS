#pragma once
// What the HOME Menu asks its host for: a title's native program, or another applet; and what it is
// told of the application it started.
#include <cstddef>
#include <cstdint>

struct ModuleHost;
struct LibraryApplet;

namespace launch {

void set_host(const ModuleHost *host);
// the menu starts again over a suspended application (an applet has closed)
void resume_state(uint64_t title);

// game thread (APT StartApplication): start this title
void request(uint64_t title);
// game thread (APT WakeupApplication): the logo has faded out; the application takes the window
void wakeup();
// game thread (APT JumpToApplication): back to the suspended application
void resume();
// game thread (APT OrderToCloseApplication): the suspended application is told to close
void close();
// an application runs, or is about to
bool active();
// its title (0: none)
uint64_t title();
// the host: the program has closed
void closed();
// the host: the application has stopped for the HOME button
void suspended();
// the application stands still under the menu
bool is_suspended();

// game thread (APT): start a system applet. The menu ends its own process next (svcExitProcess), as on
// the console, where the system starts it again once the applet has closed
void system_applet(uint32_t app, const uint8_t *parameter, size_t size);

// game thread (APT): a library applet over the menu; false: it isn't here
bool library_applet(const LibraryApplet &start);

// game thread (ns:s RebootSystem): the HOME Menu starts again (after System Settings, as on the
// console); does not return (the module ends)
[[noreturn]] void reboot();

} // namespace launch

namespace hle {
// APT tells the HOME Menu that the application has closed (takes the kernel's lock)
void home_application_exited();
// APT wakes the HOME Menu over the suspended application (takes the kernel's lock)
void home_application_suspended();
// an APT notification for the HOME Menu (takes the kernel's lock)
constexpr uint32_t NOTIFICATION_HOME_BUTTON = 1, NOTIFICATION_POWER_BUTTON = 8, NOTIFICATION_ORDER_TO_CLOSE = 11;
void home_notify(uint32_t what);
// where the application's picture is, for GetCaptureInfo: VRAM's system area, BGR8 columns as the
// LCDs read them (240 pixels each, 256 apart)
constexpr uint32_t CAPTURE_ADDRESS = 0x1F500000, CAPTURE_FORMAT_BGR8 = 1, CAPTURE_STRIDE = 256 * 3;
constexpr uint32_t CAPTURE_TOP_SIZE = 400 * CAPTURE_STRIDE, CAPTURE_BOTTOM_SIZE = 320 * CAPTURE_STRIDE;
// the suspended application's picture, there now (GetCaptureInfo: the menu is about to read it)
void home_write_capture();
}
