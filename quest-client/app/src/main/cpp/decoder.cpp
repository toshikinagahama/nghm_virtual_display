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

// More than this many frames waiting means the decoder can't keep up: drop and resync.
static constexpr size_t kMaxPending = 4;

Decoder::Decoder(int id, ANativeWindow* window, int width, int height, const std::string& codec, Connection* conn)
    : id_(id), window_(window), width_(width), height_(height),
      mime_(codec == "h264" ? "video/avc" : "video/hevc"), conn_(conn) {
    ANativeWindow_acquire(window_);
    requestKeyframe();
}

Decoder::~Decoder() {
    CodecPtr old;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        old.swap(codec_);
    }
    old.reset();  // stops and deletes (unless a callback still holds a ref; it finishes it then)
    ANativeWindow_release(window_);
}

void Decoder::requestKeyframe() {
    if (conn_) conn_->send(qvd::MsgType::KeyframeReq, uint8_t(id_), nullptr, 0);
}

Decoder::CodecPtr Decoder::createCodec(const uint8_t* csd, size_t len) {
    AMediaCodec* raw = AMediaCodec_createDecoderByType(mime_.c_str());
    if (!raw) {
        LOGE("display %d: no decoder for %s", id_, mime_.c_str());
        return nullptr;
    }
    CodecPtr codec(raw, [](AMediaCodec* c) {
        AMediaCodec_stop(c);
        AMediaCodec_delete(c);
    });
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

    // Async mode must be selected before configure().
    AMediaCodecOnAsyncNotifyCallback cb{onInputAvailable, onOutputAvailable, onFormatChanged, onError};
    AMediaCodec_setAsyncNotifyCallback(raw, cb, this);
    media_status_t st = AMediaCodec_configure(raw, fmt, window_, nullptr, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK) {
        LOGE("display %d: configure failed %d", id_, st);
        return nullptr;
    }
    {
        // Publish before start so the first input-available callbacks are accepted.
        std::lock_guard<std::mutex> lock(mutex_);
        codec_ = codec;
        freeInputs_.clear();
        inputTimeUs_.clear();
        waitingForKeyframe_ = true;
    }
    if (AMediaCodec_start(raw) != AMEDIA_OK) {
        LOGE("display %d: start failed", id_);
        std::lock_guard<std::mutex> lock(mutex_);
        codec_.reset();
        return nullptr;
    }
    LOGI("display %d: decoder %s %dx%d started", id_, mime_.c_str(), width_, height_);
    return codec;
}

void Decoder::onCodecConfig(const uint8_t* data, size_t len) {
    CodecPtr old;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Parameter sets are re-sent with every keyframe; only restart the codec when they change.
        if (codec_ && csd_.size() == len && memcmp(csd_.data(), data, len) == 0) return;
        csd_.assign(data, data + len);
        old.swap(codec_);
        freeInputs_.clear();
        pending_.clear();
    }
    old.reset();
    createCodec(data, len);
}

void Decoder::onFrame(uint64_t captureUs, uint32_t flags, const uint8_t* data, size_t len) {
    bool needKey = false;
    {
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
            needKey = true;
        }
        if (!needKey) pending_.push_back(Frame{captureUs, std::vector<uint8_t>(data, data + len)});
    }
    if (needKey) requestKeyframe();
    else pump();
}

void Decoder::pump() {
    while (true) {
        CodecPtr codec;
        int32_t idx;
        Frame f;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stats_.queue = int(pending_.size());
            if (!codec_ || freeInputs_.empty() || pending_.empty()) return;
            codec = codec_;
            idx = freeInputs_.front();
            freeInputs_.pop_front();
            f = std::move(pending_.front());
            pending_.pop_front();
            inputTimeUs_[f.captureUs] = nowUs();
            if (inputTimeUs_.size() > 32) inputTimeUs_.erase(inputTimeUs_.begin());
        }
        size_t cap = 0;
        uint8_t* buf = AMediaCodec_getInputBuffer(codec.get(), size_t(idx), &cap);
        if (!buf || cap < f.data.size()) {
            LOGE("display %d: input buffer too small (%zu < %zu)", id_, cap, f.data.size());
            AMediaCodec_queueInputBuffer(codec.get(), size_t(idx), 0, 0, 0, 0);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                waitingForKeyframe_ = true;
                pending_.clear();
            }
            requestKeyframe();
            continue;
        }
        memcpy(buf, f.data.data(), f.data.size());
        AMediaCodec_queueInputBuffer(codec.get(), size_t(idx), 0, f.data.size(), f.captureUs, 0);
    }
}

void Decoder::onInputAvailable(AMediaCodec* codec, void* ud, int32_t index) {
    auto* self = static_cast<Decoder*>(ud);
    {
        std::lock_guard<std::mutex> lock(self->mutex_);
        if (!self->codec_ || codec != self->codec_.get()) return;
        self->freeInputs_.push_back(index);
    }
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
        if (!self->codec_ || codec != self->codec_.get()) return;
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
    {
        std::lock_guard<std::mutex> lock(self->mutex_);
        self->waitingForKeyframe_ = true;
        self->pending_.clear();
    }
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
