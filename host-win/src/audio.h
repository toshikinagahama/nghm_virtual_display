// System audio -> Quest: WASAPI loopback of the default output, converted to 48 kHz stereo s16.
#pragma once
#include <atomic>
#include <functional>
#include <thread>
#include <vector>

class LoopbackAudio {
public:
    using ChunkFn = std::function<void(const std::vector<int16_t>& stereo48k, uint64_t captureUs)>;
    ~LoopbackAudio() { stop(); }
    bool start(ChunkFn fn);
    void stop();

private:
    void loop();
    ChunkFn fn_;
    std::thread thread_;
    std::atomic<bool> running_{false};
};

/// Mutes / restores the default output device so sound only comes out of the Quest.
/// NOTE: on some drivers the loopback stream is taken after the endpoint volume, so muting would also
/// silence what we capture. Check the dashboard's audio kbps / Quest output if sound disappears.
namespace OutputMute {
void mute();
void restore();
}
