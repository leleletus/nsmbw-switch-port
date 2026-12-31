#include "runtime/nwii_env.h"
#include <cstdlib>
#include "runtime/virtual_disc.h"
#include "button_icons.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;

namespace nwii::runtime {

VirtualDisc& VirtualDisc::get() {
    static VirtualDisc instance;
    return instance;
}

static std::vector<uint8_t> read_file(const fs::path& p) {
    std::vector<uint8_t> data;
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f.is_open())
        return data;
    data.resize((size_t)f.tellg());
    f.seekg(0);
    f.read(reinterpret_cast<char*>(data.data()), data.size());
    return data;
}

static uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

void VirtualDisc::add_region(uint64_t offset, uint64_t size,
                             const std::string& path) {
    if (size == 0)
        return;
    m_regions.push_back({offset, size, path});
}

// The game shows the buttons of the Wii Remote (2, 1, A, B): in its texts, with a font of pictures, and a loose 2 in two screens.
// On the console they are changed, as the file is read, for the buttons that do the same there. The files themselves are not
// touched, and one that is not exactly the expected one is served as it is. NWII_WII_BUTTONS=1 keeps the original pictures.
constexpr uint32_t kFontPixels = 96, kFontSheet = 256, kFontCell = 33, kLooseSide = 40;

// what Region::buttons says about this file
[[maybe_unused]] static int find_buttons(const fs::path& p, uint32_t len) {
    static const struct { const char* name; uint32_t len, pixels; } arcs[] = {
        {"controllerInformation.arc", 182112, 178912}, {"letterWindow.arc", 35648, 23520}};
    const std::string name = p.filename().string();
    const bool font = name == "mj2d00_PictureFont_32_RGBA8.brfnt" && len == 262568;
    uint32_t pixels = 0;
    for (const auto& a : arcs)
        if (name == a.name && len == a.len) pixels = a.pixels;
    if ((!font && !pixels) || NWII_ENV("NWII_WII_BUTTONS"))
        return 0;
    std::ifstream f(p, std::ios::binary);
    uint8_t h[kFontPixels] = {};
    if (font) {
        // cells of 32x32, sheets of 128 KB in RGB5A3, 7 cells a row, 256x256, pixels at 96
        static const uint8_t want[] = {0, 2, 0, 0, 0, 2, 0, 5, 0, 7, 0, 7, 1, 0, 1, 0, 0, 0, 0, kFontPixels};
        return f.read(reinterpret_cast<char*>(h), sizeof(h)) && std::memcmp(h, "RFNT", 4) == 0 && std::memcmp(h + 48, "TGLP", 4) == 0 &&
               h[56] == 32 && h[57] == 32 && std::memcmp(h + 60, want, sizeof(want)) == 0;
    }
    // TPL with one picture of 40x40 in RGB5A3, pixels at 64
    static const uint8_t want[] = {0, 0x20, 0xAF, 0x30, 0, 0, 0, 1, 0, 0, 0, 12, 0, 0, 0, 20, 0, 0, 0, 0,
                                   0, kLooseSide, 0, kLooseSide, 0, 0, 0, 5, 0, 0, 0, 64};
    f.seekg(pixels - 64);
    return f.read(reinterpret_cast<char*>(h), 64) && std::memcmp(h, want, sizeof(want)) == 0 ? (int)pixels : 0;
}

// dst holds the bytes [from, from + len) of the file
static void draw_buttons(int buttons, uint64_t from, uint64_t len, uint8_t* dst) {
    // one pixel of a picture in RGB5A3: blocks of 4x4
    const auto put = [&](uint32_t pixels, uint32_t width, uint32_t x, uint32_t y, uint16_t v) {
        const uint64_t at = pixels + ((y / 4 * (width / 4) + x / 4) * 16 + y % 4 * 4 + x % 4) * 2;
        if (at >= from && at < from + len) dst[at - from] = (uint8_t)(v >> 8);
        if (at + 1 >= from && at + 1 < from + len) dst[at + 1 - from] = (uint8_t)v;
    };
    if (buttons == 1) {
        for (const ButtonIcon& icon : kButtonIcons)
            for (uint32_t i = 0; i < 32 * 32; ++i)
                put(kFontPixels, kFontSheet, icon.glyph % 7 * kFontCell + 1 + i % 32, icon.glyph / 7 * kFontCell + 1 + i / 32, icon.px[i]);
    } else {
        for (uint32_t i = 0; i < kLooseSide * kLooseSide; ++i)
            put((uint32_t)buttons, kLooseSide, i % kLooseSide, i / kLooseSide, kButtonLoose[i]);
    }
}

