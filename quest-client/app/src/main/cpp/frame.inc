// ---------------------------------------------------------------- frame
// Included into main.cpp's anonymous namespace: per-frame input, interaction, UI drawing and layer submission.

XrPosef composePose(const XrPosef& parent, const XrPosef& child) {
    XrVector3f p = rotate(parent.orientation, child.position);
    return {quatMul(parent.orientation, child.orientation),
            {parent.position.x + p.x, parent.position.y + p.y, parent.position.z + p.z}};
}

XrVector3f toAnchor(const App& a, XrVector3f world) {
    return rotate(conj(a.anchor.orientation), sub(world, a.anchor.position));
}

void sendControl(App& a, const std::string& json) { a.conn.sendText(qvd::MsgType::Control, json); }

// ---- geometry / hit testing

struct ScreenGeom {
    bool curved = false;
    XrPosef pose{};
    float w = 0, h = 0, radius = 0, angle = 0;
    XrVector3f centerPoint() const {
        return curved ? add(pose.position, rotate(pose.orientation, {0, 0, -radius})) : pose.position;
    }
};

constexpr float kMinCurveRatio = 0.55f;  // radiusM / distanceM; below 0.5 the user would be outside the cylinder

ScreenGeom geometry(const App& a, const DisplayConfig& c) {
    XrQuaternionf q = quatMul(quatAxis(0, 1, 0, c.yawDeg * kDeg), quatAxis(1, 0, 0, c.pitchDeg * kDeg));
    ScreenGeom g;
    g.curved = c.shape != "flat";
    g.w = c.widthM;
    g.h = c.widthM * float(c.height) / float(c.width);
    if (!g.curved) {
        XrVector3f pos = rotate(q, {0, 0, -c.distanceM});
        g.pose = composePose(a.anchor, {q, {pos.x, pos.y + c.heightM, pos.z}});
    } else {
        // The screen's centre is distanceM away; the cylinder axis sits (distanceM - radiusM) in front of the
        // user (behind them for a gentle curve). The user must stay inside the cylinder: radius >= distance / 2.
        float r = std::max(c.radiusM, c.distanceM * kMinCurveRatio);
        XrVector3f axis = rotate(q, {0, 0, -(c.distanceM - r)});
        g.pose = composePose(a.anchor, {q, {axis.x, axis.y + c.heightM, axis.z}});
        g.radius = r;
        g.angle = c.widthM / r;
    }
    return g;
}

/// Ray against a screen/quad. Returns the distance along the ray (or -1) and u,v in [0,1] with v=0 at the top.
float hitGeom(const ScreenGeom& g, XrVector3f o, XrVector3f d, float& u, float& v, bool clip = true) {
    XrQuaternionf qi = conj(g.pose.orientation);
    XrVector3f lo = rotate(qi, sub(o, g.pose.position)), ld = rotate(qi, d);
    if (!g.curved) {
        if (std::fabs(ld.z) < 1e-5f) return -1;
        float t = -lo.z / ld.z;
        if (t <= 0) return -1;
        XrVector3f p = add(lo, mul(ld, t));
        u = p.x / g.w + 0.5f;
        v = 0.5f - p.y / g.h;
        return (!clip || (u >= 0 && u <= 1 && v >= 0 && v <= 1)) ? t : -1;
    }
    // Cylinder x^2 + z^2 = r^2 around local Y; the controller is inside it, so take the far root.
    float A = ld.x * ld.x + ld.z * ld.z, B = 2 * (lo.x * ld.x + lo.z * ld.z), C = lo.x * lo.x + lo.z * lo.z - g.radius * g.radius;
    float disc = B * B - 4 * A * C;
    if (A < 1e-6f || disc < 0) return -1;
    float t = (-B + std::sqrt(disc)) / (2 * A);
    if (t <= 0) return -1;
    XrVector3f p = add(lo, mul(ld, t));
    u = std::atan2(p.x, -p.z) / g.angle + 0.5f;
    v = 0.5f - p.y / g.h;
    return (!clip || (u >= 0 && u <= 1 && v >= 0 && v <= 1)) ? t : -1;
}

ScreenGeom quadGeom(const XrPosef& pose, float w, float h) {
    ScreenGeom g;
    g.pose = pose;
    g.w = w;
    g.h = h;
    return g;
}

constexpr float kPanelW = 0.62f;       // opened at arm's length+ (controllers)
constexpr float kPanelNearW = 0.42f;   // opened within reach so the fingertip can press it
constexpr int kPanelPxW = 1024, kPanelPxH = 1400;
float panelH(const App& a) { return a.panelW * kPanelPxH / kPanelPxW; }
constexpr float kGearW = 0.16f, kGearH = 0.07f;  // rounded-rect button above the screens
constexpr int kGearPxW = 256, kGearPxH = 112;
constexpr float kPostureW = 0.24f;  // posture badge, same height as the buttons
constexpr int kPosturePxW = 384;
constexpr float kBarGap = 0.015f;
constexpr float kCornerM = 0.10f;  // grab handles: the top-left and top-right 10 cm squares of each screen
const uint32_t kAccent = ui::rgba(90, 169, 255);

/// Centre-top of the screen group: buttons follow the screens wherever they were dragged.
/// Returns the pose of the point between the settings button and the battery badge.
XrPosef buttonBarPose(const App& a) {
    float sx = 0, sy = 0, topAngle = -1e9f, dist = 1e9f;
    for (const auto& s : a.screens) {
        const DisplayConfig& c = a.grab.screenId == s.cfg.id ? a.grab.cfg : s.cfg;
        float d = c.distanceM;
        float h = c.widthM * float(c.height) / float(c.width);
        sx += std::sin(c.yawDeg * kDeg);
        sy += std::cos(c.yawDeg * kDeg);
        // angle of the top edge as seen from the head (heightM folded in)
        float centre = c.pitchDeg * kDeg + std::atan2(c.heightM * std::cos(c.pitchDeg * kDeg), d);
        topAngle = std::max(topAngle, centre + std::atan2(h / 2, d));
        dist = std::min(dist, d);
    }
    if (a.screens.empty()) { topAngle = 0.3f; dist = 1.0f; }
    float yaw = a.screens.empty() ? 0.f : std::atan2(sx, sy);
    float bd = dist * 0.95f;                                  // slightly in front of the screens
    float pitch = std::min(topAngle + std::atan2(0.065f, bd), 1.2f);
    XrQuaternionf q = quatMul(quatAxis(0, 1, 0, yaw), quatAxis(1, 0, 0, pitch));
    XrVector3f pos = add(a.anchor.position, rotate(a.anchor.orientation, rotate(q, {0, 0, -bd})));
    return {faceTowards(pos, a.anchor.position), pos};
}

XrPosef besideBar(const App& a, float dx) {
    XrPosef c = buttonBarPose(a);
    XrVector3f pos = add(c.position, rotate(c.orientation, {dx, 0, 0}));
    return {c.orientation, pos};
}

// Row above the screens: [settings][battery][posture], centred as a group.
// Row above the top screen: [laser][settings][battery][posture], centred as a group.
constexpr float kBarTotal = kGearW + kBarGap + kGearW + kBarGap + kGearW + kBarGap + kPostureW;
XrPosef laserButtonPose(const App& a) { return besideBar(a, -kBarTotal / 2 + kGearW / 2); }
XrPosef gearPose(const App& a) { return besideBar(a, -kBarTotal / 2 + kGearW + kBarGap + kGearW / 2); }
XrPosef batteryPose(const App& a) { return besideBar(a, -kBarTotal / 2 + 2 * (kGearW + kBarGap) + kGearW / 2); }

