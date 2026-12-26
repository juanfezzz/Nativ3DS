#pragma once
// What the player chooses for every program or for one game: the host applies it (host_main.cpp), and the port's page of
// Settings (settings_port.cpp) and the launcher change it. The general ones are lines of <data>/settings.ini; a game's own
// are the same lines in <data>/per-game/<id>.ini.
#include <string>
#include <vector>

namespace port_settings {

struct Choice {
    const char *key, *line, *property; // as settings_port.cpp calls it; in the files; for the programs
    std::vector<int> values;
    int first; // which of them, with no line
};
inline std::vector<Choice> choices{
    {"layout", "layout", "home.layout", {0, 1, 2, 3, 4}, 0}, // split_view.h
    {"swap", "swap", "home.swap", {0, 1}, 0},
    {"back", "backdrop", "home.backdrop", {0, 1, 2, 3, 4, 5}, 0},
    {"filter", "picture_filter", "home.filter", {0, 1, 2, 3}, 0},
    {"stereo", "stereo_mode", "home.stereo", {0, 1, 2}, 0}, // prepare_runtime.py: stereo_mode
    {"res", "internal_scale", "home.scale", {0, 1, 2, 3, 4}, 0}, // from the next program on
    {"zone", "stick_zone", "home.stick_zone", {1500, 3500, 6000, 9000, 13000}, 2},
    {"gyro", "gyro_sensitivity", "home.gyro_sensitivity", {50, 75, 100, 150, 200}, 2},
    {"shake", "vibration", "home.vibration", {0, 1}, 0},
};
inline const std::vector<std::string> MOTIONS{"auto", "gamepad", "mouse", "phone", "off"};

} // namespace port_settings
