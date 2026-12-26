#pragma once
#include <cstdint>

namespace title_dialog {

void attach();             // the HOME Menu starts: nim:u's title download is this
bool prepare(uint64_t id); // the player opens a title: true if it has to be made native first (it has begun)

} // namespace title_dialog