/// Index (into a.screens) of the screen whose top edge is highest as seen from the user.
int topScreen(const App& a) {
    int best = -1;
    float bestAngle = -1e9f;
    for (size_t i = 0; i < a.screens.size(); i++) {
        const DisplayConfig& c = a.grab.screenId == a.screens[i].cfg.id ? a.grab.cfg : a.screens[i].cfg;
        float d = c.distanceM, h = c.widthM * float(c.height) / float(c.width);
        float top = c.pitchDeg * kDeg + std::atan2(c.heightM * std::cos(c.pitchDeg * kDeg), d) + std::atan2(h / 2, d);
        if (top > bestAngle) { bestAngle = top; best = int(i); }
    }
    return best;
}
XrPosef posturePose(const App& a) { return besideBar(a, kBarTotal / 2 - kPostureW / 2); }

// ---- input

bool headPose(App& a, XrTime t, XrPosef& out);

/// Hand tracking as a pointer: pinch (thumb + index) acts like the trigger.
void updateHandTracking(App& a, int i, XrTime t) {
    auto& h = a.hands[i];
    const bool wasPinching = h.pinching;
    h.pinching = false;
    h.selectPressed = h.grabPressed = false;
    h.select = h.grab = false;
    h.stickY = 0;
    if (!a.handTrackers[i] || !a.xrLocateHandJointsEXT) return;

    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    XrHandJointLocationsEXT locs{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
    locs.jointCount = XR_HAND_JOINT_COUNT_EXT;
    locs.jointLocations = joints;
    XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
    const bool hasAim = a.has(XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME);
    if (hasAim) locs.next = &aim;
    XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
    li.baseSpace = a.localSpace;
    li.time = t;
    if (XR_FAILED(a.xrLocateHandJointsEXT(a.handTrackers[i], &li, &locs)) || !locs.isActive) return;
    // Typing posture: back of the hand facing up and the hand well below the eyes (on the desk). Joint +Y points
    // out of the back of the hand. Hysteresis so the pointer doesn't flicker while moving between keys.
    {
        const XrHandJointLocationEXT& palm = joints[XR_HAND_JOINT_PALM_EXT];
        XrPosef head;
        const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        if ((palm.locationFlags & need) == need && headPose(a, t, head)) {
            float backUp = rotate(palm.pose.orientation, {0, 1, 0}).y;   // 1 = back of the hand straight up
            float below = head.position.y - palm.pose.position.y;         // metres below the eyes
            h.typing = h.typing ? (backUp > 0.5f && below > 0.33f) : (backUp > 0.7f && below > 0.40f);
        } else {
            h.typing = false;
        }
    }
    const XrHandJointLocationEXT& tip = joints[XR_HAND_JOINT_INDEX_TIP_EXT];
    if (tip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) {
        h.hasTip = true;
        h.tip = tip.pose.position;
    }

    if (hasAim) {
        if (!(aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB)) return;
        // The palm-up "system gesture" belongs to the OS (Meta menu): don't point while it is active.
        if (aim.status & XR_HAND_TRACKING_AIM_SYSTEM_GESTURE_BIT_FB) return;
        h.origin = aim.aimPose.position;
        h.dir = normalize(rotate(aim.aimPose.orientation, {0, 0, -1}));
        h.pinching = (aim.status & XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB) != 0;
        // Left palm-up pinch is reported as the menu button.
        if (i == 0 && (aim.status & XR_HAND_TRACKING_AIM_MENU_PRESSED_BIT_FB)) a.menuPressed = true;
    } else {
        // Fallback: ray from an estimated shoulder through the index knuckle; pinch from fingertip distance.
        XrPosef head;
        if (!headPose(a, t, head)) return;
        XrVector3f knuckle = joints[XR_HAND_JOINT_INDEX_PROXIMAL_EXT].pose.position;
        XrVector3f shoulder = add(head.position, rotate(a.anchor.orientation, {i == 0 ? -0.17f : 0.17f, -0.2f, 0.05f}));
        h.origin = knuckle;
        h.dir = normalize(sub(knuckle, shoulder));
        float pinchDist = length(sub(joints[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position, joints[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position));
        h.pinching = pinchDist < (wasPinching ? 0.035f : 0.02f);  // hysteresis
    }
    h.active = true;
    h.isHand = true;
    h.select = h.pinching;
    h.selectPressed = h.pinching && !wasPinching;
}

void syncInput(App& a, XrTime t) {
    XrActiveActionSet active{a.actionSet, XR_NULL_PATH};
    XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
    sync.countActiveActionSets = 1;
    sync.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(a.session, &sync))) return;

    auto getBool = [&](XrAction act, XrPath sub, bool& changedOn) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        gi.subactionPath = sub;
        XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
        if (XR_FAILED(xrGetActionStateBoolean(a.session, &gi, &st))) { changedOn = false; return false; }
        changedOn = st.changedSinceLastSync && st.currentState;
        return bool(st.currentState);
    };
    bool on;
    getBool(a.recenterAction, XR_NULL_PATH, on);
    if (on) a.recenterRequested = true;
    bool menuBtn;
    getBool(a.menuAction, XR_NULL_PATH, menuBtn);
    static bool handMenuWas = false;
    a.menuPressed = false;

    for (int i = 0; i < 2; i++) {
        auto& h = a.hands[i];
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        h.active = a.aimSpaces[i] && XR_SUCCEEDED(xrLocateSpace(a.aimSpaces[i], a.localSpace, t, &loc)) &&
                   (loc.locationFlags & need) == need;
        if (h.active) {
            h.origin = loc.pose.position;
            h.dir = normalize(rotate(loc.pose.orientation, {0, 0, -1}));
        }
        h.isHand = false;
        h.hasTip = false;
        h.typing = false;
        h.select = getBool(a.selectAction, a.handPaths[i], h.selectPressed);
        h.grab = getBool(a.grabAction, a.handPaths[i], h.grabPressed);
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = a.stickAction;
        gi.subactionPath = a.handPaths[i];
        XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
        h.stickY = XR_SUCCEEDED(xrGetActionStateVector2f(a.session, &gi, &st)) && st.isActive ? st.currentState.y : 0;
        if (!h.active) updateHandTracking(a, i, t);
    }
    // Hand menu gesture is level-triggered: turn it into a single press.
    bool handMenu = a.menuPressed;
    a.menuPressed = menuBtn || (handMenu && !handMenuWas);
    handMenuWas = handMenu;
}

/// Re-anchor the layout in front of the user: head position, heading only (ignore pitch/roll).
void updateAnchor(App& a, XrTime t) {
    if (!a.recenterRequested && a.anchorValid) return;
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(a.viewSpace, a.localSpace, t, &loc))) return;
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    if ((loc.locationFlags & need) != need) return;  // headset not worn / tracking lost: try again next frame
    XrVector3f fwd = rotate(loc.pose.orientation, {0, 0, -1});
    float headYaw = std::atan2(-fwd.x, -fwd.z);
    // Turn the whole screen group so its centre lands straight ahead (screens keep their relative layout).
    float sx = 0, sy = 0;
    for (const auto& s : a.screens) {
        sx += std::sin(s.cfg.yawDeg * kDeg);
        sy += std::cos(s.cfg.yawDeg * kDeg);
    }
    float groupYaw = a.screens.empty() ? 0.f : std::atan2(sx, sy);
    float yaw = headYaw - groupYaw;
    a.anchor = {quatAxis(0, 1, 0, yaw), loc.pose.position};
    a.anchorValid = true;
    a.recenterRequested = false;
    LOGI("recentered: head %.1f deg, group %.1f deg", headYaw / kDeg, groupYaw / kDeg);
}

