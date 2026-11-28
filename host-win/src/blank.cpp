#include "blank.h"

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "common.h"

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace ScreenBlanker {
static std::mutex gMutex;
static std::thread gThread;
static std::atomic<DWORD> gThreadId{0};

static BOOL CALLBACK addWindow(HMONITOR, HDC, LPRECT r, LPARAM lp) {
    auto* list = reinterpret_cast<std::vector<HWND>*>(lp);
    HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                             L"QvdBlank", L"", WS_POPUP, r->left, r->top, r->right - r->left, r->bottom - r->top,
                             nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!w) return TRUE;
    SetLayeredWindowAttributes(w, 0, 255, LWA_ALPHA);
    if (!SetWindowDisplayAffinity(w, WDA_EXCLUDEFROMCAPTURE))
        qlog("blank: this Windows version can't exclude windows from capture; not blanking");
    else
        ShowWindow(w, SW_SHOWNOACTIVATE);
    list->push_back(w);
    return TRUE;
}

void blank() {
    std::lock_guard<std::mutex> lock(gMutex);
    if (gThread.joinable()) return;
    gThread = std::thread([] {
        MSG peek;
        PeekMessageW(&peek, nullptr, 0, 0, PM_NOREMOVE);  // create the message queue first
        gThreadId = GetCurrentThreadId();
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName = L"QvdBlank";
        RegisterClassW(&wc);
        std::vector<HWND> wins;
        EnumDisplayMonitors(nullptr, nullptr, addWindow, LPARAM(&wins));
        qlog("PC screens off (mirroring to the Quest): %zu monitor(s)", wins.size());
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
        for (HWND w : wins) DestroyWindow(w);
    });
}

void restore() {
    std::lock_guard<std::mutex> lock(gMutex);
    if (!gThread.joinable()) return;
    // The thread may not have created its message queue yet: retry until the quit message lands.
    while (gThreadId == 0 || !PostThreadMessageW(gThreadId, WM_QUIT, 0, 0)) Sleep(10);
    gThreadId = 0;
    gThread.join();
    qlog("PC screens restored");
}
}  // namespace ScreenBlanker
