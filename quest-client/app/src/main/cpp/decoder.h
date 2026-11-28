// Hardware video decoder for one screen. Output goes straight into the OpenXR Android surface swapchain.
//
// Frames arrive on the network thread and are queued; a dedicated thread per decoder drives
// AMediaCodec in synchronous mode (feed input, drain output). The codec is only touched from that thread.
#pragma once
#include <media/NdkMediaCodec.h>

#include <android/native_window.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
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

    void run();
    AMediaCodec* createCodec(const std::vector<uint8_t>& csd);
    void requestKeyframe();

    const int id_;
    ANativeWindow* window_;
    const int width_, height_;
    const std::string mime_;
    Connection* conn_;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<uint8_t> csd_;
    bool csdChanged_ = false;
    std::deque<Frame> pending_;
    bool waitingForKeyframe_ = true;
    bool firstShown_ = false;
    DecoderStats stats_;
    std::atomic<bool> running_{true};
    std::thread thread_;
};