bool headPose(App& a, XrTime t, XrPosef& out) {
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(a.viewSpace, a.localSpace, t, &loc)) ||
        !(loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) return false;
    out = loc.pose;
    return true;
}

// ---- settings panel

struct Res { int w, h; const char* label; };
const Res kResolutions[] = {{1920, 1080, "1080p"}, {2560, 1440, "1440p"}, {3200, 1800, "1800p"}, {3840, 2160, "4K"},
                            {2560, 1080, "UW 1080"}, {3440, 1440, "UW 1440"}, {1440, 2560, "縦 1440"}};
constexpr int kResCount = int(sizeof(kResolutions) / sizeof(kResolutions[0]));

int resIndex(const DisplayConfig& d) {
    for (int i = 0; i < kResCount; i++) if (kResolutions[i].w == d.width && kResolutions[i].h == d.height) return i;
    return 1;
}

void openPanel(App& a, XrTime t) {
    XrPosef head;
    if (!headPose(a, t, head)) return;
    XrVector3f fwd = rotate(head.orientation, {0, 0, -1});
    fwd.y = 0;
    fwd = normalize(fwd);
    // With hands (no controllers) open it within reach, a bit lower, so a fingertip can press the buttons.
    const bool near = (a.hands[0].active && a.hands[0].isHand) || (a.hands[1].active && a.hands[1].isHand);
    a.panelW = near ? kPanelNearW : kPanelW;
    XrVector3f pos = add(add(head.position, mul(fwd, near ? 0.42f : 0.7f)), {0, near ? -0.16f : -0.12f, 0});
    a.panelPose = {faceTowards(pos, head.position), pos};
    a.panelOpen = true;
    a.panel.dirty = true;
}

void drawPanelImpl(App& a);
void drawPanel(App& a) {
    auto t0 = std::chrono::steady_clock::now();
    drawPanelImpl(a);
    float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    static int logged = 0;
    if (ms > 4 || logged++ < 3) LOGI("panel redraw took %.1f ms", ms);
}

void drawPanelImpl(App& a) {
    ui::Canvas& c = a.panel.canvas;
    ui::Font& f = a.font;
    const uint32_t bg = ui::rgba(24, 27, 34), btn = ui::rgba(46, 52, 64), btnHover = ui::rgba(70, 80, 98),
                   text = ui::rgba(230, 232, 238), dim = ui::rgba(138, 146, 163), sel = kAccent, danger = ui::rgba(120, 50, 55);
    c.clear(0);
    c.roundRect({0, 0, kPanelPxW, kPanelPxH}, 28, bg);
    a.panelButtons.clear();

    auto button = [&](ui::Rect r, const std::string& label, uint32_t color, std::function<void()> act, bool enabled = true) {
        int idx = int(a.panelButtons.size());
        uint32_t col = !enabled ? ui::rgba(36, 40, 48) : (idx == a.panelHover ? (color == btn ? btnHover : color) : color);
        c.roundRect(r, 12, col);
        int tw = f.measure(label, 30);
        f.draw(c, r.x + (r.w - tw) / 2, r.y + (r.h - 38) / 2, label, 30, enabled ? text : dim);
        a.panelButtons.push_back({r, std::move(act), enabled});
    };

    f.draw(c, 40, 30, "設定", 44, text);
    if (!a.uiConfig.notice.empty()) f.draw(c, 170, 42, a.uiConfig.notice, 26, ui::rgba(242, 184, 75));
    button({kPanelPxW - 100, 24, 64, 56}, "×", btn, [&a] { a.panelOpen = false; });

    const auto& cfg = a.uiConfig;
    int y = 110;
    const int n = int(cfg.displays.size());
    const bool mirror = cfg.mirror;
    const int selId = n > 0 ? std::clamp(a.panelSel, 0, n - 1) : 0;

    f.draw(c, 40, y + 12, "表示", 32, text);
    button({200, y, 380, 64}, "拡張ディスプレイ", mirror ? btn : sel, [&a] { sendControl(a, "{\"op\":\"mode\",\"value\":\"extended\"}"); });
    button({604, y, 380, 64}, "ミラーリング", mirror ? sel : btn, [&a] { sendControl(a, "{\"op\":\"mode\",\"value\":\"mirror\"}"); });
    y += 90;
    for (int i = 0; i < n; i++) {
        const DisplayConfig d = cfg.displays[size_t(i)];
        const bool mirrored = mirror && i == 0;  // display 0 mirrors the PC; the rest are extended screens
        // The name selects the screen that the size/curvature row below adjusts.
        button({30, y, 130, 60}, mirrored ? "PC画面" : "画面 " + std::to_string(i + 1), i == selId ? sel : btn,
               [&a, i] { a.panelSel = i; a.panel.dirty = true; });
        int ri = resIndex(d);
        auto setRes = [&a, i](int idx) {
            const Res& r = kResolutions[(idx + kResCount) % kResCount];
            sendControl(a, "{\"op\":\"resolution\",\"id\":" + std::to_string(i) + ",\"width\":" + std::to_string(r.w) +
                               ",\"height\":" + std::to_string(r.h) + "}");
        };
        button({170, y, 56, 60}, "◀", btn, [=] { setRes(ri - 1); }, !mirrored);
        char label[64];
        if (mirrored) snprintf(label, sizeof(label), "%dx%d", d.width, d.height);
        else snprintf(label, sizeof(label), "%s %dx%d", kResolutions[ri].label, d.width, d.height);
        int lw = f.measure(label, 28);
        f.draw(c, 236 + (300 - lw) / 2, y + 12, label, 28, text);
        button({546, y, 56, 60}, "▶", btn, [=] { setRes(ri + 1); }, !mirrored);
        bool flat = d.shape == "flat";
        button({620, y, 170, 60}, flat ? "平面" : "湾曲", btn, [&a, i, flat] {
            sendControl(a, "{\"op\":\"shape\",\"id\":" + std::to_string(i) + ",\"shape\":\"" + (flat ? "curved" : "flat") + "\"}");
        });
        button({808, y, 176, 60}, "削除", danger, [&a, i] {
            sendControl(a, "{\"op\":\"remove\",\"id\":" + std::to_string(i) + "}");
        }, n > 1 && !cfg.fixedDisplays && !mirrored);
        y += 84;
    }
    const char* addLabel = !cfg.fixedDisplays ? "＋ 画面を追加" : (mirror ? "ミラー中はPCの画面は消灯" : "画面の数 = つないだモニター/ダミープラグの数");
    button({40, y, 944, 64}, addLabel, btn, [&a] { sendControl(a, "{\"op\":\"add\"}"); },
           n < qvd::kMaxDisplays && !cfg.fixedDisplays);
    y += 84;

    // Size and curvature of the selected screen.
    if (n > 0) {
        const DisplayConfig d = cfg.displays[size_t(selId)];
        auto sendLayout = [&a, selId](float widthM, float radiusM) {
            char buf[128];
            snprintf(buf, sizeof(buf), "{\"op\":\"layout\",\"id\":%d,\"widthM\":%.3f,\"radiusM\":%.3f}", selId, widthM, radiusM);
            sendControl(a, buf);
        };
        char label[64];
        f.draw(c, 40, y + 12, "大きさ", 30, text);
        const float w = d.widthM, r = d.radiusM;
        button({150, y, 56, 60}, "−", btn, [=] { sendLayout(std::max(0.4f, w - 0.1f), r); }, w > 0.41f);
        snprintf(label, sizeof(label), "幅 %.1fm", w);
        int lw = f.measure(label, 28);
        f.draw(c, 216 + (190 - lw) / 2, y + 12, label, 28, text);
        button({416, y, 56, 60}, "＋", btn, [=] { sendLayout(std::min(4.0f, w + 0.1f), r); }, w < 3.99f);

        // Curvature as radius / distance: smaller = stronger curve.
        static const float kRatios[] = {0.6f, 0.8f, 1.0f, 1.5f, 2.5f, 5.0f};
        static const char* kCurveNames[] = {"強い", "やや強い", "標準", "やや弱い", "弱い", "ほぼ平ら"};
        constexpr int kCurveCount = int(sizeof(kRatios) / sizeof(kRatios[0]));
        const bool curved = d.shape != "flat";
        float ratio = r / std::max(0.3f, d.distanceM);
        int ci = 0;
        for (int k = 1; k < kCurveCount; k++)
            if (std::fabs(std::log(kRatios[k] / ratio)) < std::fabs(std::log(kRatios[ci] / ratio))) ci = k;
        const float dist = d.distanceM;
        auto setCurve = [=](int k) { sendLayout(w, dist * kRatios[k]); };
        f.draw(c, 500, y + 12, "曲がり", 30, text);
        button({610, y, 56, 60}, "−", btn, [=] { setCurve(ci + 1); }, curved && ci + 1 < kCurveCount);
        const char* cl = curved ? kCurveNames[ci] : "平面";
        lw = f.measure(cl, 28);
        f.draw(c, 676 + (232 - lw) / 2, y + 12, cl, 28, curved ? text : dim);
        button({918, y, 56, 60}, "＋", btn, [=] { setCurve(ci - 1); }, curved && ci > 0);
    }
    y += 110;

    bool questAudio = cfg.audioOutput == "quest";
    f.draw(c, 40, y + 12, "音声", 32, text);
    button({200, y, 380, 64}, "PCのスピーカー", questAudio ? btn : sel, [&a] { sendControl(a, "{\"op\":\"audio\",\"output\":\"mac\"}"); });
    button({604, y, 380, 64}, "Quest", questAudio ? sel : btn, [&a] { sendControl(a, "{\"op\":\"audio\",\"output\":\"quest\"}"); });
    y += 90;

    f.draw(c, 40, y + 12, "手で操作", 32, text);
    button({200, y, 380, 64}, "オフ", cfg.handInput ? btn : sel, [&a] { sendControl(a, "{\"op\":\"hands\",\"value\":false}"); });
    button({604, y, 380, 64}, "オン（指でつまむ）", cfg.handInput ? sel : btn, [&a] { sendControl(a, "{\"op\":\"hands\",\"value\":true}"); });
    y += 90;

    f.draw(c, 40, y + 12, "省電力", 32, text);
    button({200, y, 380, 64}, "オフ（90Hz）", cfg.powerSave ? btn : sel, [&a] { sendControl(a, "{\"op\":\"powersave\",\"value\":false}"); });
    button({604, y, 380, 64}, "オン（72Hz）", cfg.powerSave ? sel : btn, [&a] { sendControl(a, "{\"op\":\"powersave\",\"value\":true}"); });
    y += 90;

    f.draw(c, 40, y + 12, "センサー", 32, text);
    button({200, y, 380, 64}, "送信しない", cfg.sensorStream ? btn : sel, [&a] { sendControl(a, "{\"op\":\"sensors\",\"value\":false}"); });
    button({604, y, 380, 64}, "PCへ送信", cfg.sensorStream ? sel : btn, [&a] { sendControl(a, "{\"op\":\"sensors\",\"value\":true}"); });
    y += 90;

    f.draw(c, 40, y + 12, "背景", 32, text);
    button({200, y, 380, 64}, "パススルー", cfg.passthrough ? sel : btn, [&a] { sendControl(a, "{\"op\":\"background\",\"value\":\"passthrough\"}"); });
    button({604, y, 380, 64}, "暗い部屋", cfg.passthrough ? btn : sel, [&a] { sendControl(a, "{\"op\":\"background\",\"value\":\"dark\"}"); });
    y += 100;

    button({40, y, 462, 64}, "画面を正面に戻す", btn, [&a] { a.recenterRequested = true; });
    button({522, y, 462, 64}, "姿勢の基準をリセット", btn, [&a] { a.posture.resetRequested = true; });
    y += 84;
    f.draw(c, 40, y, "画面の左上・右上の角をトリガー/指でつまんで移動。前後はスティック/手を前後に。", 24, dim);
    a.panel.dirty = true;
}

