#include "decoder.h"

#include <android/log.h>
#include <media/NdkMediaFormat.h>

#include <chrono>
#include <cstring>

#include "net.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "QVD", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "QVD", __VA_ARGS__)

static uint64_t nowUs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}

static void releaseCodec(AMediaCodec* c) {
    if (!c) return;
    AMediaCodec_stop(c);
    AMediaCodec_delete(c);
}

// More than this many frames waiting means the decoder can't keep up: drop and resync.
static constexpr size_t kMaxPending = 4;

Decoder::Decoder(int id, ANativeWindow* window, int width, int height, const std::string& codec, Connection* conn)
    : id_(id), window_(window), width_(width), height_(height),
      mime_(codec == "h264" ? "video/avc" : "video/hevc"), conn_(conn) {
    ANativeWindow_acquire(window_);
    requestKeyframe();
}

Decoder::~Decoder() {
    AMediaCodec* old;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        old = detachCodec();
    }
    releaseCodec(old);
    ANativeWindow_release(window_);
}

void Decoder::requestKeyframe() {
    if (conn_) conn_->send(qvd::MsgType::KeyframeReq, uint8_t(id_), nullptr, 0);
}

// Builds and starts a codec. Called without mutex_ held: stop()/start() synchronise with the
// callback looper, which itself takes mutex_.
AMediaCodec* Decoder::createCodec(const uint8_t* csd, size_t len) {
    AMediaCodec* codec = AMediaCodec_createDecoderByType(mime_.c_str());
    if (!codec) {
        LOGE("display %d: no decoder for %s", id_, mime_.c_str());
        return nullptr;
    }
    AMediaFormat* fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime_.c_str());
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, width_);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, height_);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_MAX_WIDTH, width_);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_MAX_HEIGHT, height_);
    AMediaFormat_setBuffer(fmt, "csd-0", csd, len);
    AMediaFormat_setInt32(fmt, "low-latency", 1);                  // Android 11+: no output reordering buffer
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_PRIORITY, 0);       // realtime
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_OPERATING_RATE, 120);
    AMediaFormat_setInt32(fmt, "vendor.qti-ext-dec-low-latency.enable", 1);  // Snapdragon decode-order output

    media_status_t st = AMediaCodec_configure(codec, fmt, window_, nullptr, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK) {
        LOGE("display %d: configure failed %d", id_, st);
        AMediaCodec_delete(codec);
        return nullptr;
    }
    AMediaCodecOnAsyncNotifyCallback cb{onInputAvailable, onOutputAvailable, onFormatChanged, onError};
    AMediaCodec_setAsyncNotifyCallback(codec, cb, this);
    {
        // Publish before start so the first input-available callbacks are accepted.
        std::lock_guard<std::mutex> lock(mutex_);
        codec_ = codec;
    }
    if (AMediaCodec_start(codec) != AMEDIA_OK) {
        LOGE("display %d: start failed", id_);
        std::lock_guard<std::mutex> lock(mutex_);
        codec_ = nullptr;
        AMediaCodec_delete(codec);
        return nullptr;
    }
    LOGI("display %d: decoder %s %dx%d started", id_, mime_.c_str(), width_, height_);
    return codec;
}

AMediaCodec* Decoder::detachCodec() {
    AMediaCodec* old = codec_;
    codec_ = nullptr;
    freeInputs_.clear();
    pending_.clear();
    inputTimeUs_.clear();
    waitingForKeyframe_ = true;
    return old;
}

void Decoder::onCodecConfig(const uint8_t* data, size_t len) {
    AMediaCodec* old;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Parameter sets are re-sent with every keyframe; only restart the codec when they change.
        if (codec_ && csd_.size() == len && memcmp(csd_.data(), data, len) == 0) return;
        csd_.assign(data, data + len);
        old = detachCodec();
    }
    releaseCodec(old);
    createCodec(data, len);
}

