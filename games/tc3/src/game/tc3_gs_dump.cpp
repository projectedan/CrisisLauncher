// Opt-in diagnostic: writes everything the runtime sends to the GS as a PCSX2 GS dump (.gs), so PCSX2's renderers
// can judge the stream. Format read from PCSX2 v2.8.2 (GS/GSDump.cpp, GS/GSLzma.cpp, GS/GSState.cpp); no PCSX2 code.
//   TC3_GS_DUMP=<file.gs>      record from boot (the GS state block is an empty, reset GS)
//   TC3_GS_DUMP_VSYNCS=<n>     stop and close after n guest VSyncs (default: until exit)
//   TC3_GS_DUMP_SKIP=<n>       leave out the first n guest VSyncs (the dump then starts from an empty GS: good for
//                              reading registers and draws, not for replaying pictures)
// Every transfer is written as PATH3: the runtime's GS parses each packet from a fresh GIF tag, whatever its path.
#include "runtime/ps2_memory.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

bool tc3GsPcsx2RequestVramSnapshot();                       // tc3_gs_pcsx2.cpp

namespace {
std::mutex g_mutex;
std::FILE* g_file = nullptr;
std::atomic<int> g_state{0}; // 0 unknown, 1 recording, 2 off/finished
uint64_t g_vsyncs = 0, g_limit = 0, g_transfers = 0, g_bytes = 0, g_skip = 0;
// [tc2-recomp] 2026-11-24: an F9 dump (tc3GsDumpStart) opens on its first packet, inside the GS front end's lock, and
// asks the renderer to save GS memory at that same point of its stream; the renderer's thread then writes it into the
// state block (tc3GsDumpPatchVram). So a dump begun mid-game replays with the textures loaded before it (it began
// from an empty GS, and a replay drew almost nothing: the user's stage 1 arch, 2026-11-24).
std::atomic<bool> g_startPending{false};
std::string g_openPath;                                      // the file being written (for a late patch)
long g_vramAt = 0;                                           // where the state block's 4 MiB of GS memory sits

void put(const void* data, size_t size) { std::fwrite(data, 1, size, g_file); }
void putU32(uint32_t v) { put(&v, 4); }

void fillRegs(uint8_t* out, const GSRegisters* r) {
    std::memset(out, 0, 8192);
    if (!r) return;
    const auto at = [&](size_t offset, uint64_t v) { std::memcpy(out + offset, &v, 8); };
    at(0x00, r->pmode); at(0x10, r->smode1); at(0x20, r->smode2); at(0x30, r->srfsh);
    at(0x40, r->synch1); at(0x50, r->synch2); at(0x60, r->syncv);
    at(0x70, r->dispfb1); at(0x80, r->display1); at(0x90, r->dispfb2); at(0xA0, r->display2);
    at(0xB0, r->extbuf); at(0xC0, r->extdata); at(0xD0, r->extwrite); at(0xE0, r->bgcolor);
    at(0x1000, r->csr.load(std::memory_order_relaxed)); at(0x1010, r->imr);
    at(0x1040, r->busdir); at(0x1080, r->siglblid);
}

std::string g_startPath;                                     // set by tc3GsDumpStart: record to this file instead

// Caller holds g_mutex.
bool open() {
    const char* path = g_startPath.empty() ? std::getenv("TC3_GS_DUMP") : g_startPath.c_str();
    if (!path || !*path) { g_state = 2; return false; }
    g_file = std::fopen(path, "wb");
    if (!g_file) { std::fprintf(stderr, "[gs-dump] cannot open %s\n", path); g_state = 2; return false; }
    std::setvbuf(g_file, nullptr, _IOFBF, 4u << 20);
    if (g_startPath.empty()) {
        if (const char* n = std::getenv("TC3_GS_DUMP_VSYNCS")) g_limit = std::strtoull(n, nullptr, 10);
        if (const char* n = std::getenv("TC3_GS_DUMP_SKIP")) g_skip = std::strtoull(n, nullptr, 10);
    }

    // GS state, version 8 layout: version, 15 env registers, 2 contexts x 12 registers, 5 vertex registers,
    // 1 unused register, transfer x/y, 4 MiB of VRAM, 4 paths x (16-byte tag + u32), q.
    static const char serial[] = "SLUS-20645";
    const uint32_t serialSize = sizeof(serial) - 1;
    const uint32_t stateSize = 4 + 15 * 8 + 2 * 12 * 8 + 5 * 8 + 8 + 8 + (4u << 20) + 4 * 20 + 4;
    std::vector<uint8_t> state(stateSize, 0);
    const uint32_t version = 8, one = 1; const float q = 1.0f;
    std::memcpy(state.data(), &version, 4);
    std::memcpy(state.data() + 12, &one, 4);        // PRMODECONT.AC = 1 (reset value)
    std::memcpy(state.data() + 320, &q, 4);         // RGBAQ.Q
    std::memcpy(state.data() + stateSize - 4, &q, 4);

    putU32(0xFFFFFFFFu);                            // marks the current header layout
    putU32(36 + serialSize);                        // header block size
    const uint32_t header[9] = {version, stateSize, 36, serialSize, 0 /*crc*/, 0, 0, 36 + serialSize, 0};
    put(header, sizeof(header));
    put(serial, serialSize);
    g_vramAt = static_cast<long>(4 + 4 + sizeof(header) + serialSize) + (4 + 15 * 8 + 2 * 12 * 8 + 5 * 8 + 8 + 8);
    g_openPath = path;
    put(state.data(), state.size());
    uint8_t regs[8192]; fillRegs(regs, nullptr); put(regs, sizeof(regs));
    g_state = 1;
    std::fprintf(stderr, "[gs-dump] recording to %s (limit %llu vsyncs)\n", path, (unsigned long long)g_limit);
    return true;
}

bool ready() {
    if (g_state.load(std::memory_order_relaxed) == 2) return false;
    return g_file || open();
}
}

