// ir:rst: the New 3DS's C-stick, ZL and ZR (and an Old 3DS's Circle Pad Pro, which isn't there).
// On a New 3DS (console_model.cpp) each HID sample (hle::ir_rst_sample, from hid.cpp) goes to its
// shared memory like HID's pad ring, and the event is signaled: header (ticks, previous ticks,
// index) and 8 entries of 0x10 bytes at 0x18 (held, pressed, released, C-stick x and y). Held has
// ZL (bit 14), ZR (15) and the C-stick's directions (24 right, 25 left, 26 up, 27 down).
// On an Old 3DS it stays at zeros and its event is never signaled: no button, no stick. Miiverse
// asks for it at start, and read memory that was never mapped without it.
#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <algorithm>
#include <cstring>

namespace hle {
extern void (*ir_rst_sample)(uint32_t buttons, int16_t cstick_x, int16_t cstick_y, uint64_t ticks);

namespace {

struct IrRst : Service {
    std::shared_ptr<kernel::SharedMemory> memory = [] {
        auto m = std::make_shared<kernel::SharedMemory>();
        m->size = 0x1000, m->name = "ir:rst";
        return m;
    }();
    std::shared_ptr<kernel::Event> event = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "ir:rst");
    bool running = false;   // between Initialize and Shutdown
    uint32_t index = 7, previous = 0;

    IrRst() : Service("ir:rst") {}

    void sample(uint32_t buttons, int16_t cx, int16_t cy, uint64_t now) {
        if (!running || !memory->mapped) return;
        constexpr int THRESHOLD = 40;
        uint32_t held = buttons & (1u << 14 | 1u << 15);
        if (cx > THRESHOLD) held |= 1u << 24;
        if (cx < -THRESHOLD) held |= 1u << 25;
        if (cy > THRESHOLD) held |= 1u << 26;
        if (cy < -THRESHOLD) held |= 1u << 27;
        const uint32_t base = memory->address;
        uint64_t before;
        std::memcpy(&before, mem::ptr(base), 8);
        std::memcpy(mem::ptr(base + 8), &before, 8);
        std::memcpy(mem::ptr(base), &now, 8);
        index = (index + 1) % 8;
        mem::write32(base + 0x10, index);
        const uint32_t e = base + 0x18 + index * 0x10;
        mem::write32(e + 0, held);
        mem::write32(e + 4, held & ~previous);
        mem::write32(e + 8, previous & ~held);
        mem::write32(e + 12, uint32_t(uint16_t(cx)) | uint32_t(uint16_t(cy)) << 16);
        previous = held;
        event->signal();
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0001: { // GetHandles -> shared memory, event
            auto r = req.reply(1, 3);
            r.push_handles({kernel::add_handle(memory), kernel::add_handle(event)});
            break;
        }
        case 0x0002: // Initialize(update period in ms, raw)
            running = new_3ds();
            // (updated with HID's 60 samples a second, whatever the period)
            if (running) LOG("ir:rst: the C-stick, ZL and ZR (asked every %u ms)", req.arg(0));
            req.reply(1, 0);
            break;
        case 0x0003: // Shutdown
            running = false;
            req.reply(1, 0);
            break;
        default:
            unimplemented(*this, req);
        }
    }
};

