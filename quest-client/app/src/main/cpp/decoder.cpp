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
    thread_ = std::thread([this] { run(); });
    requestKeyframe();
}

Decoder::~Decoder() {
    running_ = false;
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    ANativeWindow_release(window_);
}

void Decoder::requestKeyframe() {
    if (conn_) conn_->send(qvd::MsgType::KeyframeReq, uint8_t(id_), nullptr, 0);
}

AMediaCodec* Decoder::createCodec(const std::vector<uint8_t>& csd) {
    AMediaCodec* codec = AMediaCodec_createDecoderByType(mime_.c_str());
    if (!codec) {
        if (conn_) conn_->remoteLog("display %d: no decoder for %s", id_, mime_.c_str());
        return nullptr;
    }
    AMediaFormat* fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime_.c_str());
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, width_);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, height_);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_MAX_WIDTH, width_);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_MAX_HEIGHT, height_);
    AMediaFormat_setBuffer(fmt, "csd-0", csd.data(), csd.size());
    AMediaFormat_setInt32(fmt, "low-latency", 1);                  // Android 11+: no output reordering buffer
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_PRIORITY, 0);       // realtime
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_OPERATING_RATE, 120);
    // Snapdragon: output each picture as soon as it is decoded instead of filling the DPB first.
    AMediaFormat_setInt32(fmt, "vendor.qti-ext-dec-low-latency.enable", 1);
    AMediaFormat_setInt32(fmt, "vendor.qti-ext-dec-picture-order.enable", 1);

    media_status_t st = AMediaCodec_configure(codec, fmt, window_, nullptr, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK) {
        if (conn_) conn_->remoteLog("display %d: decoder configure/start failed %d (%dx%d %s)", id_, st, width_, height_, mime_.c_str());
        AMediaCodec_delete(codec);
        return nullptr;
    }
    LOGI("display %d: decoder %s %dx%d started", id_, mime_.c_str(), width_, height_);
    if (conn_) conn_->remoteLog("display %d: decoder %s %dx%d started", id_, mime_.c_str(), width_, height_);
    return codec;
}

void Decoder::onCodecConfig(const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lock(mutex_);
    // Parameter sets are re-sent with every keyframe; only restart the codec when they change.
    if (csd_.size() == len && memcmp(csd_.data(), data, len) == 0) return;
    csd_.assign(data, data + len);
    csdChanged_ = true;
    pending_.clear();
    waitingForKeyframe_ = true;
    cv_.notify_all();
}

void Decoder::onFrame(uint64_t captureUs, uint32_t flags, const uint8_t* data, size_t len) {
    bool needKey = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stats_.framesIn++;
        stats_.bytesIn += len;
        bool key = (flags & qvd::kFrameFlagKeyframe) != 0;
        if (csd_.empty() || (waitingForKeyframe_ && !key)) {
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
        stats_.queue = int(pending_.size());
    }
    if (needKey) requestKeyframe();
    else cv_.notify_all();
}

void Decoder::run() {
    AMediaCodec* codec = nullptr;
    std::map<uint64_t, uint64_t> inputTimeUs;  // captureUs -> time queued to decoder
    int inFlight = 0;

    while (running_) {
        // 1. Wait for work: a new frame, a codec change, or output still to drain.
        std::vector<uint8_t> newCsd;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!csdChanged_ && pending_.empty() && inFlight == 0) {
                cv_.wait_for(lock, std::chrono::milliseconds(50));
            }
            if (csdChanged_) {
                newCsd = csd_;
                csdChanged_ = false;
            }
        }
        if (!newCsd.empty()) {
            if (codec) {
                AMediaCodec_stop(codec);
                AMediaCodec_delete(codec);
            }
            codec = createCodec(newCsd);
            inputTimeUs.clear();
            inFlight = 0;
        }
        if (!codec) continue;

        // 2. Feed one frame if the decoder has room.
        bool haveFrame;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            haveFrame = !pending_.empty();
        }
        if (haveFrame) {
            ssize_t idx = AMediaCodec_dequeueInputBuffer(codec, 2000);
            if (idx >= 0) {
                Frame frame;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    haveFrame = !pending_.empty();
                    if (haveFrame) {
                        frame = std::move(pending_.front());
                        pending_.pop_front();
                        stats_.queue = int(pending_.size());
                    }
                }
                size_t cap = 0;
                uint8_t* buf = AMediaCodec_getInputBuffer(codec, size_t(idx), &cap);
                if (!haveFrame) {
                    AMediaCodec_queueInputBuffer(codec, size_t(idx), 0, 0, 0, 0);
                } else if (!buf || cap < frame.data.size()) {
                    if (conn_) conn_->remoteLog("display %d: input buffer too small (%zu < %zu)", id_, cap, frame.data.size());
                    AMediaCodec_queueInputBuffer(codec, size_t(idx), 0, 0, 0, 0);
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        waitingForKeyframe_ = true;
                        pending_.clear();
                    }
                    requestKeyframe();
                } else {
                    memcpy(buf, frame.data.data(), frame.data.size());
                    inputTimeUs[frame.captureUs] = nowUs();
                    if (inputTimeUs.size() > 32) inputTimeUs.erase(inputTimeUs.begin());
                    AMediaCodec_queueInputBuffer(codec, size_t(idx), 0, frame.data.size(), frame.captureUs, 0);
                    inFlight++;
                }
            }
        }

        // 3. Drain every finished picture straight to the surface.
        while (true) {
            AMediaCodecBufferInfo info;
            ssize_t out = AMediaCodec_dequeueOutputBuffer(codec, &info, inFlight > 0 ? 1000 : 0);
            if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                AMediaFormat* f = AMediaCodec_getOutputFormat(codec);
                LOGI("display %d: output format %s", id_, AMediaFormat_toString(f));
                AMediaFormat_delete(f);
                continue;
            }
            if (out == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (out < 0) break;  // nothing ready yet
            bool config = info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG;
            AMediaCodec_releaseOutputBuffer(codec, size_t(out), !config);
            if (config) continue;
            if (inFlight > 0) inFlight--;
            if (!firstShown_) { firstShown_ = true; if (conn_) conn_->remoteLog("display %d: first frame shown", id_); }
            uint64_t captureUs = uint64_t(info.presentationTimeUs);
            uint32_t decodeUs = 0;
            auto it = inputTimeUs.find(captureUs);
            if (it != inputTimeUs.end()) {
                decodeUs = uint32_t(nowUs() - it->second);
                inputTimeUs.erase(it);
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stats_.framesOut++;
                stats_.decodeUsSum += decodeUs;
            }
            qvd::FrameAck ack{captureUs, decodeUs};
            if (conn_) conn_->send(qvd::MsgType::FrameAck, uint8_t(id_), &ack, sizeof(ack));
        }
    }

    if (codec) {
        AMediaCodec_stop(codec);
        AMediaCodec_delete(codec);
    }
}

DecoderStats Decoder::takeStats() {
    std::lock_guard<std::mutex> lock(mutex_);
    DecoderStats s = stats_;
    int q = stats_.queue;
    stats_ = DecoderStats{};
    stats_.queue = q;
    return s;
}
