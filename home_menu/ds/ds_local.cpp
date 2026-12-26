// The DS's local wireless between windows of this PC: the frames a DS sends are heard by the DSs of the other
// windows, with their timestamps, through a block of memory the windows share. It does what melonDS's LocalMP
// does between the instances of one process (same queues, same waits); a window is a process of its own here.
// SPDX-License-Identifier: GPL-3.0-or-later (part of the melonDS module).
#include "ds_module.h"

#include "Platform.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>

namespace {
using melonDS::u16;
using melonDS::u32;
using melonDS::u64;
using melonDS::u8;

constexpr int WINDOWS = 16;
constexpr u32 QUEUE = 0x10000, LONGEST_FRAME = 0x948, MARK = 0x4946494E;
constexpr DWORD ANSWER_MS = 25;
enum Kind : u32 { Frame, Command, Reply, Acknowledge };

struct Header {
    u32 mark, sender, kind, length; // kind: the sender's place in the host's game above the low half
    u64 time;
};
struct Queue {
    u32 end;
    u8 data[QUEUE];
};
struct Air { // zeros when the first window makes it
    volatile u32 connected; // a bit for each window whose DS listens
    u32 host;               // who sent the last command
    Queue frames, replies;
};

HANDLE mapping, lock, place, heard[WINDOWS], answered[WINDOWS];
Air *air;
int self = 0;
u32 frames_at, replies_at;
int last_host = -1;
bool on;

std::wstring name(const wchar_t *what, int n = -1) { return std::wstring(L"Local\\HomeMenu3DS-ds-") + what + (n < 0 ? L"" : std::to_wstring(n)); }

struct Locked {
    Locked() { WaitForSingleObject(lock, INFINITE); } // also if a window ended while it held it
    ~Locked() { ReleaseMutex(lock); }
};

void empty(HANDLE semaphore) {
    while (WaitForSingleObject(semaphore, 0) == WAIT_OBJECT_0) {}
}

void read(const Queue &q, u32 &at, void *to, u32 length) {
    const u32 first = std::min(length, QUEUE - at);
    if (to) std::memcpy(to, q.data + at, first), std::memcpy(static_cast<u8 *>(to) + first, q.data, length - first);
    at = (at + length) % QUEUE;
}
void write(Queue &q, const void *from, u32 length) {
    const u32 first = std::min(length, QUEUE - q.end);
    std::memcpy(q.data + q.end, from, first), std::memcpy(q.data, static_cast<const u8 *>(from) + first, length - first);
    q.end = (q.end + length) % QUEUE;
}

// windows that ended without leaving (closed at once, or a crash) don't make the others wait for them
void forget_ended() {
    for (int i = 0; i < WINDOWS; i++) {
        if (i == self || !(air->connected & (1u << i))) continue;
        if (HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, name(L"window-", i).c_str())) CloseHandle(h);
        else InterlockedAnd(reinterpret_cast<volatile LONG *>(&air->connected), ~LONG(1u << i));
    }
}

int send(u32 kind, u32 aid, const u8 *data, int length, u64 time) {
    if (!on || length < 0 || u32(length) > LONGEST_FRAME) return 0;
    u32 listening, host;
    {
        Locked l;
        listening = air->connected;
        Queue &q = kind == Reply ? air->replies : air->frames;
        const Header h{MARK, u32(self), kind | aid << 16, u32(length), time};
        write(q, &h, sizeof h);
        if (length) write(q, data, u32(length));
        if (kind == Command) {
            air->host = u32(self);
            replies_at = air->replies.end;
            empty(answered[self]);
        }
        host = air->host % WINDOWS;
    }
    if (kind == Reply) ReleaseSemaphore(answered[host], 1, nullptr);
    else
        for (int i = 0; i < WINDOWS; i++)
            if (listening & (1u << i)) ReleaseSemaphore(heard[i], 1, nullptr);
    return length;
}

int receive(u8 *data, u64 *time, bool wait) {
    if (!on) return 0;
    for (;;) {
        if (WaitForSingleObject(heard[self], wait ? ANSWER_MS : 0) != WAIT_OBJECT_0) {
            if (wait) forget_ended();
            return 0;
        }
        Locked l;
        Header h{};
        read(air->frames, frames_at, &h, sizeof h);
        if (h.mark != MARK || h.length > LONGEST_FRAME) { // it fell behind by a whole queue
            frames_at = air->frames.end;
            empty(heard[self]);
            return 0;
        }
        const bool own = int(h.sender) == self;
        read(air->frames, frames_at, own ? nullptr : data, h.length);
        if (own) continue;
        if (h.length && (h.kind & 0xFFFF) == Command) last_host = int(h.sender);
        if (time) *time = h.time;
        return int(h.length);
    }
}
} // namespace

