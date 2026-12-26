#pragma once
// Cheats as Luma3DS has them: <sd>/luma/titles/<ID>/cheats.txt or <sd>/cheats/<ID>.txt, in the Gateway /
// Action Replay format. The host's Rosalina menu (rosalina.h) lists them and turns them on, through SDL's
// global properties: luma.cheats (their names, one per line) and luma.cheats_on ("0110...").
#include <cstdint>

namespace cheats {
void start(uint64_t title, uint32_t text_end); // with its memory loaded, before it runs
void frame();                                  // at each VBlank, with the kernel's lock
} // namespace cheats
