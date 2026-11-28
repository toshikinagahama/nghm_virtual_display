// Captures one monitor with DXGI Desktop Duplication (GPU textures, only when something changes),
// and composites the mouse pointer, which duplication delivers separately.
#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "common.h"

class DesktopCapture {
public:
    using FrameFn = std::function<void(ID3D11Texture2D* bgra, uint64_t captureUs)>;
    ~DesktopCapture() { stop(); }

    /// gdiName: "\\\\.\\DISPLAYn". Creates the D3D11 device on the adapter that owns that output.
    bool start(const std::wstring& gdiName, FrameFn onFrame);
    void stop();
    /// Re-deliver the last frame (e.g. for a keyframe while the screen is static).
    void repeatLastFrame();

    /// false: leave the pointer out of the video (the Quest draws it from CURSOR messages).
    void setDrawPointer(bool on);
    /// Called on the capture thread with each new pointer shape: premultiplied RGBA (R,G,B,A bytes).
    using ShapeFn = std::function<void(std::vector<uint8_t>&& rgba, int w, int h, int hotX, int hotY)>;
    ShapeFn onShape;
    /// This monitor's rectangle in virtual-desktop (physical) pixels.
    RECT desktopRect() const { return rect_; }

    ID3D11Device* device() const { return device_.get(); }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    bool createDuplication();
    void loop();
    void updatePointerShape(const DXGI_OUTDUPL_FRAME_INFO& fi);
    void compose(uint64_t t);
    void emitShape();

    std::wstring gdiName_;
    FrameFn onFrame_;
    Com<ID3D11Device> device_;
    Com<ID3D11DeviceContext> ctx_;
    Com<IDXGIOutput1> output_;
    Com<IDXGIOutputDuplication> dup_;
    Com<ID3D11Texture2D> desktop_, out_, cursorStage_;
    int width_ = 0, height_ = 0;
    RECT rect_{};
    std::atomic<bool> drawPointer_{true};
    std::thread thread_;
    std::atomic<bool> running_{false}, repeat_{false};
    int flushRepeats_ = 0;  // re-send the last frame a couple of times so encoders that hold one frame let it out
public:
    std::atomic<int> realFrames{0}, repeatFrames{0};  // for the log: desktop changes vs flush repeats
    bool haveFrame_ = false;

    // pointer
    std::vector<uint8_t> shape_;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO shapeInfo_{};
    bool pointerVisible_ = false;
    POINT pointerPos_{};
};

/// GDI device name of the primary monitor and its pixel size.
std::wstring primaryMonitorName(int& w, int& h);

struct MonitorInfo {
    std::wstring name;  // "\\.\DISPLAYn"
    int x = 0, width = 0, height = 0;
};
/// Monitors other than the primary one (e.g. HDMI dummy plugs), left to right. Parsec virtual displays excluded.
std::vector<MonitorInfo> secondaryMonitors();
void logDisplayDevices();  // every adapter output + attached monitor, for the log
bool extendDesktop();      // Win+P "Extend"; no admin rights needed
