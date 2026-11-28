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

#include "decoder.h"
#include "json.h"
#include "net.h"
#include "qvd_protocol.h"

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
    std::vector<DisplayConfig> displays;
};

std::optional<AppConfig> parseConfig(const std::vector<uint8_t>& payload) {
    json::Value v;
    if (!json::parse(std::string(payload.begin(), payload.end()), v)) return std::nullopt;
    AppConfig c;
    c.passthrough = v["background"].string("passthrough") != "dark";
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
    XrPath handPaths[2]{};
    XrSpace gripSpaces[2]{};
    XrSpace gazeSpace = XR_NULL_HANDLE;
    bool eyeGazeSupported = false;
    XrHandTrackerEXT handTrackers[2]{};
    PFN_xrCreateHandTrackerEXT xrCreateHandTrackerEXT = nullptr;
    PFN_xrLocateHandJointsEXT xrLocateHandJointsEXT = nullptr;
    XrVector3f lastHeadVel{};

    // Screens are laid out relative to this pose: the head's position and heading (yaw only)
    // captured when the user puts the headset on or asks to recenter.
    XrPosef anchor{{0, 0, 0, 1}, {0, 0, 0}};
    bool anchorValid = false;
    std::atomic<bool> recenterRequested{true};
    XrTime lastHeadVelTime = 0;

    float refreshHz = 72;

    // Screens / network
    std::mutex screensMutex;
    std::array<std::shared_ptr<Decoder>, qvd::kMaxDisplays> decoders{};  // read by the network thread
    std::vector<Screen> screens;                                          // main thread only
    bool passthroughOn = true;

    std::mutex configMutex;
    std::optional<AppConfig> pendingConfig;
    std::atomic<bool> sendHello{false};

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
                              XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME};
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
        PFN_xrEnumerateDisplayRefreshRatesFB enumRates = nullptr;
        PFN_xrRequestDisplayRefreshRateFB requestRate = nullptr;
        xrGetInstanceProcAddr(a.instance, "xrEnumerateDisplayRefreshRatesFB", reinterpret_cast<PFN_xrVoidFunction*>(&enumRates));
        xrGetInstanceProcAddr(a.instance, "xrRequestDisplayRefreshRateFB", reinterpret_cast<PFN_xrVoidFunction*>(&requestRate));
        uint32_t n = 0;
        enumRates(a.session, 0, &n, nullptr);
        std::vector<float> rates(n);
        enumRates(a.session, n, &n, rates.data());
        // 90 Hz: smooth head motion, and 60 fps content judders less than at 72 Hz.
        float best = 0;
        for (float r : rates) if (r <= 90.5f && r > best) best = r;
        if (best > 0 && XR_SUCCEEDED(requestRate(a.session, best))) a.refreshHz = best;
    }
    return true;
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

    auto path = [&](const char* s) { XrPath p; xrStringToPath(a.instance, s, &p); return p; };
    XrActionSuggestedBinding touch[] = {{a.gripPose, path("/user/hand/left/input/grip/pose")},
                                        {a.gripPose, path("/user/hand/right/input/grip/pose")},
                                        {a.recenterAction, path("/user/hand/left/input/thumbstick/click")},
                                        {a.recenterAction, path("/user/hand/right/input/thumbstick/click")}};
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
    sb.suggestedBindings = touch;
    sb.countSuggestedBindings = 4;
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
        for (int i = 0; i < 2; i++) {
            XrHandTrackerCreateInfoEXT hci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
            hci.hand = i == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
            hci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
            if (XR_FAILED(a.xrCreateHandTrackerEXT(a.session, &hci, &a.handTrackers[i]))) a.handTrackers[i] = XR_NULL_HANDLE;
        }
    }
    return true;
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
        LOGE("display %d: surface swapchain failed %d", cfg.id, r);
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

void applyConfig(App& a, const AppConfig& c) {
    a.passthroughOn = c.passthrough;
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
        default:
            break;
    }
}

void sendHello(App& a) {
    char buf[512];
    snprintf(buf, sizeof(buf),
             "{\"proto\":%d,\"device\":\"Quest\",\"maxDecoders\":%d,\"codecs\":[\"hevc\",\"h264\"],"
             "\"refreshHz\":%.0f,\"eyeTracking\":%s,\"handTracking\":%s,\"passthrough\":%s}",
             qvd::kVersion, qvd::kMaxDisplays, a.refreshHz, a.eyeGazeSupported ? "true" : "false",
             a.handTrackers[0] ? "true" : "false", a.passthroughLayer ? "true" : "false");
    a.conn.sendText(qvd::MsgType::Hello, buf);
}

