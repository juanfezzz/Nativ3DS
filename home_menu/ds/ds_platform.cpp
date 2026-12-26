// What melonDS's core asks of the system it runs on (Platform.h): files, threads, the log, the save data,
// the microphone. SPDX-License-Identifier: GPL-3.0-or-later (it is part of the melonDS module).
#include "ds_module.h"

#include "Platform.h"
#include "pc_microphone.h"

#include <SDL3/SDL.h>
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>

namespace melonDS::Platform {

void SignalStop(StopReason reason, void *) { ds::stopped(reason == PowerOff); }

// ---- files ----

struct FileHandle {
    std::FILE *f;
};

std::string GetLocalFilePath(const std::string &name) {
    const std::filesystem::path p = std::filesystem::u8path(name);
    return p.is_absolute() ? name : reinterpret_cast<const char *>((ds::data_directory() / "ds" / p).u8string().c_str());
}

FileHandle *OpenFile(const std::string &path, FileMode mode) {
    if (!(mode & ReadWrite)) return nullptr;
    const std::filesystem::path p = std::filesystem::u8path(path);
    std::error_code ec;
    const bool exists = std::filesystem::exists(p, ec);
    std::wstring m;
    if (mode & Append) m = L"a";
    else if (!(mode & Write)) m = L"r";
    else if (mode & NoCreate) {
        if (!exists) return nullptr;
        m = L"r+";
    } else m = (mode & Preserve) && exists ? L"r+" : (mode & Read) ? L"w+" : L"w";
    if (!(mode & Text)) m += L"b";
    std::FILE *f = _wfopen(p.c_str(), m.c_str());
    return f ? new FileHandle{f} : nullptr;
}

FileHandle *OpenLocalFile(const std::string &path, FileMode mode) { return OpenFile(GetLocalFilePath(path), mode); }

bool FileExists(const std::string &name) {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::u8path(name), ec);
}
bool LocalFileExists(const std::string &name) { return FileExists(GetLocalFilePath(name)); }

bool CheckFileWritable(const std::string &path) {
    FileHandle *f = OpenFile(path, FileMode(ReadWrite | Preserve));
    return f && CloseFile(f);
}
bool CheckLocalFileWritable(const std::string &path) { return CheckFileWritable(GetLocalFilePath(path)); }

bool CloseFile(FileHandle *file) {
    const bool ok = std::fclose(file->f) == 0;
    delete file;
    return ok;
}
bool IsEndOfFile(FileHandle *file) { return std::feof(file->f) != 0; }
bool FileReadLine(char *str, int count, FileHandle *file) { return std::fgets(str, count, file->f) != nullptr; }
u64 FilePosition(FileHandle *file) { return u64(_ftelli64(file->f)); }
bool FileSeek(FileHandle *file, s64 offset, FileSeekOrigin origin) {
    return _fseeki64(file->f, offset, origin == FileSeekOrigin::Start ? SEEK_SET : origin == FileSeekOrigin::Current ? SEEK_CUR : SEEK_END) == 0;
}
void FileRewind(FileHandle *file) { std::rewind(file->f); }
u64 FileRead(void *data, u64 size, u64 count, FileHandle *file) { return std::fread(data, size, count, file->f); }
bool FileFlush(FileHandle *file) { return std::fflush(file->f) == 0; }
u64 FileWrite(const void *data, u64 size, u64 count, FileHandle *file) { return std::fwrite(data, size, count, file->f); }
u64 FileWriteFormatted(FileHandle *file, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int n = std::vfprintf(file->f, fmt, args);
    va_end(args);
    return n < 0 ? 0 : u64(n);
}
u64 FileLength(FileHandle *file) {
    const s64 at = _ftelli64(file->f);
    _fseeki64(file->f, 0, SEEK_END);
    const s64 n = _ftelli64(file->f);
    _fseeki64(file->f, at, SEEK_SET);
    return u64(n);
}

