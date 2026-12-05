// CHECK FOR UPDATES: see update.h. WinHTTP for the two requests (it also runs under Proton), BCrypt for the
// checksum, the launcher's own Python (shared\python) to unpack the zip.
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include "update.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {
constexpr const char* kApi = "https://api.github.com/repos/projectedan/CrisisLauncher/releases/latest";

std::mutex g_mutex;
UpdateStatus g_status;
std::atomic<bool> g_cancel{false};
std::string g_current;                                   // the launcher's own version
struct Found { std::string version, asset, url, sha256; uint64_t size = 0; } g_found;

void set(UpdateState state, const std::string& error = {}) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_status.state = state;
    if (!error.empty()) g_status.error = error;
}
std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string upper(std::string s) { for (char& c : s) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32); return s; }

// ---- a small JSON reader: enough for GitHub's answer ------------------------------------------------------------
struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    double number = 0; std::string text;
    std::vector<Json> items; std::vector<std::pair<std::string, Json>> fields;
    const Json* get(const char* key) const { for (const auto& f : fields) if (f.first == key) return &f.second; return nullptr; }
    std::string str(const char* key) const { const Json* j = get(key); return j && j->type == String ? j->text : std::string(); }
};
struct Reader {
    const std::string& t; size_t i = 0;
    void space() { while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) ++i; }
    static void utf8(std::string& out, unsigned c) {
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) { out += static_cast<char>(0xC0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += static_cast<char>(0xE0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 0x3F)); out += static_cast<char>(0x80 | (c & 0x3F)); }
        else { out += static_cast<char>(0xF0 | (c >> 18)); out += static_cast<char>(0x80 | ((c >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((c >> 6) & 0x3F)); out += static_cast<char>(0x80 | (c & 0x3F)); }
    }
    bool hex4(unsigned& v) {
        if (i + 4 > t.size()) return false;
        v = 0;
        for (int k = 0; k < 4; ++k) { const char c = t[i++]; v <<= 4; if (c >= '0' && c <= '9') v |= c - '0'; else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10; else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10; else return false; }
        return true;
    }
    bool string(std::string& out) {
        if (i >= t.size() || t[i] != '"') return false;
        ++i;
        while (i < t.size()) {
            const char c = t[i++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (i >= t.size()) return false;
            const char e = t[i++];
            switch (e) {
            case '"': out += '"'; break; case '\\': out += '\\'; break; case '/': out += '/'; break;
            case 'b': out += '\b'; break; case 'f': out += '\f'; break; case 'n': out += '\n'; break; case 'r': out += '\r'; break; case 't': out += '\t'; break;
            case 'u': {
                unsigned v; if (!hex4(v)) return false;
                if (v >= 0xD800 && v < 0xDC00 && i + 1 < t.size() && t[i] == '\\' && t[i + 1] == 'u') {
                    i += 2; unsigned low; if (!hex4(low)) return false;
                    v = 0x10000 + ((v - 0xD800) << 10) + (low - 0xDC00);
                }
                utf8(out, v); break;
            }
            default: return false;
            }
        }
        return false;
    }
    bool value(Json& j, int depth) {
        if (depth > 64) return false;
        space();
        if (i >= t.size()) return false;
        const char c = t[i];
        if (c == '"') { j.type = Json::String; return string(j.text); }
        if (c == '{') {
            j.type = Json::Object; ++i; space();
            if (i < t.size() && t[i] == '}') { ++i; return true; }
            for (;;) {
                space(); std::string key; if (!string(key)) return false;
                space(); if (i >= t.size() || t[i] != ':') return false; ++i;
                Json v; if (!value(v, depth + 1)) return false;
                j.fields.emplace_back(std::move(key), std::move(v));
                space(); if (i >= t.size()) return false;
                if (t[i] == ',') { ++i; continue; }
                if (t[i] == '}') { ++i; return true; }
                return false;
            }
        }
        if (c == '[') {
            j.type = Json::Array; ++i; space();
            if (i < t.size() && t[i] == ']') { ++i; return true; }
            for (;;) {
                Json v; if (!value(v, depth + 1)) return false;
                j.items.push_back(std::move(v));
                space(); if (i >= t.size()) return false;
                if (t[i] == ',') { ++i; continue; }
                if (t[i] == ']') { ++i; return true; }
                return false;
            }
        }
        if (t.compare(i, 4, "true") == 0) { j.type = Json::Bool; j.number = 1; i += 4; return true; }
        if (t.compare(i, 5, "false") == 0) { j.type = Json::Bool; i += 5; return true; }
        if (t.compare(i, 4, "null") == 0) { i += 4; return true; }
        const size_t start = i;
        while (i < t.size() && (std::strchr("+-.eE", t[i]) || (t[i] >= '0' && t[i] <= '9'))) ++i;
        if (i == start) return false;
        j.type = Json::Number; j.number = std::strtod(t.substr(start, i - start).c_str(), nullptr);
        return true;
    }
};

// ---- the web ---------------------------------------------------------------------------------------------------
// One GET; `sink` gets the body piece by piece and may stop it by returning false. HTTP redirects are followed
// (GitHub's download address sends the file from another host).
bool get(const std::string& url, const wchar_t* headers, const std::function<bool(const char*, size_t)>& sink, std::string& why) {
    const std::wstring w = wide(url);
    URL_COMPONENTS u{}; u.dwStructSize = sizeof(u);
    wchar_t host[256] = {}, path[4096] = {};
    u.lpszHostName = host; u.dwHostNameLength = 255; u.lpszUrlPath = path; u.dwUrlPathLength = 4095;
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &u)) { why = "A WRONG ADDRESS"; return false; }
    const std::string agent = "CrisisLauncher/" + g_current;
    HINTERNET session = WinHttpOpen(wide(agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) session = WinHttpOpen(wide(agent).c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { why = "THIS PC'S WEB SERVICE DID NOT START"; return false; }
    WinHttpSetTimeouts(session, 15000, 15000, 20000, 30000);
    bool ok = false;
    HINTERNET connection = WinHttpConnect(session, host, u.nPort, 0);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                        u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    if (!request) why = "NO CONNECTION";
    else if (!WinHttpSendRequest(request, headers ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, headers ? static_cast<DWORD>(-1L) : 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
             !WinHttpReceiveResponse(request, nullptr))
        why = "NO CONNECTION TO " + upper(std::string(host, host + std::wcslen(host)).c_str());
    else {
        DWORD status = 0, size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
        if (status != 200) why = "THE SERVER ANSWERED " + std::to_string(status);
        else {
            ok = true;
            std::vector<char> buffer(1 << 16);
            for (;;) {
                DWORD got = 0;
                if (!WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()), &got)) { ok = false; why = "THE CONNECTION BROKE OFF"; break; }
                if (got == 0) break;
                if (!sink(buffer.data(), got)) { ok = false; why = "STOPPED"; break; }
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}

// ---- SHA-256 ---------------------------------------------------------------------------------------------------
struct Sha256 {
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE hash = nullptr;
    Sha256() { if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0); }
    ~Sha256() { if (hash) BCryptDestroyHash(hash); if (alg) BCryptCloseAlgorithmProvider(alg, 0); }
    bool ok() const { return hash != nullptr; }
    void add(const char* data, size_t n) { BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), static_cast<ULONG>(n), 0); }
    std::string hex() {
        unsigned char out[32] = {};
        BCryptFinishHash(hash, out, sizeof(out), 0);
        static const char* k = "0123456789abcdef";
        std::string s;
        for (unsigned char c : out) { s += k[c >> 4]; s += k[c & 15]; }
        return s;
    }
};