int readBattery() {
    // sysfs battery is blocked by SELinux for apps; TODO: BatteryManager via JNI.
    return -1;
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
    int bat = readBattery();
    s += "],\"batteryPct\":" + (bat >= 0 ? std::to_string(bat) : std::string("null")) + "}";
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
    if (!a.conn.connected()) return;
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

// ---------------------------------------------------------------- frame

XrPosef composePose(const XrPosef& parent, const XrPosef& child) {
    XrVector3f p = rotate(parent.orientation, child.position);
    return {quatMul(parent.orientation, child.orientation),
            {parent.position.x + p.x, parent.position.y + p.y, parent.position.z + p.z}};
}

void syncInput(App& a) {
    XrActiveActionSet active{a.actionSet, XR_NULL_PATH};
    XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
    sync.countActiveActionSets = 1;
    sync.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(a.session, &sync))) return;
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = a.recenterAction;
    XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
    if (XR_SUCCEEDED(xrGetActionStateBoolean(a.session, &gi, &st)) && st.changedSinceLastSync && st.currentState) {
        a.recenterRequested = true;
    }
}

/// Re-anchor the layout in front of the user: head position, heading only (ignore pitch/roll).
void updateAnchor(App& a, XrTime t) {
    if (!a.recenterRequested && a.anchorValid) return;
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(a.viewSpace, a.localSpace, t, &loc))) return;
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    if ((loc.locationFlags & need) != need) return;  // headset not worn / tracking lost: try again next frame
    XrVector3f fwd = rotate(loc.pose.orientation, {0, 0, -1});
    float yaw = std::atan2(-fwd.x, -fwd.z);
    a.anchor = {quatAxis(0, 1, 0, yaw), loc.pose.position};
    a.anchorValid = true;
    a.recenterRequested = false;
    LOGI("recentered: yaw %.1f deg, pos %.2f %.2f %.2f", yaw / kDeg, loc.pose.position.x, loc.pose.position.y,
         loc.pose.position.z);
}

void renderFrame(App& a) {
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(a.session, &wi, &fs))) return;
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    xrBeginFrame(a.session, &bi);

    {
        std::optional<AppConfig> c;
        {
            std::lock_guard<std::mutex> lock(a.configMutex);
            c.swap(a.pendingConfig);
        }
        if (c) applyConfig(a, *c);
    }
    syncInput(a);
    updateAnchor(a, fs.predictedDisplayTime);

    std::vector<XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerPassthroughFB pt{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
    std::vector<XrCompositionLayerQuad> quads;
    std::vector<XrCompositionLayerCylinderKHR> cylinders;
    std::vector<XrCompositionLayerSettingsFB> settings;
    std::vector<XrCompositionLayerImageLayoutFB> layouts;
    layouts.reserve(a.screens.size());
    quads.reserve(a.screens.size());
    cylinders.reserve(a.screens.size());
    settings.reserve(a.screens.size());

    if (fs.shouldRender) {
        if (a.passthroughOn && a.passthroughLayer) {
            pt.layerHandle = a.passthroughLayer;
            layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&pt));
        }
        for (auto& s : a.screens) {
            if (!s.swapchain) continue;
            const DisplayConfig& c = s.cfg;
            XrQuaternionf q = quatMul(quatAxis(0, 1, 0, c.yawDeg * kDeg), quatAxis(1, 0, 0, c.pitchDeg * kDeg));
            XrSwapchainSubImage sub{};
            sub.swapchain = s.swapchain;
            sub.imageRect = {{0, 0}, {c.width, c.height}};
            const void* next = nullptr;
            if (a.has(XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME)) {
                // Decoded video lands in the surface top-row-first; the compositor samples GL-style
                // (bottom row first), so the image would appear upside down and mirrored.
                XrCompositionLayerImageLayoutFB il{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
                il.flags = XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
                il.next = const_cast<void*>(next);
                layouts.push_back(il);
                next = &layouts.back();
            }
            if (a.has(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME)) {
                // Compositor-side supersampling + sharpening makes small text noticeably crisper.
                XrCompositionLayerSettingsFB st{XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
                st.layerFlags = XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB |
                                XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB;
                st.next = const_cast<void*>(next);
                settings.push_back(st);
                next = &settings.back();
            }
            if (c.shape == "flat") {
                XrCompositionLayerQuad l{XR_TYPE_COMPOSITION_LAYER_QUAD};
                l.next = next;
                l.space = a.localSpace;
                l.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                l.subImage = sub;
                XrVector3f pos = rotate(q, {0, 0, -c.distanceM});
                l.pose = composePose(a.anchor, {q, {pos.x, pos.y + c.heightM, pos.z}});
                l.size = {c.widthM, c.widthM * float(c.height) / float(c.width)};
                quads.push_back(l);
                layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&quads.back()));
            } else {
                XrCompositionLayerCylinderKHR l{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
                l.next = next;
                l.space = a.localSpace;
                l.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                l.subImage = sub;
                // The user sits at the cylinder's centre, so the screen is radiusM away.
                l.pose = composePose(a.anchor, {q, {0, c.heightM, 0}});
                l.radius = c.radiusM;
                l.centralAngle = c.widthM / c.radiusM;
                l.aspectRatio = float(c.width) / float(c.height);
                cylinders.push_back(l);
                layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&cylinders.back()));
            }
        }
    }

    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = uint32_t(layers.size());
    ei.layers = layers.data();
    xrEndFrame(a.session, &ei);

    a.framesThisSecond++;
    collectSensors(a, fs.predictedDisplayTime);
    sendStats(a);
}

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
