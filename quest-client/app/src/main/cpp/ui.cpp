#include "ui.h"

#include <android/log.h>
#include <android/native_window_jni.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/stb_truetype.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "QVD", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "QVD", __VA_ARGS__)

namespace ui {

// ---------------------------------------------------------------- Font

bool Font::load(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { LOGE("font %s not found", path); return false; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data_.resize(size_t(n));
    fread(data_.data(), 1, size_t(n), f);
    fclose(f);
    auto* info = new stbtt_fontinfo;
    int offset = stbtt_GetFontOffsetForIndex(data_.data(), 0);  // .ttc index 0 = Japanese for Noto CJK
    if (offset < 0 || !stbtt_InitFont(info, data_.data(), offset)) {
        LOGE("font %s could not be parsed", path);
        delete info;
        data_.clear();
        return false;
    }
    info_ = std::shared_ptr<void>(info, [](void* p) { delete static_cast<stbtt_fontinfo*>(p); });
    return true;
}

static std::vector<uint32_t> decodeUtf8(const std::string& s) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < s.size();) {
        uint8_t c = uint8_t(s[i]);
        uint32_t cp;
        int n;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; n = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; n = 3; }
        else { cp = c & 0x07; n = 4; }
        for (int k = 1; k < n && i + k < s.size(); k++) cp = (cp << 6) | (uint8_t(s[i + k]) & 0x3F);
        out.push_back(cp);
        i += size_t(n);
    }
    return out;
}

const Font::Glyph& Font::glyph(uint32_t cp, float px) {
    auto key = std::make_pair(cp, int(px));
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    auto* info = static_cast<stbtt_fontinfo*>(info_.get());
    float scale = stbtt_ScaleForPixelHeight(info, px);
    Glyph g;
    int adv, lsb;
    stbtt_GetCodepointHMetrics(info, int(cp), &adv, &lsb);
    g.advance = int(std::lround(adv * scale));
    unsigned char* bm = stbtt_GetCodepointBitmap(info, scale, scale, int(cp), &g.w, &g.h, &g.xoff, &g.yoff);
    if (bm) {
        g.bitmap.assign(bm, bm + g.w * g.h);
        stbtt_FreeBitmap(bm, nullptr);
    }
    return cache_.emplace(key, std::move(g)).first->second;
}

int Font::draw(Canvas& c, int x, int y, const std::string& utf8, float px, uint32_t color) {
    if (!loaded()) return 0;
    auto* info = static_cast<stbtt_fontinfo*>(info_.get());
    int ascent, descent, gap;
    stbtt_GetFontVMetrics(info, &ascent, &descent, &gap);
    int baseline = y + int(std::lround(ascent * stbtt_ScaleForPixelHeight(info, px)));
    int pen = x;
    for (uint32_t cp : decodeUtf8(utf8)) {
        const Glyph& g = glyph(cp, px);
        for (int gy = 0; gy < g.h; gy++)
            for (int gx = 0; gx < g.w; gx++) {
                uint8_t a = g.bitmap[size_t(gy * g.w + gx)];
                if (a) c.blendPixel(pen + g.xoff + gx, baseline + g.yoff + gy, color, a);
            }
        pen += g.advance;
    }
    return pen - x;
}

int Font::measure(const std::string& utf8, float px) {
    if (!loaded()) return 0;
    int w = 0;
    for (uint32_t cp : decodeUtf8(utf8)) w += glyph(cp, px).advance;
    return w;
}

// ---------------------------------------------------------------- Canvas

void Canvas::clear(uint32_t c) { std::fill(px_.begin(), px_.end(), c); }

void Canvas::fill(const Rect& r, uint32_t c) {
    int x0 = std::max(0, r.x), y0 = std::max(0, r.y);
    int x1 = std::min(w_, r.x + r.w), y1 = std::min(h_, r.y + r.h);
    for (int y = y0; y < y1; y++) std::fill(px_.begin() + y * w_ + x0, px_.begin() + y * w_ + x1, c);
}

void Canvas::blendPixel(int x, int y, uint32_t c, uint8_t coverage) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_ || coverage == 0) return;
    uint32_t& d = px_[size_t(y * w_ + x)];
    // premultiplied "source over", with the source scaled by coverage
    auto ch = [](uint32_t v, int s) { return int((v >> s) & 0xFF); };
    int sa = ch(c, 24) * coverage / 255;
    int out[4];
    for (int k = 0; k < 4; k++) {
        int s = ch(c, k * 8) * coverage / 255;
        out[k] = s + ch(d, k * 8) * (255 - sa) / 255;
    }
    d = uint32_t(out[0]) | uint32_t(out[1]) << 8 | uint32_t(out[2]) << 16 | uint32_t(out[3]) << 24;
}

