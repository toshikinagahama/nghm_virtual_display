// NGHM Virtual Display — Windows host.
// Same protocol, dashboard and behaviour as the Mac host (host-mac/Sources/QVDHost/App.swift).
#include <winsock2.h>

#include <mfapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <timeapi.h>

#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "adb.h"
#include "audio.h"
#include "blank.h"
#include "common.h"
#include "config.h"
#include "dashboard_html.h"
#include "json.h"
#include "pipeline.h"
#include "server.h"
#include "vdd.h"

namespace {

const char* kUsage =
    "usage: qvd-host.exe [options]\n"
    "  --port N            Quest connection port (default 47800)\n"
    "  --dashboard-port N  dashboard port (default 47801), 0 disables it\n"
    "  --mirror            mirror the primary monitor for this run (no driver needed)\n"
    "  --console           show a console window with the log\n";

class App {
public:
    bool start(uint16_t port, uint16_t dashPort, bool forceMirror) {
        config_ = AppConfig::load();
        if (forceMirror) config_.mode = "mirror";
        if (vdd_.open()) qlog("extended displays: Parsec VDD");
        else qlog("Parsec VDD not installed: extended mode uses secondary monitors / HDMI dummy plugs (%zu connected)",
                  secondaryMonitors().size());
        logDisplayDevices();
        monitorsSeen_ = monitorKey();
        if (config_.mode == "extended" && !extendedAvailable()) {
            qlog("no virtual display driver and no secondary monitor: switching to mirror mode");
            config_.mode = "mirror";
        }

        server_.onConnect = [this] { onConnect(); };
        server_.onDisconnect = [this] {
            std::lock_guard<std::recursive_mutex> l(mutex_);
            hello_ = json::Value{};
            clientStats_ = json::Value{};
            questShowing_ = false;
            setCursorOverlay(false);
            updateAudio();
            updateBlank();
        };
        server_.onMessage = [this](qvd::MsgType t, uint8_t ch, const std::vector<uint8_t>& p) { onMessage(t, ch, p); };
        if (!server_.start(port)) return false;
        if (dashPort) {
            http_.handler = [this](const HttpServer::Request& r) { return route(r); };
            http_.start(dashPort);
        }
        {
            std::lock_guard<std::recursive_mutex> l(mutex_);
            lastEffective_ = effective();
            rebuild(allIds(lastEffective_), int(lastEffective_.displays.size()));
        }
        ticker_ = std::thread([this] {
            auto last = std::chrono::steady_clock::now();
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                auto now = std::chrono::steady_clock::now();
                tick(std::chrono::duration<double>(now - last).count());
                last = now;
            }
        });
        return true;
    }

    /// Same entry point as a CONTROL message from the Quest (runs on its own thread).
    void control(const std::string& jsonText) {
        json::Value v;
        if (json::parse(jsonText, v)) std::thread([this, v] { handleControl(v); }).detach();
    }
    void recenter() { server_.send(qvd::MsgType::Recenter, 0, nullptr, 0); }
    std::string mode() { std::lock_guard<std::recursive_mutex> l(mutex_); return config_.mode; }
    std::string audioOutput() { std::lock_guard<std::recursive_mutex> l(mutex_); return config_.audioOutput; }
    /// One-line summary for the tray tooltip / menu (UTF-8).
    std::string status() { std::lock_guard<std::recursive_mutex> l(mutex_); return status_; }
    std::string questBattery() { std::lock_guard<std::recursive_mutex> l(mutex_); return battery_; }

    /// Undo everything that outlives the process' visible state: mute, blanking, virtual displays.
    void shutdown() {
        std::lock_guard<std::recursive_mutex> l(mutex_);
        audio_.reset();
        OutputMute::restore();
        ScreenBlanker::restore();
        pipelines_.clear();
    }

private:
    // ---- config

    bool usingMonitors() const { return config_.mode == "extended" && !vdd_.available(); }
    /// Screens can be added/removed only as Parsec virtual displays (also next to the mirrored screen).
    bool canAddRemove() const { return vdd_.available(); }
    bool extendedAvailable() const { return vdd_.available() || !secondaryMonitors().empty(); }
    static std::string monitorKey() {
        std::string k;
        for (auto& m : secondaryMonitors()) k += narrow(m.name) + ":" + std::to_string(m.width) + "x" + std::to_string(m.height) + ";";
        return k;
    }

