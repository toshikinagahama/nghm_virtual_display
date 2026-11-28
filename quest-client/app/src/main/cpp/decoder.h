// Hardware video decoder for one screen. Output goes straight into the OpenXR Android surface swapchain.
//
// Threading: frames arrive on the network thread, codec callbacks on MediaCodec's looper. mutex_ only
// guards our own queues; no AMediaCodec call is ever made while holding it, because MediaCodec calls
// can wait on the same looper that is delivering a callback blocked on mutex_.
#pragma once
#include <media/NdkMediaCodec.h>

#include <android/native_window.h>

#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class Connection;

struct DecoderStats {
    int framesIn = 0, framesOut = 0, dropped = 0;
    uint64_t bytesIn = 0;
    uint64_t decodeUsSum = 0;
    int queue = 0;
};

class Decoder {
public:
    Decoder(int id, ANativeWindow* window, int width, int height, const std::string& codec, Connection* conn);
    ~Decoder();

    void onCodecConfig(const uint8_t* data, size_t len);  // Annex-B VPS/SPS/PPS
    void onFrame(uint64_t captureUs, uint32_t flags, const uint8_t* data, size_t len);

    /// Returns counters since the last call and resets them.
    DecoderStats takeStats();

private:
    struct Frame {
        uint64_t captureUs;
        std::vector<uint8_t> data;
    };
    using CodecPtr = std::shared_ptr<AMediaCodec>;

    CodecPtr createCodec(const uint8_t* csd, size_t len);
    void pump();  // without mutex_
    void requestKeyframe();

    static void onInputAvailable(AMediaCodec*, void* ud, int32_t index);
    static void onOutputAvailable(AMediaCodec*, void* ud, int32_t index, AMediaCodecBufferInfo* info);
    static void onFormatChanged(AMediaCodec*, void* ud, AMediaFormat* fmt);
    static void onError(AMediaCodec*, void* ud, media_status_t err, int32_t code, const char* detail);

    const int id_;
    ANativeWindow* window_;
    const int width_, height_;
    const std::string mime_;
    Connection* conn_;

    std::mutex mutex_;
    CodecPtr codec_;
    std::vector<uint8_t> csd_;
    std::deque<int32_t> freeInputs_;
    std::deque<Frame> pending_;
    std::map<uint64_t, uint64_t> inputTimeUs_;  // captureUs -> time queued to decoder
    bool waitingForKeyframe_ = true;
    DecoderStats stats_;
};
