#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <SDL3/SDL.h>

#include "title_download.h"

#include <memory>

namespace hle {
TitleDownload (*title_download_progress)() = nullptr;
void (*title_download_stop)() = nullptr;
namespace {
// nim:u (3dbrew: NIM Services): system updates and automatic downloads. Nothing is pending: no
// background download, no tasks, no automatic title downloads, nothing to commit. The calls that answer
// with an event finish at once.
struct NimU : Service {
    std::shared_ptr<kernel::Event> background =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "NIM background");
    Uint64 started = 0; // StartNetworkUpdate
    NimU() : Service("nim:u") {}

    static void words(Request &req, uint32_t n) {
        auto r = req.reply(1 + n, 0);
        for (uint32_t i = 0; i < n; i++) r.push(0);
    }
    // (count; mapped buffer) -> 0 entries, the buffer given back
    static void none_listed(Request &req) {
        auto r = req.reply(2, 2);
        r.push(0);
        r.push(req.arg(1));
        r.push(req.arg(2));
    }

    void handle(Request &req) override {
        std::shared_ptr<kernel::Event> event = background;
        switch (req.id()) {
        case 0x0005: // GetBackgroundEventForMenu: nothing in the background
        case 0x0006: // GetBackgroundEventForNews
            break;
        case 0x0011: // UpdateAutoTitleDownloadTasksAsync -> event
        case 0x0012: // StartPendingAutoTitleDownloadTasksAsync -> event
            event = std::make_shared<kernel::Event>(kernel::ResetType::Sticky, "NIM async");
            event->signaled = true;
            break;
        case 0x0002: { // GetProgress: SystemUpdateProgress (state, last result; bytes and titles, done and total, u64)
            // System Settings' update: it starts (1), compares this console's titles with the server's list (2)
            // and has nothing to do (6: "La consola ya está actualizada"; 5, complete: "Se ha terminado de
            // actualizar la consola"); either way System Settings restarts the console next (ns:s RebootSystem).
            // The last system version came out in 2023, and it is the one here: no server is asked
            const Uint64 ms = SDL_GetTicks() - started;
            auto r = req.reply(11, 0);
            r.push(!started ? 0 : ms < 800 ? 1 : ms < 4000 ? 2 : 6);
            for (int i = 0; i < 9; i++) r.push(0);
            return;
        }
        case 0x000A: // GetBackgroundProgress: the same, idle
            return words(req, 10);
        case 0x0008: // GetCustomerSupportCode
        case 0x0009: // IsCommittableAllSystemTitles: no
        case 0x000D: // IsRegistered: no
        case 0x0015: // IsPendingAutoTitleDownloadTasks: no
        case 0x0016: // GetNumAutoTitleDownloadTasks: 0
        case 0x001F: // GetTslXmlSize: 0
        case 0x0023: // GetDtlXmlSize: 0
            return words(req, 1);
        case 0x0025: // UpdateAccountStatus: result and support code
            return words(req, 2);
        case 0x002A: // IsSystemUpdateAvailable: result, support code; no
            return words(req, 3);
        case 0x0028: { // GetTitleDownloadProgress: state (7: done), last result, bytes done and total
            const TitleDownload p = title_download_progress ? title_download_progress() : TitleDownload();
            auto r = req.reply(7, 0);
            r.push(p.state), r.push(p.result);
            r.push(uint32_t(p.done)), r.push(uint32_t(p.done >> 32)), r.push(uint32_t(p.total)), r.push(uint32_t(p.total >> 32));
            return;
        }
        case 0x0013: // GetAsyncResult: the last asynchronous call's result (done, success) and its support code
            return words(req, 2);
        case 0x000F: // GetTaskInfos(count; buffer)
        case 0x0017: // GetAutoTitleDownloadTaskInfos(count; buffer)
        case 0x001C: // GetDbgTasks
        case 0x0020: // GetTslXml
        case 0x0024: // GetDtlXml
            return none_listed(req);
        case 0x000E: // FindTaskInfo(title): not registered
            req.reply(1, 0, 0xC8A12C0A);
            return;
        case 0x0001: // StartNetworkUpdate
            LOG("nim: a system update is asked for: the console has the last version");
            started = SDL_GetTicks();
            req.reply(1, 0);
            return;
        case 0x0003: // Cancel
        case 0x0004: // CommitSystemTitles
        case 0x0007: // FormatSaveData
        case 0x000B: // GetSavedHash
        case 0x000C: // UnregisterTask
        case 0x0010: // DeleteUnmanagedContexts
        case 0x0014: // CancelAsyncCall
        case 0x0018: // CancelAutoTitleDownloadTask
        case 0x0019: // SetAutoDbgDat
        case 0x001B: // SetDbgTasks
        case 0x001D: // DeleteDbgData
        case 0x001E: // SetTslXml
        case 0x0021: // DeleteTslXml
        case 0x0022: // SetDtlXml
        case 0x0027: // StopTitleDownload
            if (title_download_stop) title_download_stop();
            req.reply(1, 0);
            return;
        case 0x0029: // RegisterTask
        case 0x002B: // (no output)
        case 0x002C: // UpdateTickets
            req.reply(1, 0);
            return;
        default: return unimplemented(*this, req);
        }
        req.reply(1, 2).push_handles({kernel::add_handle(event)});
    }
};

} // namespace

void register_nim_u() { register_service({"nim:u"}, std::make_shared<NimU>()); }

} // namespace hle