    AppConfig effective() const {
        int w = 1920, h = 1080;
        primaryMonitorName(w, h);
        if (config_.mode == "mirror") {
            // Extra screens next to the mirror are Parsec virtual displays: without the driver, mirror only.
            AppConfig c = config_.effective(w, h);
            if (!vdd_.available()) c.displays.resize(1);
            return c;
        }
        if (!usingMonitors()) return config_;
        // One screen per connected secondary monitor, laid out from the saved settings of the same slot.
        AppConfig c = config_;
        auto mons = secondaryMonitors();
        c.displays.clear();
        for (size_t i = 0; i < mons.size(); i++) {
            DisplayConfig d = i < config_.displays.size() ? config_.displays[i] : DisplayConfig{};
            if (i >= config_.displays.size() && !c.displays.empty()) {
                const auto& prev = c.displays.back();
                d.yawDeg = prev.yawDeg - apparentWidthDeg(prev) - 2;
            }
            d.id = int(i);
            d.width = mons[i].width & ~1;
            d.height = mons[i].height & ~1;
            c.displays.push_back(d);
        }
        return c;
    }

    std::wstring sourceFor(int id) const {
        if (config_.mode == "mirror" && id == 0) { int w, h; return primaryMonitorName(w, h); }
        if (usingMonitors()) {
            auto mons = secondaryMonitors();
            return id < int(mons.size()) ? mons[size_t(id)].name : L"";
        }
        return L"";  // Parsec virtual display
    }

    static std::vector<int> allIds(const AppConfig& c) {
        std::vector<int> v;
        for (auto& d : c.displays) v.push_back(d.id);
        return v;
    }

    void rebuild(const std::vector<int>& ids, int trimTo) {
        while (int(pipelines_.size()) > trimTo) pipelines_.pop_back();
        AppConfig eff = effective();
        for (int id : ids) {
            if (id >= int(eff.displays.size())) continue;
            std::unique_ptr<DisplayPipeline> p;
            for (int attempt = 1; attempt <= 3; attempt++) {
                if (id < int(pipelines_.size())) pipelines_[size_t(id)].reset();
                p = std::make_unique<DisplayPipeline>(eff.displays[size_t(id)], &server_, &vdd_, sourceFor(id));
                if (p->start()) break;
                qlog("display %d failed to start (attempt %d)", id, attempt);
                p.reset();
                Sleep(1000);
            }
            if (p) p->setPointerOverlay(cursorOverlay_);
            if (id < int(pipelines_.size())) pipelines_[size_t(id)] = std::move(p);
            else pipelines_.push_back(std::move(p));
        }
        cursorReset_ = true;
    }

    // ---- pointer overlay

    void setCursorOverlay(bool on) {
        cursorOverlay_ = on;
        for (auto& p : pipelines_) if (p) p->setPointerOverlay(on);
        cursorReset_ = true;
        if (on && !cursorThreadStarted_) { cursorThreadStarted_ = true; std::thread([this] { cursorLoop(); }).detach(); }
    }

