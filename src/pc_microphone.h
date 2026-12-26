#pragma once
// The PC's recording device the player has chosen (home.microphone, from the port's options in Settings): its
// name, "off" for none of them, or nothing for Windows' own. Another one unplugged leaves Windows'.
#include <SDL3/SDL.h>

#include <cstring>

namespace pc_microphone {

inline const char *chosen() { return SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.microphone", ""); }
inline bool off() { return !std::strcmp(chosen(), "off"); }

inline SDL_AudioDeviceID device() {
    SDL_AudioDeviceID found = SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
    int count = 0;
    SDL_AudioDeviceID *ids = *chosen() ? SDL_GetAudioRecordingDevices(&count) : nullptr;
    for (int i = 0; ids && i < count; i++)
        if (const char *name = SDL_GetAudioDeviceName(ids[i]); name && !std::strcmp(name, chosen())) found = ids[i];
    SDL_free(ids);
    return found;
}

} // namespace pc_microphone
