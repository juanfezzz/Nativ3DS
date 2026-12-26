#pragma once
// nim:u's GetTitleDownloadProgress, as the HOME Menu follows it in its "Descargando..." dialog. Only the
// HOME Menu has a download, one of its own (title_dialog.cpp).
#include <cstdint>

namespace hle {

struct TitleDownload {
    uint32_t state = 0;  // 0 none, 7 done
    uint32_t result = 0; // negative: it failed
    uint64_t done = 0, total = 0;
};
extern TitleDownload (*title_download_progress)();
extern void (*title_download_stop)(); // "Cancelar": the menu waits until the state is 0

} // namespace hle