// ---- installing ------------------------------------------------------------------------------------------------
// A game's new config\launch.txt, with the env lines a player had added to the old one (those whose names the new
// one has no line for: the issue 9 fix is one).
std::string mergedLaunch(const std::string& oldText, const std::string& newText) {
    const auto name = [](const std::string& line) {
        if (line.rfind("env ", 0) != 0) return std::string();
        const size_t eq = line.find('=');
        return eq == std::string::npos ? std::string() : line.substr(4, eq - 4);
    };
    std::vector<std::string> names;
    std::istringstream fresh(newText);
    for (std::string line; std::getline(fresh, line);) { if (!line.empty() && line.back() == '\r') line.pop_back(); if (!name(line).empty()) names.push_back(name(line)); }
    std::string out = newText;
    if (!out.empty() && out.back() != '\n') out += "\r\n";
    std::istringstream old(oldText);
    for (std::string line; std::getline(old, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string n = name(line);
        if (!n.empty() && std::find(names.begin(), names.end(), n) == names.end()) { out += line + "\r\n"; names.push_back(n); }
    }
    return out;
}
std::string readAll(const fs::path& p) { std::ifstream in(p, std::ios::binary); std::ostringstream s; s << in.rdbuf(); return s.str(); }
bool writeAll(const fs::path& p, const std::string& text) { std::ofstream out(p, std::ios::binary | std::ios::trunc); out << text; return static_cast<bool>(out); }

// The launcher's Python, without a window, waited for. Returns its exit code (-1: it did not start).
int python(const fs::path& root, const std::wstring& args) {
    const fs::path exe = root / "shared" / "python" / "python.exe";
    std::wstring line = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, root.c_str(), &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

// Windows: the unpacked release copied over the launcher's folder. A file that cannot be written (in use) is moved
// aside first. Returns an error for the panel, empty when every file went in.
std::string copyOver(const fs::path& from, const fs::path& root) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path rel = fs::relative(it->path(), from, ec);
        if (ec) return "COULD NOT READ THE UNPACKED FILES";
        const fs::path dest = root / rel;
        fs::create_directories(dest.parent_path(), ec); ec.clear();
        const auto parts = std::vector<fs::path>(rel.begin(), rel.end());
        const bool launch = parts.size() == 4 && parts[0] == "games" && parts[2] == "config" && parts[3] == "launch.txt";
        if (launch && fs::exists(dest, ec)) {
            if (!writeAll(dest, mergedLaunch(readAll(dest), readAll(it->path())))) return "COULD NOT WRITE " + upper(rel.generic_string());
            continue;
        }
        fs::copy_file(it->path(), dest, fs::copy_options::overwrite_existing, ec);
        if (ec) {                                        // in use (the running launcher, its DLL): moved aside, then copied
            ec.clear();
            fs::path aside = dest; aside += ".old-update";
            fs::remove(aside, ec); ec.clear();
            fs::rename(dest, aside, ec);
            if (!ec) fs::copy_file(it->path(), dest, fs::copy_options::overwrite_existing, ec);
            if (ec) return "COULD NOT REPLACE " + upper(rel.generic_string());
        }
    }
    return ec ? "COULD NOT READ THE UNPACKED FILES" : std::string();
}