bool tc3GsDumpActive() {
    if (g_startPending.load(std::memory_order_relaxed)) return true;   // opens on the next packet (tc3GsDumpTransfer)
    const int s = g_state.load(std::memory_order_relaxed);
    if (s) return s == 1;
    std::lock_guard<std::mutex> lock(g_mutex);
    return ready();
}

void tc3GsDumpTransfer(const uint8_t* data, uint32_t sizeBytes) {
    sizeBytes &= ~15u;
    if (!data || !sizeBytes) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_startPending.exchange(false)) {
        // An F9 start: open here, on a packet boundary, and have the renderer save GS memory just before this packet.
        if (ready() && !tc3GsPcsx2RequestVramSnapshot())
            std::fprintf(stderr, "[gs-dump] no renderer to take GS memory from: the dump starts from an empty GS\n");
    }
    if (!ready() || g_skip) return;
    const uint8_t head[2] = {0 /*Transfer*/, 2 /*Path3*/};
    put(head, 2); putU32(sizeBytes); put(data, sizeBytes);
    ++g_transfers; g_bytes += sizeBytes;
}

void tc3GsDumpVSync(const GSRegisters& regs, uint64_t tick) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_startPending.load(std::memory_order_relaxed)) return;   // an F9 dump begins with its first packet
    if (!ready()) return;
    if (g_skip) { --g_skip; return; }
    uint8_t block[1 + 8192]; block[0] = 3; /*Registers*/ fillRegs(block + 1, &regs); put(block, sizeof(block));
    const uint8_t vsync[2] = {1 /*VSync*/, static_cast<uint8_t>(tick & 1u)};
    put(vsync, 2);
    ++g_vsyncs;
    if (g_limit && g_vsyncs >= g_limit) {
        std::fclose(g_file); g_file = nullptr; g_state = 2;
        std::fprintf(stderr, "[gs-dump] finished: vsyncs=%llu transfers=%llu bytes=%llu\n",
                     (unsigned long long)g_vsyncs, (unsigned long long)g_transfers, (unsigned long long)g_bytes);
        std::fflush(stderr); // stderr is block-buffered in this port; the recording script waits for this line
    }
}

// Starts a recording now, from a key press (F9 in tc3_quick_menu.cpp): `vsyncs` fields into `path`. It opens on the
// next packet the GS gets; with the PCSX2 renderer the state block then holds GS memory as it was at that packet.
void tc3GsDumpStart(const char* path, uint64_t vsyncs) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file || g_startPending) return;                        // already recording
    g_startPath = path; g_limit = vsyncs; g_skip = 0; g_vsyncs = g_transfers = g_bytes = 0;
    g_state = 0;
    g_startPending = true;
}

// The renderer's thread, when it reaches the start of an F9 dump: GS memory into the state block. The dump may still be
// recording (written in place) or already closed (opened again for the patch).
void tc3GsDumpPatchVram(const uint8_t* vram, size_t size) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!vram || size != (4u << 20) || g_openPath.empty() || g_vramAt <= 0) return;
    std::FILE* f = g_file;
    const bool reopened = f == nullptr;
    if (reopened && !(f = std::fopen(g_openPath.c_str(), "r+b"))) {
        std::fprintf(stderr, "[gs-dump] cannot reopen %s for its GS memory\n", g_openPath.c_str());
        return;
    }
    std::fflush(f);
    const long end = std::ftell(f);
    std::fseek(f, g_vramAt, SEEK_SET);
    std::fwrite(vram, 1, size, f);
    if (reopened) std::fclose(f);
    else std::fseek(f, end, SEEK_SET);
    std::fprintf(stderr, "[gs-dump] GS memory at the dump's start saved into %s\n", g_openPath.c_str());
}
