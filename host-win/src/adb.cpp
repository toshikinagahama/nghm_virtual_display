#include "adb.h"

#include <chrono>
#include <map>
#include <sstream>

#include <shlobj.h>

#include "common.h"

static std::wstring exeDir() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path, n);
    return p.substr(0, p.find_last_of(L"\\/") + 1);
}

static bool fileExists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

AdbWatcher::~AdbWatcher() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void AdbWatcher::start() {
    dir_ = exeDir();
    if (fileExists(dir_ + L"platform-tools\\adb.exe")) adb_ = dir_ + L"platform-tools\\adb.exe";
    else {
        wchar_t found[MAX_PATH];
        if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, found, nullptr)) adb_ = found;
    }
    if (fileExists(dir_ + L"QuestVirtualDisplay.apk")) apk_ = dir_ + L"QuestVirtualDisplay.apk";
    if (adb_.empty()) {
        setStatus("adb が見つかりません（platform-tools をこのフォルダに置いてください）");
        qlog("adb not found: put platform-tools next to qvd-host.exe");
        return;
    }
    qlog("adb: %s%s", narrow(adb_).c_str(), apk_.empty() ? "" : ", Quest app found");
    running_ = true;
    thread_ = std::thread([this] { loop(); });
}

std::string AdbWatcher::status() {
    std::lock_guard<std::mutex> l(mutex_);
    return status_;
}

void AdbWatcher::setStatus(const std::string& s) {
    std::lock_guard<std::mutex> l(mutex_);
    status_ = s;
}

int AdbWatcher::run(const std::wstring& args, std::string& out, unsigned timeoutMs) {
    out.clear();
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + adb_ + L"\" " + args;
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir_.c_str(), &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return -1; }
    char buf[4096];
    DWORD n;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            if (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
            while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
            break;
        }
        if (std::chrono::steady_clock::now() > deadline) { TerminateProcess(pi.hProcess, 1); break; }
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(rd);
    return int(code);
}

void AdbWatcher::loop() {
    while (running_) {
        std::string out;
        run(L"devices", out, 10000);
        std::map<std::string, std::string> present;
        std::istringstream ss(out);
        std::string line;
        std::getline(ss, line);  // "List of devices attached"
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t tab = line.find('\t');
            if (tab != std::string::npos) present[line.substr(0, tab)] = line.substr(tab + 1);
        }
        for (auto it = ready_.begin(); it != ready_.end();) it = present[*it] == "device" ? std::next(it) : ready_.erase(it);
        if (present.empty()) setStatus("Quest: USBでつないでください");
        for (auto& [serial, state] : present) {
            if (state == "unauthorized") setStatus("Questで「USBデバッグを許可」してください");
            else if (state == "device" && !ready_.count(serial)) setup(serial);
            else if (state != "device") setStatus("adb: " + state);
        }
        for (int i = 0; i < 20 && running_; i++) Sleep(100);
    }
}

/// Settings file remembering which APK build was installed on which headset.
static std::wstring stampFile(const std::string& serial) {
    wchar_t* base = nullptr;
    std::wstring dir = L".";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &base))) {
        dir = std::wstring(base) + L"\\QuestVirtualDisplay";
        CoTaskMemFree(base);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\apk-" + widen(serial) + L".txt";
}

void AdbWatcher::setup(const std::string& serial) {
    setStatus("Questを準備中…");
    qlog("adb: setting up %s", serial.c_str());
    std::wstring s = L"-s " + widen(serial) + L" ";
    std::string out;
    if (run(s + L"reverse tcp:" + std::to_wstring(port_) + L" tcp:" + std::to_wstring(port_), out, 10000) != 0) {
        setStatus("adb reverse に失敗");
        qlog("adb reverse failed: %s", out.c_str());
        return;
    }
    if (!apk_.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        GetFileAttributesExW(apk_.c_str(), GetFileExInfoStandard, &fa);
        std::string stamp = std::to_string(fa.nFileSizeLow) + "-" + std::to_string(fa.ftLastWriteTime.dwLowDateTime);
        std::string saved;
        if (FILE* f = _wfopen(stampFile(serial).c_str(), L"rb")) {
            char b[128] = {};
            fread(b, 1, sizeof(b) - 1, f);
            fclose(f);
            saved = b;
        }
        run(s + L"shell pm path dev.hama.qvd", out, 10000);
        if (out.find("package:") == std::string::npos || saved != stamp) {
            setStatus("Questにアプリをインストール中…");
            int rc = run(s + L"install -r \"" + apk_ + L"\"", out, 180000);
            qlog("adb install: %s", out.c_str());
            if (rc == 0)
                if (FILE* f = _wfopen(stampFile(serial).c_str(), L"wb")) { fputs(stamp.c_str(), f); fclose(f); }
        }
    }
    run(s + L"shell am start -n dev.hama.qvd/android.app.NativeActivity", out, 10000);
    ready_.insert(serial);
    setStatus("Quest: 接続済み");
}