void checkThread() {
    const char* test = std::getenv("LAUNCHER_UPDATE_URL");
    std::string body, why;
    const bool ok = get(test && *test ? test : kApi, L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n",
                        [&](const char* d, size_t n) { body.append(d, n); return body.size() < (4u << 20); }, why);
    if (!ok) { set(UpdateState::Failed, why); return; }
    Json root; Reader r{body};
    if (!r.value(root, 0) || root.type != Json::Object) { set(UpdateState::Failed, "GITHUB'S ANSWER COULD NOT BE READ"); return; }
    std::string tag = root.str("tag_name");
    if (tag.empty()) { set(UpdateState::Failed, "NO RELEASE FOUND"); return; }
    if (tag[0] == 'v' || tag[0] == 'V') tag.erase(0, 1);
    Found found; found.version = tag;
    const std::string ending = updateForLinux() ? "-linux-x64.tar.gz" : "-windows-x64.zip";
    if (const Json* assets = root.get("assets"); assets && assets->type == Json::Array)
        for (const Json& a : assets->items) {
            const std::string name = a.str("name");
            if (name.size() < ending.size() || name.compare(name.size() - ending.size(), ending.size(), ending) != 0) continue;
            found.asset = name; found.url = a.str("browser_download_url");
            const std::string digest = a.str("digest");
            if (digest.rfind("sha256:", 0) == 0) found.sha256 = digest.substr(7);
            if (const Json* s = a.get("size"); s && s->type == Json::Number) found.size = static_cast<uint64_t>(s->number);
        }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_status.version = found.version;
    g_status.size = found.size;
    if (updateCompare(found.version, g_current) <= 0) { g_status.state = UpdateState::Latest; return; }
    if (found.asset.empty() || found.url.empty()) { g_status.state = UpdateState::Failed; g_status.error = "NO DOWNLOAD FOR THIS SYSTEM IN " + found.version; return; }
    g_found = found;
    g_status.state = UpdateState::Newer;
}

