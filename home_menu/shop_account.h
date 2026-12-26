#pragma once
// The console's shop account, as nim asks Nintendo for it (system_dumps/sysmodules/0004013000002c02):
// its registration (ias GetChallenge and GetRegistrationInfo, signed by the console) and its state
// (ecs GetAccountStatus). A console with no account is registered, once, as it is the first time it
// opens the eShop (ias Register; the user asked for it). Nothing here links, transfers, deletes or buys.
#include <cstdint>
#include <string>

namespace shop_account {

struct Account {
    bool known = false;        // the servers answered
    std::string id, country;
    std::string status;        // R registered, T transferred, P transfer pending, U none
    std::string device_token;  // secret: never logged
    uint64_t device_id = 0;    // with the 3DS's platform (4) in the high word
};

// asks the first time (a few seconds, without the kernel's lock) and remembers a good answer
Account get();

} // namespace shop_account