namespace ds {

int local_start() {
    self = 0, on = false, last_host = -1;
    SetLastError(0);
    for (; self < WINDOWS; self++) { // the first place no other window has
        place = CreateMutexW(nullptr, FALSE, name(L"window-", self).c_str());
        if (place && GetLastError() != ERROR_ALREADY_EXISTS) break;
        if (place) CloseHandle(place), place = nullptr;
    }
    if (self == WINDOWS) return self = 0; // too many: this one plays alone
    lock = CreateMutexW(nullptr, FALSE, name(L"lock").c_str());
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Air), name(L"air").c_str());
    air = mapping ? static_cast<Air *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Air))) : nullptr;
    bool all = lock && air;
    for (int i = 0; i < WINDOWS; i++) {
        heard[i] = CreateSemaphoreW(nullptr, 0, 0x7FFFFFFF, name(L"heard-", i).c_str());
        answered[i] = CreateSemaphoreW(nullptr, 0, 0x7FFFFFFF, name(L"answered-", i).c_str());
        all = all && heard[i] && answered[i];
    }
    if (!all) log("ds: no local wireless (%lu)", GetLastError()), local_stop();
    return self;
}

void local_stop() {
    melonDS::Platform::MP_End(nullptr);
    if (air) UnmapViewOfFile(air), air = nullptr;
    auto close = [](HANDLE &h) {
        if (h) CloseHandle(h), h = nullptr;
    };
    for (int i = 0; i < WINDOWS; i++) close(heard[i]), close(answered[i]);
    close(mapping), close(lock), close(place);
}

} // namespace ds

namespace melonDS::Platform {

void MP_Begin(void *) {
    if (!air) return;
    Locked l;
    frames_at = air->frames.end, replies_at = air->replies.end;
    empty(heard[self]), empty(answered[self]);
    InterlockedOr(reinterpret_cast<volatile LONG *>(&air->connected), LONG(1u << self));
    if (!on) ds::log("ds: the game uses the local wireless (window %d)", self + 1);
    on = true;
}
void MP_End(void *) {
    if (!air || !on) return;
    on = false;
    InterlockedAnd(reinterpret_cast<volatile LONG *>(&air->connected), ~LONG(1u << self));
}
int MP_SendPacket(u8 *data, int length, u64 time, void *) { return send(Frame, 0, data, length, time); }
int MP_RecvPacket(u8 *data, u64 *time, void *) { return receive(data, time, false); }
int MP_SendCmd(u8 *data, int length, u64 time, void *) { return send(Command, 0, data, length, time); }
int MP_SendReply(u8 *data, int length, u64 time, u16 aid, void *) { return send(Reply, aid, data, length, time); }
int MP_SendAck(u8 *data, int length, u64 time, void *) { return send(Acknowledge, 0, data, length, time); }
int MP_RecvHostPacket(u8 *data, u64 *time, void *) {
    if (!on || (last_host >= 0 && !(air->connected & (1u << last_host)))) return -1; // the host has left
    return receive(data, time, true);
}
u16 MP_RecvReplies(u8 *packets, u64 time, u16 places, void *) {
    if (!on) return 0;
    u16 got = 0;
    u32 replied = 1u << self;
    const u32 listening = air->connected;
    if ((replied & listening) == listening) return 0; // everybody has left
    for (;;) {
        if (WaitForSingleObject(answered[self], ANSWER_MS) != WAIT_OBJECT_0) return forget_ended(), got;
        Locked l;
        Header h{};
        read(air->replies, replies_at, &h, sizeof h);
        if (h.mark != MARK || h.length > LONGEST_FRAME) {
            replies_at = air->replies.end;
            empty(answered[self]);
            return 0;
        }
        const u32 aid = h.kind >> 16;
        const bool use = int(h.sender) != self && h.time + 32 >= time && aid >= 1 && aid <= 15 && h.length <= 1024;
        read(air->replies, replies_at, use && h.length ? packets + (aid - 1) * 1024 : nullptr, h.length);
        if (int(h.sender) == self || h.time + 32 < time) continue; // an old one
        if (use && h.length) got |= u16(1u << aid);
        replied |= 1u << (h.sender % WINDOWS);
        if ((replied & listening) == listening || (got & places) == places) return got;
    }
}

} // namespace melonDS::Platform
