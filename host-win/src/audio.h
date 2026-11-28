// System audio -> Quest: WASAPI loopback of the default output, converted to 48 kHz stereo s16.
#pragma once
#include <atomic>
#include <string>
#include <functional>
#include <thread>
#include <vector>

class LoopbackAudio {
public:
    using ChunkFn = std::function<void(const std::vector<int16_t>& stereo48k, uint64_t captureUs)>;
    ~LoopbackAudio() { stop(); }
    bool start(ChunkFn fn);
    void stop();
    /// Loudest sample (0-32767) since the last call: 0 while sound plays means muting killed the capture.
    int takePeak() { return peak_.exchange(0); }

private:
    void loop();
    ChunkFn fn_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<int> peak_{0};
};

/// Mutes / restores the default output device so sound only comes out of the Quest.
/// NOTE: on some drivers the loopback stream is taken after the endpoint volume, so muting would also
/// silence what we capture. Check the dashboard's audio kbps / Quest output if sound disappears.
namespace OutputMute {
void mute();
void restore();
/// Re-reads every muted output; re-applies mute/volume 0 if something (e.g. an OEM audio utility)
/// turned it back up. Returns a short description for the log.
std::string checkAndEnforce();
}