// ir:USER with a Circle Pad Pro on it (3dbrew: IR Services, IRUSER Shared Memory, Circle Pad Pro).
// Games made before the New 3DS read a second stick, ZL and ZR from the Circle Pad Pro; a New 3DS
// answers them with its own C-stick, and here the PC's right stick (the C-stick of hid.cpp) and
// ZL/ZR play that part, on either model. The program sends requests (SendIrnop: the payload) and the
// accessory's answers go to the receive ring of the shared memory as packets: 0xA5, network id, length
// (one byte, or 0x40 | high, low), payload, CRC-8-CCITT. Request 1 asks for the input every N ms
// (answer 0x10: stick as two 12-bit fields, then ZL/ZR/R bits set when NOT held), 2 for calibration
// data (answer 0x11: offset 0x800, scale 1.0, so the game gets stick * 8 + 0x800 back to the stick).
struct IrUser : Service {
    std::shared_ptr<kernel::SharedMemory> memory;
    std::shared_ptr<kernel::Event> receive = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "ir:USER receive");
    std::shared_ptr<kernel::Event> send = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "ir:USER send");
    std::shared_ptr<kernel::Event> status =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "ir:USER connection");
    bool with_info = false, connected = false;
    uint32_t receive_size = 0, receive_packets = 0, write_at = 0;
    uint32_t period_ms = 0; // input answers every this many ms, 0 = none asked
    uint64_t last_answer = 0;
    uint8_t network_id = 0x5D;

    IrUser() : Service("ir:USER") {}

    static uint8_t crc8(const uint8_t *p, size_t n) {
        uint8_t c = 0;
        for (size_t i = 0; i < n; i++) {
            c ^= p[i];
            for (int b = 0; b < 8; b++) c = uint8_t(c & 0x80 ? c << 1 ^ 0x07 : c << 1);
        }
        return c;
    }

    uint32_t base() const { return memory ? memory->address : 0; }
    uint32_t info_at() const { return base() + 0x10; } // ReceiveBufferInfo (only with InitializeIrnopShared)
    uint32_t ring_at() const { return base() + (with_info ? 0x20 : 0); }

    void set_status() {
        if (!memory || !with_info) return;
        uint8_t *s = mem::ptr(base());
        s[8] = connected ? 2 : 0;  // connection status
        s[9] = 0;                  // trying to connect
        s[0xA] = connected ? 1 : 0; // role: requester
        s[0xC] = connected ? 1 : 0;
        s[0xD] = connected ? network_id : 0;
        s[0xE] = 1;
    }

    // a packet from the accessory into the receive ring
    void deliver(const std::vector<uint8_t> &payload) {
        if (!memory || !receive_packets) return;
        std::vector<uint8_t> p = {0xA5, network_id};
        if (payload.size() < 0x40) p.push_back(uint8_t(payload.size()));
        else p.push_back(uint8_t(0x40 | payload.size() >> 8)), p.push_back(uint8_t(payload.size()));
        p.insert(p.end(), payload.begin(), payload.end());
        p.push_back(crc8(p.data(), p.size()));
        const uint32_t table = ring_at(), data = table + receive_packets * 8;
        const uint32_t data_size = receive_size > receive_packets * 8 ? receive_size - receive_packets * 8 : 0;
        if (data_size < p.size()) return;
        uint32_t start = 0, end = 0, count = 0;
        if (with_info) start = mem::read32(info_at()), end = mem::read32(info_at() + 4), count = mem::read32(info_at() + 8);
        if (count >= receive_packets) return; // full: the program hasn't released any
        if (count == 0) write_at = mem::read32(table + start * 8) % data_size; // after the last one released
        for (size_t i = 0; i < p.size(); i++) mem::ptr(data)[(write_at + i) % data_size] = p[i];
        mem::write32(table + end * 8, write_at);
        mem::write32(table + end * 8 + 4, uint32_t(p.size()));
        write_at = uint32_t((write_at + p.size()) % data_size);
        if (with_info) {
            mem::write32(info_at() + 4, (end + 1) % receive_packets);
            mem::write32(info_at() + 8, count + 1);
        }
        receive->signal();
    }

    void request(const uint8_t *q, uint32_t n) {
        if (!n || !connected) return;
        switch (q[0]) {
        case 1: // read input every q[1] ms
            period_ms = n > 1 ? std::max<uint32_t>(q[1], 8) : 16;
            break;
        case 2: { // read calibration data(offset, size)
            const uint16_t offset = n >= 4 ? uint16_t(q[2] | q[3] << 8) : 0, size = n >= 6 ? uint16_t(q[4] | q[5] << 8) : 0x10;
            std::vector<uint8_t> a = {0x11, uint8_t(offset), uint8_t(offset >> 8), uint8_t(size), uint8_t(size >> 8)};
            uint8_t set[0x10] = {0, 0x00, 0x08, 0x80}; // offset x = y = 0x800
            const float one = 1.0f;
            std::memcpy(set + 4, &one, 4), std::memcpy(set + 8, &one, 4);
            set[15] = crc8(set, 15);
            for (uint32_t i = 0; i < size; i++) a.push_back(set[i % 0x10]);
            deliver(a);
            break;
        }
        default: // 3, 4, 5: answered with 0x12, 0x13, 0x14 and a 0
            if (q[0] >= 3 && q[0] <= 5) deliver({uint8_t(0x0F + q[0]), 0});
        }
        send->signal();
    }

    void sample(uint32_t buttons, int16_t cx, int16_t cy, uint64_t now) {
        if (!connected || !period_ms) return;
        if (now - last_answer < uint64_t(period_ms) * 268111 && last_answer) return; // ticks per ms
        last_answer = now;
        const uint32_t x = uint32_t(std::clamp(0x800 + cx * 8, 0, 0xFFF)), y = uint32_t(std::clamp(0x800 + cy * 8, 0, 0xFFF));
        const uint8_t keys = uint8_t(0x1F | (buttons & 1u << 14 ? 0 : 0x20) | (buttons & 1u << 15 ? 0 : 0x40) |
                                     (buttons & 1u << 8 ? 0 : 0x80));
        deliver({0x10, uint8_t(x), uint8_t(x >> 8 | y << 4), uint8_t(y >> 4), keys, 0});
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0001:   // InitializeIrnop(shared size, receive size, packets, send size, packets, bit rate, memory)
        case 0x0018: { // InitializeIrnopShared(the same; status and buffer info in the memory too)
            memory = kernel::get<kernel::SharedMemory>(req.arg(7));
            with_info = req.id() == 0x0018;
            receive_size = req.arg(1), receive_packets = req.arg(2), write_at = 0;
            connected = false, period_ms = 0;
            if (memory) std::memset(mem::ptr(base()), 0, std::min<uint32_t>(req.arg(0), memory->size ? memory->size : req.arg(0)));
            set_status();
            LOG("ir:USER: initialized (%s, receive %#x bytes, %u packets)", with_info ? "shared" : "plain", receive_size,
                receive_packets);
            req.reply(1, 0);
            break;
        }
        case 0x0002: // FinalizeIrnop
            connected = false, period_ms = 0, memory.reset();
            req.reply(1, 0);
            break;
        case 0x0003: // ClearReceiveBuffer
            if (memory && with_info) for (int i = 0; i < 3; i++) mem::write32(info_at() + 4 * i, 0);
            write_at = 0;
            req.reply(1, 0);
            break;
        case 0x0004: // ClearSendBuffer
            req.reply(1, 0);
            break;
        case 0x0006:   // RequireConnection(device): the Circle Pad Pro answers
        case 0x0007:   // AutoConnection
        case 0x0008: { // AnyConnection
            if (!connected) LOG("ir:USER: a Circle Pad Pro is connected (the C-stick or the PC's right stick, ZL, ZR)");
            connected = true;
            set_status();
            status->signal();
            req.reply(1, 0);
            break;
        }
        case 0x0009: // Disconnect
            connected = false, period_ms = 0;
            set_status();
            status->signal();
            req.reply(1, 0);
            break;
        case 0x000A: case 0x000B: case 0x000C: { // Get{Receive,Send,ConnectionStatus}Event
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(req.id() == 0x000A ? receive : req.id() == 0x000B ? send : status)});
            break;
        }
        case 0x000D:   // SendIrnop(size, static buffer)
        case 0x000E: { // SendIrnopLarge(size, mapped buffer)
            const uint32_t n = req.arg(0), at = req.arg(2);
            request(mem::ptr(at), n);
            req.reply(1, 0);
            break;
        }
        case 0x0019: { // ReleaseReceivedData(count)
            if (memory && with_info && receive_packets) {
                const uint32_t count = mem::read32(info_at() + 8), n = std::min(req.arg(0), count);
                mem::write32(info_at(), (mem::read32(info_at()) + n) % receive_packets);
                mem::write32(info_at() + 8, count - n);
            }
            req.reply(1, 0);
            break;
        }
        case 0x0013: { // GetConnectionStatus
            auto r = req.reply(2, 0);
            r.push(connected ? 2 : 0);
            break;
        }
        case 0x0017: { // GetConnectionRole
            auto r = req.reply(2, 0);
            r.push(connected ? 1 : 0);
            break;
        }
        case 0x0005: // WaitConnection
        case 0x001A: // SetOwnMachineId
            req.reply(1, 0);
            break;
        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace

void register_ir_rst() {
    static std::shared_ptr<IrRst> service;
    static std::shared_ptr<IrUser> circle_pad_pro;
    service = std::make_shared<IrRst>();
    circle_pad_pro = std::make_shared<IrUser>();
    register_service({"ir:rst"}, service);
    register_service({"ir:USER"}, circle_pad_pro);
    ir_rst_sample = [](uint32_t buttons, int16_t cx, int16_t cy, uint64_t now) {
        if (service) service->sample(buttons, cx, cy, now);
        if (circle_pad_pro) circle_pad_pro->sample(buttons, cx, cy, now);
    };
}

} // namespace hle
