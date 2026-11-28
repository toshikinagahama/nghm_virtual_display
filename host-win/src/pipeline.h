// One Quest screen: source display (Parsec virtual display or the primary monitor when mirroring)
// -> capture -> hardware encoder -> server.
#pragma once
#include <memory>
#include <mutex>
#include <string>

#include "capture.h"
#include "config.h"
#include "encoder.h"
#include "json.h"
#include "server.h"
#include "vdd.h"

struct DisplayStats {
    std::mutex m;
    int captured = 0, encoded = 0, sent = 0, dropped = 0, keyframes = 0;
    uint64_t bytes = 0, encodeUs = 0, latencyUs = 0, latencyMaxUs = 0, decodeUs = 0;
    int acks = 0;
    json::Value snapshot = json::object();
    void roll(double seconds);
};

class DisplayPipeline {
public:
    /// existingMonitor: capture that monitor ("\\.\DISPLAYn": primary when mirroring, or a secondary /
    /// dummy-plug monitor). Empty: create a Parsec virtual display.
    DisplayPipeline(DisplayConfig cfg, QvdServer* server, ParsecVdd* vdd, std::wstring existingMonitor)
        : cfg_(cfg), server_(server), vdd_(vdd), existing_(std::move(existingMonitor)) {}
    ~DisplayPipeline() { stop(); }

    bool start();
    void stop();
    void requestKeyframe();
    void setId(int id) { cfg_.id = id; }  // after an earlier display was removed

    const DisplayConfig& config() const { return cfg_; }
    /// Actual size being streamed (the virtual display may not support the requested mode).
    int width() const { return capture_.width() ? capture_.width() : cfg_.width; }
    int height() const { return capture_.height() ? capture_.height() : cfg_.height; }
    std::string deviceName() const { return narrow(device_); }
    std::string encoderName() const { return encoder_ ? encoder_->name() : ""; }
    std::string encoderDebug() const { return encoder_ ? encoder_->debugState() : "no encoder"; }
    /// Desktop changes / flush repeats since the last call.
    std::pair<int, int> takeFrameCounts() { return {capture_.realFrames.exchange(0), capture_.repeatFrames.exchange(0)}; }
    DisplayStats stats;

    // Pointer overlay: the Quest draws the pointer from CURSOR messages, so it skips encode/decode latency.
    void setPointerOverlay(bool on) { capture_.setDrawPointer(!on); }
    RECT desktopRect() const { return capture_.desktopRect(); }
    /// Latest pointer shape as a CURSOR_SHAPE payload; serial changes with each new shape (0 = none yet).
    int cursorShape(std::vector<uint8_t>* payload) {
        std::lock_guard<std::mutex> l(shapeMutex_);
        if (payload) *payload = shape_;
        return shapeSerial_;
    }

private:
    void onFrame(ID3D11Texture2D* tex, uint64_t t);
    void onEncoded(EncodedFrame&& f);

    DisplayConfig cfg_;
    QvdServer* server_;
    ParsecVdd* vdd_;
    std::wstring existing_;
    std::wstring device_;
    int vddIndex_ = -1;
    DesktopCapture capture_;
    std::unique_ptr<MfEncoder> encoder_;
    std::mutex stateMutex_;
    bool waitingForKeyframe_ = true;
    std::mutex shapeMutex_;
    std::vector<uint8_t> shape_;
    int shapeSerial_ = 0;
};
