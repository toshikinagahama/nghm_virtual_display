#include "pipeline.h"

#include <cstring>

void DisplayStats::roll(double s) {
    std::lock_guard<std::mutex> lock(m);
    using namespace json;
    Value o = object();
    o.obj["captureFps"] = num(captured / s);
    o.obj["encodeFps"] = num(encoded / s);
    o.obj["sendFps"] = num(sent / s);
    o.obj["encodeMs"] = num(encoded ? double(encodeUs) / encoded / 1000 : 0);
    o.obj["mbps"] = num(double(bytes) * 8 / s / 1e6);
    o.obj["dropped"] = num(dropped);
    o.obj["keyframes"] = num(keyframes);
    o.obj["latencyMs"] = acks ? num(double(latencyUs) / acks / 1000) : Value{};
    o.obj["latencyMaxMs"] = acks ? num(double(latencyMaxUs) / 1000) : Value{};
    o.obj["decodeMs"] = acks ? num(double(decodeUs) / acks / 1000) : Value{};
    snapshot = o;
    captured = encoded = sent = dropped = keyframes = acks = 0;
    bytes = encodeUs = latencyUs = latencyMaxUs = decodeUs = 0;
}

bool DisplayPipeline::start() {
    if (!existing_.empty()) {
        device_ = existing_;
    } else {
        if (!vdd_ || !vdd_->available()) {
            qlog("display %d: extended mode needs the Parsec Virtual Display Driver (not installed) - use mirror mode", cfg_.id);
            return false;
        }
        device_ = vdd_->addDisplay(cfg_.width, cfg_.height, cfg_.fps, vddIndex_);
        if (device_.empty()) return false;
    }
    capture_.onShape = [this](std::vector<uint8_t>&& rgba, int w, int h, int hx, int hy) {
        qvd::CursorShapeHeader hd{uint16_t(w), uint16_t(h), uint16_t(hx), uint16_t(hy)};
        std::lock_guard<std::mutex> l(shapeMutex_);
        shape_.resize(sizeof(hd) + rgba.size());
        memcpy(shape_.data(), &hd, sizeof(hd));
        memcpy(shape_.data() + sizeof(hd), rgba.data(), rgba.size());
        shapeSerial_++;
    };
    if (!capture_.start(device_, [this](ID3D11Texture2D* t, uint64_t us) { onFrame(t, us); })) return false;
    encoder_ = std::make_unique<MfEncoder>();
    if (!encoder_->init(capture_.device(), capture_.width(), capture_.height(), cfg_.fps, cfg_.bitrateMbps, cfg_.codec != "h264",
                        [this](EncodedFrame&& f) { onEncoded(std::move(f)); })) {
        qlog("display %d: no usable hardware encoder", cfg_.id);
        encoder_.reset();
        return false;
    }
    if (encoder_->isHevc() != (cfg_.codec != "h264")) cfg_.codec = encoder_->isHevc() ? "hevc" : "h264";
    capture_.repeatLastFrame();
    return true;
}

void DisplayPipeline::stop() {
    capture_.stop();
    if (encoder_) encoder_->shutdown();
    encoder_.reset();
    if (vddIndex_ >= 0 && vdd_) vdd_->removeDisplay(vddIndex_);
    vddIndex_ = -1;
}

void DisplayPipeline::requestKeyframe() {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        waitingForKeyframe_ = true;
    }
    if (encoder_) encoder_->requestKeyframe();
    capture_.repeatLastFrame();  // the screen may be static: make sure a frame goes out
}

void DisplayPipeline::onFrame(ID3D11Texture2D* tex, uint64_t t) {
    {
        std::lock_guard<std::mutex> lock(stats.m);
        stats.captured++;
    }
    if (encoder_ && !encoder_->encode(tex, t)) {
        std::lock_guard<std::mutex> lock(stats.m);
        stats.dropped++;
    }
}

void DisplayPipeline::onEncoded(EncodedFrame&& f) {
    {
        std::lock_guard<std::mutex> lock(stats.m);
        stats.encoded++;
        stats.encodeUs += f.encodeUs;
        if (f.keyframe) stats.keyframes++;
    }
    if (!server_->connected()) return;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (waitingForKeyframe_ && !f.keyframe) { std::lock_guard<std::mutex> l(stats.m); stats.dropped++; return; }
        if (!f.keyframe && server_->pendingBytes() > QvdServer::kMaxPendingBytes) {
            // Link backed up: skip frames and resync with a keyframe.
            waitingForKeyframe_ = true;
            if (encoder_) encoder_->requestKeyframe();
            std::lock_guard<std::mutex> l(stats.m);
            stats.dropped++;
            return;
        }
        if (f.keyframe) waitingForKeyframe_ = false;
    }
    const uint8_t ch = uint8_t(cfg_.id);
    if (!f.paramSets.empty()) server_->send(qvd::MsgType::VideoCodec, ch, f.paramSets.data(), f.paramSets.size());
    std::vector<uint8_t> payload(sizeof(qvd::VideoFrameHeader) + f.data.size());
    qvd::VideoFrameHeader h{f.captureUs, f.keyframe ? qvd::kFrameFlagKeyframe : 0u};
    memcpy(payload.data(), &h, sizeof(h));
    memcpy(payload.data() + sizeof(h), f.data.data(), f.data.size());
    if (server_->send(qvd::MsgType::VideoFrame, ch, payload.data(), payload.size())) {
        std::lock_guard<std::mutex> lock(stats.m);
        stats.sent++;
        stats.bytes += payload.size() + sizeof(qvd::Header);
    }
}
