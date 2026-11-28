#include "vdd.h"

#include <setupapi.h>

#include <chrono>
#include <cmath>
#include <vector>

// {00b41627-04c4-429e-a26e-0265cf50c8fa}
static const GUID kParsecVddInterface = {0x00b41627, 0x04c4, 0x429e, {0xa2, 0x6e, 0x02, 0x65, 0xcf, 0x50, 0xc8, 0xfa}};
enum : unsigned long {
    VDD_IOCTL_ADD = 0x0022e004,
    VDD_IOCTL_REMOVE = 0x0022a008,
    VDD_IOCTL_UPDATE = 0x0022a00c,
    VDD_IOCTL_VERSION = 0x0022e010,
};

ParsecVdd::~ParsecVdd() {
    running_ = false;
    if (keepalive_.joinable()) keepalive_.join();
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
}

bool ParsecVdd::open() {
    HDEVINFO info = SetupDiGetClassDevsW(&kParsecVddInterface, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE) return false;
    SP_DEVICE_INTERFACE_DATA ifd{sizeof(ifd)};
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(info, nullptr, &kParsecVddInterface, i, &ifd); i++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(info, &ifd, nullptr, 0, &need, nullptr);
        std::vector<BYTE> buf(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(info, &ifd, detail, need, nullptr, nullptr)) continue;
        handle_ = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED | FILE_FLAG_WRITE_THROUGH,
                              nullptr);
        if (handle_ != INVALID_HANDLE_VALUE) break;
    }
    SetupDiDestroyDeviceInfoList(info);
    if (handle_ == INVALID_HANDLE_VALUE) return false;
    qlog("Parsec VDD found (driver version %lu)", ioctl(VDD_IOCTL_VERSION, nullptr, 0));
    running_ = true;
    keepalive_ = std::thread([this] {
        while (running_) {
            ioctl(VDD_IOCTL_UPDATE, nullptr, 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
    return true;
}

unsigned long ParsecVdd::ioctl(unsigned long code, const void* in, size_t inLen) {
    std::lock_guard<std::mutex> lock(mutex_);
    BYTE inBuf[32] = {};
    if (in && inLen) memcpy(inBuf, in, inLen < sizeof(inBuf) ? inLen : sizeof(inBuf));
    DWORD out = 0, transferred = 0;
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DeviceIoControl(handle_, code, inBuf, sizeof(inBuf), &out, sizeof(out), nullptr, &ov);
    BOOL ok = GetOverlappedResultEx(handle_, &ov, &transferred, 5000, FALSE);
    CloseHandle(ov.hEvent);
    return ok ? out : ~0ul;
}

std::set<std::wstring> ParsecVdd::activeParsecDisplays() {
    std::set<std::wstring> out;
    DISPLAY_DEVICEW ad{sizeof(ad)};
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &ad, 0); i++) {
        // Only outputs of the Parsec adapter, never the real panel (a mix-up once picked \\.\DISPLAY1).
        if (!(ad.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) || (ad.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) ||
            !wcsstr(ad.DeviceString, L"Parsec")) {
            ad = DISPLAY_DEVICEW{sizeof(ad)};
            continue;
        }
        DISPLAY_DEVICEW md{sizeof(md)};
        for (DWORD j = 0; EnumDisplayDevicesW(ad.DeviceName, j, &md, 0); j++) {
            if (wcsstr(md.DeviceID, L"PSCCDD0")) { out.insert(ad.DeviceName); break; }  // Parsec monitor id
        }
        ad = DISPLAY_DEVICEW{sizeof(ad)};
    }
    return out;
}

std::wstring ParsecVdd::addDisplay(int width, int height, int hz, int& vddIndex) {
    auto before = activeParsecDisplays();
    vddIndex = int(ioctl(VDD_IOCTL_ADD, nullptr, 0));
    ioctl(VDD_IOCTL_UPDATE, nullptr, 0);
    if (vddIndex < 0) { qlog("Parsec VDD: add display failed"); return {}; }
    // Windows takes a moment to attach the new monitor to the desktop.
    for (int i = 0; i < 50; i++) {
        for (const auto& d : activeParsecDisplays())
            if (!before.count(d)) {
                qlog("Parsec VDD: display #%d is %s", vddIndex, narrow(d).c_str());
                if (!setMode(d, width, height, hz)) qlog("  (keeping the driver's default mode)");
                return d;
            }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    qlog("Parsec VDD: added display #%d but Windows did not attach it", vddIndex);
    removeDisplay(vddIndex);
    return {};
}

void ParsecVdd::removeDisplay(int vddIndex) {
    if (vddIndex < 0 || !available()) return;
    uint16_t be = uint16_t(((vddIndex & 0xFF) << 8) | ((vddIndex >> 8) & 0xFF));  // driver expects big-endian
    ioctl(VDD_IOCTL_REMOVE, &be, sizeof(be));
    ioctl(VDD_IOCTL_UPDATE, nullptr, 0);
}

bool ParsecVdd::setMode(const std::wstring& device, int width, int height, int hz) {
    // Never touch the primary (built-in) display's mode.
    MONITORINFOEXW pm{};
    pm.cbSize = sizeof(pm);
    GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &pm);
    if (_wcsicmp(pm.szDevice, device.c_str()) == 0) {
        qlog("refusing to change the mode of the primary display %s", narrow(device).c_str());
        return false;
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    dm.dmPelsWidth = DWORD(width);
    dm.dmPelsHeight = DWORD(height);
    dm.dmDisplayFrequency = DWORD(hz);
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    LONG r = ChangeDisplaySettingsExW(device.c_str(), &dm, nullptr, CDS_UPDATEREGISTRY | CDS_GLOBAL, nullptr);
    if (r == DISP_CHANGE_SUCCESSFUL) return true;
    // Not in the driver's mode list: report what is available so the user can pick one.
    qlog("Parsec VDD: %dx%d@%d not supported by %s (code %ld). Available:", width, height, hz, narrow(device).c_str(), r);
    DEVMODEW m{};
    m.dmSize = sizeof(m);
    std::set<std::pair<DWORD, DWORD>> seen;
    for (DWORD i = 0; EnumDisplaySettingsW(device.c_str(), i, &m); i++)
        if (seen.insert({m.dmPelsWidth, m.dmPelsHeight}).second) qlog("  %lux%lu", m.dmPelsWidth, m.dmPelsHeight);
    // Fall back to the available mode closest in pixel count.
    DWORD bw = 0, bh = 0;
    double best = 1e18;
    for (auto [w, h] : seen) {
        double d = std::fabs(double(w) * h - double(width) * height);
        if (d < best) { best = d; bw = w; bh = h; }
    }
    if (!bw) return false;
    dm.dmPelsWidth = bw;
    dm.dmPelsHeight = bh;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    return ChangeDisplaySettingsExW(device.c_str(), &dm, nullptr, CDS_UPDATEREGISTRY | CDS_GLOBAL, nullptr) == DISP_CHANGE_SUCCESSFUL;
}
