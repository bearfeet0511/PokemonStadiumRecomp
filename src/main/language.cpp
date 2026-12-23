// language.cpp - see language.h.
//
// Stadium keeps all its text in one archive, "textdata" (pret's name; US ROM
// 0x783760). Layout: 8 zero bytes, u32 total size, u32 section count, then one
// 16-byte entry per section (u32 offset from the archive start, u32 size, two
// words the game uses at run time). The game loads the header once
// (2E110.c func_8002D510) and each section on demand from archive + offset.
//
// The European versions are different builds of the code, but their textdata
// has the same layout and the same sections in the same order, plus one
// European-only section at the end that the US code never asks for. So we
// leave the US code alone and:
//   - put the other language's whole archive in the runtime's ROM extension
//     (served to PI reads at ROM offset 0x02000000 and up), and
//   - rewrite the US header in place so each of the 46 US sections points
//     there (offset = 0x02000000 - 0x783760 + its offset in that archive).
// Nothing from any ROM is stored in this project; it's read at start-up.

#include "language.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#ifdef __ANDROID__
#include <miniz.h>
#endif

#include "app_paths.h"
#include "librecomp/game.hpp"

namespace pkmnstadium::language {
namespace {

constexpr uint32_t kUsTextdata = 0x783760;
constexpr uint32_t kUsSections = 46;
constexpr uint32_t kHeaderSize = 0x10 + kUsSections * 0x10;

std::mutex g_mutex;
std::vector<uint8_t> g_archive; // the archive the game reads (empty = US, from the ROM)

uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

void put_be32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
}

std::string cfg_value(const std::string& key) {
    std::ifstream cfg(exe_dir() / "launcher.cfg");
    std::string line;
    while (std::getline(cfg, line)) {
        if (line.rfind(key + "=", 0) == 0) {
            std::string v = line.substr(key.size() + 1);
            while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
            return v;
        }
    }
    return "";
}

// Reads an N64 ROM in any of the three byte orders and returns it big-endian (.z64).
std::vector<uint8_t> read_z64(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> rom((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (rom.size() < 0x1000) return {};
    if (rom[0] == 0x37 && rom[1] == 0x80) { // .v64: 16-bit swapped
        for (size_t i = 0; i + 1 < rom.size(); i += 2) std::swap(rom[i], rom[i + 1]);
    } else if (rom[0] == 0x40 && rom[1] == 0x12) { // .n64: 32-bit little-endian
        for (size_t i = 0; i + 3 < rom.size(); i += 4) {
            std::swap(rom[i], rom[i + 3]);
            std::swap(rom[i + 1], rom[i + 2]);
        }
    }
    if (rom[0] != 0x80 || rom[1] != 0x37) return {};
    return rom;
}

// Checks a textdata archive at `at`: sane header, every section inside it.
bool valid_archive(const std::vector<uint8_t>& rom, size_t at, uint32_t min_sections) {
    if (at + 0x10 > rom.size()) return false;
    const uint8_t* p = rom.data() + at;
    if (be32(p) != 0 || be32(p + 4) != 0) return false;
    const uint32_t size = be32(p + 8), count = be32(p + 12);
    if (count < min_sections || count > 64 || size < 0x10 + count * 0x10 || size > 0x40000) return false;
    if (at + size > rom.size()) return false;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t off = be32(p + 0x10 + k * 0x10), sz = be32(p + 0x14 + k * 0x10);
        if (off < 0x10 + count * 0x10 || off > size || sz > size - off) return false;
    }
    return true;
}

// Finds the text archive in another version of Stadium: a valid archive with
// 46-47 sections whose section 37 is the move-name table (165 strings, the
// first starting right after the table), as in the US one.
size_t find_archive(const std::vector<uint8_t>& rom) {
    constexpr uint32_t kMoveSection = 37, kMoves = 165;
    for (size_t at = 0x100000; at + 0x400 < rom.size(); at += 0x10) {
        if (rom[at + 8] != 0 || rom[at + 12] != 0 || rom[at + 13] != 0 || rom[at + 14] != 0) continue;
        const uint32_t count = rom[at + 15];
        if (count != kUsSections && count != kUsSections + 1) continue;
        if (!valid_archive(rom, at, kUsSections)) continue;
        if (be32(rom.data() + at + 0x14 + kMoveSection * 0x10) < 4 + kMoves * 4) continue;
        const uint8_t* moves = rom.data() + at + be32(rom.data() + at + 0x10 + kMoveSection * 0x10);
        if (be32(moves) != kMoves || be32(moves + 4) != 4 + kMoves * 4) continue;
        return at;
    }
    return 0;
}

#ifdef __ANDROID__
// func_8002BFC4 (2C1C0.c) loads built-in teams from this archive.
// Only change nickname bytes in the runtime cartridge, before the game
// copies a team. Never substitute by nickname in a player's party.
bool install_german_trainer_names(uint8_t* rdram, std::span<const uint8_t> us,
                                  std::span<const uint8_t> de) {
    constexpr size_t base = 0x898000, german = 0x876000, size = 0x31EB0;
    if (us.size() < base + size || de.size() < german + size) return false;
    const auto src = de.subspan(german, size);
    const auto dst = us.subspan(base, size);
    if (mz_crc32(0, dst.data(), size) != 0x393084A6u ||
        mz_crc32(0, src.data(), size) != 0x5A23896Du) return false;

    std::vector<uint8_t> teams(dst.begin(), dst.end());
    for (size_t i = 0; i < 62; ++i) {
        // Two rounds of 31 entries. 0..22 are trainer groups, 29 is
        // the built-in quick battle pair. All others are rental pools.
        if (i % 31 > 22 && i % 31 != 29) continue;
        const size_t group = be32(src.data() + 16 * (i + 1));
        if (group > size - 4) return false;
        const size_t count = be32(src.data() + group);
        if (count > (size - group - 4) / 0x230) return false;
        for (size_t j = 0; j < count; ++j) {
            const size_t team = group + 4 + j * 0x230;
            const size_t slots = src[team + 0x37];
            if (slots > 6 || slots != dst[team + 0x37]) return false;
            for (size_t k = 0; k < slots; ++k) {
                const size_t mon = team + 0x38 + k * 0x54;
                const size_t name = mon + 0x30;
                if (src[mon] != dst[mon] || src[name + 10] != 0) return false;
                std::copy_n(src.data() + name, 11, teams.data() + name);
            }
        }
    }
    if (!recomp::patch_rom(base, teams.data(), size)) return false;
    for (size_t i = 0; i < size; ++i)
        rdram[(0x30000000u + base + i) ^ 3] = teams[i];
    return true;
}

// 373A0.c reads seven BE words at D_15C0000: size and six relative
// offsets. The nested ALSeqFiles also use relative offsets. Relocating
// the complete archive keeps the wave tables, clip lengths and samples
// together, including the 657 MORT streams selected via D_800FC714.
// Both images were checked against the US loader's fixed buffer limits.
bool install_german_audio(uint8_t* rdram, std::span<const uint8_t> us,
                          std::span<const uint8_t> de) {
    constexpr size_t us_base = 0x15C0000, de_base = 0x1596000;
    constexpr size_t us_size = 0xA2C050, de_size = 0xA37C00;
    static_assert(us_size < de_size && us_base + de_size <= recomp::rom_extension_base);
    if (us.size() < us_base + de_size || de.size() < de_base + de_size) return false;

    const auto original = us.subspan(us_base, us_size);
    const auto audio = de.subspan(de_base, de_size);
    // Only the verified US v1.0 and NPOD bank layouts are supported.
    // Refuse to overwrite non-padding at the end of a modified cartridge.
    if (mz_crc32(0, original.data(), original.size()) != 0x826B6BBBu ||
        mz_crc32(0, audio.data(), audio.size()) != 0x47685BE6u ||
        !std::all_of(us.begin() + us_base + us_size, us.begin() + us_base + de_size,
                     [](uint8_t b) { return b == 0xFF; })) return false;

    // PI DMA uses the in-memory ROM. The runtime has already mirrored the
    // cartridge before on_init_callback, so update direct KSEG1 reads too.
    if (!recomp::patch_rom(us_base, audio.data(), audio.size())) return false;
    for (size_t i = 0; i < audio.size(); ++i)
        rdram[(0x30000000u + us_base + i) ^ 3] = audio[i];
    return true;
}
#endif

// US v1.0, pret 29BA0.h: a 0x54-byte party record starts with the
// 1-based Pokédex number. The nickname at +0x30 is ten bytes plus NUL.
struct SpeciesName {
    std::string original;
    uint32_t localized = 0;
};
std::array<SpeciesName, 151> species;
std::atomic<bool> names_ready{false};

void prepare_names(uint8_t* rdram, std::span<const uint8_t> us, std::span<const uint8_t> archive) {
    // Section 36 has the same Pokédex order in all versions. Do this before
    // redirecting the US archive header. The renderer needs a guest pointer,
    // so mirror this section at the extension's KSEG1 cart address, just as
    // librecomp mirrors the original 32 MiB cart. No party/save bytes change.
    constexpr size_t entry = 0x10 + 36 * 0x10;
    constexpr uint32_t cart = 0xB0000000u + recomp::rom_extension_base;
    const auto table = [](std::span<const uint8_t> data) -> std::span<const uint8_t> {
        const uint32_t off = be32(data.data() + entry);
        const uint32_t size = be32(data.data() + entry + 4);
        if (off > data.size() || size > data.size() - off || size < 4 + 151 * 4 ||
            be32(data.data() + off) != 151) return {};
        return data.subspan(off, size);
    };
    const auto original = table(us.subspan(kUsTextdata));
    const auto local = table(archive);
    if (original.empty() || local.empty()) return;
    const uint32_t section = cart + be32(archive.data() + entry);
    const auto name = [](std::span<const uint8_t> data, uint32_t off) -> std::string {
        if (off < 4 + 151 * 4 || off >= data.size()) return {};
        size_t n = 0;
        while (n <= 10 && off + n < data.size() && data[off + n]) {
            // The game also passes names as printf format strings.
            if (data[off + n] < 0x20 || data[off + n] == '%') return {};
            ++n;
        }
        if (n > 10 || off + n == data.size()) return {};
        return std::string(reinterpret_cast<const char*>(data.data() + off), n);
    };
    for (size_t i = 0; i < species.size(); ++i) {
        const auto src = name(original, be32(original.data() + 4 + 4 * i));
        const uint32_t off = be32(local.data() + 4 + 4 * i);
        const auto dst = name(local, off);
        if (src.empty() || dst.empty() || src == dst) continue;
        species[i] = {src, section + off};
    }
    for (size_t i = 0; i < local.size(); ++i)
        rdram[((section - 0x80000000u) + i) ^ 3] = local[i];
}

} // namespace

// Called only for display. A nickname matching another species stays intact.
extern "C" uint32_t stadium_display_name(const uint8_t* rdram, uint32_t addr) {
    if (!names_ready.load() || addr < 0x80000030u || addr > 0x80800000u - 11 || (addr & 3)) return addr;
    const auto byte = [rdram](uint32_t a) { return rdram[(a - 0x80000000u) ^ 3]; };
    const uint8_t dex = byte(addr - 0x30);
    if (!dex || dex > species.size()) return addr;
    const auto& item = species[dex - 1];
    if (!item.localized) return addr;
    for (size_t i = 0; i <= item.original.size(); ++i)
        if (byte(addr + i) != uint8_t(item.original.c_str()[i])) return addr;
    return item.localized;
}

void apply(uint8_t* rdram) {
    const std::string lang = cfg_value("language");
    if (lang.empty() || lang == "en") return;
    const char region = lang == "es" ? 'S' : lang == "fr" ? 'F' : lang == "de" ? 'D' : 0;
    if (region == 0) {
        std::fprintf(stderr, "[language] unknown language '%s'; keeping English\n", lang.c_str());
        return;
    }
    std::filesystem::path path = cfg_value("language_rom");
    if (!path.empty() && path.is_relative()) path = exe_dir() / path;
    if (path.empty() || !std::filesystem::exists(path)) {
        std::fprintf(stderr, "[language] %s chosen but its Stadium ROM isn't set or is missing; keeping English\n", lang.c_str());
        return;
    }
    const std::vector<uint8_t> other = read_z64(path);
    // Game code at 0x3B: "NPO" + region (E = US, S = Spain, F = France, D = Germany).
    if (other.size() < 0x40 || other[0x3B] != 'N' || other[0x3C] != 'P' || other[0x3D] != 'O' || other[0x3E] != uint8_t(region)) {
        std::fprintf(stderr, "[language] %s isn't the %s version of Pokemon Stadium; keeping English\n",
                     path.filename().string().c_str(), lang == "es" ? "Spanish" : lang == "de" ? "German" : "French");
        return;
    }
    const size_t at = find_archive(other);
    const std::span<const uint8_t> us = recomp::get_rom();
    if (at == 0 || us.size() < kUsTextdata + kHeaderSize || be32(us.data() + kUsTextdata + 12) != kUsSections) {
        std::fprintf(stderr, "[language] text not found (other ROM at 0x%zX); keeping English\n", at);
        return;
    }
    std::vector<uint8_t> archive(other.begin() + at, other.begin() + at + be32(other.data() + at + 8));

    prepare_names(rdram, us, archive);

    // The US header, with every section pointing into the other archive.
    std::vector<uint8_t> header(us.begin() + kUsTextdata, us.begin() + kUsTextdata + kHeaderSize);
    put_be32(header.data() + 8, uint32_t(archive.size()));
    for (uint32_t k = 0; k < kUsSections; ++k) {
        uint8_t* e = header.data() + 0x10 + k * 0x10;
        put_be32(e, recomp::rom_extension_base - kUsTextdata + be32(archive.data() + 0x10 + k * 0x10));
        put_be32(e + 4, be32(archive.data() + 0x14 + k * 0x10));
        put_be32(e + 8, 0);
        put_be32(e + 12, 0);
    }
    if (!recomp::patch_rom(kUsTextdata, header.data(), header.size())) {
        std::fprintf(stderr, "[language] couldn't patch the text header; keeping English\n");
        return;
    }
    {
        std::lock_guard lock(g_mutex);
        g_archive = archive;
    }
    recomp::set_rom_extension(std::move(archive));
    names_ready.store(true);
#ifdef __ANDROID__
    if (lang == "de") {
        std::fprintf(stderr, "[language] %s\n", install_german_trainer_names(rdram, us, other)
            ? "German trainer nicknames installed"
            : "trainer archive mismatch; keeping US nicknames");
        const bool installed = install_german_audio(rdram, us, other);
        std::fprintf(stderr, "[language] %s\n", installed
            ? "German audio installed (6 banks, 657 announcer clips)"
            : "audio layout mismatch or patch failed; keeping US audio");
    }
#endif
    std::fprintf(stderr, "[language] %s text from %s (archive at 0x%zX, %u sections)\n",
                 lang.c_str(), path.filename().string().c_str(), at, be32(other.data() + at + 12));
}

std::vector<std::string> text_section(int section) {
    std::vector<uint8_t> archive;
    {
        std::lock_guard lock(g_mutex);
        archive = g_archive;
    }
    if (archive.empty()) {
        const std::span<const uint8_t> rom = recomp::get_rom();
        if (rom.size() < kUsTextdata + 0x10) return {};
        const uint32_t size = be32(rom.data() + kUsTextdata + 8);
        if (rom.size() < kUsTextdata + size) return {};
        archive.assign(rom.begin() + kUsTextdata, rom.begin() + kUsTextdata + size);
    }
    if (section < 0 || uint32_t(section) >= be32(archive.data() + 12)) return {};
    const uint32_t off = be32(archive.data() + 0x10 + section * 0x10);
    const uint32_t size = be32(archive.data() + 0x14 + section * 0x10);
    if (off + size > archive.size() || size < 4) return {};
    const uint8_t* d = archive.data() + off;
    // A string table: u32 count, then u32 offsets from the section start.
    const uint32_t count = be32(d);
    if (count == 0 || 4 + count * 4 > size) return {};
    std::vector<std::string> out;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t s = be32(d + 4 + i * 4);
        if (s >= size) break;
        const uint8_t* end = std::find(d + s, d + size, uint8_t(0));
        out.emplace_back(reinterpret_cast<const char*>(d + s), reinterpret_cast<const char*>(end));
    }
    return out;
}

} // namespace pkmnstadium::language
