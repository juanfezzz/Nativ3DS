#pragma once
// The console's own friend card, as the Friend List leaves it with frd:a (UpdatePreference 0x040B,
// UpdateFavoriteGame 0x040D, UpdateComment 0x040F, UpdatePlayingGame 0x040A, UpdateNcPrincipalId
// 0x040E, and SaveData 0x0405 to keep it): in <data>/friends/my_card.bin, so that it is there the
// next time (the Friend List shows its introduction again while the card is new). frd's getters
// read it, and the online client (friends.cpp) sends it to the server when it logs in.
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace my_card {

// GameKey: title id and version
struct GameKey {
    uint64_t title;
    uint32_t version, padding;
};

struct Card {
    uint32_t magic = MAGIC;
    uint8_t is_public = 1, show_game = 1, show_history = 1;
    uint8_t saved = 0; // SaveData has been called: the card has been made
    GameKey favorite{}, playing{};
    char16_t comment[17] = {}; // 16 units and a zero
    uint16_t padding = 0;
    uint32_t nc_principal_id = 0;

    static constexpr uint32_t MAGIC = 0x3144524Bu; // "KRD1"
};

inline std::filesystem::path file(const std::filesystem::path &data) { return data / "friends" / "my_card.bin"; }

inline Card load(const std::filesystem::path &data) {
    Card c;
    std::ifstream f(file(data), std::ios::binary);
    Card read;
    if (f.read(reinterpret_cast<char *>(&read), sizeof read) && read.magic == Card::MAGIC) c = read;
    c.comment[16] = 0;
    return c;
}

inline bool save(const std::filesystem::path &data, const Card &c) {
    std::error_code ec;
    std::filesystem::create_directories(file(data).parent_path(), ec);
    const auto temporary = file(data).string() + ".tmp";
    {
        std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
        if (!f.write(reinterpret_cast<const char *>(&c), sizeof c)) return false;
    }
    std::filesystem::rename(temporary, file(data), ec);
    return !ec;
}

} // namespace my_card
