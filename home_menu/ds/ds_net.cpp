// The DS's internet: melonDS's wireless access point ("melonAP", in the firmware's first connection) and
// behind it a network of its own (libslirp) that goes out through the PC's connection. Nothing to install and
// no administrator's permission. SPDX-License-Identifier: GPL-3.0-or-later (part of the melonDS module).
#include "ds_module.h"

#include "Net.h"
#include "Net_Slirp.h"
#include "Platform.h"

#include <memory>

namespace {
std::unique_ptr<melonDS::Net> net;
}

namespace ds {
void net_start() {
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
    net = std::make_unique<melonDS::Net>();
    net->RegisterInstance(0);
    net->SetDriver(std::make_unique<melonDS::Net_Slirp>([](const melonDS::u8 *frame, int size) { net->RXEnqueue(frame, size); }));
}
void net_stop() {
    if (!net) return;
    net->SetDriver(nullptr);
    net->UnregisterInstance(0);
    net.reset();
    WSACleanup();
}
} // namespace ds

namespace melonDS::Platform {
int Net_SendPacket(u8 *data, int size, void *) {
    static bool said = false;
    if (!said) said = true, ds::log("ds: the game uses the network");
    return net ? net->SendPacket(data, size, 0) : 0;
}
int Net_RecvPacket(u8 *data, void *) { return net ? net->RecvPacket(data, 0) : 0; }
} // namespace melonDS::Platform
