#include "runtime/nwii_env.h"
#include <cstdlib>
#include "runtime/virtual_disc.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>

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
            } else {
                std::cout << "[VDisc] Missing file: " << host << std::endl;
            }
        }
    }
}

// Read-ahead for streamed music. The game asks for the next 16 KB of the song every 0.45 s and this runtime answers a disc
// read on the game thread: on a Switch SD card that held the game for 3-6 ms, a late frame about twice a second in every
// level with music. Small reads that follow one another in a file are recognised, and a thread keeps the next 64-128 KB in
// memory. The first piece after a jump back (the song's loop point) is kept too. NWII_READ_AHEAD_OFF=1: off.
namespace {
constexpr uint32_t kSlot = 64 * 1024, kSmall = 64 * 1024;
struct ReadAhead {
    struct Slot { uint64_t off = 0; uint32_t len = 0; std::vector<uint8_t> data; };
    std::mutex m;
    std::condition_variable cv;
    std::thread th;
    bool started = false, quit = false, busy = false;
    Slot slot[2], loop;
    int fill = 0;                       // slot being filled while busy
    uint64_t req_off = 0, req_base = 0; // file position on the disc = req_base
    uint32_t req_len = 0;
    std::string req_path;
    uint64_t next = ~0ull;              // where the current stream goes on (game thread only)
    bool stream = false;

    ~ReadAhead() { stop(); }
    void stop() {
        {
            std::lock_guard<std::mutex> lk(m);
            quit = true;
        }
        cv.notify_all();
        if (th.joinable()) th.join();
    }
    void run() {
        std::string path;
        FILE* f = nullptr;
        std::unique_lock<std::mutex> lk(m);
        for (;;) {
            cv.wait(lk, [&] { return quit || busy; });
            if (quit) break;
            Slot& s = slot[fill];
            const uint64_t off = req_off, base = req_base;
            const uint32_t len = req_len;
            const std::string want = req_path;
            lk.unlock();
            if (want != path) {
                if (f) fclose(f);
                f = fopen(want.c_str(), "rb");
                path = want;
            }
            s.data.resize(kSlot);
            size_t got = 0;
#ifdef _WIN32
            if (f && _fseeki64(f, (long long)(off - base), SEEK_SET) == 0) got = fread(s.data.data(), 1, len, f);
#else
            if (f && fseeko(f, (off_t)(off - base), SEEK_SET) == 0) got = fread(s.data.data(), 1, len, f);
#endif
            lk.lock();
            s.off = off;
            s.len = (uint32_t)got;
            busy = false;
        }
        if (f) fclose(f);
    }
    // m held. Copies the whole range from memory, or nothing.
    bool copy(uint64_t off, uint32_t len, uint8_t* dst) {
        for (int pass = 0; pass < 2; ++pass) {
            uint64_t p = off;
            const uint64_t end = off + len;
            while (p < end) {
                const Slot* hit = nullptr;
                for (const Slot* s : {&slot[0], &slot[1], &loop})
                    if (s->len && p >= s->off && p < s->off + s->len) { hit = s; break; }
                if (!hit) return false;
                const uint32_t n = (uint32_t)std::min<uint64_t>(end, hit->off + hit->len) - (uint32_t)p;
                if (pass) std::memcpy(dst + (p - off), hit->data.data() + (p - hit->off), n);
                p += n;
            }
        }
        return true;
    }
    // m held. Asks for what follows `from` when less than one slot of it is in memory.
    void more(uint64_t from, uint64_t base, uint64_t size, const std::string& path) {
        if (busy || quit) return;
        uint64_t p = from;
        int keep = -1;
        for (int k = 0; k < 2; ++k)
            for (int i = 0; i < 2; ++i)
                if (slot[i].len && p >= slot[i].off && p < slot[i].off + slot[i].len) {
                    if (keep < 0) keep = i;
                    p = slot[i].off + slot[i].len;
                }
        if (p - from >= kSlot || p >= base + size) return;
        fill = keep < 0 ? 0 : 1 - keep;
        slot[fill].len = 0;
        req_off = p;
        req_len = (uint32_t)std::min<uint64_t>(kSlot, base + size - p);
        req_base = base;
        req_path = path;
        busy = true;
        if (!started) { started = true; th = std::thread([this] { run(); }); }
        cv.notify_one();
    }
};
ReadAhead& read_ahead() { static ReadAhead r; return r; }
}  // namespace

void VirtualDisc::stop_read_ahead() { read_ahead().stop(); }

size_t VirtualDisc::read(uint64_t offset, uint32_t len, uint8_t* dst) {
    static const bool on = NWII_ENV("NWII_READ_AHEAD_OFF") == nullptr;
    static const bool log_slow = NWII_ENV("NWII_SPIKE_LOG") != nullptr;
    if (!m_valid)
        return 0;
    const Region* r = nullptr;
    ReadAhead& ra = read_ahead();
    if (on && len >= 0x1000 && len <= kSmall)
        for (const auto& x : m_regions)
            if (offset >= x.offset && offset + len <= x.offset + x.size) { r = &x; break; }
    if (r) {
        std::lock_guard<std::mutex> lk(ra.m);
        if (ra.copy(offset, len, dst)) {
            ra.next = offset + len;
            ra.stream = true;
            ra.more(ra.next, r->offset, r->size, r->host_path);
            return len;
        }
    }
    const auto t0 = std::chrono::steady_clock::now();
    const size_t got = read_now(offset, len, dst);
    if (log_slow) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (ms > 1.0) std::printf("[SPIKE] disc read 0x%llx len 0x%x: %.1f ms\n", (unsigned long long)offset, len, ms);
    }
    if (r && got == len) {
        const bool follows = offset == ra.next;
        const bool jump = ra.stream && !follows && ra.next > offset && ra.next - offset <= r->size && ra.next > r->offset &&
                          ra.next <= r->offset + r->size;  // back inside the song that was playing: its loop point
        ra.next = offset + len;
        ra.stream = follows || jump;
        if (ra.stream) {
            std::lock_guard<std::mutex> lk(ra.m);
            if (jump) {
                ra.loop.data.assign(dst, dst + len);
                ra.loop.off = offset;
                ra.loop.len = len;
            }
            ra.more(ra.next, r->offset, r->size, r->host_path);
        }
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
