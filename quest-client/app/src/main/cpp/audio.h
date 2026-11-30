// Plays the Mac's system audio (48 kHz stereo s16) with AAudio in low-latency mode.
#pragma once
#include <aaudio/AAudio.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

class AudioPlayer {
public:
    ~AudioPlayer() { stop(); }
    void push(const int16_t* frames, size_t frameCount);  // network thread
    void stop();
    /// Reopen the stream on the next push. Horizon OS mutes a stream opened while the app is not focused
    /// (e.g. launched with the headset off) and keeps it muted, so this runs whenever focus comes back.
    void restart() { needRestart_ = true; }
    int bufferedMs();

private:
    bool ensureStarted();
    static aaudio_data_callback_result_t onData(AAudioStream*, void* user, void* audio, int32_t frames);
    static void onError(AAudioStream*, void* user, aaudio_result_t err);

    static constexpr int kRate = 48000, kChannels = 2;
    static constexpr size_t kCapacity = kRate / 2;           // 500 ms ring
    static constexpr size_t kTarget = kRate * 40 / 1000;     // keep ~40 ms queued (absorbs USB/capture jitter)
    static constexpr size_t kMax = kRate * 120 / 1000;       // beyond this we are drifting behind: skip ahead

    std::mutex mutex_;
    std::vector<int16_t> ring_ = std::vector<int16_t>(kCapacity * kChannels);
    size_t read_ = 0, count_ = 0;  // in frames
    bool priming_ = true;
    AAudioStream* stream_ = nullptr;
    std::atomic<bool> needRestart_{false};
};
