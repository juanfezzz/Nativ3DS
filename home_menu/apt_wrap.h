// APT's Wrap (0x46) and Unwrap (0x47): AES-CCM with the console's keyslot 0x31, the key every 3DS
// shares (games seal data they send to other consoles with it: Mario Kart 7's players' data in local
// play). The wrapped form: [nonce][ciphertext][16-byte MAC]; the plain form has the nonce at
// nonce_offset. Without the key (no aes_keys.txt) the data is kept as it is, with a MAC of zeros:
// two windows understand each other, a real console doesn't.
#pragma once

#include <cstdint>
#include <vector>

namespace apt_wrap {

// out: output_size bytes. False when Unwrap finds a MAC that doesn't match (the data was not
// sealed with this key, or was changed on the way).
bool wrap(const std::vector<uint8_t> &in, uint32_t nonce_offset, uint32_t nonce_size, std::vector<uint8_t> &out);
bool unwrap(const std::vector<uint8_t> &in, uint32_t nonce_offset, uint32_t nonce_size, std::vector<uint8_t> &out);

} // namespace apt_wrap
