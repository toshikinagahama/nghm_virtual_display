// Parsec Virtual Display Driver (signed IddCx driver, installed separately) control.
// Protocol as used by the open-source parsec-vdd project (github.com/nomi-san/parsec-vdd, MIT).
// Displays only stay alive while we "ping" the driver at least every second.
#pragma once
#include <atomic>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "common.h"

class ParsecVdd {
public:
    ~ParsecVdd();
    bool open();  // false when the driver is not installed
    bool available() const { return handle_ != INVALID_HANDLE_VALUE; }

    /// Adds a display and returns its GDI device name (e.g. "\\\\.\\DISPLAY5"); empty on failure.
    std::wstring addDisplay(int width, int height, int hz, int& vddIndex);
    void removeDisplay(int vddIndex);

    static std::set<std::wstring> activeParsecDisplays();
    static bool setMode(const std::wstring& device, int width, int height, int hz);

private:
    unsigned long ioctl(unsigned long code, const void* in, size_t inLen);
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::mutex mutex_;
    std::thread keepalive_;
    std::atomic<bool> running_{false};
};
