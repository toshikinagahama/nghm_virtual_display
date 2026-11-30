#include "config.h"

#include <shlobj.h>

#include <algorithm>

#include "common.h"

static const int kMaxDisplays = 4;

AppConfig AppConfig::fromJson(const json::Value& v) {
    AppConfig c;
    c.mode = v["mode"].string("mirror");
    c.background = v["background"].string("passthrough");
    c.audioOutput = v["audioOutput"].string("mac") == "quest" ? "quest" : "pc";
    c.handInput = v["handInput"].boolean(true);
    c.settingsVersion = int(v["settingsVersion"].number(1));
    if (c.settingsVersion < 2) { c.handInput = true; c.settingsVersion = 2; }  // v2: pinch input on by default
    c.powerSave = v["powerSave"].boolean(false);
    c.laserAlways = v["laserAlways"].boolean(false);
    c.sensorStream = v["sensorStream"].boolean(false);
    if (v["displays"].type == json::Value::Array && !v["displays"].arr.empty()) {
        c.displays.clear();
        for (const auto& d : v["displays"].arr) {
            DisplayConfig x;
            x.id = int(d["id"].number(double(c.displays.size())));
            x.width = int(d["width"].number(2560));
            x.height = int(d["height"].number(1440));
            x.fps = int(d["fps"].number(60));
            x.codec = d["codec"].string("hevc");
            x.bitrateMbps = d["bitrateMbps"].number(30);
            x.hiDPI = d["hiDPI"].boolean(false);
            x.shape = d["shape"].string("curved");
            x.widthM = d["widthM"].number(1.2);
            x.distanceM = d["distanceM"].number(1.0);
            x.radiusM = d["radiusM"].number(1.0);
            x.yawDeg = d["yawDeg"].number(0);
            x.pitchDeg = d["pitchDeg"].number(0);
            x.heightM = d["heightM"].number(0);
            c.displays.push_back(x);
        }
    }
    return c.sanitized();
}

json::Value AppConfig::toJson() const {
    using namespace json;
    Value o = object();
    o.obj["mode"] = str(mode);
    o.obj["background"] = str(background);
    // The Quest client and the shared dashboard know "mac" | "quest"; "mac" means "the PC's speakers".
    o.obj["audioOutput"] = str(audioOutput == "quest" ? "quest" : "mac");
    o.obj["handInput"] = flag(handInput);
    o.obj["settingsVersion"] = num(settingsVersion);
    o.obj["powerSave"] = flag(powerSave);
    o.obj["laserAlways"] = flag(laserAlways);
    o.obj["sensorStream"] = flag(sensorStream);
    Value arr = array();
    for (const auto& d : displays) {
        Value x = object();
        x.obj["id"] = num(d.id);
        x.obj["width"] = num(d.width);
        x.obj["height"] = num(d.height);
        x.obj["fps"] = num(d.fps);
        x.obj["codec"] = str(d.codec);
        x.obj["bitrateMbps"] = num(d.bitrateMbps);
        x.obj["hiDPI"] = flag(d.hiDPI);
        x.obj["shape"] = str(d.shape);
        x.obj["widthM"] = num(d.widthM);
        x.obj["distanceM"] = num(d.distanceM);
        x.obj["radiusM"] = num(d.radiusM);
        x.obj["yawDeg"] = num(d.yawDeg);
        x.obj["pitchDeg"] = num(d.pitchDeg);
        x.obj["heightM"] = num(d.heightM);
        arr.arr.push_back(x);
    }
    o.obj["displays"] = arr;
    return o;
}

AppConfig AppConfig::sanitized() const {
    AppConfig c = *this;
    if (c.displays.empty()) c.displays.push_back(DisplayConfig{});
    if (c.displays.size() > size_t(kMaxDisplays)) c.displays.resize(kMaxDisplays);
    for (size_t i = 0; i < c.displays.size(); i++) {
        auto& d = c.displays[i];
        d.id = int(i);
        d.width = std::clamp(d.width & ~1, 640, 7680);
        d.height = std::clamp(d.height & ~1, 360, 4320);
        d.fps = std::clamp(d.fps, 24, 120);
        if (d.codec != "h264") d.codec = "hevc";
        d.bitrateMbps = std::clamp(d.bitrateMbps, 2.0, 200.0);
        if (d.shape != "flat") d.shape = "curved";
        d.widthM = std::clamp(d.widthM, 0.2, 10.0);
        d.distanceM = std::clamp(d.distanceM, 0.3, 10.0);
        d.radiusM = std::clamp(d.radiusM, d.distanceM * 0.55, 20.0);  // keep the user inside the cylinder
    }
    if (c.background != "dark") c.background = "passthrough";
    if (c.mode != "mirror") c.mode = "extended";
    if (c.audioOutput != "quest") c.audioOutput = "pc";
    return c;
}

AppConfig AppConfig::effective(int mirrorW, int mirrorH) const {
    if (mode != "mirror") return *this;
    AppConfig c = *this;
    if (c.displays.empty()) c.displays = {DisplayConfig{}};
    c.displays[0].id = 0;
    c.displays[0].width = mirrorW & ~1;
    c.displays[0].height = mirrorH & ~1;
    return c;
}

static std::wstring configPath() {
    wchar_t* base = nullptr;
    std::wstring dir, oldDir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &base))) {
        dir = std::wstring(base) + L"\\NGHMVirtualDisplay";
        oldDir = std::wstring(base) + L"\\QuestVirtualDisplay";  // name before the rename
        CoTaskMemFree(base);
    } else {
        dir = L".";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring path = dir + L"\\config.json";
    // Carry the saved settings over once (fails harmlessly if there is nothing to copy or it already exists).
    if (!oldDir.empty()) CopyFileW((oldDir + L"\\config.json").c_str(), path.c_str(), TRUE);
    return path;
}

AppConfig AppConfig::load() {
    FILE* f = _wfopen(configPath().c_str(), L"rb");
    if (!f) return AppConfig{};
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    fclose(f);
    json::Value v;
    if (!json::parse(text, v)) return AppConfig{};
    return fromJson(v);
}

void AppConfig::save() const {
    FILE* f = _wfopen(configPath().c_str(), L"wb");
    if (!f) return;
    std::string text = json::write(toJson());
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
}
