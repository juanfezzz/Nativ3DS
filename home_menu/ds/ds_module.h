#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later (part of the melonDS module)
#include <cstdint>
#include <filesystem>

namespace ds {
void log(const char *format, ...);
std::filesystem::path data_directory(); // the HOME Menu's user data
void stopped(bool switched_off);        // the DS stopped by itself
void save_changed(const uint8_t *data, uint32_t size);
void connections_changed();             // the internet connections in the DS's firmware (ds_module.cpp)
void net_start();                       // ds_net.cpp
void net_stop();
void shake(uint32_t ms);                // the DS Rumble Pak: the controllers vibrate (window.h)
int local_start(); // ds_local.cpp: this window's place among those that play DS games, from 0
void local_stop();
} // namespace ds
