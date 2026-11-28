#include "capture.h"

#include <algorithm>
#include <chrono>
#include <cstring>

bool DesktopCapture::start(const std::wstring& gdiName, FrameFn onFrame) {
    gdiName_ = gdiName;
    onFrame_ = std::move(onFrame);
    // Find the adapter/output for this monitor.
    Com<IDXGIFactory1> factory;
    QCHECK(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.put())));
    Com<IDXGIAdapter1> adapter;
    for (UINT ai = 0; !output_ && factory->EnumAdapters1(ai, adapter.put()) != DXGI_ERROR_NOT_FOUND; ai++) {
        Com<IDXGIOutput> out;
        for (UINT oi = 0; adapter->EnumOutputs(oi, out.put()) != DXGI_ERROR_NOT_FOUND; oi++) {
            DXGI_OUTPUT_DESC d;
            out->GetDesc(&d);
            if (_wcsicmp(d.DeviceName, gdiName.c_str()) == 0) {
                rect_ = d.DesktopCoordinates;
                output_ = out.as<IDXGIOutput1>();
                break;
            }
        }
        if (output_) break;
    }
    if (!output_) { qlog("capture: no DXGI output for %s", narrow(gdiName).c_str()); return false; }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    QCHECK(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                             levels, 2, D3D11_SDK_VERSION, device_.put(), nullptr, ctx_.put()));
    // The Media Foundation encoder uses the same device from its own thread.
    if (auto mt = device_.as<ID3D10Multithread>()) mt->SetMultithreadProtected(TRUE);
    if (!createDuplication()) return false;

    DXGI_ADAPTER_DESC1 ad;
    adapter->GetDesc1(&ad);
    qlog("capture: %s %dx%d on %s", narrow(gdiName).c_str(), width_, height_, narrow(ad.Description).c_str());
    running_ = true;
    thread_ = std::thread([this] { loop(); });
    return true;
}

bool DesktopCapture::createDuplication() {
    dup_.reset();
    HRESULT h = output_->DuplicateOutput(device_.get(), dup_.put());
    if (FAILED(h)) { qlog("capture: DuplicateOutput failed %s", hr(h).c_str()); return false; }
    DXGI_OUTDUPL_DESC dd;
    dup_->GetDesc(&dd);
    if (int(dd.ModeDesc.Width) != width_ || int(dd.ModeDesc.Height) != height_ || !desktop_) {
        width_ = int(dd.ModeDesc.Width);
        height_ = int(dd.ModeDesc.Height);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = UINT(width_);
        td.Height = UINT(height_);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        QCHECK(device_->CreateTexture2D(&td, nullptr, desktop_.put()));
        QCHECK(device_->CreateTexture2D(&td, nullptr, out_.put()));
        haveFrame_ = false;
    }
    return true;
}

void DesktopCapture::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    dup_.reset();
}

void DesktopCapture::repeatLastFrame() { repeat_ = true; }

void DesktopCapture::setDrawPointer(bool on) {
    if (drawPointer_.exchange(on) != on) repeat_ = true;  // re-send the picture with/without the pointer
}

void DesktopCapture::loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (running_) {
        if (!dup_) {
            // Lost (mode change, secure desktop, UAC...): retry until the desktop is back.
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            createDuplication();
            continue;
        }
        DXGI_OUTDUPL_FRAME_INFO fi;
        Com<IDXGIResource> res;
        // Right after a change wait only 2 ms before pushing a flush frame (Intel's encoder holds one frame).
        HRESULT h = dup_->AcquireNextFrame(flushRepeats_ > 0 ? 2 : 16, &fi, res.put());
        if (h == DXGI_ERROR_WAIT_TIMEOUT) {
            // Some hardware encoders (e.g. Intel's MFT) keep one frame inside until the next input. When the screen
            // stops changing, push the same picture again (nearly free to encode) so the last real one comes out.
            bool flush = flushRepeats_ > 0;
            if (flush) flushRepeats_--;
            if ((repeat_.exchange(false) || flush) && haveFrame_) {
                repeatFrames++;
                compose(nowUs());
            }
            continue;
        }
        if (h == DXGI_ERROR_ACCESS_LOST || h == DXGI_ERROR_INVALID_CALL) { dup_.reset(); continue; }
        if (FAILED(h)) { qlog("capture: AcquireNextFrame %s", hr(h).c_str()); dup_.reset(); continue; }
        uint64_t t = nowUs();
        bool desktopChanged = fi.LastPresentTime.QuadPart != 0 || fi.AccumulatedFrames > 0;
        if (desktopChanged) {
            if (auto tex = res.as<ID3D11Texture2D>()) {
                ctx_->CopyResource(desktop_.get(), tex.get());
                haveFrame_ = true;
            }
        }
        updatePointerShape(fi);
        dup_->ReleaseFrame();
        bool pointerMoved = fi.LastMouseUpdateTime.QuadPart != 0 && drawPointer_;
        if (haveFrame_ && (desktopChanged || pointerMoved || repeat_.exchange(false))) {
            realFrames++;
            compose(t);
            flushRepeats_ = 2;
        }
    }
}