void drawLaserButton(App& a) {
    ui::Canvas& c = a.laserButton.canvas;
    const bool on = a.uiConfig.laserAlways;
    c.clear(0);
    c.roundRect({2, 2, kGearPxW - 4, kGearPxH - 4}, 26, on ? kAccent : ui::rgba(24, 27, 34));
    const char* label = on ? "光線 ON" : "光線 OFF";
    int tw = a.font.measure(label, 44);
    a.font.draw(c, (kGearPxW - tw) / 2, (kGearPxH - 56) / 2, label, 44, on ? ui::rgba(6, 18, 31) : ui::rgba(230, 232, 238));
    a.laserButton.dirty = true;
}

void drawStaticOverlays(App& a) {
    drawLaserButton(a);
    // gear button
    {
        ui::Canvas& c = a.gear.canvas;
        c.clear(0);
        c.roundRect({2, 2, kGearPxW - 4, kGearPxH - 4}, 26, ui::rgba(24, 27, 34));
        int tw = a.font.measure("設定", 52);
        a.font.draw(c, (kGearPxW - tw) / 2, (kGearPxH - 66) / 2, "設定", 52, ui::rgba(230, 232, 238));
        a.gear.dirty = true;
    }
    // cursor dot
    {
        ui::Canvas& c = a.cursor.canvas;
        c.clear(0);
        c.circle(32, 32, 30, ui::rgba(20, 20, 24, 200));
        c.circle(32, 32, 22, ui::rgba(255, 255, 255));
        a.cursor.dirty = true;
    }
    // laser: bright near the hand, fading out towards the far end (top row = far)
    {
        ui::Canvas& c = a.laser.canvas;
        for (int y = 0; y < c.height(); y++) {
            uint8_t alpha = uint8_t(40 + 160 * y / c.height());
            c.fill({0, y, c.width(), 1}, ui::rgba(200, 225, 255, alpha));
        }
        a.laser.dirty = true;
    }
    // grab highlight: a solid accent sheet drawn just behind the screen, visible as a rim
    a.highlight.canvas.clear(ui::rgba(90, 169, 255, 230));
    a.highlight.dirty = true;
}

bool initOverlays(App& a) {
    if (!a.font.loaded()) a.font.load("/system/fonts/NotoSansCJK-Regular.ttc");
    auto mk = [&](ui::Overlay& o, int w, int h) { return o.create(a.session, a.xrCreateSwapchainAndroidSurfaceKHR, a.env, w, h); };
    if (!mk(a.panel, kPanelPxW, kPanelPxH) || !mk(a.gear, kGearPxW, kGearPxH) || !mk(a.batteryOverlay, kGearPxW, kGearPxH) ||
        !mk(a.laserButton, kGearPxW, kGearPxH) ||
        !mk(a.postureOverlay, kPosturePxW, kGearPxH) || !mk(a.cursor, 64, 64) || !mk(a.laser, 8, 256) ||
        !mk(a.highlight, 8, 8) || !mk(a.hostCursor, App::kHostCursorPx, App::kHostCursorPx)) {
        return false;
    }
    drawStaticOverlays(a);
    drawPanel(a);  // pre-render so the first open is instant (also logs the redraw cost)
    return true;
}

// ---- battery badge next to the settings button