void Decoder::onFrame(uint64_t captureUs, uint32_t flags, const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lock(mutex_);
    stats_.framesIn++;
    stats_.bytesIn += len;
    bool key = (flags & qvd::kFrameFlagKeyframe) != 0;
    if (!codec_ || (waitingForKeyframe_ && !key)) {
        stats_.dropped++;
        return;
    }
    if (key) {
        // A keyframe makes everything queued before it useless.
        stats_.dropped += int(pending_.size());
        pending_.clear();
        waitingForKeyframe_ = false;
    } else if (pending_.size() >= kMaxPending) {
        stats_.dropped += int(pending_.size()) + 1;
        pending_.clear();
        waitingForKeyframe_ = true;
        requestKeyframe();
        return;
    }
    pending_.push_back(Frame{captureUs, key, std::vector<uint8_t>(data, data + len)});
    pump();
}

void Decoder::pump() {
    while (codec_ && !freeInputs_.empty() && !pending_.empty()) {
        int32_t idx = freeInputs_.front();
        freeInputs_.pop_front();
        Frame f = std::move(pending_.front());
        pending_.pop_front();
        size_t cap = 0;
        uint8_t* buf = AMediaCodec_getInputBuffer(codec_, size_t(idx), &cap);
        if (!buf || cap < f.data.size()) {
            LOGE("display %d: input buffer too small (%zu < %zu)", id_, cap, f.data.size());
            AMediaCodec_queueInputBuffer(codec_, size_t(idx), 0, 0, 0, 0);
            waitingForKeyframe_ = true;
            requestKeyframe();
            continue;
        }
        memcpy(buf, f.data.data(), f.data.size());
        inputTimeUs_[f.captureUs] = nowUs();
        if (inputTimeUs_.size() > 32) inputTimeUs_.erase(inputTimeUs_.begin());
        AMediaCodec_queueInputBuffer(codec_, size_t(idx), 0, f.data.size(), f.captureUs, 0);
    }
    stats_.queue = int(pending_.size());
}

void Decoder::onInputAvailable(AMediaCodec* codec, void* ud, int32_t index) {
    auto* self = static_cast<Decoder*>(ud);
    std::lock_guard<std::mutex> lock(self->mutex_);
    if (codec != self->codec_) return;
    self->freeInputs_.push_back(index);
    self->pump();
}

void Decoder::onOutputAvailable(AMediaCodec* codec, void* ud, int32_t index, AMediaCodecBufferInfo* info) {
    auto* self = static_cast<Decoder*>(ud);
    if (info->flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) {
        AMediaCodec_releaseOutputBuffer(codec, size_t(index), false);
        return;
    }
    // Render immediately: the compositor samples the newest buffer of the surface swapchain.
    AMediaCodec_releaseOutputBuffer(codec, size_t(index), true);
    uint64_t captureUs = uint64_t(info->presentationTimeUs);
    uint32_t decodeUs = 0;
    {
        std::lock_guard<std::mutex> lock(self->mutex_);
        if (codec != self->codec_) return;
        auto it = self->inputTimeUs_.find(captureUs);
        if (it != self->inputTimeUs_.end()) {
            decodeUs = uint32_t(nowUs() - it->second);
            self->inputTimeUs_.erase(it);
        }
        self->stats_.framesOut++;
        self->stats_.decodeUsSum += decodeUs;
    }
    qvd::FrameAck ack{captureUs, decodeUs};
    if (self->conn_) self->conn_->send(qvd::MsgType::FrameAck, uint8_t(self->id_), &ack, sizeof(ack));
}

void Decoder::onFormatChanged(AMediaCodec*, void* ud, AMediaFormat* fmt) {
    auto* self = static_cast<Decoder*>(ud);
    LOGI("display %d: output format %s", self->id_, AMediaFormat_toString(fmt));
}

void Decoder::onError(AMediaCodec*, void* ud, media_status_t err, int32_t code, const char* detail) {
    auto* self = static_cast<Decoder*>(ud);
    LOGE("display %d: codec error %d/%d %s", self->id_, err, code, detail ? detail : "");
    std::lock_guard<std::mutex> lock(self->mutex_);
    self->waitingForKeyframe_ = true;
    self->pending_.clear();
    self->requestKeyframe();
}

DecoderStats Decoder::takeStats() {
    std::lock_guard<std::mutex> lock(mutex_);
    DecoderStats s = stats_;
    int q = stats_.queue;
    stats_ = DecoderStats{};
    stats_.queue = q;
    return s;
}