void DesktopCapture::updatePointerShape(const DXGI_OUTDUPL_FRAME_INFO& fi) {
    if (fi.LastMouseUpdateTime.QuadPart != 0) {
        pointerVisible_ = fi.PointerPosition.Visible != 0;
        pointerPos_ = fi.PointerPosition.Position;
    }
    if (fi.PointerShapeBufferSize == 0) return;
    shape_.resize(fi.PointerShapeBufferSize);
    UINT need = 0;
    if (FAILED(dup_->GetFramePointerShape(UINT(shape_.size()), shape_.data(), &need, &shapeInfo_))) { shape_.clear(); return; }
    emitShape();
}

/// Converts the DXGI pointer shape to premultiplied RGBA. Inverting (XOR) pixels can't be expressed with alpha,
/// so they become opaque black, which reads well on the usual light backgrounds.
void DesktopCapture::emitShape() {
    if (!onShape || shape_.empty()) return;
    const bool mono = shapeInfo_.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    const int w = int(shapeInfo_.Width), h = int(mono ? shapeInfo_.Height / 2 : shapeInfo_.Height);
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return;
    std::vector<uint8_t> out(size_t(w) * h * 4, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t* o = &out[(size_t(y) * w + x) * 4];
            uint32_t argb = 0;  // straight-alpha 0xAARRGGBB
            if (mono) {
                const uint8_t bit = uint8_t(0x80 >> (x % 8));
                bool andBit = shape_[size_t(y) * shapeInfo_.Pitch + x / 8] & bit;
                bool xorBit = shape_[size_t(y + h) * shapeInfo_.Pitch + x / 8] & bit;
                if (!andBit) argb = xorBit ? 0xFFFFFFFFu : 0xFF000000u;
                else if (xorBit) argb = 0xFF000000u;  // invert
            } else {
                uint32_t s = reinterpret_cast<const uint32_t*>(shape_.data() + size_t(y) * shapeInfo_.Pitch)[x];
                if (shapeInfo_.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) argb = s;
                else if (!(s >> 24)) argb = s | 0xFF000000u;          // masked colour: replace
                else if (s & 0xFFFFFFu) argb = 0xFF000000u;           // XOR with a colour: invert-ish
            }
            uint32_t a = argb >> 24;
            o[0] = uint8_t(((argb >> 16) & 0xFF) * a / 255);
            o[1] = uint8_t(((argb >> 8) & 0xFF) * a / 255);
            o[2] = uint8_t((argb & 0xFF) * a / 255);
            o[3] = uint8_t(a);
        }
    }
    onShape(std::move(out), w, h, int(shapeInfo_.HotSpot.x), int(shapeInfo_.HotSpot.y));
}