void updateBatteryOverlay(App& a) {
    const auto& b = a.battery;
    if (!b.valid) return;
    std::string sub;
    if (b.charging) sub = "充電中";
    else if (b.currentMa < -50) {
        float hours = b.chargeUah / 1000.f / -b.currentMa;
        char buf[32];
        snprintf(buf, sizeof(buf), "残り約%.1f時間", hours);
        sub = buf;
    }
    std::string key = std::to_string(b.pct) + "|" + sub;
    if (key == a.batteryText) return;
    a.batteryText = key;

    ui::Canvas& c = a.batteryOverlay.canvas;
    c.clear(0);
    c.roundRect({2, 2, kGearPxW - 4, kGearPxH - 4}, 26, ui::rgba(24, 27, 34));
    // battery glyph
    uint32_t col = b.pct <= 20 ? ui::rgba(239, 107, 107) : (b.charging ? ui::rgba(76, 195, 138) : ui::rgba(230, 232, 238));
    c.frame({22, 34, 56, 30}, 3, col);
    c.fill({78, 42, 5, 14}, col);
    c.fill({27, 39, std::max(1, 46 * std::clamp(b.pct, 0, 100) / 100), 20}, col);
    std::string pct = std::to_string(b.pct) + "%";
    a.font.draw(c, 96, sub.empty() ? 26 : 10, pct, sub.empty() ? 52 : 44, ui::rgba(230, 232, 238));
    if (!sub.empty()) a.font.draw(c, 96, 64, sub, 26, ui::rgba(138, 146, 163));
    a.batteryOverlay.dirty = true;
}

// ---- posture badge

/// Estimated load on the cervical spine for a given forward head tilt (Hansraj 2014 model, rough guide).
float neckLoadKg(float deg) {
    static const float a[] = {0, 15, 30, 45, 60}, kg[] = {5.0f, 12.2f, 18.1f, 22.2f, 27.2f};
    deg = std::clamp(deg, 0.f, 60.f);
    for (int i = 0; i < 4; i++)
        if (deg <= a[i + 1]) return kg[i] + (kg[i + 1] - kg[i]) * (deg - a[i]) / (a[i + 1] - a[i]);
    return kg[4];
}

// Rough head/neck geometry (adult averages) relative to the headset, in the head's own frame (-Z forward).
const XrVector3f kHeadCentreFromHmd{0, -0.02f, 0.09f};  // head centre sits ~9 cm behind the visor
const XrVector3f kNeckBaseFromHmd{0, -0.22f, 0.12f};     // C7 / base of the neck, measured upright

/// Forward tilt of the neck (C7 -> head centre) from vertical, in degrees, in the reference frame.
float neckTiltDeg(const XrPosef& refHmd, const XrPosef& hmd) {
    // The neck base stays where it was in the reference posture (the torso is assumed not to move).
    XrQuaternionf refYaw = refHmd.orientation;
    XrVector3f base = add(refHmd.position, rotate(refYaw, kNeckBaseFromHmd));
    XrVector3f head = add(hmd.position, rotate(hmd.orientation, kHeadCentreFromHmd));
    XrVector3f v = rotate(conj(refYaw), sub(head, base));  // in the reference head frame
    return std::atan2(-v.z, v.y) / kDeg;                   // + = head ahead of the neck base
}

void updatePosture(App& a, XrTime t) {
    XrPosef head;
    if (!headPose(a, t, head)) return;
    auto& p = a.posture;
    if (!p.baseSet || p.resetRequested) {
        // Take the reference only once the head has been still (<1.5 cm, <4°) and roughly level
        // (within 20°) for 1.5 s, so picking the headset up or glancing around doesn't count.
        XrVector3f f = rotate(head.orientation, {0, 0, -1});
        float pitch = std::asin(std::clamp(f.y, -1.f, 1.f)) / kDeg;
        XrVector3f cf = rotate(p.candidate.orientation, {0, 0, -1});
        bool still = p.candidateSince && length(sub(head.position, p.candidate.position)) < 0.015f && dot(f, cf) > std::cos(4 * kDeg);
        if (!still || std::fabs(pitch) > 20) {
            p.candidate = head;
            p.candidateSince = t;
        } else if (t - p.candidateSince > 1'500'000'000) {
            // Keep only the heading so that looking straight ahead counts as 0.
            p.base = {quatAxis(0, 1, 0, std::atan2(-f.x, -f.z)), head.position};
            p.baseSet = true;
            p.resetRequested = false;
            p.valid = false;
            p.candidateSince = 0;
            a.postureText.clear();
            LOGI("posture reference set");
        }
        if (!p.baseSet) return;
    }
    XrVector3f fwd = rotate(head.orientation, {0, 0, -1});
    float down = -std::asin(std::clamp(fwd.y, -1.f, 1.f)) / kDeg;
    float fwdCm = -rotate(conj(p.base.orientation), sub(head.position, p.base.position)).z * 100.f;
    float neck = neckTiltDeg(p.base, head) - neckTiltDeg(p.base, p.base);
    // ~1 s smoothing at 72-90 Hz
    const float k = 0.02f;
    p.downDeg = p.valid ? p.downDeg + (down - p.downDeg) * k : down;
    p.forwardCm = p.valid ? p.forwardCm + (fwdCm - p.forwardCm) * k : fwdCm;
    p.neckDeltaDeg = p.valid ? p.neckDeltaDeg + (neck - p.neckDeltaDeg) * k : neck;
    p.valid = true;

    // Redraw at most 4x per second, and only when the rounded values change.
    if (t - p.lastDraw < 250'000'000) return;
    float deg = std::max(0.f, p.downDeg);
    int degI = int(std::lround(deg));
    int cm = int(std::lround(p.forwardCm));
    int neckI = int(std::lround(p.neckDeltaDeg));
    std::string key = std::to_string(degI) + "|" + std::to_string(cm) + "|" + std::to_string(neckI);
    if (key == a.postureText) return;
    a.postureText = key;
    p.lastDraw = t;

    const uint32_t ok = ui::rgba(76, 195, 138), warn = ui::rgba(242, 184, 75), bad = ui::rgba(239, 107, 107),
                   ghost = ui::rgba(90, 96, 110), dim = ui::rgba(138, 146, 163);
    const bool neckMode = cm >= 3 || neckI >= 5;  // head has moved forward: show neck posture vs reference
    uint32_t col = neckMode ? (neckI < 10 ? ok : (neckI < 20 ? warn : bad)) : (deg < 15 ? ok : (deg < 30 ? warn : bad));

    ui::Canvas& c = a.postureOverlay.canvas;
    c.clear(0);
    c.roundRect({2, 2, kPosturePxW - 4, kGearPxH - 4}, 26, ui::rgba(24, 27, 34));
    // Side view (facing right): neck base fixed, neck line to the head; the reference posture in grey.
    const float sx = 44, sy = 94, len = 40, r = 12;
    auto figure = [&](float neckDeg, float headDownDeg, uint32_t color) {
        float na = std::clamp(neckDeg, -20.f, 70.f) * kDeg;
        float hx = sx + std::sin(na) * len, hy = sy - std::cos(na) * len;
        for (int i = 0; i <= 16; i++) c.circle(sx + (hx - sx) * i / 16.f, sy + (hy - sy) * i / 16.f, 2.5f, color);
        c.circle(hx, hy - r * 0.6f, r, color);
        // gaze tick shows where the face points
        float ga = std::clamp(headDownDeg, -40.f, 80.f) * kDeg;
        float gx = hx + std::cos(ga) * (r + 10), gy = hy - r * 0.6f + std::sin(ga) * (r + 10);
        c.circle(gx, gy, 3.f, color);
    };
    c.fill({int(sx) - 22, int(sy), 44, 4}, dim);
    if (neckMode) figure(0, 0, ghost);
    figure(neckMode ? p.neckDeltaDeg : 0, p.downDeg, col);

    char line1[64], line2[96];
    if (neckMode) {
        snprintf(line1, sizeof(line1), "首 前傾 %+d°", neckI);
        snprintf(line2, sizeof(line2), "基準から 頭%dcm前・下向き%d°", cm, degI);
    } else {
        snprintf(line1, sizeof(line1), "下向き %d°", degI);
        snprintf(line2, sizeof(line2), "首への負担 約%.0fkg（目安）", neckLoadKg(deg));
    }
    if (p.resetRequested) snprintf(line2, sizeof(line2), "基準を取得中…正面を向いて静止");
    a.font.draw(c, 100, 10, line1, 44, col);
    a.font.draw(c, 100, 66, line2, 24, dim);
    a.postureOverlay.dirty = true;
}

