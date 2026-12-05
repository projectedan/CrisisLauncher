// Reading .max and .psu saves (save.h). The .max reader is E:\Download\Porting\tools\max_to_card.py in C++ (the
// script that made the ports' test saves, 2026-11-25); the format as in mymc's ps2save.py: a 92-byte header
// (magic "Ps2PowerSave", crc32, the save folder's name [32], icon.sys's title [32], two lengths, the file count),
// then LZARI-compressed data (Haruhiko Okumura's LZARI, 1989: N 4096, F 60, threshold 2, a 15-bit arithmetic
// coder). Unpacked: for each file a u32 size and a 32-byte name, the data, then padding so that the next entry
// starts at 8 mod 16.
#include "save.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace {
constexpr size_t kLargest = 64u * 1024 * 1024;       // no save is near this: a bound for a damaged or made-up file

uint32_t u32(const unsigned char* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
std::string nameAt(const unsigned char* p, size_t most) {
    size_t n = 0; while (n < most && p[n]) ++n;
    return std::string(reinterpret_cast<const char*>(p), n);
}
bool safeName(const std::string& s) {
    if (s.empty() || s == "." || s == "..") return false;
    for (const unsigned char c : s) if (c < 32 || c > 126 || std::strchr("\\/:*?\"<>|", c)) return false;
    return true;
}

// ---- LZARI ---------------------------------------------------------------------------------------------------------
constexpr int N = 4096, F = 60, THRESHOLD = 2, N_CHAR = 256 - THRESHOLD + F, M = 15;
constexpr uint64_t Q1 = 1ull << M, Q2 = 2 * Q1, Q3 = 3 * Q1, Q4 = 4 * Q1, MAX_CUM = Q1 - 1;

struct Lzari {
    const unsigned char* data; size_t size; size_t bit = 0;
    int charToSym[N_CHAR] = {}, symToChar[N_CHAR + 1] = {};
    uint64_t symFreq[N_CHAR + 1] = {}, symCum[N_CHAR + 1] = {}, positionCum[N + 1] = {};
    uint64_t low = 0, high = Q4, value = 0;

    int getBit() {
        const size_t byte = bit >> 3, at = bit & 7; ++bit;
        return byte < size ? (data[byte] >> (7 - at)) & 1 : 0;
    }
    void start() {
        for (int sym = N_CHAR; sym >= 1; --sym) {
            const int ch = sym - 1;
            charToSym[ch] = sym; symToChar[sym] = ch; symFreq[sym] = 1;
            symCum[sym - 1] = symCum[sym] + symFreq[sym];
        }
        symFreq[0] = 0;
        for (int i = N; i >= 1; --i) positionCum[i - 1] = positionCum[i] + 10000 / (i + 200);
        for (int i = 0; i < M + 2; ++i) value = 2 * value + getBit();
    }
    void updateModel(int sym) {
        if (symCum[0] >= MAX_CUM) {
            uint64_t c = 0;
            for (int i = N_CHAR; i > 0; --i) { symCum[i] = c; symFreq[i] = (symFreq[i] + 1) >> 1; c += symFreq[i]; }
            symCum[0] = c;
        }
        int i = sym;
        while (symFreq[i] == symFreq[i - 1]) --i;
        if (i < sym) {
            const int chI = symToChar[i], chSym = symToChar[sym];
            symToChar[i] = chSym; symToChar[sym] = chI;
            charToSym[chI] = sym; charToSym[chSym] = i;
        }
        ++symFreq[i];
        while (i > 0) { --i; ++symCum[i]; }
    }
    // false: the numbers have left the coder's range (not LZARI data)
    bool normalize() {
        for (int turns = 0; turns < 64; ++turns) {
            if (low >= Q2) { if (value < Q2) return false; value -= Q2; low -= Q2; high -= Q2; }
            else if (low >= Q1 && high <= Q3) { if (value < Q1) return false; value -= Q1; low -= Q1; high -= Q1; }
            else if (high > Q2) return true;
            low += low; high += high; value = 2 * value + getBit();
        }
        return false;
    }
    bool decodeChar(int& ch) {
        if (high <= low || value < low) return false;
        const uint64_t range = high - low;
        const uint64_t x = ((value - low + 1) * symCum[0] - 1) / range;
        int i = 1, j = N_CHAR;
        while (i < j) { const int k = (i + j) / 2; if (symCum[k] > x) i = k + 1; else j = k; }
        const int sym = i;
        high = low + (range * symCum[sym - 1]) / symCum[0];
        low = low + (range * symCum[sym]) / symCum[0];
        if (!normalize()) return false;
        ch = symToChar[sym];
        updateModel(sym);
        return true;
    }
    bool decodePosition(int& position) {
        if (high <= low || value < low) return false;
        const uint64_t range = high - low;
        const uint64_t x = ((value - low + 1) * positionCum[0] - 1) / range;
        int i = 1, j = N;
        while (i < j) { const int k = (i + j) / 2; if (positionCum[k] > x) i = k + 1; else j = k; }
        position = i - 1;
        high = low + (range * positionCum[position]) / positionCum[0];
        low = low + (range * positionCum[position + 1]) / positionCum[0];
        return normalize();
    }
};

bool lzariDecode(const unsigned char* data, size_t size, size_t outLength, std::vector<unsigned char>& out) {
    Lzari z{data, size};
    z.start();
    std::vector<unsigned char> text(N, ' ');
    int r = N - F;
    out.clear(); out.reserve(outLength);
    while (out.size() < outLength) {
        int c = 0;
        if (!z.decodeChar(c)) return false;
        if (c < 256) {
            out.push_back(static_cast<unsigned char>(c));
            text[r] = static_cast<unsigned char>(c); r = (r + 1) & (N - 1);
        } else {
            int position = 0;
            if (!z.decodePosition(position)) return false;
            const int from = (r - position - 1) & (N - 1), count = c - 255 + THRESHOLD;
            for (int k = 0; k < count; ++k) {
                const unsigned char c2 = text[(from + k) & (N - 1)];
                out.push_back(c2);
                text[r] = c2; r = (r + 1) & (N - 1);
            }
        }
    }
    out.resize(outLength);
    return true;
}

bool readMax(const std::vector<unsigned char>& raw, Save& save, std::string& why) {
    if (raw.size() < 92) { why = "THAT FILE IS TOO SHORT TO BE A SAVE"; return false; }
    save.folder = nameAt(raw.data() + 16, 32);
    const uint32_t count = u32(raw.data() + 84), length = u32(raw.data() + 88);
    if (count == 0 || count > 256 || length == 0 || length > kLargest) { why = "THAT SAVE FILE IS DAMAGED"; return false; }
    std::vector<unsigned char> body;
    if (!lzariDecode(raw.data() + 92, raw.size() - 92, length, body)) { why = "THAT SAVE FILE IS DAMAGED"; return false; }
    size_t at = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (at + 36 > body.size()) { why = "THAT SAVE FILE IS DAMAGED"; return false; }
        const uint32_t size = u32(body.data() + at);
        SaveFile file; file.name = nameAt(body.data() + at + 4, 32);
        at += 36;
        if (size > body.size() - at) { why = "THAT SAVE FILE IS DAMAGED"; return false; }
        file.data.assign(body.begin() + at, body.begin() + at + size);
        save.files.push_back(std::move(file));
        at += size;
        at = (at + 8 + 15) / 16 * 16 - 8;
    }
    // the entries must end where the header says (the last one's padding included), or the format is not this one
    if (at != length) { why = "THAT SAVE FILE IS DAMAGED"; return false; }
    return true;
}

