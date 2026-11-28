#include "common.h"

#include <cstdarg>
#include <mutex>

static std::mutex gLogMutex;
static FILE* gLogFile = nullptr;

static FILE* logFile() {
    if (gLogFile) return gLogFile;
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path, n);
    p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"qvd-host.log";
    gLogFile = _wfopen(p.c_str(), L"w");
    return gLogFile;
}

void qlog(const char* fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[2200];
    snprintf(line, sizeof(line), "%02d:%02d:%02d.%03d %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    std::lock_guard<std::mutex> lock(gLogMutex);
    fputs(line, stderr);
    if (FILE* f = logFile()) { fputs(line, f); fflush(f); }
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string hr(HRESULT h) {
    wchar_t buf[512] = {};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, DWORD(h), 0, buf, 512, nullptr);
    std::string m = narrow(buf);  // UTF-8, so Japanese messages aren't garbled in the log
    while (!m.empty() && (m.back() == '\n' || m.back() == '\r')) m.pop_back();
    char head[32];
    snprintf(head, sizeof(head), "0x%08lx", (unsigned long)h);
    return m.empty() ? head : std::string(head) + " (" + m + ")";
}