// ---- interaction

/// Direct touch: when the index fingertip is just in front of the panel it overrides the ray (hover follows
/// the finger), and pushing it ~1 cm in counts as a press. Pulling back 2.5 cm releases (hysteresis).
void updatePanelTouch(App& a, App::HandInput& h) {
    const bool wasNear = h.touchNear;
    h.touchNear = false;
    if (!a.panelOpen || !h.isHand || !h.hasTip) { h.touching = false; return; }
    XrVector3f lp = rotate(conj(a.panelPose.orientation), sub(h.tip, a.panelPose.position));  // +z = towards the user
    const float w = a.panelW, ht = panelH(a);
    const bool inside = std::fabs(lp.x) < w / 2 && std::fabs(lp.y) < ht / 2;
    if (!inside || lp.z > (wasNear ? 0.12f : 0.08f) || lp.z < -0.06f) { h.touching = false; return; }
    h.touchNear = true;
    h.target = App::HandInput::Panel;
    h.screen = -1;
    h.onEdge = false;
    h.u = lp.x / w + 0.5f;
    h.v = 0.5f - lp.y / ht;
    h.hitPoint = add(a.panelPose.position, rotate(a.panelPose.orientation, {lp.x, lp.y, 0}));
    h.hitDist = length(sub(h.hitPoint, h.origin));
    // The finger, not the pinch, presses while it is this close.
    const bool pressed = !h.touching && lp.z < 0.01f;
    if (pressed) h.touching = true;
    else if (h.touching && lp.z > 0.025f) h.touching = false;
    h.select = h.touching;
    h.selectPressed = pressed;
}

void updateInteraction(App& a, XrTime t) {
    float dt = a.lastFrameTime ? float(t - a.lastFrameTime) * 1e-9f : 0.f;
    a.lastFrameTime = t;
    if (dt > 0.1f) dt = 0.1f;

    // Hit test each controller ray against UI and screens (nearest wins).
    int hover = -1;
    for (auto& h : a.hands) {
        h.target = App::HandInput::None;
        h.screen = -1;
        h.onEdge = false;
        h.nearTop = false;
        if (!h.active) continue;
        float best = 1e9f, u, v;
        auto consider = [&](App::HandInput::Target tgt, const ScreenGeom& g, int screen) {
            float d = hitGeom(g, h.origin, h.dir, u, v);
            if (d > 0 && d < best) {
                best = d;
                h.target = tgt;
                h.screen = screen;
                h.u = u;
                h.v = v;
                h.hitDist = d;
                h.hitPoint = add(h.origin, mul(h.dir, d));
                // Only the two top corners grab, so the bottom (taskbar/dock) and sides never move a screen by accident.
                h.onEdge = tgt == App::HandInput::Screen && v * g.h < kCornerM &&
                           (u * g.w < kCornerM || (1 - u) * g.w < kCornerM);
            }
        };
        // The settings panel is drawn on top of everything, so it also wins the ray even when a screen is nearer.
        if (a.panelOpen) consider(App::HandInput::Panel, quadGeom(a.panelPose, a.panelW, panelH(a)), -1);
        if (h.target != App::HandInput::Panel) consider(App::HandInput::Gear, quadGeom(gearPose(a), kGearW, kGearH), -1);
        if (h.target != App::HandInput::Panel) consider(App::HandInput::LaserButton, quadGeom(laserButtonPose(a), kGearW, kGearH), -1);
        for (size_t i = 0; h.target != App::HandInput::Panel && i < a.screens.size(); i++) {
            const DisplayConfig& c = a.grab.screenId == a.screens[i].cfg.id ? a.grab.cfg : a.screens[i].cfg;
            consider(App::HandInput::Screen, geometry(a, c), int(i));
        }
        if (h.target == App::HandInput::None) {
            // Pointing slightly outside a screen near its top (margin 15 cm): laser only, no cursor.
            const float m = 0.15f;
            for (size_t si = 0; si < a.screens.size(); si++) {
                const auto& s = a.screens[si];
                const DisplayConfig& c = a.grab.screenId == s.cfg.id ? a.grab.cfg : s.cfg;
                ScreenGeom g = geometry(a, c);
                float d = hitGeom(g, h.origin, h.dir, u, v, false);
                if (d > 0 && u > -m / g.w && u < 1 + m / g.w && v > -m / g.h && v <= 0.5f) {
                    h.nearTop = true;
                    h.nearScreen = int(si);
                    h.nearDist = d;
                    break;
                }
            }
        }
        updatePanelTouch(a, h);
        // Hands on the keyboard: no laser, no pinch (unless the finger is at the panel or a drag is under way).
        if (h.typing && !h.touchNear && a.grab.hand != int(&h - a.hands)) {
            h.target = App::HandInput::None;
            h.nearTop = false;
            h.onEdge = false;
            h.select = h.selectPressed = false;
            continue;
        }
        if (h.target == App::HandInput::Panel) {
            int px = int(h.u * kPanelPxW), py = int(h.v * kPanelPxH);
            for (size_t b = 0; b < a.panelButtons.size(); b++)
                if (a.panelButtons[b].enabled && a.panelButtons[b].r.contains(px, py)) hover = int(b);
        }
    }
    if (hover != a.panelHover) {
        a.panelHover = hover;
        if (a.panelOpen) drawPanel(a);
    }

    if (a.menuPressed) {
        if (a.panelOpen) a.panelOpen = false;
        else openPanel(a, t);
    }

    // Dragging a screen
    if (a.grab.hand >= 0) {
        auto& h = a.hands[a.grab.hand];
        if (!h.active || (!h.select && !h.grab)) {
            // Release: commit the layout to the host (it saves it and echoes the config back).
            const DisplayConfig& c = a.grab.cfg;
            char buf[256];
            snprintf(buf, sizeof(buf),
                     "{\"op\":\"layout\",\"id\":%d,\"yawDeg\":%.2f,\"pitchDeg\":%.2f,\"distanceM\":%.3f,\"radiusM\":%.3f,\"heightM\":0}",
                     c.id, c.yawDeg, c.pitchDeg, c.distanceM, c.radiusM);
            sendControl(a, buf);
            for (auto& s : a.screens) if (s.cfg.id == c.id) s.cfg = c;
            a.grab = App::Grab{};
        } else {
            if (h.isHand) {
                // No thumbstick: moving the hand away from / towards the head pushes / pulls (amplified).
                XrPosef head;
                if (headPose(a, t, head)) {
                    float hd = length(sub(h.origin, head.position));
                    a.grab.dist = std::clamp(a.grab.startDist + (hd - a.grab.startHandDist) * 4.f, 0.25f, 6.0f);
                }
            } else {
                a.grab.dist = std::clamp(a.grab.dist + h.stickY * 1.5f * dt, 0.25f, 6.0f);
            }
            XrVector3f v = toAnchor(a, add(h.origin, mul(h.dir, a.grab.dist)));
            float d = std::max(0.3f, length(v));
            float yaw = std::atan2(-v.x, -v.z) - a.grab.offYaw;
            float pitch = std::asin(std::clamp(v.y / d, -1.f, 1.f)) - a.grab.offPitch;
            a.grab.cfg.yawDeg = yaw / kDeg;
            a.grab.cfg.pitchDeg = pitch / kDeg;
            a.grab.cfg.distanceM = d;
            a.grab.cfg.radiusM = d * a.grab.curveRatio;
        }
        return;
    }

    for (int i = 0; i < 2; i++) {
        auto& h = a.hands[i];
        bool startGrab = h.target == App::HandInput::Screen && h.onEdge && (h.selectPressed || h.grabPressed);
        if (startGrab) {
            const Screen& s = a.screens[size_t(h.screen)];
            ScreenGeom g = geometry(a, s.cfg);
            XrVector3f hp = toAnchor(a, h.hitPoint), cp = toAnchor(a, g.centerPoint());
            float hd = length(hp), cd = length(cp);
            float hy = std::atan2(-hp.x, -hp.z), hpit = std::asin(std::clamp(hp.y / hd, -1.f, 1.f));
            float cy = std::atan2(-cp.x, -cp.z), cpit = std::asin(std::clamp(cp.y / cd, -1.f, 1.f));
            a.grab.hand = i;
            a.grab.screenId = s.cfg.id;
            a.grab.dist = h.hitDist;
            a.grab.startDist = h.hitDist;
            {
                XrPosef head;
                a.grab.startHandDist = headPose(a, t, head) ? length(sub(h.origin, head.position)) : 0;
            }
            a.grab.offYaw = hy - cy;
            a.grab.offPitch = hpit - cpit;
            a.grab.cfg = s.cfg;
            // Express the layout as yaw/pitch/distance around the head; height folds into pitch.
            a.grab.cfg.yawDeg = cy / kDeg;
            a.grab.cfg.pitchDeg = cpit / kDeg;
            a.grab.cfg.heightM = 0;
            a.grab.curveRatio = std::max(kMinCurveRatio, s.cfg.radiusM / std::max(0.3f, s.cfg.distanceM));
            a.grab.cfg.distanceM = cd;
            a.grab.cfg.radiusM = cd * a.grab.curveRatio;
            return;
        }
        // One press per 0.4 s on UI: a flickering pinch otherwise sends the same command several times.
        if (h.selectPressed && (h.target == App::HandInput::Gear || h.target == App::HandInput::Panel ||
                                h.target == App::HandInput::LaserButton)) {
            if (t - a.lastPressTime < 400'000'000) continue;
            a.lastPressTime = t;
        }
        if (h.selectPressed && h.target == App::HandInput::LaserButton) {
            // Flip locally right away; the host saves it and echoes the config back.
            a.uiConfig.laserAlways = !a.uiConfig.laserAlways;
            drawLaserButton(a);
            sendControl(a, a.uiConfig.laserAlways ? "{\"op\":\"laser\",\"value\":true}" : "{\"op\":\"laser\",\"value\":false}");
            return;
        }
        if (h.selectPressed && h.target == App::HandInput::Gear) {
            if (a.panelOpen) a.panelOpen = false;
            else openPanel(a, t);
            return;
        }
        if (h.selectPressed && h.target == App::HandInput::Panel && a.panelHover >= 0) {
            auto act = a.panelButtons[size_t(a.panelHover)].action;
            if (act) act();
            if (a.panelOpen) drawPanel(a);
            return;
        }
    }
}