bool VirtualDisc::init(const std::string& game_dir) {
    if (m_init_done)
        return m_valid;
    m_init_done = true;
    m_dir = game_dir;

    fs::path root(game_dir);
    fs::path sys = root / "sys";
    if (!fs::exists(sys / "fst.bin") || !fs::exists(sys / "boot.bin")) {
        
        if (fs::exists(root / "fst.bin") && fs::exists(root / "boot.bin")) {
            sys = root;
        } else {
            return false;
        }
    }

    m_boot_data = read_file(sys / "boot.bin");
    m_fst_data = read_file(sys / "fst.bin");
    if (m_boot_data.size() < 0x440 || m_fst_data.empty()) {
        std::cout << "[VDisc] boot.bin/fst.bin too small, ignoring" << std::endl;
        return false;
    }

    m_is_wii = be32(&m_boot_data[0x18]) == 0x5D1C9EA3;
    int shift = m_is_wii ? 2 : 0;

    uint64_t dol_off = (uint64_t)be32(&m_boot_data[0x420]) << shift;
    uint64_t fst_off = (uint64_t)be32(&m_boot_data[0x424]) << shift;
    uint64_t fst_size = (uint64_t)be32(&m_boot_data[0x428]) << shift;

    add_region(0, 0x440, (sys / "boot.bin").string());
    if (fs::exists(sys / "bi2.bin"))
        add_region(0x440, fs::file_size(sys / "bi2.bin"),
                   (sys / "bi2.bin").string());
    if (fs::exists(sys / "apploader.img"))
        add_region(0x2440, fs::file_size(sys / "apploader.img"),
                   (sys / "apploader.img").string());
    if (dol_off && fs::exists(sys / "main.dol"))
        add_region(dol_off, fs::file_size(sys / "main.dol"),
                   (sys / "main.dol").string());
    if (fst_off)
        add_region(fst_off, fst_size ? fst_size : m_fst_data.size(),
                   (sys / "fst.bin").string());

    parse_fst();

    std::sort(m_regions.begin(), m_regions.end(),
              [](const Region& a, const Region& b) { return a.offset < b.offset; });

    m_valid = true;
    std::cout << "[VDisc] Extracted disc: " << (m_is_wii ? "Wii" : "GC")
              << ", " << m_regions.size() << " regions, FST "
              << m_fst_data.size() << " bytes" << std::endl;
    return true;
}

