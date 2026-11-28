// Quest Virtual Display — Windows host.
// Same protocol, dashboard and behaviour as the Mac host (host-mac/Sources/QVDHost/App.swift).
#include <winsock2.h>

#include <mfapi.h>
#include <objbase.h>
#include <timeapi.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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
    "  --mirror            mirror the primary monitor for this run (no driver needed)\n";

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
    bool extendedAvailable() const { return vdd_.available() || !secondaryMonitors().empty(); }
    static std::string monitorKey() {
        std::string k;
        for (auto& m : secondaryMonitors()) k += narrow(m.name) + ":" + std::to_string(m.width) + "x" + std::to_string(m.height) + ";";
        return k;
    }

    AppConfig effective() const {
        int w = 1920, h = 1080;
        primaryMonitorName(w, h);
        if (!usingMonitors()) return config_.effective(w, h);
        // One screen per connected secondary monitor, laid out from the saved settings of the same slot.
        AppConfig c = config_;
        auto mons = secondaryMonitors();
        c.displays.clear();
        for (size_t i = 0; i < mons.size(); i++) {
            DisplayConfig d = i < config_.displays.size() ? config_.displays[i] : DisplayConfig{};
            if (i >= config_.displays.size() && !c.displays.empty()) {
                const auto& prev = c.displays.back();
                double span = prev.shape == "curved" ? prev.widthM / prev.radiusM * 180 / M_PI : 2 * std::atan(prev.widthM / 2 / prev.distanceM) * 180 / M_PI;
                d.yawDeg = prev.yawDeg - span - 2;
            }
            d.id = int(i);
            d.width = mons[i].width & ~1;
            d.height = mons[i].height & ~1;
            c.displays.push_back(d);
        }
        return c;
    }

    std::wstring sourceFor(int id) const {
        if (config_.mode == "mirror") { int w, h; return primaryMonitorName(w, h); }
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
            if (id < int(pipelines_.size())) pipelines_[size_t(id)] = std::move(p);
            else pipelines_.push_back(std::move(p));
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
        v.obj["fixedDisplays"] = json::flag(config_.mode == "mirror" || usingMonitors());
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
                if (json::parse(std::string(p.begin(), p.end()), v)) { std::lock_guard<std::recursive_mutex> l(mutex_); hello_ = v; }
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
        } else if (op == "resolution" && valid && !mirror) {
            c.displays[size_t(id)].width = int(o["width"].number(2560));
            c.displays[size_t(id)].height = int(o["height"].number(1440));
        } else if (op == "shape" && valid) {
            c.displays[size_t(id)].shape = o["shape"].string() == "flat" ? "flat" : "curved";
        } else if (op == "add" && !mirror && !usingMonitors() && c.displays.size() < 4) {
            DisplayConfig d = c.displays.back();
            d.id = int(c.displays.size());
            double span = d.shape == "curved" ? d.widthM / d.radiusM * 180 / M_PI : 2 * std::atan(d.widthM / 2 / d.distanceM) * 180 / M_PI;
            d.yawDeg -= span + 2;
            c.displays.push_back(d);
        } else if (op == "remove" && valid && !mirror && !usingMonitors() && c.displays.size() > 1) {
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
                double fov = c.shape == "curved" ? c.widthM / c.radiusM * 180 / M_PI : 2 * std::atan(c.widthM / 2 / c.distanceM) * 180 / M_PI;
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
    bool questShowing_ = false;
    std::string monitorsSeen_;
    std::string notice_;  // shown in the Quest settings panel (why a request could not be applied)
    AppConfig lastEffective_;
    int tickCount_ = 0;
    int sensorCount_ = 0;
    std::thread ticker_;
};

App* gApp = nullptr;

BOOL WINAPI onConsoleEvent(DWORD) {
    qlog("shutting down");
    if (gApp) gApp->shutdown();
    ExitProcess(0);
}

}  // namespace

int main(int argc, char** argv) {
    uint16_t port = qvd::kDefaultPort, dashPort = qvd::kDashboardPort;
    bool mirror = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { if (i + 1 >= argc) { fputs(kUsage, stderr); exit(2); } return argv[++i]; };
        if (a == "--port") port = uint16_t(std::stoi(next()));
        else if (a == "--dashboard-port") dashPort = uint16_t(std::stoi(next()));
        else if (a == "--mirror") mirror = true;
        else { fputs(kUsage, stderr); return a == "-h" || a == "--help" ? 0 : 2; }
    }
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
    qlog("Quest Virtual Display host (Windows)");
    if (!app.start(port, dashPort, mirror)) return 1;
    for (;;) Sleep(1000);
}
