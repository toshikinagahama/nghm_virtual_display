// Same settings model as the Mac host (host-mac/Sources/QVDHost/Config.swift); same JSON on the wire.
#pragma once
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "json.h"

struct DisplayConfig {
    int id = 0;
    int width = 2560, height = 1440, fps = 60;
    std::string codec = "hevc";
    double bitrateMbps = 30;
    bool hiDPI = false;  // Mac only; kept so configs round-trip
    std::string shape = "curved";
    double widthM = 1.2, distanceM = 1.0, radiusM = 1.0, yawDeg = 0, pitchDeg = 0, heightM = 0;

    bool needsRebuild(const DisplayConfig& o) const {
        return width != o.width || height != o.height || fps != o.fps || codec != o.codec || bitrateMbps != o.bitrateMbps;
    }
};

/// Horizontal angle (degrees) the screen covers as seen from the user. A curved screen's centre is distanceM
/// away and it bends on a cylinder of radius radiusM whose axis is (distanceM - radiusM) in front of the user.
inline double apparentWidthDeg(const DisplayConfig& d) {
    const double kRad = 57.29577951308232;
    if (d.shape != "curved") return 2 * std::atan(d.widthM / 2 / d.distanceM) * kRad;
    double r = std::max(d.radiusM, d.distanceM * 0.55), half = d.widthM / 2 / r;
    return 2 * std::atan2(r * std::sin(half), d.distanceM - r + r * std::cos(half)) * kRad;
}

struct AppConfig {
    std::string mode = "extended";  // "extended" | "mirror"
    std::string background = "passthrough";
    std::string audioOutput = "pc";  // "pc" (shown as "mac" on the wire for compatibility) | "quest"
    bool handInput = true, powerSave = false, sensorStream = false;  // pinch input on by default
    int settingsVersion = 2;
    std::vector<DisplayConfig> displays{DisplayConfig{}};

    static AppConfig fromJson(const json::Value& v);
    json::Value toJson() const;
    AppConfig sanitized() const;
    /// What actually runs: mirror = one screen at the primary monitor's resolution, laid out like display 0.
    AppConfig effective(int mirrorW, int mirrorH) const;

    static AppConfig load();
    void save() const;
};