/// out = desktop + pointer. The pointer is blended on the CPU over a small staging copy of its area.
void DesktopCapture::compose(uint64_t t) {
    ctx_->CopyResource(out_.get(), desktop_.get());
    if (drawPointer_ && pointerVisible_ && !shape_.empty()) {
        const bool mono = shapeInfo_.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
        int cw = int(shapeInfo_.Width), ch = int(mono ? shapeInfo_.Height / 2 : shapeInfo_.Height);
        int x0 = std::max(0, int(pointerPos_.x)), y0 = std::max(0, int(pointerPos_.y));
        int x1 = std::min(width_, int(pointerPos_.x) + cw), y1 = std::min(height_, int(pointerPos_.y) + ch);
        if (x1 > x0 && y1 > y0) {
            D3D11_TEXTURE2D_DESC sd{};
            if (cursorStage_) cursorStage_->GetDesc(&sd);
            if (!cursorStage_ || int(sd.Width) < cw || int(sd.Height) < ch) {
                D3D11_TEXTURE2D_DESC td{};
                td.Width = UINT(std::max(cw, 64));
                td.Height = UINT(std::max(ch, 64));
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_STAGING;
                td.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
                cursorStage_.reset();
                device_->CreateTexture2D(&td, nullptr, cursorStage_.put());
            }
            D3D11_BOX box{UINT(x0), UINT(y0), 0, UINT(x1), UINT(y1), 1};
            ctx_->CopySubresourceRegion(cursorStage_.get(), 0, 0, 0, 0, desktop_.get(), 0, &box);
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ctx_->Map(cursorStage_.get(), 0, D3D11_MAP_READ_WRITE, 0, &m))) {
                const int sx = x0 - pointerPos_.x, sy = y0 - pointerPos_.y;
                for (int y = 0; y < y1 - y0; y++) {
                    auto* dst = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(m.pData) + size_t(y) * m.RowPitch);
                    for (int x = 0; x < x1 - x0; x++) {
                        int px = sx + x, py = sy + y;
                        uint32_t& d = dst[x];
                        if (mono) {
                            const uint8_t* row = shape_.data() + size_t(py) * shapeInfo_.Pitch;
                            const uint8_t bit = uint8_t(0x80 >> (px % 8));
                            bool andBit = row[px / 8] & bit;
                            bool xorBit = (shape_.data() + size_t(py + ch) * shapeInfo_.Pitch)[px / 8] & bit;
                            uint32_t v = (andBit ? d : 0xFF000000u) ^ (xorBit ? 0x00FFFFFFu : 0u);
                            d = v | 0xFF000000u;
                        } else {
                            uint32_t s = reinterpret_cast<const uint32_t*>(shape_.data() + size_t(py) * shapeInfo_.Pitch)[px];
                            if (shapeInfo_.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
                                uint32_t a = s >> 24;
                                auto ch8 = [&](int sh) { return (((s >> sh) & 0xFF) * a + ((d >> sh) & 0xFF) * (255 - a)) / 255; };
                                d = 0xFF000000u | ch8(16) << 16 | ch8(8) << 8 | ch8(0);
                            } else {  // masked colour: alpha 0 = replace, 0xFF = XOR
                                d = ((s >> 24) ? (d ^ s) : s) | 0xFF000000u;
                            }
                        }
                    }
                }
                ctx_->Unmap(cursorStage_.get(), 0);
                D3D11_BOX src{0, 0, 0, UINT(x1 - x0), UINT(y1 - y0), 1};
                ctx_->CopySubresourceRegion(out_.get(), 0, UINT(x0), UINT(y0), 0, cursorStage_.get(), 0, &src);
            }
        }
    }
    onFrame_(out_.get(), t);
}

std::wstring primaryMonitorName(int& w, int& h) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    GetMonitorInfoW(mon, &mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    w = int(dm.dmPelsWidth);
    h = int(dm.dmPelsHeight);
    return mi.szDevice;
}

static BOOL CALLBACK collectMonitor(HMONITOR mon, HDC, LPRECT, LPARAM lp) {
    auto* out = reinterpret_cast<std::vector<MonitorInfo>*>(lp);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi) || (mi.dwFlags & MONITORINFOF_PRIMARY)) return TRUE;
    // Skip Parsec virtual displays: those are managed by the VDD path.
    DISPLAY_DEVICEW md{sizeof(md)};
    for (DWORD j = 0; EnumDisplayDevicesW(mi.szDevice, j, &md, 0); j++)
        if (wcsstr(md.DeviceID, L"PSCCDD0")) return TRUE;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    out->push_back({mi.szDevice, int(dm.dmPosition.x), int(dm.dmPelsWidth), int(dm.dmPelsHeight)});
    return TRUE;
}

std::vector<MonitorInfo> secondaryMonitors() {
    std::vector<MonitorInfo> v;
    EnumDisplayMonitors(nullptr, nullptr, collectMonitor, LPARAM(&v));
    std::sort(v.begin(), v.end(), [](const MonitorInfo& a, const MonitorInfo& b) { return a.x < b.x; });
    if (v.size() > 4) v.resize(4);
    return v;
}

void logDisplayDevices() {
    DISPLAY_DEVICEW ad{sizeof(ad)};
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &ad, 0); i++) {
        DISPLAY_DEVICEW md{sizeof(md)};
        bool hasMonitor = EnumDisplayDevicesW(ad.DeviceName, 0, &md, 0) != 0;
        qlog("display device %s: %s%s%s monitor=%s", narrow(ad.DeviceName).c_str(), narrow(ad.DeviceString).c_str(),
             (ad.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ? " [desktop]" : "",
             (ad.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) ? " [primary]" : "",
             hasMonitor ? narrow(md.DeviceString).c_str() : "(none)");
        ad = DISPLAY_DEVICEW{sizeof(ad)};
    }
}

bool extendDesktop() {
    // Same as Win+P "Extend": turns a duplicated / disconnected-from-desktop monitor into its own screen.
    LONG r = SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND);
    qlog("switching Windows to 'Extend these displays': %s", r == ERROR_SUCCESS ? "ok" : std::to_string(r).c_str());
    return r == ERROR_SUCCESS;
}
