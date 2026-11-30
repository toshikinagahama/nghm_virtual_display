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
    std::string mode = "mirror";  // "extended" | "mirror" (display 0 = primary monitor, the rest Parsec virtual displays)
    std::string background = "passthrough";
    std::string audioOutput = "pc";  // "pc" (shown as "mac" on the wire for compatibility) | "quest"
    bool handInput = true, powerSave = false, sensorStream = false;  // pinch input on by default
    bool laserAlways = false;  // Quest: always draw the pointer laser
    int settingsVersion = 2;
    std::vector<DisplayConfig> displays = defaultDisplays();

    /// First-run layout: the mirrored PC screen low in front (where the laptop is), one extended screen above it.
    static std::vector<DisplayConfig> defaultDisplays() {
        DisplayConfig mirror;
        mirror.widthM = 1.4;
        mirror.distanceM = 1.8;
        mirror.radiusM = 1.8;
        mirror.pitchDeg = -24;
        DisplayConfig above;
        above.id = 1;
        above.width = 3200;
        above.height = 1800;
        above.widthM = 2.2;
        above.distanceM = 1.6;
        above.radiusM = 2.4;
        above.pitchDeg = 13;
        return {mirror, above};
    }

    static AppConfig fromJson(const json::Value& v);
    json::Value toJson() const;
    AppConfig sanitized() const;
    /// What actually runs: in mirror mode display 0 is the primary monitor at its own resolution; any further
    /// displays stay extended (Parsec virtual displays).
    AppConfig effective(int mirrorW, int mirrorH) const;

    static AppConfig load();
    void save() const;
};
