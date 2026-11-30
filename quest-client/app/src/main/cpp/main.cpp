// Quest Virtual Display — OpenXR client.
//
// Each PC display is decoded by AMediaCodec straight into an OpenXR Android surface swapchain and
// shown as a quad (flat) or cylinder (curved) composition layer. No GL rendering of our own: the
// runtime compositor samples the video surface directly, which gives the sharpest text.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <unistd.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <array>
#include <functional>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "audio.h"
#include "decoder.h"
#include "json.h"
#include "net.h"
#include "qvd_protocol.h"
#include "ui.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "QVD", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "QVD", __VA_ARGS__)
#define XR_CHECK(x)                                                    \
    do {                                                               \
        XrResult _r = (x);                                             \
        if (XR_FAILED(_r)) { LOGE("%s failed: %d", #x, _r); return false; } \
    } while (0)

namespace {

// ---------------------------------------------------------------- config

struct DisplayConfig {
    int id = 0;
    int width = 2560, height = 1440, fps = 60;
    std::string codec = "hevc";
    std::string shape = "curved";
    float widthM = 1.2f, distanceM = 1.0f, radiusM = 1.0f;
    float yawDeg = 0, pitchDeg = 0, heightM = 0;

    bool sameVideo(const DisplayConfig& o) const {
        return width == o.width && height == o.height && codec == o.codec;
    }
};

struct AppConfig {
    bool passthrough = true;
    bool mirror = false;               // mirroring the Mac's screen instead of extended displays
    bool fixedDisplays = false;        // screens come from physical monitors: no add/remove
    std::string notice;                // message from the host (e.g. why a setting could not be applied)
    std::string audioOutput = "mac";  // "mac" | "quest"
    bool handInput = true;             // hand tracking as a pointer (pinch); off saves battery
    bool powerSave = false;            // 72 Hz + power-savings CPU/GPU levels
    bool laserAlways = false;          // always draw the pointer laser
    bool sensorStream = false;         // stream head/controller/hand data to the PC
    std::vector<DisplayConfig> displays;
};

std::optional<AppConfig> parseConfig(const std::vector<uint8_t>& payload) {
    json::Value v;
    if (!json::parse(std::string(payload.begin(), payload.end()), v)) return std::nullopt;
    AppConfig c;
    c.passthrough = v["background"].string("passthrough") != "dark";
    c.audioOutput = v["audioOutput"].string("mac");
    c.mirror = v["mode"].string("extended") == "mirror";
    c.fixedDisplays = v["fixedDisplays"].boolean(false);  // Windows sets it in mirror mode; the Mac adds extended screens
    c.notice = v["notice"].string();
    c.handInput = v["handInput"].boolean(true);
    c.powerSave = v["powerSave"].boolean(false);
    c.laserAlways = v["laserAlways"].boolean(false);
    c.sensorStream = v["sensorStream"].boolean(false);
    for (const auto& d : v["displays"].arr) {
        DisplayConfig dc;
        dc.id = int(d["id"].number(double(c.displays.size())));
        dc.width = int(d["width"].number(2560));
        dc.height = int(d["height"].number(1440));
        dc.fps = int(d["fps"].number(60));
        dc.codec = d["codec"].string("hevc");
        dc.shape = d["shape"].string("curved");
        dc.widthM = float(d["widthM"].number(1.2));
        dc.distanceM = float(d["distanceM"].number(1.0));
        dc.radiusM = float(d["radiusM"].number(1.0));
        dc.yawDeg = float(d["yawDeg"].number(0));
        dc.pitchDeg = float(d["pitchDeg"].number(0));
        dc.heightM = float(d["heightM"].number(0));
        if (dc.id >= 0 && dc.id < qvd::kMaxDisplays) c.displays.push_back(dc);
    }
    return c;
}

// ---------------------------------------------------------------- math

XrQuaternionf quatMul(XrQuaternionf a, XrQuaternionf b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
XrQuaternionf quatAxis(float x, float y, float z, float rad) {
    float s = std::sin(rad / 2);
    return {x * s, y * s, z * s, std::cos(rad / 2)};
}
XrVector3f rotate(XrQuaternionf q, XrVector3f v) {
    // v' = q * v * q^-1
    XrQuaternionf p{v.x, v.y, v.z, 0};
    XrQuaternionf qi{-q.x, -q.y, -q.z, q.w};
    XrQuaternionf r = quatMul(quatMul(q, p), qi);
    return {r.x, r.y, r.z};
}
constexpr float kDeg = float(M_PI / 180.0);

XrVector3f add(XrVector3f a, XrVector3f b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
XrVector3f sub(XrVector3f a, XrVector3f b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
XrVector3f mul(XrVector3f a, float k) { return {a.x * k, a.y * k, a.z * k}; }
float dot(XrVector3f a, XrVector3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
XrVector3f cross(XrVector3f a, XrVector3f b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(XrVector3f a) { return std::sqrt(dot(a, a)); }
XrVector3f normalize(XrVector3f a) { float l = length(a); return l > 1e-6f ? mul(a, 1 / l) : XrVector3f{0, 0, -1}; }
XrQuaternionf conj(XrQuaternionf q) { return {-q.x, -q.y, -q.z, q.w}; }

/// Rotation whose local X/Y/Z axes map to the given orthonormal world axes.
XrQuaternionf quatFromAxes(XrVector3f x, XrVector3f y, XrVector3f z) {
    float tr = x.x + y.y + z.z;
    XrQuaternionf q;
    if (tr > 0) {
        float s = std::sqrt(tr + 1) * 2;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, s / 4};
    } else if (x.x > y.y && x.x > z.z) {
        float s = std::sqrt(1 + x.x - y.y - z.z) * 2;
        q = {s / 4, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    } else if (y.y > z.z) {
        float s = std::sqrt(1 + y.y - x.x - z.z) * 2;
        q = {(y.x + x.y) / s, s / 4, (z.y + y.z) / s, (z.x - x.z) / s};
    } else {
        float s = std::sqrt(1 + z.z - x.x - y.y) * 2;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, s / 4, (x.y - y.x) / s};
    }
    return q;
}

/// Orientation of a layer at `pos` whose front (+Z) faces `eye`, kept upright.
XrQuaternionf faceTowards(XrVector3f pos, XrVector3f eye) {
    XrVector3f z = normalize(sub(eye, pos));
    XrVector3f x = normalize(cross({0, 1, 0}, z));
    return quatFromAxes(x, cross(z, x), z);
}

// ---------------------------------------------------------------- app state

struct Screen {
    DisplayConfig cfg;
    XrSwapchain swapchain = XR_NULL_HANDLE;
    jobject surface = nullptr;  // global ref
    ANativeWindow* window = nullptr;
    std::shared_ptr<Decoder> decoder;
};

struct App {
    android_app* android = nullptr;
    JNIEnv* env = nullptr;

    // EGL (only needed because OpenXR sessions require a graphics binding)
    EGLDisplay eglDisplay = EGL_NO_DISPLAY;
    EGLConfig eglConfig = nullptr;
    EGLContext eglContext = EGL_NO_CONTEXT;
    EGLSurface eglSurface = EGL_NO_SURFACE;

    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace localSpace = XR_NULL_HANDLE;
    XrSpace viewSpace = XR_NULL_HANDLE;
    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    bool sessionRunning = false;
    std::set<std::string> enabledExts;
    bool has(const char* e) const { return enabledExts.count(e) > 0; }

    PFN_xrCreateSwapchainAndroidSurfaceKHR xrCreateSwapchainAndroidSurfaceKHR = nullptr;

    // Passthrough
    XrPassthroughFB passthrough = XR_NULL_HANDLE;
    XrPassthroughLayerFB passthroughLayer = XR_NULL_HANDLE;
    PFN_xrCreatePassthroughFB xrCreatePassthroughFB = nullptr;
    PFN_xrCreatePassthroughLayerFB xrCreatePassthroughLayerFB = nullptr;
    PFN_xrPassthroughStartFB xrPassthroughStartFB = nullptr;
    PFN_xrPassthroughLayerResumeFB xrPassthroughLayerResumeFB = nullptr;

    // Input / sensors
    XrActionSet actionSet = XR_NULL_HANDLE;
    XrAction gripPose = XR_NULL_HANDLE;
    XrAction gazePose = XR_NULL_HANDLE;
    XrAction recenterAction = XR_NULL_HANDLE;  // thumbstick click on either controller
    XrAction aimPose = XR_NULL_HANDLE;
    XrAction selectAction = XR_NULL_HANDLE;    // trigger
    XrAction grabAction = XR_NULL_HANDLE;      // grip (squeeze)
    XrAction menuAction = XR_NULL_HANDLE;      // left menu button
    XrAction stickAction = XR_NULL_HANDLE;     // thumbstick 2D
    XrSpace aimSpaces[2]{};
    XrPath handPaths[2]{};
    XrSpace gripSpaces[2]{};
    XrSpace gazeSpace = XR_NULL_HANDLE;
    bool eyeGazeSupported = false;
    XrHandTrackerEXT handTrackers[2]{};
    PFN_xrCreateHandTrackerEXT xrCreateHandTrackerEXT = nullptr;
    PFN_xrLocateHandJointsEXT xrLocateHandJointsEXT = nullptr;
    PFN_xrDestroyHandTrackerEXT xrDestroyHandTrackerEXT = nullptr;
    XrVector3f lastHeadVel{};

    // Screens are laid out relative to this pose: the head's position and heading (yaw only)
    // captured when the user puts the headset on or asks to recenter.
    XrPosef anchor{{0, 0, 0, 1}, {0, 0, 0}};
    bool anchorValid = false;
    std::atomic<bool> recenterRequested{true};
    XrTime lastHeadVelTime = 0;

    float refreshHz = 72;
    bool powerSaveOn = false;
    bool sensorStream = false;
    PFN_xrEnumerateDisplayRefreshRatesFB enumRates = nullptr;
    PFN_xrRequestDisplayRefreshRateFB requestRate = nullptr;
    PFN_xrPerfSettingsSetPerformanceLevelEXT setPerfLevel = nullptr;

    // Screens / network
    std::mutex screensMutex;
    std::array<std::shared_ptr<Decoder>, qvd::kMaxDisplays> decoders{};  // read by the network thread
    std::vector<Screen> screens;                                          // main thread only
    bool passthroughOn = true;

    std::mutex configMutex;
    std::optional<AppConfig> pendingConfig;
    std::atomic<bool> sendHello{false};

    // UI
    AppConfig uiConfig;              // last config from the host, shown in the settings panel
    ui::Font font;
    bool overlaysReady = false;
    ui::Overlay panel, gear, highlight, cursor, laser;
    ui::Overlay laserButton;              // "光線 ON/OFF" left of the settings button
    // Host mouse pointer, drawn over the video (CURSOR / CURSOR_SHAPE). Written by the network thread.
    static constexpr int kHostCursorPx = 128;
    ui::Overlay hostCursor;
    struct HostCursor {
        int channel = -1;  // display the pointer is on, -1 = none
        int x = 0, y = 0;
        bool shapeDirty = false;
        int w = 0, h = 0, hotX = 0, hotY = 0;
        std::vector<uint32_t> px;
    };
    std::mutex hostCursorMutex;
    HostCursor hostCursorNet;            // network thread -> main
    int hcW = 0, hcH = 0, hcHotX = 0, hcHotY = 0;  // shape currently in hostCursor (main thread)
    bool panelOpen = false;
    float panelW = 0.62f;                // metres; smaller when opened within reach for touch
    int panelSel = 0;                    // screen whose size/curvature the panel adjusts
    XrPosef panelPose{{0, 0, 0, 1}, {0, 0, -0.8f}};
    struct Button { ui::Rect r; std::function<void()> action; bool enabled = true; };
    std::vector<Button> panelButtons;
    int panelHover = -1;

    struct HandInput {
        bool active = false;          // controller or tracked hand
        bool isHand = false;          // input comes from hand tracking (pinch) rather than a controller
        bool pinching = false;
        XrVector3f origin{}, dir{0, 0, -1};
        bool select = false, grab = false, selectPressed = false, grabPressed = false;
        float stickY = 0;
        // what the ray hits this frame
        enum Target { None, Screen, Panel, Gear, LaserButton } target = None;
        int screen = -1;
        bool onEdge = false;
        bool nearTop = false;         // just outside a screen's upper half: still show the laser
        int nearScreen = -1;          // which screen nearTop refers to
        float nearDist = 0;
        float hitDist = 0, u = 0, v = 0;
        XrVector3f hitPoint{};
        // Direct touch (hand tracking): the index fingertip pokes the settings panel.
        bool hasTip = false;
        XrVector3f tip{};
        bool touchNear = false;       // fingertip is just in front of the panel: it drives hover/press
        bool touching = false;        // fingertip is pressed into the panel
        bool typing = false;          // back of the hand up, low in front: on the keyboard, so no pointer
    } hands[2];
    bool menuPressed = false;

    struct Grab {
        int hand = -1, screenId = -1;
        float startHandDist = 0, startDist = 0;  // hands: push/pull by moving the hand
        float dist = 0;               // controller -> grabbed point
        float offYaw = 0, offPitch = 0;
        float curveRatio = 1;         // radiusM / distanceM, kept while pushing/pulling
        DisplayConfig cfg;            // live layout while dragging
    } grab;
    XrTime lastFrameTime = 0;
    XrTime lastPressTime = 0;  // debounce: pinch detection can flicker and fire several presses

    struct Battery {
        bool valid = false, charging = false;
        int pct = -1, chargeUah = 0;
        float currentMa = 0;  // smoothed; negative = discharging
    } battery;
    ui::Overlay batteryOverlay;
    std::string batteryText;  // what the overlay currently shows

    // Posture from the headset: pitch (looking down) and how far the head moved forward since recenter.
    struct Posture {
        bool valid = false;
        float downDeg = 0;    // smoothed, + = looking down
        float forwardCm = 0;  // smoothed, + = head in front of where it was at recenter
        XrPosef base{{0, 0, 0, 1}, {0, 0, 0}};  // head pose (full orientation) of the reference posture
        bool baseSet = false;                      // reference = first time the headset is worn
        bool resetRequested = false;               // "set reference to now" from the panel
        float neckDeltaDeg = 0;                    // smoothed neck forward tilt relative to the reference
        XrPosef candidate{{0, 0, 0, 1}, {0, 0, 0}};  // reference is taken once the head is still
        XrTime candidateSince = 0;
        XrTime lastDraw = 0;
    } posture;
    ui::Overlay postureOverlay;
    std::string postureText;

    AudioPlayer audio;
    std::atomic<int64_t> lastAudioUs{0};

    Connection conn;
    int framesThisSecond = 0;
    std::chrono::steady_clock::time_point lastStats = std::chrono::steady_clock::now();
};

App gApp;

// ---------------------------------------------------------------- EGL

bool initEGL(App& a) {
    a.eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(a.eglDisplay, nullptr, nullptr);
    const EGLint attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                              EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(a.eglDisplay, attribs, &a.eglConfig, 1, &n) || n == 0) return false;
    const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    a.eglContext = eglCreateContext(a.eglDisplay, a.eglConfig, EGL_NO_CONTEXT, ctxAttribs);
    const EGLint pbAttribs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    a.eglSurface = eglCreatePbufferSurface(a.eglDisplay, a.eglConfig, pbAttribs);
    return a.eglContext != EGL_NO_CONTEXT && eglMakeCurrent(a.eglDisplay, a.eglSurface, a.eglSurface, a.eglContext);
}

// ---------------------------------------------------------------- OpenXR setup

void setPowerSave(App& a, bool on);

bool initInstance(App& a) {
    PFN_xrInitializeLoaderKHR initLoader = nullptr;
    xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", reinterpret_cast<PFN_xrVoidFunction*>(&initLoader));
    if (initLoader) {
        XrLoaderInitInfoAndroidKHR li{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
        li.applicationVM = a.android->activity->vm;
        li.applicationContext = a.android->activity->clazz;
        initLoader(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR*>(&li));
    }

    uint32_t count = 0;
    xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr);
    std::vector<XrExtensionProperties> props(count, {XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(nullptr, count, &count, props.data());
    std::set<std::string> available;
    for (auto& p : props) available.insert(p.extensionName);

    const char* required[] = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
                              XR_KHR_ANDROID_SURFACE_SWAPCHAIN_EXTENSION_NAME, XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME};
    const char* optional[] = {XR_FB_PASSTHROUGH_EXTENSION_NAME, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME,
                              XR_EXT_HAND_TRACKING_EXTENSION_NAME, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME,
                              XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME,
                              XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME, XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME,
                              XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME};
    std::vector<const char*> exts;
    for (auto* e : required) {
        if (!available.count(e)) { LOGE("required extension %s missing", e); return false; }
        exts.push_back(e);
    }
    for (auto* e : optional) if (available.count(e)) exts.push_back(e);
    for (auto* e : exts) a.enabledExts.insert(e);

    XrInstanceCreateInfoAndroidKHR android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    android.applicationVM = a.android->activity->vm;
    android.applicationActivity = a.android->activity->clazz;
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    ci.next = &android;
    strncpy(ci.applicationInfo.applicationName, "QuestVirtualDisplay", XR_MAX_APPLICATION_NAME_SIZE);
    ci.applicationInfo.applicationVersion = 1;
    strncpy(ci.applicationInfo.engineName, "none", XR_MAX_ENGINE_NAME_SIZE);
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = uint32_t(exts.size());
    ci.enabledExtensionNames = exts.data();
    XR_CHECK(xrCreateInstance(&ci, &a.instance));

    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR_CHECK(xrGetSystem(a.instance, &sgi, &a.system));

    if (a.has(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME)) {
        XrSystemEyeGazeInteractionPropertiesEXT eye{XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
        XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
        sp.next = &eye;
        xrGetSystemProperties(a.instance, a.system, &sp);
        a.eyeGazeSupported = eye.supportsEyeGazeInteraction;
    }
    xrGetInstanceProcAddr(a.instance, "xrCreateSwapchainAndroidSurfaceKHR",
                          reinterpret_cast<PFN_xrVoidFunction*>(&a.xrCreateSwapchainAndroidSurfaceKHR));
    LOGI("OpenXR instance ready; eye gaze %s", a.eyeGazeSupported ? "supported" : "not supported");
    return true;
}

bool initSession(App& a) {
    PFN_xrGetOpenGLESGraphicsRequirementsKHR getReqs = nullptr;
    xrGetInstanceProcAddr(a.instance, "xrGetOpenGLESGraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&getReqs));
    XrGraphicsRequirementsOpenGLESKHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    getReqs(a.instance, a.system, &reqs);

    XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    binding.display = a.eglDisplay;
    binding.config = a.eglConfig;
    binding.context = a.eglContext;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &binding;
    sci.systemId = a.system;
    XR_CHECK(xrCreateSession(a.instance, &sci, &a.session));

    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.poseInReferenceSpace.orientation.w = 1;
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;  // origin = head at start; recenter with the Meta button
    XR_CHECK(xrCreateReferenceSpace(a.session, &rs, &a.localSpace));
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XR_CHECK(xrCreateReferenceSpace(a.session, &rs, &a.viewSpace));

    if (a.has(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME)) {
        xrGetInstanceProcAddr(a.instance, "xrEnumerateDisplayRefreshRatesFB", reinterpret_cast<PFN_xrVoidFunction*>(&a.enumRates));
        xrGetInstanceProcAddr(a.instance, "xrRequestDisplayRefreshRateFB", reinterpret_cast<PFN_xrVoidFunction*>(&a.requestRate));
    }
    if (a.has(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME)) {
        xrGetInstanceProcAddr(a.instance, "xrPerfSettingsSetPerformanceLevelEXT", reinterpret_cast<PFN_xrVoidFunction*>(&a.setPerfLevel));
    }
    setPowerSave(a, false);
    return true;
}

/// Power saving: 72 Hz display and CPU/GPU pinned to the power-savings level (decode is done by the
/// dedicated video block, and we draw almost nothing ourselves). Off: 90 Hz, sustained-high levels.
void setPowerSave(App& a, bool on) {
    if (a.enumRates && a.requestRate) {
        uint32_t n = 0;
        a.enumRates(a.session, 0, &n, nullptr);
        std::vector<float> rates(n);
        a.enumRates(a.session, n, &n, rates.data());
        float want = on ? 72.f : 90.f, best = 0;
        for (float r : rates) if (r <= want + 0.5f && r > best) best = r;
        if (best > 0 && XR_SUCCEEDED(a.requestRate(a.session, best))) a.refreshHz = best;
    }
    if (a.setPerfLevel) {
        XrPerfSettingsLevelEXT lvl = on ? XR_PERF_SETTINGS_LEVEL_POWER_SAVINGS_EXT : XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
        a.setPerfLevel(a.session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, lvl);
        a.setPerfLevel(a.session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, lvl);
    }
    a.powerSaveOn = on;
    LOGI("power save %s: %.0f Hz", on ? "on" : "off", a.refreshHz);
}

void initPassthrough(App& a) {
    if (!a.has(XR_FB_PASSTHROUGH_EXTENSION_NAME)) return;
    auto get = [&](const char* name, auto& fn) {
        xrGetInstanceProcAddr(a.instance, name, reinterpret_cast<PFN_xrVoidFunction*>(&fn));
    };
    get("xrCreatePassthroughFB", a.xrCreatePassthroughFB);
    get("xrCreatePassthroughLayerFB", a.xrCreatePassthroughLayerFB);
    get("xrPassthroughStartFB", a.xrPassthroughStartFB);
    get("xrPassthroughLayerResumeFB", a.xrPassthroughLayerResumeFB);
    XrPassthroughCreateInfoFB pci{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};
    pci.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
    if (XR_FAILED(a.xrCreatePassthroughFB(a.session, &pci, &a.passthrough))) { LOGE("passthrough unavailable"); return; }
    XrPassthroughLayerCreateInfoFB lci{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB};
    lci.passthrough = a.passthrough;
    lci.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
    lci.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
    if (XR_FAILED(a.xrCreatePassthroughLayerFB(a.session, &lci, &a.passthroughLayer))) a.passthroughLayer = XR_NULL_HANDLE;
}

bool initInput(App& a) {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(asci.actionSetName, "qvd");
    strcpy(asci.localizedActionSetName, "QVD");
    XR_CHECK(xrCreateActionSet(a.instance, &asci, &a.actionSet));

    xrStringToPath(a.instance, "/user/hand/left", &a.handPaths[0]);
    xrStringToPath(a.instance, "/user/hand/right", &a.handPaths[1]);
    XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
    aci.actionType = XR_ACTION_TYPE_POSE_INPUT;
    strcpy(aci.actionName, "grip_pose");
    strcpy(aci.localizedActionName, "Grip Pose");
    aci.countSubactionPaths = 2;
    aci.subactionPaths = a.handPaths;
    XR_CHECK(xrCreateAction(a.actionSet, &aci, &a.gripPose));

    XrActionCreateInfo rci{XR_TYPE_ACTION_CREATE_INFO};
    rci.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
    strcpy(rci.actionName, "recenter");
    strcpy(rci.localizedActionName, "Recenter screens");
    XR_CHECK(xrCreateAction(a.actionSet, &rci, &a.recenterAction));

    auto makeAction = [&](XrAction& out, XrActionType type, const char* name, bool perHand) {
        XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
        ci.actionType = type;
        strcpy(ci.actionName, name);
        strcpy(ci.localizedActionName, name);
        if (perHand) { ci.countSubactionPaths = 2; ci.subactionPaths = a.handPaths; }
        return XR_SUCCEEDED(xrCreateAction(a.actionSet, &ci, &out));
    };
    if (!makeAction(a.aimPose, XR_ACTION_TYPE_POSE_INPUT, "aim_pose", true) ||
        !makeAction(a.selectAction, XR_ACTION_TYPE_BOOLEAN_INPUT, "select", true) ||
        !makeAction(a.grabAction, XR_ACTION_TYPE_BOOLEAN_INPUT, "grab", true) ||
        !makeAction(a.menuAction, XR_ACTION_TYPE_BOOLEAN_INPUT, "menu", false) ||
        !makeAction(a.stickAction, XR_ACTION_TYPE_VECTOR2F_INPUT, "stick", true)) {
        LOGE("could not create actions");
        return false;
    }

    auto path = [&](const char* s) { XrPath p; xrStringToPath(a.instance, s, &p); return p; };
    XrActionSuggestedBinding touch[] = {{a.gripPose, path("/user/hand/left/input/grip/pose")},
                                        {a.gripPose, path("/user/hand/right/input/grip/pose")},
                                        {a.recenterAction, path("/user/hand/left/input/thumbstick/click")},
                                        {a.recenterAction, path("/user/hand/right/input/thumbstick/click")},
                                        {a.aimPose, path("/user/hand/left/input/aim/pose")},
                                        {a.aimPose, path("/user/hand/right/input/aim/pose")},
                                        {a.selectAction, path("/user/hand/left/input/trigger/value")},
                                        {a.selectAction, path("/user/hand/right/input/trigger/value")},
                                        {a.grabAction, path("/user/hand/left/input/squeeze/value")},
                                        {a.grabAction, path("/user/hand/right/input/squeeze/value")},
                                        {a.menuAction, path("/user/hand/left/input/menu/click")},
                                        {a.stickAction, path("/user/hand/left/input/thumbstick")},
                                        {a.stickAction, path("/user/hand/right/input/thumbstick")}};
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
    sb.suggestedBindings = touch;
    sb.countSuggestedBindings = uint32_t(sizeof(touch) / sizeof(touch[0]));
    XR_CHECK(xrSuggestInteractionProfileBindings(a.instance, &sb));

    if (a.eyeGazeSupported) {
        XrActionCreateInfo gci{XR_TYPE_ACTION_CREATE_INFO};
        gci.actionType = XR_ACTION_TYPE_POSE_INPUT;
        strcpy(gci.actionName, "eye_gaze");
        strcpy(gci.localizedActionName, "Eye Gaze");
        if (XR_SUCCEEDED(xrCreateAction(a.actionSet, &gci, &a.gazePose))) {
            XrActionSuggestedBinding eye{a.gazePose, path("/user/eyes_ext/input/gaze_ext/pose")};
            XrInteractionProfileSuggestedBinding esb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            esb.interactionProfile = path("/interaction_profiles/ext/eye_gaze_interaction");
            esb.suggestedBindings = &eye;
            esb.countSuggestedBindings = 1;
            xrSuggestInteractionProfileBindings(a.instance, &esb);
        }
    }

    for (int i = 0; i < 2; i++) {
        XrActionSpaceCreateInfo sci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        sci.action = a.gripPose;
        sci.subactionPath = a.handPaths[i];
        sci.poseInActionSpace.orientation.w = 1;
        xrCreateActionSpace(a.session, &sci, &a.gripSpaces[i]);
        sci.action = a.aimPose;
        xrCreateActionSpace(a.session, &sci, &a.aimSpaces[i]);
    }
    if (a.gazePose) {
        XrActionSpaceCreateInfo sci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        sci.action = a.gazePose;
        sci.poseInActionSpace.orientation.w = 1;
        xrCreateActionSpace(a.session, &sci, &a.gazeSpace);
    }
    XrSessionActionSetsAttachInfo att{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    att.countActionSets = 1;
    att.actionSets = &a.actionSet;
    XR_CHECK(xrAttachSessionActionSets(a.session, &att));

    if (a.has(XR_EXT_HAND_TRACKING_EXTENSION_NAME)) {
        xrGetInstanceProcAddr(a.instance, "xrCreateHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&a.xrCreateHandTrackerEXT));
        xrGetInstanceProcAddr(a.instance, "xrLocateHandJointsEXT", reinterpret_cast<PFN_xrVoidFunction*>(&a.xrLocateHandJointsEXT));
        xrGetInstanceProcAddr(a.instance, "xrDestroyHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&a.xrDestroyHandTrackerEXT));
    }
    return true;
}

/// Hand trackers exist only while "hand input" is on: without them the app does no hand work at all.
void setHandTracking(App& a, bool on) {
    if (!a.xrCreateHandTrackerEXT) return;
    for (int i = 0; i < 2; i++) {
        if (on && !a.handTrackers[i]) {
            XrHandTrackerCreateInfoEXT hci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
            hci.hand = i == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
            hci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
            if (XR_FAILED(a.xrCreateHandTrackerEXT(a.session, &hci, &a.handTrackers[i]))) a.handTrackers[i] = XR_NULL_HANDLE;
        } else if (!on && a.handTrackers[i]) {
            a.xrDestroyHandTrackerEXT(a.handTrackers[i]);
            a.handTrackers[i] = XR_NULL_HANDLE;
        }
    }
    LOGI("hand input %s", on ? "on" : "off");
}

// ---------------------------------------------------------------- screens

void destroyScreen(App& a, Screen& s) {
    {
        std::lock_guard<std::mutex> lock(a.screensMutex);
        a.decoders[s.cfg.id].reset();
    }
    s.decoder.reset();  // stops the codec before the surface goes away
    if (s.window) ANativeWindow_release(s.window);
    if (s.surface) a.env->DeleteGlobalRef(s.surface);
    if (s.swapchain) xrDestroySwapchain(s.swapchain);
    s = Screen{};
}

bool createScreen(App& a, Screen& s, const DisplayConfig& cfg) {
    s.cfg = cfg;
    XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    sci.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    // Android surface swapchains: the Meta runtime rejects non-zero format/sample/face/array/mip.
    sci.format = 0;
    sci.sampleCount = 0;
    sci.width = uint32_t(cfg.width);
    sci.height = uint32_t(cfg.height);
    sci.faceCount = 0;
    sci.arraySize = 0;
    sci.mipCount = 0;
    jobject surface = nullptr;
    XrResult r = a.xrCreateSwapchainAndroidSurfaceKHR(a.session, &sci, &s.swapchain, &surface);
    if (XR_FAILED(r) || !surface) {
        a.conn.remoteLog("display %d: surface swapchain %dx%d failed %d", cfg.id, cfg.width, cfg.height, r);
        return false;
    }
    s.surface = a.env->NewGlobalRef(surface);
    s.window = ANativeWindow_fromSurface(a.env, s.surface);
    s.decoder = std::make_shared<Decoder>(cfg.id, s.window, cfg.width, cfg.height, cfg.codec, &a.conn);
    std::lock_guard<std::mutex> lock(a.screensMutex);
    a.decoders[cfg.id] = s.decoder;
    LOGI("display %d: %dx%d %s %s", cfg.id, cfg.width, cfg.height, cfg.codec.c_str(), cfg.shape.c_str());
    return true;
}

void setHandTracking(App& a, bool on);
void setPowerSave(App& a, bool on);

void drawLaserButton(App& a);

void applyConfig(App& a, const AppConfig& c) {
    a.passthroughOn = c.passthrough;
    setHandTracking(a, c.handInput);
    if (c.powerSave != a.powerSaveOn) setPowerSave(a, c.powerSave);
    a.sensorStream = c.sensorStream;
    const bool laserChanged = a.uiConfig.laserAlways != c.laserAlways;
    a.uiConfig = c;
    a.panel.dirty = true;
    if (laserChanged && a.laserButton.swapchain()) drawLaserButton(a);
    std::vector<Screen> next(c.displays.size());
    for (size_t i = 0; i < c.displays.size(); i++) {
        const auto& cfg = c.displays[i];
        // Keep the decoder when only the layout changed.
        auto it = std::find_if(a.screens.begin(), a.screens.end(), [&](const Screen& s) { return s.swapchain && s.cfg.id == cfg.id; });
        if (it != a.screens.end() && it->cfg.sameVideo(cfg)) {
            next[i] = std::move(*it);
            *it = Screen{};
            next[i].cfg = cfg;
        }
    }
    for (auto& s : a.screens) if (s.swapchain) destroyScreen(a, s);
    for (size_t i = 0; i < next.size(); i++) {
        if (!next[i].swapchain) createScreen(a, next[i], c.displays[i]);
    }
    a.screens = std::move(next);
}

// ---------------------------------------------------------------- network callbacks

void onMessage(qvd::MsgType type, uint8_t channel, std::vector<uint8_t>& p) {
    App& a = gApp;
    switch (type) {
        case qvd::MsgType::Audio:
            if (p.size() > 8) {
                a.audio.push(reinterpret_cast<const int16_t*>(p.data() + 8), (p.size() - 8) / 4);
                a.lastAudioUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch()).count();
            }
            break;
        case qvd::MsgType::Recenter:
            a.recenterRequested = true;
            break;
        case qvd::MsgType::Config:
            if (auto c = parseConfig(p)) {
                std::lock_guard<std::mutex> lock(a.configMutex);
                a.pendingConfig = std::move(*c);
            }
            break;
        case qvd::MsgType::VideoCodec:
        case qvd::MsgType::VideoFrame: {
            if (channel >= qvd::kMaxDisplays) return;
            std::shared_ptr<Decoder> d;
            {
                std::lock_guard<std::mutex> lock(a.screensMutex);
                d = a.decoders[channel];
            }
            if (!d) return;
            if (type == qvd::MsgType::VideoCodec) {
                d->onCodecConfig(p.data(), p.size());
            } else if (p.size() > sizeof(qvd::VideoFrameHeader)) {
                qvd::VideoFrameHeader h;
                memcpy(&h, p.data(), sizeof(h));
                d->onFrame(h.captureTimeUs, h.flags, p.data() + sizeof(h), p.size() - sizeof(h));
            }
            break;
        }
        case qvd::MsgType::Cursor:
            if (p.size() >= sizeof(qvd::CursorState)) {
                qvd::CursorState cs;
                memcpy(&cs, p.data(), sizeof(cs));
                std::lock_guard<std::mutex> lock(a.hostCursorMutex);
                auto& c = a.hostCursorNet;
                if (cs.visible) { c.channel = channel; c.x = cs.x; c.y = cs.y; }
                else if (c.channel == channel) c.channel = -1;
            }
            break;
        case qvd::MsgType::CursorShape:
            if (p.size() >= sizeof(qvd::CursorShapeHeader)) {
                qvd::CursorShapeHeader h;
                memcpy(&h, p.data(), sizeof(h));
                if (h.w == 0 || h.h == 0 || h.w > 256 || h.h > 256 || p.size() < sizeof(h) + size_t(h.w) * h.h * 4) break;
                std::lock_guard<std::mutex> lock(a.hostCursorMutex);
                auto& c = a.hostCursorNet;
                c.w = h.w; c.h = h.h; c.hotX = h.hotX; c.hotY = h.hotY;
                c.px.resize(size_t(h.w) * h.h);
                memcpy(c.px.data(), p.data() + sizeof(h), c.px.size() * 4);
                c.shapeDirty = true;
            }
            break;
        default:
            break;
    }
}

void sendHello(App& a) {
    char buf[512];
    snprintf(buf, sizeof(buf),
             "{\"proto\":%d,\"device\":\"Quest\",\"maxDecoders\":%d,\"codecs\":[\"hevc\",\"h264\"],"
             "\"refreshHz\":%.0f,\"eyeTracking\":%s,\"handTracking\":%s,\"passthrough\":%s,\"cursorOverlay\":true}",
             qvd::kVersion, qvd::kMaxDisplays, a.refreshHz, a.eyeGazeSupported ? "true" : "false",
             a.handTrackers[0] ? "true" : "false", a.passthroughLayer ? "true" : "false");
    a.conn.sendText(qvd::MsgType::Hello, buf);
}

/// Battery via android.os.BatteryManager (sysfs is blocked by SELinux for apps). Main thread only.
void readBattery(App& a) {
    JNIEnv* env = a.env;
    static jobject bm = nullptr;
    static jmethodID getInt = nullptr, isCharging = nullptr;
    if (!bm) {
        jclass ctx = env->FindClass("android/content/Context");
        jmethodID gss = env->GetMethodID(ctx, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
        jstring name = env->NewStringUTF("batterymanager");
        jobject o = env->CallObjectMethod(a.android->activity->clazz, gss, name);
        env->DeleteLocalRef(name);
        if (env->ExceptionCheck() || !o) { env->ExceptionClear(); return; }
        bm = env->NewGlobalRef(o);
        jclass bmc = env->FindClass("android/os/BatteryManager");
        getInt = env->GetMethodID(bmc, "getIntProperty", "(I)I");
        isCharging = env->GetMethodID(bmc, "isCharging", "()Z");
    }
    auto& b = a.battery;
    b.pct = env->CallIntMethod(bm, getInt, 4);          // BATTERY_PROPERTY_CAPACITY
    int currentUa = env->CallIntMethod(bm, getInt, 2);  // BATTERY_PROPERTY_CURRENT_NOW (+ = charging)
    b.chargeUah = env->CallIntMethod(bm, getInt, 1);    // BATTERY_PROPERTY_CHARGE_COUNTER
    b.charging = env->CallBooleanMethod(bm, isCharging);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return; }
    // Smooth the instantaneous current; it jumps around with load.
    b.currentMa = b.valid ? b.currentMa * 0.8f + currentUa / 1000.f * 0.2f : currentUa / 1000.f;
    b.valid = true;
}

void sendStats(App& a) {
    auto now = std::chrono::steady_clock::now();
    double dt = std::chrono::duration<double>(now - a.lastStats).count();
    if (dt < 1.0) return;
    a.lastStats = now;
    std::string s = "{\"fps\":" + std::to_string(a.framesThisSecond / dt) + ",\"displays\":[";
    a.framesThisSecond = 0;
    bool first = true;
    for (auto& sc : a.screens) {
        if (!sc.decoder) continue;
        DecoderStats st = sc.decoder->takeStats();
        char buf[256];
        snprintf(buf, sizeof(buf), "%s{\"id\":%d,\"recvFps\":%.1f,\"decodeMs\":%.2f,\"dropped\":%d,\"recvMbps\":%.2f,\"queue\":%d}",
                 first ? "" : ",", sc.cfg.id, st.framesIn / dt, st.framesOut ? st.decodeUsSum / 1000.0 / st.framesOut : 0.0,
                 st.dropped, st.bytesIn * 8 / dt / 1e6, st.queue);
        s += buf;
        first = false;
    }
    readBattery(a);
    const auto& b = a.battery;
    char tail[256];
    snprintf(tail, sizeof(tail),
             "],\"headDownDeg\":%.1f,\"headForwardCm\":%.1f,\"neckDeltaDeg\":%.1f,\"refreshHz\":%.0f,\"powerSave\":%s,\"audioBufferMs\":%d,\"batteryPct\":%d,\"charging\":%s,\"batteryMa\":%.0f,\"batteryMah\":%d,\"background\":\"%s\"}",
             a.posture.downDeg, a.posture.forwardCm, a.posture.neckDeltaDeg, a.refreshHz, a.powerSaveOn ? "true" : "false", a.audio.bufferedMs(), b.valid ? b.pct : -1, b.charging ? "true" : "false", b.currentMa, b.chargeUah / 1000,
             a.passthroughOn ? "passthrough" : "dark");
    s += tail;
    a.conn.sendText(qvd::MsgType::Stats, s);
}

// ---------------------------------------------------------------- sensors

struct SensorBatch {
    std::vector<uint8_t> buf{0, 0};
    uint16_t count = 0;
    void add(qvd::SensorKind kind, XrTime t, const float* v, uint16_t n) {
        qvd::SensorSampleHeader h{uint16_t(kind), n, uint64_t(t)};
        auto* hp = reinterpret_cast<const uint8_t*>(&h);
        buf.insert(buf.end(), hp, hp + sizeof(h));
        auto* vp = reinterpret_cast<const uint8_t*>(v);
        buf.insert(buf.end(), vp, vp + n * sizeof(float));
        count++;
    }
    void addPose(qvd::SensorKind kind, XrTime t, const XrPosef& p) {
        float v[7] = {p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w};
        add(kind, t, v, 7);
    }
};

void collectSensors(App& a, XrTime t) {
    if (!a.conn.connected() || !a.sensorStream) return;
    SensorBatch b;

    XrSpaceVelocity vel{XR_TYPE_SPACE_VELOCITY};
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    loc.next = &vel;
    if (XR_SUCCEEDED(xrLocateSpace(a.viewSpace, a.localSpace, t, &loc)) &&
        (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
        b.addPose(qvd::SensorKind::HeadPose, t, loc.pose);
        if (vel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) {
            float v[6] = {vel.linearVelocity.x, vel.linearVelocity.y, vel.linearVelocity.z,
                          vel.angularVelocity.x, vel.angularVelocity.y, vel.angularVelocity.z};
            b.add(qvd::SensorKind::HeadVelocity, t, v, 6);
            // OpenXR exposes no raw IMU: derive acceleration from successive velocities.
            if (a.lastHeadVelTime > 0 && t > a.lastHeadVelTime) {
                float dt = float(t - a.lastHeadVelTime) * 1e-9f;
                float acc[3] = {(vel.linearVelocity.x - a.lastHeadVel.x) / dt, (vel.linearVelocity.y - a.lastHeadVel.y) / dt,
                                (vel.linearVelocity.z - a.lastHeadVel.z) / dt};
                b.add(qvd::SensorKind::HeadAccel, t, acc, 3);
            }
            a.lastHeadVel = vel.linearVelocity;
            a.lastHeadVelTime = t;
        }
    }

    for (int i = 0; i < 2; i++) {
        XrSpaceLocation cl{XR_TYPE_SPACE_LOCATION};
        if (a.gripSpaces[i] && XR_SUCCEEDED(xrLocateSpace(a.gripSpaces[i], a.localSpace, t, &cl)) &&
            (cl.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT)) {
            b.addPose(i == 0 ? qvd::SensorKind::ControllerLPose : qvd::SensorKind::ControllerRPose, t, cl.pose);
        }
    }
    if (a.gazeSpace) {
        XrSpaceLocation gl{XR_TYPE_SPACE_LOCATION};
        if (XR_SUCCEEDED(xrLocateSpace(a.gazeSpace, a.localSpace, t, &gl)) &&
            (gl.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT)) {
            b.addPose(qvd::SensorKind::EyeGaze, t, gl.pose);
        }
    }
    for (int i = 0; i < 2; i++) {
        if (!a.handTrackers[i]) continue;
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
        XrHandJointLocationsEXT locs{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        locs.jointCount = XR_HAND_JOINT_COUNT_EXT;
        locs.jointLocations = joints;
        XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        li.baseSpace = a.localSpace;
        li.time = t;
        if (XR_FAILED(a.xrLocateHandJointsEXT(a.handTrackers[i], &li, &locs)) || !locs.isActive) continue;
        float v[XR_HAND_JOINT_COUNT_EXT * 7];
        for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT; j++) {
            const XrPosef& p = joints[j].pose;
            float* o = v + j * 7;
            o[0] = p.position.x; o[1] = p.position.y; o[2] = p.position.z;
            o[3] = p.orientation.x; o[4] = p.orientation.y; o[5] = p.orientation.z; o[6] = p.orientation.w;
        }
        b.add(i == 0 ? qvd::SensorKind::HandLJoints : qvd::SensorKind::HandRJoints, t, v, XR_HAND_JOINT_COUNT_EXT * 7);
    }

    if (b.count == 0) return;
    memcpy(b.buf.data(), &b.count, 2);
    a.conn.send(qvd::MsgType::Sensor, 0, b.buf.data(), b.buf.size());
}

#include "frame.inc"

void pollXrEvents(App& a) {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(a.instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            auto* e = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
            a.state = e->state;
            LOGI("session state %d", a.state);
            if (a.state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (XR_SUCCEEDED(xrBeginSession(a.session, &bi))) a.sessionRunning = true;
            } else if (a.state == XR_SESSION_STATE_FOCUSED) {
                a.recenterRequested = true;  // headset (re)mounted: put the screens in front again
                a.audio.restart();           // a stream opened while unfocused stays muted by the OS
            } else if (a.state == XR_SESSION_STATE_STOPPING) {
                xrEndSession(a.session);
                a.sessionRunning = false;
            } else if (a.state == XR_SESSION_STATE_EXITING || a.state == XR_SESSION_STATE_LOSS_PENDING) {
                ANativeActivity_finish(a.android->activity);
            }
        }
        if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            a.recenterRequested = true;  // system recenter (hold the Meta button)
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

}  // namespace

void android_main(android_app* app) {
    App& a = gApp;
    a.android = app;
    app->activity->vm->AttachCurrentThread(&a.env, nullptr);

    if (!initEGL(a) || !initInstance(a) || !initSession(a) || !initInput(a)) {
        LOGE("initialisation failed");
        ANativeActivity_finish(app->activity);
    } else {
        initPassthrough(a);
        a.conn.start(qvd::kDefaultPort, onMessage, [](bool connected) {
            if (connected) gApp.sendHello = true;
        });
    }

    while (!app->destroyRequested) {
        int events;
        android_poll_source* source;
        // Block only when the session is not running.
        while (ALooper_pollOnce(a.sessionRunning ? 0 : 100, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
            if (source) source->process(app, source);
            if (app->destroyRequested) break;
        }
        if (!a.instance) continue;
        pollXrEvents(a);
        if (a.sendHello.exchange(false)) sendHello(a);
        if (a.sessionRunning) renderFrame(a);
    }

    a.conn.stop();
    for (auto& s : a.screens) destroyScreen(a, s);
    if (a.session) xrDestroySession(a.session);
    if (a.instance) xrDestroyInstance(a.instance);
    app->activity->vm->DetachCurrentThread();
}
