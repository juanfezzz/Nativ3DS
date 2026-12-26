#pragma once
// A runtime as a module (a DLL with its own guest memory, kernel, GPU state and sound) in a host
// program's window. Unloading the module forgets everything, so loading it again is a fresh start.
#include <cstddef>
#include <cstdint>

struct SDL_Window;
struct SDL_Renderer;
struct SDL_GPUDevice;
union SDL_Event;

#ifdef _WIN32
#define MODULE_EXPORT extern "C" __declspec(dllexport)
#else
#define MODULE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

constexpr uint32_t MODULE_VERSION = 4;

// What the HOME Menu asks of the application it started (ModuleHost::application)
enum class ApplicationRequest : uint32_t {
    Wakeup, // APT WakeupApplication: the menu's logo has faded out; the application takes the window
    Resume, // APT JumpToApplication: back to the suspended application
    Close,  // APT CloseApplication: the suspended application is ordered to close
    JumpHome, // APT JumpToHomeMenu, from the application itself: it is ready for the menu (HOME)
};

// A library applet (the software keyboard, the error display...) that runs over the program that
// starts it, which stands still until it ends: what starts it and, at its end, what it gives back. The
// memory block its handle names belongs to the program that starts it: its bytes go over, and back.
struct LibraryApplet {
    uint32_t app;    // its applet id (start)
    uint32_t caller; // the applet id of the program that starts it (start)
    const uint8_t *parameter;
    size_t parameter_size;
    const uint8_t *block; // the memory block's bytes (null: no block)
    size_t block_size;
    const uint8_t *capture_info; // the caller's capture request (CaptureBufferInfo), if any (start)
    size_t capture_info_size;
    const uint8_t *capture_top, *capture_bottom; // the caller's picture, RGBA 400x240 and 320x240 (start)
};

// What the host gives the module; valid as long as the module is loaded. The functions are called
// on any of the module's threads.
struct ModuleHost {
    uint32_t version;
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_GPUDevice *device; // null: no GPU renderer
    const char *image, *font; // UTF-8 paths; font may be empty
    const uint8_t *parameter; // what started this program, if anything
    size_t parameter_size;
    void (*launch)(uint64_t title, const char *program); // start a title's native program (UTF-8 path)
    void (*applet)(uint32_t app, const uint8_t *parameter, size_t size); // asked for; the module ends next
    void (*exited)(int code);
    void (*failed)(const char *message);
    void (*application)(ApplicationRequest what); // the HOME Menu's, for the application it started
    uint64_t suspended_title; // an application already stands still under the menu (0: none)
    // a library applet: true if the host runs it (the program stands still, ModuleApi::library_result
    // gives what it returned); false: there is none here
    bool (*library_applet)(const LibraryApplet *start);
    void (*library_done)(const LibraryApplet *result); // a library applet's: it ends next
    const LibraryApplet *library; // what started this module, if it is a library applet (else null)
    // an APT message (signal 5) between a library applet and its caller, either way: `app` is the
    // sender's applet id, the block its shared memory as it is now (the software keyboard asks its
    // caller to check the text, and the caller answers)
    void (*library_message)(const LibraryApplet *message);
};

enum class ModuleNotice : uint32_t {
    ApplicationClosed,
    PowerButton,
    OrderToClose,
    HomeButton,           // pressed while the menu runs over a suspended application; to an installed
                          // title, pressed while it runs (it goes to the menu with JumpHome)
    ApplicationSuspended, // the application has stopped for the HOME button: the menu wakes up over it
    ApplicationResumed,   // to the application: it runs again after the HOME Menu
};

// The application's last picture, for the HOME Menu to show over it: RGBA, 400x240 and 320x240
constexpr int CAPTURE_TOP_WIDTH = 400, CAPTURE_BOTTOM_WIDTH = 320, CAPTURE_HEIGHT = 240;

// The host's window thread calls these.
struct ModuleApi {
    uint32_t version;
    bool (*start)(const ModuleHost *host);
    void (*event)(const SDL_Event *event); // for the next frame
    bool (*frame)(); // does a frame; true if it drew (into the current render target)
    void (*pause)(bool paused); // stops or resumes its clock and sound
    void (*notify)(ModuleNotice what);
    void (*dump)(); // its threads, to the log
    void (*fault)(const void *exception_record); // a crash: describes it in its own terms (any thread)
    void (*stop)(); // ends its threads and releases all it has; only unloading may follow
    void (*capture)(const uint8_t *top, const uint8_t *bottom); // the application's picture (see above)
    void (*library_result)(const LibraryApplet *result); // the library applet it started has ended
    void (*library_message)(const LibraryApplet *message); // see ModuleHost::library_message
};

// the one symbol a module exports
using ModuleEntry = const ModuleApi *(*)();
#define MODULE_ENTRY "module_api"