// ---- layers

struct LayerList {
    std::vector<XrCompositionLayerBaseHeader*> layers;
    std::vector<XrCompositionLayerQuad> quads;
    std::vector<XrCompositionLayerCylinderKHR> cylinders;
    std::vector<XrCompositionLayerSettingsFB> settings;
    std::vector<XrCompositionLayerImageLayoutFB> layouts;
    LayerList() {
        // Pointers into these vectors are handed to xrEndFrame, so they must never reallocate.
        quads.reserve(16);
        cylinders.reserve(16);
        settings.reserve(16);
        layouts.reserve(32);
    }
};

const void* layerChain(App& a, LayerList& L, bool sharpen) {
    const void* next = nullptr;
    if (a.has(XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME)) {
        // Our surfaces are written top row first; the compositor samples GL-style (bottom row first).
        XrCompositionLayerImageLayoutFB il{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
        il.flags = XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
        L.layouts.push_back(il);
        next = &L.layouts.back();
    }
    if (sharpen && a.has(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME)) {
        // Compositor-side supersampling + sharpening makes small text noticeably crisper.
        XrCompositionLayerSettingsFB st{XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
        st.layerFlags = XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB | XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB;
        st.next = const_cast<void*>(next);
        L.settings.push_back(st);
        next = &L.settings.back();
    }
    return next;
}

void pushQuad(App& a, LayerList& L, XrSwapchain sc, int pw, int ph, const XrPosef& pose, float w, float h, bool alpha, bool sharpen) {
    XrCompositionLayerQuad l{XR_TYPE_COMPOSITION_LAYER_QUAD};
    l.next = layerChain(a, L, sharpen);
    l.layerFlags = alpha ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;
    l.space = a.localSpace;
    l.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    l.subImage.swapchain = sc;
    l.subImage.imageRect = {{0, 0}, {pw, ph}};
    l.pose = pose;
    l.size = {w, h};
    L.quads.push_back(l);
    L.layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&L.quads.back()));
}

void pushGeom(App& a, LayerList& L, XrSwapchain sc, int pw, int ph, const ScreenGeom& g, bool alpha, bool sharpen) {
    if (!g.curved) {
        pushQuad(a, L, sc, pw, ph, g.pose, g.w, g.h, alpha, sharpen);
        return;
    }
    XrCompositionLayerCylinderKHR l{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
    l.next = layerChain(a, L, sharpen);
    l.layerFlags = alpha ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;
    l.space = a.localSpace;
    l.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    l.subImage.swapchain = sc;
    l.subImage.imageRect = {{0, 0}, {pw, ph}};
    l.pose = g.pose;
    l.radius = g.radius;
    l.centralAngle = g.angle;
    l.aspectRatio = g.w / g.h;
    L.cylinders.push_back(l);
    L.layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&L.cylinders.back()));
}

