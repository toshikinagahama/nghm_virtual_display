// CPU-drawn overlays (settings panel, buttons, cursor, laser, grab highlight).
//
// Each overlay is an OpenXR Android surface swapchain that we fill with ANativeWindow_lock(), so no GL
// renderer is needed: the compositor draws it as a quad/cylinder layer like the video screens.
#pragma once
#include <android/native_window.h>
#include <jni.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <EGL/egl.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ui {

// Premultiplied RGBA packed as little-endian 0xAABBGGRR (byte order R,G,B,A).
inline uint32_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return uint32_t(r * a / 255) | uint32_t(g * a / 255) << 8 | uint32_t(b * a / 255) << 16 | uint32_t(a) << 24;
}

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

class Font {
public:
    bool load(const char* path);
    bool loaded() const { return !data_.empty(); }
    /// Draws UTF-8 text with its baseline-top at y. Returns the advance width.
    int draw(class Canvas& c, int x, int y, const std::string& utf8, float px, uint32_t color);
    int measure(const std::string& utf8, float px);

private:
    struct Glyph {
        int w = 0, h = 0, xoff = 0, yoff = 0, advance = 0;
        std::vector<uint8_t> bitmap;
    };
    const Glyph& glyph(uint32_t cp, float px);
    std::vector<uint8_t> data_;
    std::shared_ptr<void> info_;  // stbtt_fontinfo
    std::map<std::pair<uint32_t, int>, Glyph> cache_;
};

class Canvas {
public:
    Canvas(int w = 0, int h = 0) { resize(w, h); }
    void resize(int w, int h) { w_ = w; h_ = h; px_.assign(size_t(w) * h, 0); }
    int width() const { return w_; }
    int height() const { return h_; }
    uint32_t* data() { return px_.data(); }

    void clear(uint32_t c);
    void fill(const Rect& r, uint32_t c);
    void roundRect(const Rect& r, int radius, uint32_t c);
    void frame(const Rect& r, int thickness, uint32_t c);
    void circle(float cx, float cy, float radius, uint32_t c);
    void blendPixel(int x, int y, uint32_t c, uint8_t coverage);

private:
    int w_ = 0, h_ = 0;
    std::vector<uint32_t> px_;
};

/// A CPU canvas shown as a composition layer.
class Overlay {
public:
    bool create(XrSession session, PFN_xrCreateSwapchainAndroidSurfaceKHR createFn, JNIEnv* env, int w, int h);
    void destroy(JNIEnv* env);
    bool valid() const { return swapchain_ != XR_NULL_HANDLE && window_; }
    /// Copies the canvas to the surface if it changed since the last upload.
    void upload();

    Canvas canvas;
    bool dirty = true;
    XrSwapchain swapchain() const { return swapchain_; }
    int width() const { return canvas.width(); }
    int height() const { return canvas.height(); }

private:
    XrSwapchain swapchain_ = XR_NULL_HANDLE;
    jobject surface_ = nullptr;
    ANativeWindow* window_ = nullptr;
};

}  // namespace ui
