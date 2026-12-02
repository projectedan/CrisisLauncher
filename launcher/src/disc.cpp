// ISO 9660, as little of it as finding one file in the root folder takes. A sector is 2048 bytes in an .iso; a raw CD
// image (.bin) keeps 2352 bytes a sector with the data 16 bytes in (mode 1) or 24 (mode 2). Which of the three it is
// shows in sector 16, where the volume descriptor starts with a type byte and "CD001".
#include "disc.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
namespace {
struct Image {
    std::ifstream file; uint64_t sector = 2048, data = 0;
    bool read(uint32_t lba, char* out) {                     // one sector's 2048 data bytes
        file.clear(); file.seekg(static_cast<std::streamoff>(lba * sector + data));
        return static_cast<bool>(file.read(out, 2048));
    }
};
uint32_t le32(const char* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
}

std::string discSerial(std::string& path) {
    std::error_code ec;
    fs::path p = fs::u8path(path);
    std::string ext = p.extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == ".cue") {                                     // the image is the file its first FILE line names
        std::ifstream cue(p);
        for (std::string line; std::getline(cue, line);) {
            const size_t a = line.find('"'), b = line.rfind('"');
            if (line.find("FILE") != std::string::npos && a != std::string::npos && b > a) {
                p = p.parent_path() / fs::u8path(line.substr(a + 1, b - a - 1));
                const auto s = p.u8string(); path.assign(s.begin(), s.end());
                break;
            }
        }
    }
    Image image; image.file.open(p, std::ios::binary);
    if (!image.file) return "";
    char sector[2048];
    static const struct { uint64_t size, data; } kLayouts[] = {{2048, 0}, {2352, 24}, {2352, 16}};
    bool found = false;
    for (const auto& layout : kLayouts) {
        image.sector = layout.size; image.data = layout.data;
        if (image.read(16, sector) && sector[0] == 1 && !std::memcmp(sector + 1, "CD001", 5)) { found = true; break; }
    }
    if (!found) return "";
    // the root folder's record sits at 156 in the volume descriptor: its first sector at +2, its length at +10
    uint32_t lba = le32(sector + 156 + 2); const uint32_t length = le32(sector + 156 + 10);
    for (uint32_t done = 0; done < length && done < 64 * 2048; done += 2048, ++lba) {
        if (!image.read(lba, sector)) return "";
        for (int at = 0; at < 2048 && static_cast<unsigned char>(sector[at]) >= 34;) {
            const int size = static_cast<unsigned char>(sector[at]), nameLength = static_cast<unsigned char>(sector[at + 32]);
            if (at + size > 2048) break;
            const std::string name(sector + at + 33, static_cast<size_t>(std::min(nameLength, size - 33)));
            if (name.rfind("SYSTEM.CNF", 0) == 0) {
                char text[2048];
                if (!image.read(le32(sector + at + 2), text)) return "";
                // BOOT2 = cdrom0:\SLUS_209.27;1
                const std::string cnf(text, std::min<size_t>(le32(sector + at + 10), sizeof(text)));
                const size_t boot = cnf.find("cdrom0:");
                if (boot == std::string::npos) return "";
                size_t a = boot + 7; while (a < cnf.size() && (cnf[a] == '\\' || cnf[a] == '/')) ++a;
                size_t b = a; while (b < cnf.size() && cnf[b] != ';' && cnf[b] != '\r' && cnf[b] != '\n' && cnf[b] != ' ') ++b;
                std::string serial = cnf.substr(a, b - a);
                for (char& c : serial) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                return serial;
            }
            at += size;
        }
    }
    return "";
}
