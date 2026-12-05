#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <shlguid.h>
#include "proc.h"
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace {
std::wstring wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring upperW(std::wstring s) { for (wchar_t& c : s) c = static_cast<wchar_t>(std::towupper(c)); return s; }

// The launcher's environment with `extra` laid over it, as the block CreateProcess takes (sorted, each NAME=value
// ended by a zero, the block by another).
std::wstring environmentBlock(const std::vector<std::pair<std::string, std::string>>& extra) {
    std::map<std::wstring, std::wstring> vars;                   // upper-case name -> NAME=value
    if (wchar_t* block = GetEnvironmentStringsW()) {
        for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
            const std::wstring entry(p);
            const size_t eq = entry.find(L'=', 1);               // names like "=C:" start with '='
            if (eq != std::wstring::npos) vars[upperW(entry.substr(0, eq))] = entry;
        }
        FreeEnvironmentStringsW(block);
    }
    for (const auto& [name, value] : extra) vars[upperW(wide(name))] = wide(name) + L"=" + wide(value);
    std::wstring out;
    for (const auto& [key, entry] : vars) { out += entry; out.push_back(L'\0'); }
    out.push_back(L'\0');
    return out;
}
HANDLE inheritableFile(const std::string& path) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    return CreateFileW(wide(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}
}

struct Run {
    HANDLE process = nullptr, job = nullptr, pipe = nullptr;
    std::thread reader;
    std::mutex mutex;
    std::deque<std::string> lines;
    std::atomic<bool> readerDone{true};
};