    /// Polls the pointer at ~240 Hz and sends CURSOR (on change) and CURSOR_SHAPE (new shape / new display).
    void cursorLoop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        timeBeginPeriod(1);
        int lastCh = -1, lastX = INT_MIN, lastY = INT_MIN, sentShapeCh = -1, sentShapeSerial = -1;
        std::vector<uint8_t> shape;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::microseconds(4000));
            if (!cursorOverlay_ || !server_.connected()) { lastCh = -1; sentShapeCh = -1; continue; }
            if (cursorReset_.exchange(false)) { lastCh = -1; lastX = INT_MIN; sentShapeCh = -1; }
            CURSORINFO ci{sizeof(ci)};
            bool showing = GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING);
            int ch = -1, x = 0, y = 0, shapeSerial = 0;
            {
                std::lock_guard<std::recursive_mutex> l(mutex_);
                for (size_t i = 0; showing && i < pipelines_.size(); i++) {
                    auto& p = pipelines_[i];
                    if (!p) continue;
                    RECT r = p->desktopRect();
                    if (ci.ptScreenPos.x < r.left || ci.ptScreenPos.x >= r.right || ci.ptScreenPos.y < r.top || ci.ptScreenPos.y >= r.bottom) continue;
                    ch = int(i);
                    // Stream size = captured size, but scale anyway in case they ever differ.
                    x = int((ci.ptScreenPos.x - r.left) * int64_t(p->width()) / std::max<LONG>(1, r.right - r.left));
                    y = int((ci.ptScreenPos.y - r.top) * int64_t(p->height()) / std::max<LONG>(1, r.bottom - r.top));
                    shapeSerial = p->cursorShape(nullptr);
                    if (ch != sentShapeCh || shapeSerial != sentShapeSerial) shapeSerial = p->cursorShape(&shape);
                    break;
                }
            }
            if (ch != lastCh && lastCh >= 0) {
                qvd::CursorState cs{0, 0, 0};
                server_.send(qvd::MsgType::Cursor, uint8_t(lastCh), &cs, sizeof(cs));
            }
            if (ch < 0) { lastCh = -1; continue; }
            if ((ch != sentShapeCh || shapeSerial != sentShapeSerial) && shapeSerial > 0 && !shape.empty()) {
                if (server_.send(qvd::MsgType::CursorShape, uint8_t(ch), shape.data(), shape.size())) {
                    sentShapeCh = ch;
                    sentShapeSerial = shapeSerial;
                }
            }
            if (ch != lastCh || x != lastX || y != lastY) {
                qvd::CursorState cs{x, y, 1};
                server_.send(qvd::MsgType::Cursor, uint8_t(ch), &cs, sizeof(cs));
                lastCh = ch; lastX = x; lastY = y;
            }
        }
    }

    void apply(AppConfig next) {
        std::lock_guard<std::recursive_mutex> l(mutex_);
        next = next.sanitized();
        notice_.clear();
        if (next.mode == "extended" && !extendedAvailable()) {
            // A plug may be connected but duplicated (or not part of the desktop): try Win+P "Extend" first.
            logDisplayDevices();
            if (extendDesktop()) {
                for (int i = 0; i < 20 && secondaryMonitors().empty(); i++) Sleep(250);
                monitorsSeen_ = monitorKey();
            }
            if (!extendedAvailable()) {
                qlog("extended mode needs the Parsec VDD or a secondary monitor / HDMI dummy plug; staying in mirror mode");
                notice_ = "拡張にできません：ダミープラグ（またはサブモニター）が見つかりません";
                next.mode = "mirror";
            }
        }
        AppConfig old = config_;
        config_ = next;
        config_.save();
        AppConfig oldEff = old.mode == "mirror" ? old.effective(width0(), height0()) : lastEffective_;
        AppConfig newEff = effective();
        std::vector<int> changed;
        if (old.mode != next.mode) {
            pipelines_.clear();
            changed = allIds(newEff);
        } else {
            for (auto& d : newEff.displays)
                if (d.id >= int(oldEff.displays.size()) || d.needsRebuild(oldEff.displays[size_t(d.id)])) changed.push_back(d.id);
        }
        rebuild(changed, int(newEff.displays.size()));
        lastEffective_ = newEff;
        sendConfig();
        updateAudio();
        updateBlank();
    }

    int width0() const { int w = 1920, h = 1080; primaryMonitorName(w, h); return w; }
    int height0() const { int w = 1920, h = 1080; primaryMonitorName(w, h); return h; }

    /// The config as the Quest should see it: effective displays at the size actually being streamed.
    json::Value configForQuest() {
        AppConfig eff = effective();
        for (size_t i = 0; i < eff.displays.size() && i < pipelines_.size(); i++) {
            if (!pipelines_[i]) continue;
            eff.displays[i].width = pipelines_[i]->width();
            eff.displays[i].height = pipelines_[i]->height();
            eff.displays[i].codec = pipelines_[i]->config().codec;
        }
        // Only screens that actually started.
        std::vector<DisplayConfig> live;
        for (size_t i = 0; i < eff.displays.size() && i < pipelines_.size(); i++)
            if (pipelines_[i]) live.push_back(eff.displays[i]);
        eff.displays = live.empty() ? eff.displays : live;
        json::Value v = eff.toJson();
        // Screens come from physical monitors (or mirroring): the panel can't add/remove them.
        v.obj["fixedDisplays"] = json::flag(!canAddRemove());
        if (!notice_.empty()) v.obj["notice"] = json::str(notice_);
        return v;
    }

    void sendConfig() { server_.sendText(qvd::MsgType::Config, json::write(configForQuest())); }

    void onConnect() {
        std::lock_guard<std::recursive_mutex> l(mutex_);
        sendConfig();
        for (auto& p : pipelines_) if (p) p->requestKeyframe();
        updateAudio();
        updateBlank();
    }

    void updateAudio() {
        bool want = config_.audioOutput == "quest" && server_.connected();
        if (want && !audio_) {
            audio_ = std::make_unique<LoopbackAudio>();
            audio_->start([this](const std::vector<int16_t>& pcm, uint64_t t) {
                std::vector<uint8_t> payload(8 + pcm.size() * 2);
                memcpy(payload.data(), &t, 8);
                memcpy(payload.data() + 8, pcm.data(), pcm.size() * 2);
                if (server_.send(qvd::MsgType::Audio, 0, payload.data(), payload.size())) audioBytes_ += payload.size();
            });
            OutputMute::mute();
        } else if (!want && audio_) {
            audio_.reset();
            OutputMute::restore();
        }
    }

    /// Only black out the PC once the Quest has really shown a frame, so a failure never leaves the
    /// user with no picture anywhere.
    void updateBlank() {
        if (config_.mode == "mirror" && server_.connected() && questShowing_) ScreenBlanker::blank();
        else ScreenBlanker::restore();
    }

    // ---- messages from the Quest

    void onMessage(qvd::MsgType type, uint8_t ch, const std::vector<uint8_t>& p) {
        switch (type) {
            case qvd::MsgType::FrameAck: {
                if (p.size() < 12) return;
                uint64_t cap;
                uint32_t dec;
                memcpy(&cap, p.data(), 8);
                memcpy(&dec, p.data() + 8, 4);
                std::lock_guard<std::recursive_mutex> l(mutex_);
                if (ch < pipelines_.size() && pipelines_[ch]) {
                    uint64_t now = nowUs();
                    if (now < cap) return;
                    auto& s = pipelines_[ch]->stats;
                    std::lock_guard<std::mutex> sl(s.m);
                    s.acks++;
                    s.latencyUs += now - cap;
                    s.latencyMaxUs = std::max<uint64_t>(s.latencyMaxUs, now - cap);
                    s.decodeUs += dec;
                }
                if (!questShowing_) {
                    questShowing_ = true;
                    qlog("Quest is showing display %u (first frame acknowledged)", ch);
                    updateBlank();
                }
                break;
            }
            case qvd::MsgType::KeyframeReq: {
                std::lock_guard<std::recursive_mutex> l(mutex_);
                if (ch < pipelines_.size() && pipelines_[ch]) pipelines_[ch]->requestKeyframe();
                break;
            }
            case qvd::MsgType::Hello: {
                qlog("hello from Quest: %.*s", int(p.size()), reinterpret_cast<const char*>(p.data()));
                json::Value v;
                if (json::parse(std::string(p.begin(), p.end()), v)) {
                    std::lock_guard<std::recursive_mutex> l(mutex_);
                    hello_ = v;
                    setCursorOverlay(v["cursorOverlay"].boolean());
                }
                break;
            }
            case qvd::MsgType::Stats: {
                json::Value v;
                if (json::parse(std::string(p.begin(), p.end()), v)) { std::lock_guard<std::recursive_mutex> l(mutex_); clientStats_ = v; }
                break;
            }
            case qvd::MsgType::Log:
                qlog("[quest] %.*s", int(p.size()), reinterpret_cast<const char*>(p.data()));
                break;
            case qvd::MsgType::Control: {
                json::Value v;
                if (!json::parse(std::string(p.begin(), p.end()), v)) return;
                qlog("control from Quest: %.*s", int(p.size()), reinterpret_cast<const char*>(p.data()));
                // Applying may take seconds (driver, encoder): don't block the receive thread.
                std::thread([this, v] { handleControl(v); }).detach();
                break;
            }
            case qvd::MsgType::Sensor: {
                std::lock_guard<std::recursive_mutex> l(mutex_);
                if (p.size() >= 2) sensorCount_ += p[0] | (p[1] << 8);
                break;
            }
            default:
                break;
        }
    }

    void handleControl(const json::Value& o) {
        std::string op = o["op"].string();
        AppConfig c;
        {
            std::lock_guard<std::recursive_mutex> l(mutex_);
            c = config_;
        }
        int id = int(o["id"].number(-1));
        bool valid = id >= 0 && id < int(c.displays.size());
        bool mirror = c.mode == "mirror";
        if (op == "layout" && valid) {
            auto& d = c.displays[size_t(id)];
            d.yawDeg = o["yawDeg"].number(d.yawDeg);
            d.pitchDeg = o["pitchDeg"].number(d.pitchDeg);
            d.distanceM = o["distanceM"].number(d.distanceM);
            d.radiusM = o["radiusM"].number(d.radiusM);
            d.widthM = o["widthM"].number(d.widthM);
            d.heightM = o["heightM"].number(d.heightM);
        } else if (op == "resolution" && valid && !mirror && usingMonitors()) {
            // A dummy plug / monitor: change its Windows display mode, then restart that screen.
            std::wstring dev = sourceFor(id);
            int w = int(o["width"].number(2560)), h = int(o["height"].number(1440));
            ParsecVdd::setMode(dev, w, h, 60);
            std::lock_guard<std::recursive_mutex> l(mutex_);
            rebuild({id}, int(pipelines_.size()));
            lastEffective_ = effective();
            monitorsSeen_ = monitorKey();  // our own mode change, not a hot-plug
            sendConfig();
            return;
        } else if (op == "resolution" && valid && !(mirror && id == 0)) {
            c.displays[size_t(id)].width = int(o["width"].number(2560));
            c.displays[size_t(id)].height = int(o["height"].number(1440));
        } else if (op == "shape" && valid) {
            c.displays[size_t(id)].shape = o["shape"].string() == "flat" ? "flat" : "curved";
        } else if (op == "add" && canAddRemove() && c.displays.size() < 4) {
            DisplayConfig d = c.displays.back();
            d.id = int(c.displays.size());
            d.yawDeg -= apparentWidthDeg(d) + 2;
            c.displays.push_back(d);
        } else if (op == "remove" && valid && canAddRemove() && !(mirror && id == 0) && c.displays.size() > 1) {
            removeDisplay(id);
            return;
        } else if (op == "audio") {
            c.audioOutput = o["output"].string() == "quest" ? "quest" : "pc";
        } else if (op == "background") {
            c.background = o["value"].string() == "dark" ? "dark" : "passthrough";
        } else if (op == "mode") {
            c.mode = o["value"].string() == "mirror" ? "mirror" : "extended";
        } else if (op == "hands") {
            c.handInput = o["value"].boolean(false);
        } else if (op == "powersave") {
            c.powerSave = o["value"].boolean(false);
        } else if (op == "laser") {
            c.laserAlways = o["value"].boolean(false);
        } else if (op == "sensors") {
            c.sensorStream = o["value"].boolean(false);
        } else {
            return;
        }
        apply(c);
    }

    /// Remove one display without disturbing the others: later pipelines keep running and shift id.
    void removeDisplay(int id) {
        std::lock_guard<std::recursive_mutex> l(mutex_);
        if (id >= int(pipelines_.size())) return;
        pipelines_.erase(pipelines_.begin() + id);
        config_.displays.erase(config_.displays.begin() + id);
        config_ = config_.sanitized();
        for (size_t i = 0; i < pipelines_.size(); i++) if (pipelines_[i]) pipelines_[i]->setId(int(i));
        config_.save();
        sendConfig();
        for (auto& p : pipelines_) if (p) p->requestKeyframe();
    }

    // ---- periodic stats

    static double cpuPercent() {
        static ULONGLONG lastIdle = 0, lastTotal = 0;
        FILETIME idle, kernel, user;
        GetSystemTimes(&idle, &kernel, &user);
        auto u = [](FILETIME f) { return (ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        ULONGLONG i = u(idle), t = u(kernel) + u(user);
        double pct = lastTotal ? 100.0 * (1.0 - double(i - lastIdle) / double(std::max<ULONGLONG>(1, t - lastTotal))) : 0;
        lastIdle = i;
        lastTotal = t;
        return pct;
    }

    static double processCpuPercent(double dt) {
        static ULONGLONG last = 0;
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        auto v = [](FILETIME f) { return (ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        ULONGLONG now = v(k) + v(u);
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        double pct = last ? double(now - last) / 1e7 / dt * 100.0 : 0;
        last = now;
        (void)si;
        return pct;
    }

    void tick(double dt) {
        using namespace json;
        std::string msg;
        {
            std::lock_guard<std::recursive_mutex> l(mutex_);
            Value displays = array();
            for (auto& p : pipelines_) {
                if (!p) continue;
                p->stats.roll(dt);
                Value s;
                {
                    std::lock_guard<std::mutex> sl(p->stats.m);
                    s = p->stats.snapshot;
                }
                const auto& c = p->config();
                s.obj["id"] = num(c.id);
                s.obj["resolution"] = str(std::to_string(p->width()) + "x" + std::to_string(p->height()));
                s.obj["codec"] = str(c.codec);
                s.obj["displayID"] = str(p->deviceName());
                s.obj["encoder"] = str(p->encoderName());
                double fov = apparentWidthDeg(c);
                s.obj["ppd"] = num(fov > 0 ? p->width() / fov : 0);
                displays.arr.push_back(s);
            }
            Value host = object();
            host.obj["cpuPct"] = num(cpuPercent());
            host.obj["processCpuPct"] = num(processCpuPercent(dt));
            Value audio = object();
            audio.obj["output"] = str(config_.audioOutput == "quest" ? "quest" : "mac");
            audio.obj["streaming"] = flag(audio_ != nullptr);
            audio.obj["kbps"] = num(double(audioBytes_.exchange(0)) * 8 / dt / 1000);
            Value snap = object();
            snap.obj["connected"] = flag(server_.connected());
            snap.obj["pendingKB"] = num(double(server_.pendingBytes() / 1024));
            snap.obj["host"] = host;
            snap.obj["displays"] = displays;
            snap.obj["client"] = clientStats_;
            snap.obj["hello"] = hello_;
            snap.obj["sensors"] = object();
            snap.obj["sensorRate"] = num(sensorCount_ / dt);
            snap.obj["audio"] = audio;
            snap.obj["platform"] = str("windows");
            sensorCount_ = 0;
            msg = write(snap);
            // Tray text
            if (server_.connected()) {
                double fps = 0, lat = -1;
                for (auto& d : displays.arr) { fps = std::max(fps, d["sendFps"].number()); lat = std::max(lat, d["latencyMs"].number(-1)); }
                status_ = "Quest: 接続中 · 画面" + std::to_string(displays.arr.size()) + "枚";
                if (fps > 0.5) status_ += " · " + std::to_string(int(fps + 0.5)) + "fps";
                if (lat >= 0) status_ += " · 遅延" + std::to_string(int(lat + 0.5)) + "ms";
            } else {
                status_ = "Quest: 未接続";
            }
            battery_.clear();
            if (clientStats_.type == Value::Object && clientStats_["batteryPct"].number(-1) >= 0)
                battery_ = "Questの電池 " + std::to_string(int(clientStats_["batteryPct"].number())) + "%" +
                           (clientStats_["charging"].boolean(false) ? "（充電中）" : "");
            // Every 5 s, a one-line health report per display for remote debugging via the log file.
            if (++tickCount_ % 5 == 0 && server_.connected()) {
                for (size_t i = 0; i < pipelines_.size(); i++) {
                    if (!pipelines_[i]) { qlog("status #%zu: not running", i); continue; }
                    const Value& d = displays.arr.size() > i ? displays.arr[i] : Value{};
                    auto [real, rep] = pipelines_[i]->takeFrameCounts();
                    qlog("status #%zu: changes %.0f/s (+%.0f flush) enc %.0f sent %.0f fps, drop %.0f, %.1f Mbps, lat %.0f ms, enc %.1f ms | %s", i,
                         real / 5.0, rep / 5.0, d["encodeFps"].number(), d["sendFps"].number(), d["dropped"].number(),
                         d["mbps"].number(), d["latencyMs"].number(-1), d["encodeMs"].number(), pipelines_[i]->encoderDebug().c_str());
                }
                if (audio_) qlog("audio: streaming to Quest, capture peak %d/32767, PC output %s", audio_->takePeak(),
                                 OutputMute::checkAndEnforce().c_str());
                SYSTEM_POWER_STATUS ps{};
                if (GetSystemPowerStatus(&ps))
                    qlog("power: %s, battery %d%%, battery saver %s", ps.ACLineStatus == 1 ? "AC" : "battery",
                         ps.BatteryLifePercent == 255 ? -1 : int(ps.BatteryLifePercent), (ps.SystemStatusFlag & 1) ? "ON" : "off");
                if (clientStats_.type == Value::Object) {
                    std::string q;
                    for (const auto& d : clientStats_["displays"].arr)
                        q += " #" + std::to_string(int(d["id"].number())) + " recv " + std::to_string(int(d["recvFps"].number())) +
                             " fps dec " + std::to_string(int(d["decodeMs"].number())) + " ms drop " + std::to_string(int(d["dropped"].number()));
                    qlog("quest: %.0f fps,%s", clientStats_["fps"].number(), q.c_str());
                } else {
                    qlog("quest: no stats yet");
                }
            }
        }
        http_.broadcast(msg);
        // Dummy plug inserted/removed (or its mode changed): rebuild the screens.
        if (tickCount_ % 5 == 0 && usingMonitors()) {
            std::string k = monitorKey();
            if (k != monitorsSeen_) {
                monitorsSeen_ = k;
                qlog("secondary monitors changed: %s", k.empty() ? "(none)" : k.c_str());
                std::thread([this] {
                    std::lock_guard<std::recursive_mutex> l(mutex_);
                    pipelines_.clear();
                    AppConfig eff = effective();
                    rebuild(allIds(eff), int(eff.displays.size()));
                    lastEffective_ = eff;
                    sendConfig();
                }).detach();
            }
        }
        uint64_t t = nowUs();
        server_.send(qvd::MsgType::Ping, 0, &t, 8);
    }

    // ---- dashboard

    HttpServer::Response route(const HttpServer::Request& r) {
        if (r.method == "GET" && (r.path == "/" || r.path == "/index.html"))
            return {200, "text/html; charset=utf-8", std::string(reinterpret_cast<const char*>(kDashboardHtml), kDashboardHtmlSize)};
        if (r.method == "GET" && r.path == "/api/config") {
            std::lock_guard<std::recursive_mutex> l(mutex_);
            return {200, "application/json", json::write(config_.toJson())};
        }
        if (r.method == "POST" && r.path == "/api/config") {
            json::Value v;
            if (!json::parse(r.body, v)) return {400, "text/plain", "invalid config"};
            AppConfig c = AppConfig::fromJson(v);
            std::thread([this, c] { apply(c); }).detach();
            return {200, "application/json", "{\"ok\":true}"};
        }
        if (r.method == "POST" && r.path == "/api/keyframe") {
            std::lock_guard<std::recursive_mutex> l(mutex_);
            for (auto& p : pipelines_) if (p) p->requestKeyframe();
            return {200, "application/json", "{\"ok\":true}"};
        }
        if (r.method == "POST" && r.path == "/api/recenter") {
            server_.send(qvd::MsgType::Recenter, 0, nullptr, 0);
            return {200, "application/json", "{\"ok\":true}"};
        }
        return {404, "text/plain", "not found"};
    }

    std::recursive_mutex mutex_;
    AppConfig config_;
    ParsecVdd vdd_;
    QvdServer server_;
    HttpServer http_;
    std::vector<std::unique_ptr<DisplayPipeline>> pipelines_;
    std::unique_ptr<LoopbackAudio> audio_;
    std::atomic<uint64_t> audioBytes_{0};
    json::Value hello_, clientStats_;
    std::atomic<bool> cursorOverlay_{false}, cursorReset_{true};
    bool cursorThreadStarted_ = false;
    bool questShowing_ = false;
    std::string status_ = "Quest: 未接続", battery_;
    std::string monitorsSeen_;
    std::string notice_;  // shown in the Quest settings panel (why a request could not be applied)
    AppConfig lastEffective_;
    int tickCount_ = 0;
    int sensorCount_ = 0;
    std::thread ticker_;
};

App* gApp = nullptr;
AdbWatcher* gAdb = nullptr;

// ---------------------------------------------------------------- tray icon

constexpr UINT WM_TRAY = WM_APP + 1;
enum : UINT { ID_DASH = 100, ID_RECENTER, ID_EXT, ID_MIRROR, ID_AUDIO_PC, ID_AUDIO_QUEST, ID_STARTUP, ID_LOG, ID_QUIT };
NOTIFYICONDATAW gNid{};
UINT gTaskbarCreated = 0;
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValue = L"NGHMVirtualDisplay";
const wchar_t* kOldRunValue = L"QuestVirtualDisplay";  // name before the rename

std::wstring exePath() {
    wchar_t p[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, p, MAX_PATH);
    return std::wstring(p, n);
}

bool startupEnabled() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    bool on = RegQueryValueExW(k, kRunValue, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    bool old = RegQueryValueExW(k, kOldRunValue, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(k);
    return on || old;
}

void setStartup(bool on) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring v = L"\"" + exePath() + L"\"";  // per-user, no admin rights needed
        RegSetValueExW(k, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), DWORD((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, kRunValue);
    }
    RegDeleteValueW(k, kOldRunValue);  // drop the entry from before the rename
    RegCloseKey(k);
}

void addTrayIcon(HWND hwnd) {
    gNid.cbSize = sizeof(gNid);
    gNid.hWnd = hwnd;
    gNid.uID = 1;
    gNid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    gNid.uCallbackMessage = WM_TRAY;
    gNid.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    if (!gNid.hIcon) gNid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy(gNid.szTip, L"NGHM Virtual Display");
    Shell_NotifyIconW(NIM_ADD, &gNid);
}

void updateTip() {
    std::wstring tip = L"NGHM Virtual Display\n" + widen(gApp->status());
    wcsncpy(gNid.szTip, tip.c_str(), 127);
    gNid.szTip[127] = 0;
    gNid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &gNid);
}

void openUrl(const std::wstring& u) { ShellExecuteW(nullptr, L"open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

void showMenu(HWND hwnd) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, widen(gApp->status()).c_str());
    std::string bat = gApp->questBattery();
    if (!bat.empty()) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, widen(bat).c_str());
    if (gAdb) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, widen(gAdb->status()).c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_DASH, L"ダッシュボードを開く");
    AppendMenuW(m, MF_STRING, ID_RECENTER, L"画面を正面に戻す");
    HMENU mode = CreatePopupMenu();
    bool mirror = gApp->mode() == "mirror";
    AppendMenuW(mode, MF_STRING | (mirror ? 0 : MF_CHECKED), ID_EXT, L"拡張ディスプレイ");
    AppendMenuW(mode, MF_STRING | (mirror ? MF_CHECKED : 0), ID_MIRROR, L"ミラーリング（PCの画面は消灯）");
    AppendMenuW(m, MF_POPUP, UINT_PTR(mode), L"表示");
    HMENU audio = CreatePopupMenu();
    bool quest = gApp->audioOutput() == "quest";
    AppendMenuW(audio, MF_STRING | (quest ? 0 : MF_CHECKED), ID_AUDIO_PC, L"PCのスピーカー");
    AppendMenuW(audio, MF_STRING | (quest ? MF_CHECKED : 0), ID_AUDIO_QUEST, L"Quest");
    AppendMenuW(m, MF_POPUP, UINT_PTR(audio), L"音声");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (startupEnabled() ? MF_CHECKED : 0), ID_STARTUP, L"Windows の起動時に起動");
    AppendMenuW(m, MF_STRING, ID_LOG, L"ログを開く");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"終了");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);  // required so the menu closes when clicking elsewhere
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(m);
    switch (cmd) {
        case ID_DASH: openUrl(L"http://127.0.0.1:47801"); break;
        case ID_RECENTER: gApp->recenter(); break;
        case ID_EXT: gApp->control(R"({"op":"mode","value":"extended"})"); break;
        case ID_MIRROR: gApp->control(R"({"op":"mode","value":"mirror"})"); break;
        case ID_AUDIO_PC: gApp->control(R"({"op":"audio","output":"mac"})"); break;
        case ID_AUDIO_QUEST: gApp->control(R"({"op":"audio","output":"quest"})"); break;
        case ID_STARTUP: setStartup(!startupEnabled()); break;
        case ID_LOG: {
            std::wstring p = exePath();
            openUrl(p.substr(0, p.find_last_of(L"\\/") + 1) + L"qvd-host.log");
            break;
        }
        case ID_QUIT: PostMessageW(hwnd, WM_CLOSE, 0, 0); break;
    }
}

