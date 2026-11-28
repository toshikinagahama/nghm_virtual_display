// Plug-and-play: polls `adb devices`; when a Quest appears, sets up `adb reverse`, installs/updates the
// Quest app (QuestVirtualDisplay.apk next to the exe) and launches it. adb is platform-tools\adb.exe next
// to the exe (Android SDK Platform-Tools zip, nothing to install) or adb on PATH.
#pragma once
#include <atomic>
#include <mutex>
#include <set>
#include <string>
#include <thread>

class AdbWatcher {
public:
    explicit AdbWatcher(unsigned short port) : port_(port) {}
    ~AdbWatcher();
    void start();
    std::string status();  // UTF-8, for the tray menu

private:
    void loop();
    void setup(const std::string& serial);
    int run(const std::wstring& args, std::string& out, unsigned timeoutMs = 60000);
    void setStatus(const std::string& s);

    unsigned short port_;
    std::wstring adb_, apk_, dir_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::mutex mutex_;
    std::string status_ = "adb: 確認中…";
    std::set<std::string> ready_;
};