void VirtualDisc::parse_fst() {
    const uint8_t* fst = m_fst_data.data();
    size_t fst_len = m_fst_data.size();
    if (fst_len < 12)
        return;

    uint32_t num_entries = be32(fst + 8);
    if ((uint64_t)num_entries * 12 > fst_len)
        return;
    const char* strings = reinterpret_cast<const char*>(fst + num_entries * 12);
    size_t strings_len = fst_len - num_entries * 12;
    int shift = m_is_wii ? 2 : 0;

    fs::path files_root = fs::path(m_dir) / "files";

    std::vector<std::pair<uint32_t, fs::path>> dirs;
    dirs.push_back({num_entries, files_root});

    for (uint32_t i = 1; i < num_entries; ++i) {
        while (dirs.size() > 1 && i >= dirs.back().first)
            dirs.pop_back();

        const uint8_t* e = fst + i * 12;
        bool is_dir = e[0] != 0;
        uint32_t name_off = ((uint32_t)e[1] << 16) | ((uint32_t)e[2] << 8) | e[3];
        uint32_t off_raw = be32(e + 4);
        uint32_t len = be32(e + 8);

        std::string name;
        if (name_off < strings_len)  // the table may not end in a zero
            name = std::string(strings + name_off, strnlen(strings + name_off, strings_len - name_off));
        // a disc's names are plain ones: never leave the game's folder
        if (name == ".." || name == "." || name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
            std::cout << "[VDisc] Bad file name in the FST: skipped" << std::endl;
            name = "_";
        }

        if (is_dir) {
            dirs.push_back({len, dirs.back().second / name});
        } else {
            uint64_t off = (uint64_t)off_raw << shift;
            fs::path host = dirs.back().second / name;
            if (fs::exists(host)) {
                add_region(off, len, host.string());
#ifdef __SWITCH__
                if (len) m_regions.back().buttons = find_buttons(host, len);
#endif
            } else {
                std::cout << "[VDisc] Missing file: " << host << std::endl;
            }
        }
    }
}

size_t VirtualDisc::read(uint64_t offset, uint32_t len, uint8_t* dst) {
    static const bool log_slow = NWII_ENV("NWII_SPIKE_LOG") != nullptr;
    std::lock_guard<std::mutex> io(m_io);
    const auto t0 = std::chrono::steady_clock::now();
    const size_t got = read_now(offset, len, dst);
    if (log_slow) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (ms > 1.0) std::printf("[SPIKE] disc read 0x%llx len 0x%x: %.1f ms\n", (unsigned long long)offset, len, ms);
    }
    return got;
}

size_t VirtualDisc::read_now(uint64_t offset, uint32_t len, uint8_t* dst) {
    if (!m_valid)
        return 0;
    std::memset(dst, 0, len);

    uint64_t end = offset + len;
    uint64_t covered = 0;
    for (const auto& r : m_regions) {
        if (r.offset >= end || r.offset + r.size <= offset)
            continue;
        uint64_t lo = std::max(offset, r.offset);
        uint64_t hi = std::min(end, r.offset + r.size);

        FILE* f = nullptr;
        if (m_cached_path == r.host_path && m_cached_file != nullptr) {
            f = m_cached_file;
        } else {
            if (m_cached_file) {
                fclose(m_cached_file);
                m_cached_file = nullptr;
            }
            f = fopen(r.host_path.c_str(), "rb");
            if (f) {
                m_cached_path = r.host_path;
                m_cached_file = f;
                // NWII_DVDLOG=1: name each disc file as reads move onto it.
                static const bool log_files = NWII_ENV("NWII_DVDLOG") != nullptr;
                if (log_files)
                    std::cout << "[DVD] file " << r.host_path << "\n";
            }
        }

        if (!f) {
            std::cout << "[VDisc] ERROR: Cannot open file " << r.host_path << "\n";
            continue;
        }
        
#ifdef _WIN32
        _fseeki64(f, (long long)(lo - r.offset), SEEK_SET);
#else
        fseeko(f, (off_t)(lo - r.offset), SEEK_SET);
#endif
        size_t bytes_read = fread(dst + (lo - offset), 1, hi - lo, f);
        if (bytes_read < (hi - lo)) {
            static int trunc_budget = 20;
            if (trunc_budget > 0) {
                trunc_budget--;
                std::cout << "[VDisc] TRUNCATED FILE: " << r.host_path 
                          << " expected " << (hi - lo) << " but got " << bytes_read << "\n";
            }
        }
        if (r.buttons)
            draw_buttons(r.buttons, lo - r.offset, bytes_read, dst + (lo - offset));
        covered += bytes_read;
    }

    if (covered < len) {
        static int miss_budget = 40;
        if (miss_budget > 0) {
            miss_budget--;
            std::cout << "[VDisc] MISS: read off=0x" << std::hex << offset
                      << " len=0x" << len << " covered=0x" << covered
                      << std::dec << " (no file region)\n";
        }
    }
    return covered;
}

} 