void Canvas::roundRect(const Rect& r, int radius, uint32_t c) {
    radius = std::min(radius, std::min(r.w, r.h) / 2);
    const bool opaque = (c >> 24) == 0xFF;
    for (int y = r.y; y < r.y + r.h; y++) {
        const bool cornerRow = y < r.y + radius || y >= r.y + r.h - radius;
        if (!cornerRow) {
            // Straight band: a plain span (blend only if translucent).
            if (opaque) fill({r.x, y, r.w, 1}, c);
            else for (int x = r.x; x < r.x + r.w; x++) blendPixel(x, y, c, 255);
            continue;
        }
        for (int x = r.x; x < r.x + r.w; x++) {
            if (x >= r.x + radius && x < r.x + r.w - radius) {
                // between the two corners of a corner row: still fully covered
                if (opaque && y >= 0 && y < h_ && x >= 0 && x < w_) px_[size_t(y * w_ + x)] = c;
                else blendPixel(x, y, c, 255);
                continue;
            }
            // distance outside the rounded corner, for anti-aliased edges
            float dx = std::max({float(r.x + radius - x - 0.5f), 0.f, float(x + 0.5f - (r.x + r.w - radius))});
            float dy = std::max({float(r.y + radius - y - 0.5f), 0.f, float(y + 0.5f - (r.y + r.h - radius))});
            float d = std::sqrt(dx * dx + dy * dy) - float(radius);
            float cov = std::clamp(0.5f - d, 0.f, 1.f);
            if (cov > 0) blendPixel(x, y, c, uint8_t(cov * 255));
        }
    }
}

void Canvas::frame(const Rect& r, int t, uint32_t c) {
    fill({r.x, r.y, r.w, t}, c);
    fill({r.x, r.y + r.h - t, r.w, t}, c);
    fill({r.x, r.y, t, r.h}, c);
    fill({r.x + r.w - t, r.y, t, r.h}, c);
}

void Canvas::circle(float cx, float cy, float radius, uint32_t c) {
    for (int y = int(cy - radius - 1); y <= int(cy + radius + 1); y++)
        for (int x = int(cx - radius - 1); x <= int(cx + radius + 1); x++) {
            float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy) - radius;
            float cov = std::clamp(0.5f - d, 0.f, 1.f);
            if (cov > 0) blendPixel(x, y, c, uint8_t(cov * 255));
        }
}

// ---------------------------------------------------------------- Overlay

bool Overlay::create(XrSession session, PFN_xrCreateSwapchainAndroidSurfaceKHR createFn, JNIEnv* env, int w, int h) {
    XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    sci.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    sci.width = uint32_t(w);
    sci.height = uint32_t(h);
    jobject surface = nullptr;
    if (XR_FAILED(createFn(session, &sci, &swapchain_, &surface)) || !surface) {
        LOGE("overlay swapchain %dx%d failed", w, h);
        return false;
    }
    surface_ = env->NewGlobalRef(surface);
    window_ = ANativeWindow_fromSurface(env, surface_);
    ANativeWindow_setBuffersGeometry(window_, w, h, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM);
    canvas.resize(w, h);
    dirty = true;
    return true;
}

void Overlay::destroy(JNIEnv* env) {
    if (window_) ANativeWindow_release(window_);
    if (surface_) env->DeleteGlobalRef(surface_);
    if (swapchain_) xrDestroySwapchain(swapchain_);
    window_ = nullptr;
    surface_ = nullptr;
    swapchain_ = XR_NULL_HANDLE;
}

void Overlay::upload() {
    if (!dirty || !window_) return;
    ANativeWindow_Buffer buf;
    if (ANativeWindow_lock(window_, &buf, nullptr) != 0) return;
    auto* dst = static_cast<uint8_t*>(buf.bits);
    const int rows = std::min(buf.height, canvas.height());
    const int cols = std::min(buf.width, canvas.width());
    for (int y = 0; y < rows; y++) {
        memcpy(dst + size_t(y) * buf.stride * 4, canvas.data() + size_t(y) * canvas.width(), size_t(cols) * 4);
    }
    ANativeWindow_unlockAndPost(window_);
    dirty = false;
}

}  // namespace ui