LRESULT CALLBACK trayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == gTaskbarCreated) { addTrayIcon(hwnd); return 0; }  // Explorer restarted
    switch (msg) {
        case WM_TRAY:
            if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) showMenu(hwnd);
            else if (LOWORD(lp) == WM_LBUTTONDBLCLK) openUrl(L"http://127.0.0.1:47801");
            return 0;
        case WM_TIMER: updateTip(); return 0;
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION:
        case WM_CLOSE:
            qlog("shutting down");
            Shell_NotifyIconW(NIM_DELETE, &gNid);
            gApp->shutdown();
            ExitProcess(0);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void runTray() {
    gTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wc{};
    wc.lpfnWndProc = trayProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"QvdTray";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowW(L"QvdTray", L"NGHM Virtual Display", 0, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    addTrayIcon(hwnd);
    SetTimer(hwnd, 1, 1000, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

BOOL WINAPI onConsoleEvent(DWORD) {
    qlog("shutting down");
    if (gApp) gApp->shutdown();
    ExitProcess(0);
}

}  // namespace

int main(int argc, char** argv) {
    uint16_t port = qvd::kDefaultPort, dashPort = qvd::kDashboardPort;
    bool mirror = false, console = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { if (i + 1 >= argc) { fputs(kUsage, stderr); exit(2); } return argv[++i]; };
        if (a == "--port") port = uint16_t(std::stoi(next()));
        else if (a == "--dashboard-port") dashPort = uint16_t(std::stoi(next()));
        else if (a == "--mirror") mirror = true;
        else if (a == "--console") console = true;
        else { fputs(kUsage, stderr); return a == "-h" || a == "--help" ? 0 : 2; }
    }
    // Only one host at a time (it owns the ports, the virtual displays and the mute state).
    CreateMutexW(nullptr, TRUE, L"NGHMVirtualDisplayHost");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"NGHM Virtual Display はすでに起動しています（タスクトレイ）。", L"NGHM Virtual Display", MB_ICONINFORMATION);
        return 0;
    }
    if (startupEnabled()) setStartup(true);  // moves an autostart entry from before the rename to the new name
    if (console && AllocConsole()) { freopen("CONOUT$", "w", stderr); SetConsoleOutputCP(CP_UTF8); }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // real pixel sizes
    // Don't let Windows' power throttling (EcoQoS) slow us down, and keep the PC awake while streaming.
    PROCESS_POWER_THROTTLING_STATE pt{};
    pt.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pt.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    pt.StateMask = 0;  // 0 = throttling off
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof(pt));
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    timeBeginPeriod(1);

    static App app;
    gApp = &app;
    SetConsoleCtrlHandler(onConsoleEvent, TRUE);
    qlog("NGHM Virtual Display host (Windows)");
    if (!app.start(port, dashPort, mirror)) {
        MessageBoxW(nullptr, L"起動できませんでした。qvd-host.log を確認してください。", L"NGHM Virtual Display", MB_ICONERROR);
        return 1;
    }
    static AdbWatcher adb(port);  // plug-and-play: adb reverse + install + launch when a Quest is plugged in
    gAdb = &adb;
    adb.start();
    runTray();
    return 0;
}