void Log(LogLevel level, const char *fmt, ...) {
    static const bool all = std::getenv("HOME_DS_LOG") != nullptr;
    if (level == Debug && !all) return;
    static int lines = 0; // a game that touches unknown registers says so on every frame
    if (!all && ++lines > 300) return;
    char text[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    size_t n = std::strlen(text);
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r')) text[--n] = 0;
    if (n) ds::log("melonds: %s", text);
}

// ---- threads ----

struct Thread {
    SDL_Thread *thread;
    std::function<void()> work;
};
Thread *Thread_Create(std::function<void()> work) {
    auto *t = new Thread{nullptr, std::move(work)};
    t->thread = SDL_CreateThread(([](void *p) { return static_cast<Thread *>(p)->work(), 0; }), "ds renderer", t);
    return t;
}
void Thread_Wait(Thread *t) {
    if (t->thread) SDL_WaitThread(t->thread, nullptr);
    t->thread = nullptr;
}
void Thread_Free(Thread *t) {
    Thread_Wait(t);
    delete t;
}

struct Semaphore {
    SDL_Semaphore *s;
};
Semaphore *Semaphore_Create() { return new Semaphore{SDL_CreateSemaphore(0)}; }
void Semaphore_Free(Semaphore *s) {
    SDL_DestroySemaphore(s->s);
    delete s;
}
void Semaphore_Reset(Semaphore *s) {
    while (SDL_TryWaitSemaphore(s->s)) {}
}
void Semaphore_Wait(Semaphore *s) { SDL_WaitSemaphore(s->s); }
bool Semaphore_TryWait(Semaphore *s, int ms) { return SDL_WaitSemaphoreTimeout(s->s, ms); }
void Semaphore_Post(Semaphore *s, int count) {
    for (int i = 0; i < count; i++) SDL_SignalSemaphore(s->s);
}

struct Mutex {
    std::mutex m;
};
Mutex *Mutex_Create() { return new Mutex; }
void Mutex_Free(Mutex *m) { delete m; }
void Mutex_Lock(Mutex *m) { m->m.lock(); }
void Mutex_Unlock(Mutex *m) { m->m.unlock(); }
bool Mutex_TryLock(Mutex *m) { return m->m.try_lock(); }

void Sleep(u64 us) { SDL_DelayNS(us * 1000); }
u64 GetMSCount() { return SDL_GetTicks(); }
u64 GetUSCount() { return SDL_GetTicksNS() / 1000; }

// ---- the cartridge's save data ----

void WriteNDSSave(const u8 *data, u32 size, u32, u32, void *) { ds::save_changed(data, size); }
void WriteGBASave(const u8 *, u32, u32, u32, void *) {}
void WriteFirmware(const Firmware &, u32, u32, void *) { ds::connections_changed(); } // the rest is made again from the console's settings
void WriteDateTime(int, int, int, int, int, int, void *) {} // the time is the PC's

// (the wireless: ds_local.cpp between windows, ds_net.cpp the internet)

// ---- cameras (DSi games only) ----

void Camera_Start(int, void *) {}
void Camera_Stop(int, void *) {}
void Camera_CaptureFrame(int, u32 *frame, int width, int height, bool yuv, void *) {
    for (int i = 0; i < (yuv ? width * height / 2 : width * height); i++) frame[i] = yuv ? 0x80008000u : 0;
}

// ---- the microphone: the PC's, open while the game listens ----

namespace {
std::mutex mic_lock;
SDL_AudioStream *mic = nullptr;
} // namespace

void Mic_Start(void *) {
    std::lock_guard lk(mic_lock);
    if (mic || pc_microphone::off() || std::getenv("HOME_NO_MICROPHONE")) return;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, 47743};
    mic = SDL_OpenAudioDeviceStream(pc_microphone::device(), &spec, nullptr, nullptr);
    if (mic) SDL_ResumeAudioStreamDevice(mic);
    ds::log(mic ? "ds: the game listens to the microphone" : "ds: no microphone: %s", SDL_GetError());
}
void Mic_Stop(void *) {
    std::lock_guard lk(mic_lock);
    if (mic) SDL_DestroyAudioStream(mic);
    mic = nullptr;
}
int Mic_ReadInput(s16 *data, int count, void *) {
    std::lock_guard lk(mic_lock);
    if (!mic) return 0;
    if (SDL_GetAudioStreamAvailable(mic) > 47743 / 5 * 2) SDL_ClearAudioStream(mic); // what it heard while paused
    const int n = SDL_GetAudioStreamData(mic, data, count * 2);
    return n > 0 ? n / 2 : 0;
}

// ---- AAC (the DSi Sound application's), accessories ----

AACDecoder *AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder *) {}
bool AAC_Configure(AACDecoder *, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder *, const void *, int, void *, int) { return false; }
bool Addon_KeyDown(KeyType, void *) { return false; }
void Addon_RumbleStart(u32 ms, void *) { ds::shake(ms); }
void Addon_RumbleStop(void *) {}
float Addon_MotionQuery(MotionQueryType, void *) { return 0; }

struct DynamicLibrary;
DynamicLibrary *DynamicLibrary_Load(const char *name) { return reinterpret_cast<DynamicLibrary *>(SDL_LoadObject(name)); }
void DynamicLibrary_Unload(DynamicLibrary *lib) { SDL_UnloadObject(reinterpret_cast<SDL_SharedObject *>(lib)); }
void *DynamicLibrary_LoadFunction(DynamicLibrary *lib, const char *name) {
    return reinterpret_cast<void *>(SDL_LoadFunction(reinterpret_cast<SDL_SharedObject *>(lib), name));
}

} // namespace melonDS::Platform