/// Host pointer as a small quad lying on the screen surface at the pointer position.
void pushHostCursor(App& a, LayerList& L) {
    int ch, x, y;
    {
        std::lock_guard<std::mutex> lock(a.hostCursorMutex);
        auto& c = a.hostCursorNet;
        if (c.shapeDirty) {
            // Fit the bitmap into the square canvas (downscale only if larger), top-left aligned.
            const int N = App::kHostCursorPx;
            const int S = std::max(c.w, c.h);
            const float k = S > N ? float(S) / N : 1.f;
            ui::Canvas& cv = a.hostCursor.canvas;
            cv.clear(0);
            uint32_t* dst = cv.data();
            for (int py = 0; py < N; py++) {
                int sy = int(py * k);
                if (sy >= c.h) break;
                for (int px = 0; px < N; px++) {
                    int sx = int(px * k);
                    if (sx >= c.w) break;
                    dst[py * N + px] = c.px[size_t(sy) * c.w + sx];
                }
            }
            a.hostCursor.dirty = true;
            a.hcW = c.w; a.hcH = c.h; a.hcHotX = c.hotX; a.hcHotY = c.hotY;
            c.shapeDirty = false;
        }
        ch = c.channel; x = c.x; y = c.y;
    }
    if (ch < 0 || a.hcW == 0) return;
    for (auto& s : a.screens) {
        if (!s.swapchain || s.cfg.id != ch) continue;
        const DisplayConfig& c = a.grab.screenId == s.cfg.id ? a.grab.cfg : s.cfg;
        ScreenGeom g = geometry(a, c);
        const float side = float(App::kHostCursorPx) * std::max(1.f, float(std::max(a.hcW, a.hcH)) / App::kHostCursorPx);
        // Centre of the (square) canvas in stream pixels, then in u,v.
        float u = (x - a.hcHotX + side / 2) / float(c.width);
        float v = (y - a.hcHotY + side / 2) / float(c.height);
        float sideM = side / float(c.width) * g.w;
        XrPosef local;
        if (!g.curved) {
            local = {{0, 0, 0, 1}, {(u - 0.5f) * g.w, (0.5f - v) * g.h, 0.002f}};
        } else {
            float th = (u - 0.5f) * g.angle, r = g.radius - 0.002f;
            local = {quatAxis(0, 1, 0, -th), {r * std::sin(th), (0.5f - v) * g.h, -r * std::cos(th)}};
        }
        a.hostCursor.upload();
        pushQuad(a, L, a.hostCursor.swapchain(), App::kHostCursorPx, App::kHostCursorPx, composePose(g.pose, local), sideM, sideM, true, false);
        return;
    }
}

void renderFrame(App& a) {
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(a.session, &wi, &fs))) return;
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    xrBeginFrame(a.session, &bi);
    const XrTime t = fs.predictedDisplayTime;

    {
        std::optional<AppConfig> c;
        {
            std::lock_guard<std::mutex> lock(a.configMutex);
            c.swap(a.pendingConfig);
        }
        if (c) {
            applyConfig(a, *c);
            if (a.panelOpen) drawPanel(a);
        }
    }
    if (!a.overlaysReady) a.overlaysReady = initOverlays(a);
    syncInput(a, t);
    updateAnchor(a, t);
    if (a.overlaysReady) updateInteraction(a, t);

    LayerList L;
    XrCompositionLayerPassthroughFB pt{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
    if (fs.shouldRender) {
        if (a.passthroughOn && a.passthroughLayer) {
            pt.layerHandle = a.passthroughLayer;
            L.layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&pt));
        }

        // Highlight rim behind the screen that is hovered on its edge or being dragged.
        int hl = -1;
        for (auto& h : a.hands) if (h.target == App::HandInput::Screen && h.onEdge) hl = a.screens[size_t(h.screen)].cfg.id;
        if (a.grab.hand >= 0) hl = a.grab.screenId;

        for (auto& s : a.screens) {
            if (!s.swapchain) continue;
            const DisplayConfig& c = a.grab.screenId == s.cfg.id ? a.grab.cfg : s.cfg;
            ScreenGeom g = geometry(a, c);
            if (a.overlaysReady && s.cfg.id == hl) {
                ScreenGeom r = g;
                const float rim = 0.015f;
                if (g.curved) {
                    r.radius = g.radius + 0.01f;
                    r.angle = (g.w + 2 * rim) / r.radius;
                } else {
                    r.pose.position = add(g.pose.position, rotate(g.pose.orientation, {0, 0, -0.01f}));
                }
                r.w = g.w + 2 * rim;
                r.h = g.h + 2 * rim;
                pushGeom(a, L, a.highlight.swapchain(), 8, 8, r, true, false);
            }
            pushGeom(a, L, s.swapchain, c.width, c.height, g, false, true);
        }

        if (a.overlaysReady) pushHostCursor(a, L);

        if (a.overlaysReady) {
            a.gear.upload();
            a.laserButton.upload();
            a.panel.upload();
            a.cursor.upload();
            a.laser.upload();
            a.highlight.upload();
            pushQuad(a, L, a.gear.swapchain(), kGearPxW, kGearPxH, gearPose(a), kGearW, kGearH, true, false);
            pushQuad(a, L, a.laserButton.swapchain(), kGearPxW, kGearPxH, laserButtonPose(a), kGearW, kGearH, true, false);
            updateBatteryOverlay(a);
            a.batteryOverlay.upload();
            if (!a.batteryText.empty())
                pushQuad(a, L, a.batteryOverlay.swapchain(), kGearPxW, kGearPxH, batteryPose(a), kGearW, kGearH, true, false);
            updatePosture(a, t);
            a.postureOverlay.upload();
            if (!a.postureText.empty())
                pushQuad(a, L, a.postureOverlay.swapchain(), kPosturePxW, kGearPxH, posturePose(a), kPostureW, kGearH, true, false);
            if (a.panelOpen) pushQuad(a, L, a.panel.swapchain(), kPanelPxW, kPanelPxH, a.panelPose, a.panelW, panelH(a), true, true);

            XrPosef head;
            bool haveHead = headPose(a, t, head);
            for (int hi = 0; hi < 2; hi++) {
                auto& h = a.hands[hi];
                if (!h.active || !haveHead) continue;
                const bool always = a.uiConfig.laserAlways && !h.typing;
                // Laser OFF: only while pointing at UI, dragging, or at the upper half of the top screen.
                if (!always && h.target == App::HandInput::None && a.grab.hand != hi && !h.nearTop) continue;
                if (h.touchNear) {
                    // Fingertip over the panel: no laser, just a dot where the finger will press.
                    XrVector3f p = add(h.hitPoint, rotate(a.panelPose.orientation, {0, 0, 0.003f}));
                    const float size = h.touching ? 0.014f : 0.009f;
                    pushQuad(a, L, a.cursor.swapchain(), 64, 64, {a.panelPose.orientation, p}, size, size, true, false);
                    continue;
                }
                // Resting on a screen where you read/work shouldn't paint a laser over it: without "always",
                // only the top screen's upper half shows it (the grab handles are there). The open panel shows it too.
                if (!always && !a.panelOpen && a.grab.hand != hi && h.target == App::HandInput::Screen &&
                    (h.v > 0.5f || h.screen != topScreen(a))) continue;
                if (!always && !a.panelOpen && a.grab.hand != hi && h.target == App::HandInput::None && h.nearTop &&
                    h.nearScreen != topScreen(a)) continue;
                float len = h.target != App::HandInput::None ? h.hitDist : (h.nearTop ? h.nearDist : 1.5f);
                XrVector3f mid = add(h.origin, mul(h.dir, len / 2));
                XrVector3f y = h.dir;
                XrVector3f zc = sub(head.position, mid);
                XrVector3f z = normalize(sub(zc, mul(y, dot(zc, y))));
                XrVector3f x = cross(y, z);
                pushQuad(a, L, a.laser.swapchain(), 8, 256, {quatFromAxes(x, y, z), mid}, 0.003f, len, true, false);
                if (h.target != App::HandInput::None) {
                    XrVector3f p = add(h.hitPoint, mul(h.dir, -0.004f));
                    float size = h.onEdge ? 0.02f : 0.012f;
                    pushQuad(a, L, a.cursor.swapchain(), 64, 64, {faceTowards(p, h.origin), p}, size, size, true, false);
                }
            }
        }
    }

    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = t;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = uint32_t(L.layers.size());
    ei.layers = L.layers.data();
    XrResult er = xrEndFrame(a.session, &ei);
    if (XR_FAILED(er)) LOGE("xrEndFrame failed %d (%u layers)", er, ei.layerCount);

    a.framesThisSecond++;
    collectSensors(a, t);
    sendStats(a);
}