Run* runStart(const RunOptions& o, std::string& error) {
    Run* run = new Run;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE writeEnd = nullptr, outFile = nullptr, errFile = nullptr;
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul; si.hStdOutput = nul; si.hStdError = nul;
    if (o.capture) {
        CreatePipe(&run->pipe, &writeEnd, &sa, 1 << 16);
        SetHandleInformation(run->pipe, HANDLE_FLAG_INHERIT, 0);
        si.hStdOutput = writeEnd; si.hStdError = writeEnd;
    } else {
        if (!o.outFile.empty()) { outFile = inheritableFile(o.outFile); if (outFile != INVALID_HANDLE_VALUE) si.hStdOutput = outFile; }
        if (!o.errFile.empty()) { errFile = inheritableFile(o.errFile); if (errFile != INVALID_HANDLE_VALUE) si.hStdError = errFile; }
    }
    std::wstring command = L"\"" + wide(o.exe) + L"\"" + (o.args.empty() ? L"" : L" " + wide(o.args));
    std::wstring env = environmentBlock(o.env);
    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | (o.capture ? CREATE_NO_WINDOW : 0);
    const BOOL ok = CreateProcessW(wide(o.exe).c_str(), command.data(), nullptr, nullptr, TRUE, flags, env.data(),
                                   o.cwd.empty() ? nullptr : wide(o.cwd).c_str(), &si, &pi);
    const DWORD why = GetLastError();
    for (HANDLE h : {writeEnd, outFile, errFile, nul}) if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok) {
        error = "could not start " + o.exe + " (Windows error " + std::to_string(why) + ")";
        if (run->pipe) CloseHandle(run->pipe);
        delete run;
        return nullptr;
    }
    if (o.endWithLauncher) {
        run->job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(run->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        AssignProcessToJobObject(run->job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    run->process = pi.hProcess;
    if (run->pipe) {
        run->readerDone = false;
        run->reader = std::thread([run] {
            std::string pending; char buffer[4096]; DWORD got = 0;
            while (ReadFile(run->pipe, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
                pending.append(buffer, got);
                size_t at;
                while ((at = pending.find('\n')) != std::string::npos) {
                    std::string line = pending.substr(0, at);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    pending.erase(0, at + 1);
                    std::lock_guard<std::mutex> lock(run->mutex);
                    run->lines.push_back(std::move(line));
                }
            }
            if (!pending.empty()) { std::lock_guard<std::mutex> lock(run->mutex); run->lines.push_back(pending); }
            run->readerDone = true;
        });
    }
    return run;
}
bool runLine(Run* run, std::string& line) {
    std::lock_guard<std::mutex> lock(run->mutex);
    if (run->lines.empty()) return false;
    line = std::move(run->lines.front()); run->lines.pop_front();
    return true;
}
bool runEnded(Run* run, int& exitCode) {
    if (WaitForSingleObject(run->process, 0) != WAIT_OBJECT_0 || !run->readerDone) return false;
    { std::lock_guard<std::mutex> lock(run->mutex); if (!run->lines.empty()) return false; }
    DWORD code = 0; GetExitCodeProcess(run->process, &code);
    exitCode = static_cast<int>(code);
    return true;
}
void runStop(Run* run) {
    if (run->job) TerminateJobObject(run->job, 1); else TerminateProcess(run->process, 1);
}
void runFree(Run* run) {
    if (!run) return;
    if (run->reader.joinable()) {
        // a reader still waiting means the program (or a child holding the pipe) is alive: end it first
        if (!run->readerDone) runStop(run);
        run->reader.join();
    }
    if (run->pipe) CloseHandle(run->pipe);
    if (run->job) CloseHandle(run->job);
    CloseHandle(run->process);
    delete run;
}

bool chooseDiscImage(std::string& path) {
    wchar_t file[1024] = L"";
    OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = L"Disc images (*.iso, *.bin, *.cue)\0*.iso;*.bin;*.cue\0All files\0*.*\0";
    ofn.lpstrFile = file; ofn.nMaxFile = 1024;
    ofn.lpstrTitle = L"Choose your disc image";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return false;
    path = narrow(file);
    return true;
}
bool chooseSaveFile(std::string& path) {
    wchar_t file[1024] = L"";
    OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = L"PlayStation 2 saves (*.max, *.psu)\0*.max;*.psu\0All files\0*.*\0";
    ofn.lpstrFile = file; ofn.nMaxFile = 1024;
    ofn.lpstrTitle = L"Choose a save to import";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return false;
    path = narrow(file);
    return true;
}
void moveWindowWithMouse(void* window) {
    const HWND h = static_cast<HWND>(window);
    ReleaseCapture();
    SendMessageW(h, WM_NCLBUTTONDOWN, HTCAPTION, 0);         // Windows' own move loop, until the button is let go
    // that loop takes the button's release for itself: tell the window library the button is up, or it would go on
    // believing it held and miss the next press
    POINT at; GetCursorPos(&at); ScreenToClient(h, &at);
    PostMessageW(h, WM_LBUTTONUP, 0, MAKELPARAM(at.x, at.y));
}
bool chooseFolder(std::string& path) {
    bool chosen = false;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog* dialog = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        DWORD options = 0; dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
        dialog->SetTitle(L"Choose the folder that holds your disc images");
        if (SUCCEEDED(dialog->Show(GetActiveWindow()))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item))) {
                PWSTR name = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) { path = narrow(name); CoTaskMemFree(name); chosen = true; }
                item->Release();
            }
        }
        dialog->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return chosen;
}
// A Windows shortcut (.lnk) on the player's desktop. LAUNCHER_DESKTOP_DIR=<folder> (test): that folder instead.
bool desktopShortcut(const std::string& name, const std::string& exe, const std::string& arguments, const std::string& startDir,
                     const std::string& icon, std::string& why) {
    std::wstring folder;
    wchar_t test[1024];
    if (const DWORD n = GetEnvironmentVariableW(L"LAUNCHER_DESKTOP_DIR", test, 1024); n > 0 && n < 1024) folder = test;
    else {
        PWSTR desktop = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop))) folder = desktop;
        CoTaskMemFree(desktop);
    }
    if (folder.empty()) { why = "WINDOWS DID NOT SAY WHERE YOUR DESKTOP IS"; return false; }
    bool made = false;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IShellLinkW* link = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        link->SetPath(wide(exe).c_str()); link->SetArguments(wide(arguments).c_str());
        link->SetWorkingDirectory(wide(startDir).c_str()); link->SetIconLocation(wide(icon).c_str(), 0);
        link->SetDescription(wide(name).c_str());
        IPersistFile* file = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
            made = SUCCEEDED(file->Save((folder + L"\\" + wide(name) + L".lnk").c_str(), TRUE));
            file->Release();
        }
        link->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    if (!made) why = "THE SHORTCUT COULD NOT BE WRITTEN TO YOUR DESKTOP";
    return made;
}
bool openxrRuntimeInstalled() {
    wchar_t value[1024]; DWORD size = sizeof(value);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", L"ActiveRuntime", RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS && value[0] != 0;
}
void screenSize(int& width, int& height) { width = GetSystemMetrics(SM_CXSCREEN); height = GetSystemMetrics(SM_CYSCREEN); }
void openFolder(const std::string& path) { ShellExecuteW(nullptr, L"open", wide(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
