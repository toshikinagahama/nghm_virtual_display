#include "audio.h"

#include <android/log.h>

#include <algorithm>
#include <cstring>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "QVD", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "QVD", __VA_ARGS__)

bool AudioPlayer::ensureStarted() {
    if (needRestart_.exchange(false)) stop();
    if (stream_) return true;
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(b, kRate);
    AAudioStreamBuilder_setChannelCount(b, kChannels);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setDataCallback(b, onData, this);
    AAudioStreamBuilder_setErrorCallback(b, onError, this);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &stream_);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) {
        LOGE("AAudio open failed: %s", AAudio_convertResultToText(r));
        stream_ = nullptr;
        return false;
    }
    AAudioStream_requestStart(stream_);
    LOGI("audio: AAudio started, %d Hz, burst %d frames", AAudioStream_getSampleRate(stream_),
         AAudioStream_getFramesPerBurst(stream_));
    return true;
}

void AudioPlayer::stop() {
    if (!stream_) return;
    AAudioStream_requestStop(stream_);
    AAudioStream_close(stream_);
    stream_ = nullptr;
}

void AudioPlayer::push(const int16_t* frames, size_t n) {
    if (!ensureStarted()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (n > kCapacity) {
        frames += (n - kCapacity) * kChannels;
        n = kCapacity;
    }
    // Drop the oldest audio if the ring would overflow.
    if (count_ + n > kCapacity) {
        size_t drop = count_ + n - kCapacity;
        read_ = (read_ + drop) % kCapacity;
        count_ -= drop;
    }
    size_t write = (read_ + count_) % kCapacity;
    for (size_t i = 0; i < n;) {
        size_t chunk = std::min(n - i, kCapacity - write);
        memcpy(&ring_[write * kChannels], frames + i * kChannels, chunk * kChannels * sizeof(int16_t));
        write = (write + chunk) % kCapacity;
        i += chunk;
    }
    count_ += n;
    // Too far behind (e.g. after a hiccup): jump forward so latency stays low.
    if (count_ > kMax) {
        size_t skip = count_ - kTarget;
        read_ = (read_ + skip) % kCapacity;
        count_ -= skip;
    }
}

int AudioPlayer::bufferedMs() {
    std::lock_guard<std::mutex> lock(mutex_);
    return int(count_ * 1000 / kRate);
}

aaudio_data_callback_result_t AudioPlayer::onData(AAudioStream*, void* user, void* audio, int32_t frames) {
    auto* self = static_cast<AudioPlayer*>(user);
    auto* out = static_cast<int16_t*>(audio);
    std::lock_guard<std::mutex> lock(self->mutex_);
    size_t want = size_t(frames);
    // Wait until a small cushion has built up before playing (and again after an underrun).
    if (self->priming_ && self->count_ < kTarget) {
        memset(out, 0, want * kChannels * sizeof(int16_t));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    self->priming_ = false;
    size_t have = std::min(want, self->count_);
    for (size_t i = 0; i < have;) {
        size_t chunk = std::min(have - i, kCapacity - self->read_);
        memcpy(out + i * kChannels, &self->ring_[self->read_ * kChannels], chunk * kChannels * sizeof(int16_t));
        self->read_ = (self->read_ + chunk) % kCapacity;
        i += chunk;
    }
    self->count_ -= have;
    if (have < want) {
        memset(out + have * kChannels, 0, (want - have) * kChannels * sizeof(int16_t));
        self->priming_ = true;
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AudioPlayer::onError(AAudioStream*, void* user, aaudio_result_t err) {
    // e.g. output device changed: reopen on the next push (not allowed from this callback).
    LOGE("AAudio error %s", AAudio_convertResultToText(err));
    static_cast<AudioPlayer*>(user)->needRestart_ = true;
}
