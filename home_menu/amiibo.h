#pragma once
// amiibo: the NTAG215 dumps (.bin, 532/540/572 bytes) the NFC service (nfc.cpp) and the host's picker
// (amiibo_picker.h) use. Their protected part is encrypted and signed with the console's NFC keys,
// which come from the user's aes_keys.txt (nfcSecret0/1Phrase, Seed, HmacKey, nfcKeyY, nfcIv and the
// keyslot 0x39 key X): nothing of them is in the repository. Written from the public description of
// the format (amiitool's), not from any emulator.
//
// Everything here works on the tag's own layout (page order), decrypted.
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace amiibo {

constexpr size_t TAG_SIZE = 0x21C;   // 540: the whole NTAG215
constexpr size_t SIGNED_SIZE = 0x208; // what the keys protect
using Tag = std::array<uint8_t, TAG_SIZE>;

// whether aes_keys.txt has the NFC keys (otherwise nothing can be read or written); `why` says what lacks
bool keys_ready(std::string *why = nullptr);

// a dump from its file: decrypted, and its two signatures checked. False (with why) otherwise
bool load(const std::filesystem::path &file, Tag &plain, std::string &why);
// signed and encrypted again, into the file (its length as it was: 540 if new)
bool save(const std::filesystem::path &file, const Tag &plain, std::string &why);

// a new amiibo (as the ones written with an app on a blank tag): this 8-byte ID (amiiboapi's hex,
// head then tail), a random UID and salt, no owner and no game data. Decrypted
Tag blank(uint64_t id);

// fields of a decrypted tag
uint64_t id(const Tag &t);                   // the 8 bytes at 0x54, big-endian
std::array<uint8_t, 7> uid(const Tag &t);    // the serial number
std::u16string nickname(const Tag &t);       // the owner's name for it, empty if not registered

// a path as UTF-8 text (C++20's u8string is a std::u8string)
inline std::string utf8(const std::filesystem::path &p) {
    const auto s = p.u8string();
    return {s.begin(), s.end()};
}

// where the user's amiibo are: <data>/amiibo (HOME_DATA_DIR, or dist/userdata/home-menu)
std::filesystem::path folder();

} // namespace amiibo