// .psu: 512-byte memory card directory entries. The first is the save's folder (its length: the entries in it, "."
// and ".." included), then one for each of those; a file's data follows its entry, filled up to a multiple of 1024.
// Entry: u16 mode (0x20 set: a folder, 0x10 set: a file), u32 length at 4, the name at 0x40.
bool readPsu(const std::vector<unsigned char>& raw, Save& save, std::string& why) {
    constexpr size_t kEntry = 512;
    const auto damaged = [&] { why = "THAT SAVE FILE IS DAMAGED"; return false; };
    if (raw.size() < kEntry * 3) return damaged();
    const auto mode = [&](size_t at) { return static_cast<unsigned>(raw[at] | raw[at + 1] << 8); };
    if (!(mode(0) & 0x20)) return damaged();
    save.folder = nameAt(raw.data() + 0x40, 32);
    const uint32_t entries = u32(raw.data() + 4);
    if (entries < 2 || entries > 258) return damaged();
    size_t at = kEntry;
    for (uint32_t i = 0; i < entries; ++i) {
        if (at + kEntry > raw.size()) return damaged();
        const unsigned m = mode(at); const uint32_t size = u32(raw.data() + at + 4);
        const std::string name = nameAt(raw.data() + at + 0x40, 32);
        at += kEntry;
        if (m & 0x20) { if (name != "." && name != "..") return damaged(); continue; }   // a folder inside a save: not this format
        if (!(m & 0x10) || size > raw.size() - at) return damaged();
        SaveFile file; file.name = name;
        file.data.assign(raw.begin() + at, raw.begin() + at + size);
        save.files.push_back(std::move(file));
        at += (static_cast<size_t>(size) + 1023) / 1024 * 1024;
    }
    return true;
}

std::string ending(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    std::string e = dot == std::string::npos ? std::string() : path.substr(dot);
    for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e;
}
}  // namespace

bool saveLooksLikeOne(const std::string& path) {
    const std::string e = ending(path);
    if (e == ".max" || e == ".psu") return true;
    char magic[12] = {};
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    return in.read(magic, 12) && !std::memcmp(magic, "Ps2PowerSave", 12);
}

bool saveRead(const std::string& path, Save& save, std::string& why) {
    save = Save{}; why.clear();
    std::error_code ec;
    const std::filesystem::path file = std::filesystem::u8path(path);
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) { why = "THAT FILE COULD NOT BE READ"; return false; }
    if (size > kLargest) { why = "THAT FILE IS TOO LARGE TO BE A SAVE"; return false; }
    std::vector<unsigned char> raw(static_cast<size_t>(size));
    std::ifstream in(file, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size())) && !raw.empty()) { why = "THAT FILE COULD NOT BE READ"; return false; }
    bool ok = false;
    if (raw.size() >= 12 && !std::memcmp(raw.data(), "Ps2PowerSave", 12)) ok = readMax(raw, save, why);
    else if (ending(path) == ".psu") ok = readPsu(raw, save, why);
    else why = "THAT FILE IS NOT A SAVE THIS CAN READ (.MAX OR .PSU)";
    if (!ok) { save = Save{}; return false; }
    if (save.files.empty()) { why = "THAT SAVE HOLDS NO FILES"; save = Save{}; return false; }
    bool safe = safeName(save.folder);
    for (const SaveFile& f : save.files) safe = safe && safeName(f.name);
    if (!safe) { why = "THAT SAVE'S FILE NAMES ARE NOT USABLE"; save = Save{}; return false; }
    return true;
}
