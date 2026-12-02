// shortcuts.vdf is Valve's binary key-value format: a node is a type byte, a zero-ended name, then its value:
//   0x00  a map: nodes until a 0x08 byte        0x01  a zero-ended string        0x02  a 32-bit integer
// The file is one map named "shortcuts" holding a map per shortcut, named "0", "1", ...
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include "steam.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
namespace {
std::string steamFolder() {
    if (const char* test = std::getenv("LAUNCHER_STEAM_DIR"); test && *test) return test;
    // under the Linux runner: Steam's Linux folder, reached through the drive Wine gives the whole file system
    if (const char* lin = std::getenv("LAUNCHER_LINUX_STEAM"); lin && *lin == '/') return std::string("Z:") + lin;
    wchar_t path[1024]; DWORD size = sizeof(path);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS) return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, path, -1, s.data(), n, nullptr, nullptr);
    return s;
}
bool steamRunning() {
    if (std::getenv("LAUNCHER_STEAM_DIR")) return false;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry); bool found = false;
    for (BOOL ok = Process32FirstW(snap, &entry); ok && !found; ok = Process32NextW(snap, &entry)) found = !_wcsicmp(entry.szExeFile, L"steam.exe");
    CloseHandle(snap);
    return found;
}
uint32_t crc32(const std::string& s) {
    uint32_t crc = 0xFFFFFFFFu;
    for (unsigned char c : s) { crc ^= c; for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u))); }
    return ~crc;
}
void putString(std::string& out, const char* name, const std::string& value) { out.push_back('\x01'); out += name; out.push_back('\0'); out += value; out.push_back('\0'); }
void putInt(std::string& out, const char* name, uint32_t value) { out.push_back('\x02'); out += name; out.push_back('\0'); out.append(reinterpret_cast<const char*>(&value), 4); }

// Walks one map's nodes from `at` (just past the map's name) to its closing byte; false if the data is not as
// expected. `depth` 1 is the "shortcuts" map: its children's names are counted and their AppName collected.
bool walk(const std::string& d, size_t& at, int depth, int& count, std::vector<std::string>& names) {
    while (at < d.size()) {
        const unsigned char type = static_cast<unsigned char>(d[at++]);
        if (type == 0x08) return true;
        const size_t nameEnd = d.find('\0', at);
        if (nameEnd == std::string::npos) return false;
        const std::string name = d.substr(at, nameEnd - at); at = nameEnd + 1;
        if (type == 0x00) { if (depth == 1) ++count; if (!walk(d, at, depth + 1, count, names)) return false; }
        else if (type == 0x01) {
            const size_t end = d.find('\0', at);
            if (end == std::string::npos) return false;
            if (depth == 2 && !_stricmp(name.c_str(), "AppName")) names.push_back(d.substr(at, end - at));
            at = end + 1;
        } else if (type == 0x02) { if (at + 4 > d.size()) return false; at += 4; }
        else return false;                                   // a type this does not know: leave the file alone
    }
    return false;
}
}

int steamAdd(const SteamShortcut& sc, std::string& message, bool& running) {
    running = steamRunning();
    const std::string steam = steamFolder();
    std::error_code ec;
    if (steam.empty() || !fs::is_directory(fs::u8path(steam) / "userdata", ec)) { message = "STEAM WAS NOT FOUND ON THIS PC"; return 0; }
    int added = 0, already = 0, unreadable = 0;
    for (const auto& account : fs::directory_iterator(fs::u8path(steam) / "userdata", ec)) {
        const std::string id = account.path().filename().string();
        if (!account.is_directory(ec) || id.empty() || id == "0" || id.find_first_not_of("0123456789") != std::string::npos) continue;
        const fs::path file = account.path() / "config" / "shortcuts.vdf";
        std::string data;
        if (std::ifstream in(file, std::ios::binary); in) data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (data.empty()) data = std::string("\0shortcuts\0\x08\x08", 13);      // no list yet: an empty one
        // the list as it is: its header, each shortcut, and the two closing bytes
        size_t at = 0; int count = 0; std::vector<std::string> names;
        const bool header = data.size() >= 13 && data[0] == '\0' && !_stricmp(data.c_str() + 1, "shortcuts");
        if (header) at = 11;
        if (!header || !walk(data, at, 1, count, names) || at + 1 != data.size() || data.back() != '\x08') { ++unreadable; continue; }
        bool have = false;
        for (const std::string& n : names) have = have || n == sc.name;
        if (have) { ++already; continue; }
        std::string entry;
        entry.push_back('\0'); entry += std::to_string(count); entry.push_back('\0');
        const std::string quotedExe = "\"" + sc.exe + "\"";
        putInt(entry, "appid", crc32(quotedExe + sc.name) | 0x80000000u);
        putString(entry, "AppName", sc.name);
        putString(entry, "Exe", quotedExe);
        putString(entry, "StartDir", "\"" + sc.startDir + "\"");
        putString(entry, "icon", sc.icon);
        putString(entry, "ShortcutPath", "");
        putString(entry, "LaunchOptions", sc.arguments);
        putInt(entry, "IsHidden", 0); putInt(entry, "AllowDesktopConfig", 1); putInt(entry, "AllowOverlay", 1);
        putInt(entry, "OpenVR", 0); putInt(entry, "Devkit", 0);
        putString(entry, "DevkitGameID", ""); putInt(entry, "DevkitOverrideAppID", 0); putInt(entry, "LastPlayTime", 0);
        putString(entry, "FlatpakAppID", "");
        entry.push_back('\0'); entry += "tags"; entry.push_back('\0'); entry.push_back('\x08');
        entry.push_back('\x08');
        data.insert(data.size() - 2, entry);                 // before the two bytes that close the list
        fs::create_directories(file.parent_path(), ec);
        // the list as it was is kept beside it once, then the new one is written whole and swapped in
        const fs::path keep = file.parent_path() / "shortcuts.before-crisis-launcher.vdf";
        if (fs::exists(file, ec) && !fs::exists(keep, ec)) fs::copy_file(file, keep, ec);
        const fs::path fresh = file.parent_path() / "shortcuts.vdf.new";
        { std::ofstream out(fresh, std::ios::binary | std::ios::trunc); out.write(data.data(), static_cast<std::streamsize>(data.size())); if (!out) { ++unreadable; continue; } }
        fs::rename(fresh, file, ec);
        if (ec) { fs::remove(fresh, ec); ++unreadable; continue; }
        ++added;
    }
    if (added + already == 0) message = unreadable ? "STEAM'S SHORTCUT LIST COULD NOT BE READ: NOTHING WAS CHANGED" : "NO STEAM ACCOUNT WAS FOUND ON THIS PC";
    return added + already;
}