void installThread(fs::path root) {
    Found found; { std::lock_guard<std::mutex> lock(g_mutex); found = g_found; g_status.got = 0; g_status.size = found.size; }
    if (found.sha256.size() != 64) { set(UpdateState::Failed, "NO CHECKSUM WAS PUBLISHED FOR THE DOWNLOAD"); return; }
    std::error_code ec;
    const fs::path folder = root / "update";
    fs::create_directories(folder, ec);
    const fs::path part = folder / fs::u8path(found.asset + ".part"), file = folder / fs::u8path(found.asset);
    Sha256 sha;
    if (!sha.ok()) { set(UpdateState::Failed, "THIS PC COULD NOT CHECK THE DOWNLOAD"); return; }
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out) { set(UpdateState::Failed, "COULD NOT WRITE TO THE LAUNCHER'S FOLDER"); return; }
        uint64_t got = 0;
        std::string why;
        const bool ok = get(found.url, nullptr, [&](const char* d, size_t n) {
            if (g_cancel.load()) return false;
            out.write(d, static_cast<std::streamsize>(n)); sha.add(d, n); got += n;
            std::lock_guard<std::mutex> lock(g_mutex); g_status.got = got;
            return static_cast<bool>(out);
        }, why);
        out.close();
        if (!ok || g_cancel.load()) { fs::remove(part, ec); set(g_cancel.load() ? UpdateState::Idle : UpdateState::Failed, g_cancel.load() ? std::string() : why); return; }
        if (found.size && got != found.size) { fs::remove(part, ec); set(UpdateState::Failed, "THE DOWNLOAD CAME SHORT"); return; }
    }
    if (sha.hex() != found.sha256) { fs::remove(part, ec); set(UpdateState::Failed, "THE DOWNLOAD DID NOT MATCH ITS CHECKSUM"); return; }
    fs::remove(file, ec); ec.clear();
    fs::rename(part, file, ec);
    if (ec) { set(UpdateState::Failed, "COULD NOT KEEP THE DOWNLOAD"); return; }
    set(UpdateState::Installing);
    if (updateForLinux()) {                              // the start file unpacks it once the launcher has closed
        if (!writeAll(folder / "pending.txt", found.asset + "\n")) { set(UpdateState::Failed, "COULD NOT WRITE TO THE LAUNCHER'S FOLDER"); return; }
        set(UpdateState::Installed);
        return;
    }
    const fs::path staged = folder / "staged";
    fs::remove_all(staged, ec); ec.clear();
    fs::create_directories(staged, ec);
    const int code = python(root, L"-I -c \"import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])\" \"" + file.wstring() + L"\" \"" + staged.wstring() + L"\"");
    const fs::path top = staged / "CrisisLauncher";
    if (code != 0 || !fs::exists(top / "CrisisLauncher.exe", ec)) { fs::remove_all(staged, ec); set(UpdateState::Failed, code < 0 ? "THE LAUNCHER'S PYTHON IS MISSING" : "THE DOWNLOAD COULD NOT BE UNPACKED"); return; }
    const std::string why = copyOver(top, root);
    fs::remove_all(staged, ec); ec.clear();
    fs::remove(file, ec);
    if (!why.empty()) { set(UpdateState::Failed, why); return; }
    set(UpdateState::Installed);
}

bool busy(UpdateState s) { return s == UpdateState::Checking || s == UpdateState::Downloading || s == UpdateState::Installing; }
}

void updateCheck(const std::string& current) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (busy(g_status.state) || g_status.state == UpdateState::Installed) return;
        g_current = current; g_status = UpdateStatus{}; g_status.state = UpdateState::Checking;
    }
    std::thread(checkThread).detach();
}
void updateInstall(const std::string& root) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_status.state != UpdateState::Newer) return;
        g_status.state = UpdateState::Downloading; g_status.error.clear();
    }
    g_cancel = false;
    std::thread(installThread, fs::u8path(root)).detach();
}
void updateCancel() { g_cancel = true; }
void updateForget() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!busy(g_status.state) && g_status.state != UpdateState::Installed) g_status = UpdateStatus{};
}
UpdateStatus updateStatus() { std::lock_guard<std::mutex> lock(g_mutex); return g_status; }
bool updateForLinux() { const char* s = std::getenv("LAUNCHER_LINUX_START"); return s && *s; }

void updateCleanUp(const std::string& rootText) {
    const fs::path root = fs::u8path(rootText);
    // the files moved aside: the launcher that moved them may still be closing as this one starts (it starts this one
    // first), so they are tried again for a while on a thread of their own
    const auto sweep = [root] {
        int left = 0; std::error_code ec;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name.size() > 11 && name.compare(name.size() - 11, 11, ".old-update") == 0) { std::error_code e; if (!fs::remove(it->path(), e) || e) ++left; }
        }
        return left;
    };
    if (sweep() > 0)
        std::thread([sweep] { for (int i = 0; i < 40 && sweep() > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(500)); }).detach();
    std::error_code ec;
    if (!fs::exists(root / "update" / "pending.txt", ec)) { ec.clear(); fs::remove_all(root / "update", ec); }
}
bool updateRestart(const std::string& rootText, std::string& why) {
    const fs::path root = fs::u8path(rootText), exe = root / "CrisisLauncher.exe";
    std::wstring line = L"\"" + exe.wstring() + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, root.c_str(), &si, &pi)) { why = "THE NEW LAUNCHER DID NOT START: OPEN IT AGAIN BY HAND"; return false; }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
int updateCompare(const std::string& a, const std::string& b) {
    const auto parts = [](std::string s) {
        if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(0, 1);
        std::vector<long> n; long v = 0; bool any = false;
        for (char c : s) {
            if (c >= '0' && c <= '9') { v = v * 10 + (c - '0'); any = true; }
            else if (c == '.') { n.push_back(v); v = 0; any = false; }
            else break;
        }
        if (any || n.empty()) n.push_back(v);
        return n;
    };
    std::vector<long> x = parts(a), y = parts(b);
    const size_t len = std::max(x.size(), y.size()); x.resize(len, 0); y.resize(len, 0);
    for (size_t i = 0; i < len; ++i) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
