#include "audio.h"

#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>

#include "common.h"

bool LoopbackAudio::start(ChunkFn fn) {
    fn_ = std::move(fn);
    running_ = true;
    thread_ = std::thread([this] { loop(); });
    return true;
}

void LoopbackAudio::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void LoopbackAudio::loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        Com<IMMDeviceEnumerator> en;
        Com<IMMDevice> dev;
        Com<IAudioClient> client;
        Com<IAudioCaptureClient> cap;
        WAVEFORMATEX* wf = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(en.put()))) ||
            FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, dev.put())) ||
            FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.put()))) ||
            FAILED(client->GetMixFormat(&wf))) {
            qlog("audio: no default output device");
            CoUninitialize();
            return;
        }
        HRESULT h = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 200000 /*20 ms*/, 0, wf, nullptr);
        if (FAILED(h) || FAILED(client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(cap.put())))) {
            qlog("audio: loopback init failed %s", hr(h).c_str());
            CoTaskMemFree(wf);
            CoUninitialize();
            return;
        }
        // Work out the sample format (usually 32-bit float).
        bool isFloat = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            auto* ext = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(wf);
            isFloat = IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        }
        const int ch = wf->nChannels, bits = wf->wBitsPerSample, rate = int(wf->nSamplesPerSec);
        qlog("audio: loopback %d Hz, %d ch, %d-bit %s", rate, ch, bits, isFloat ? "float" : "PCM");
        client->Start();

        double resamplePos = 0;  // fractional read position for rate -> 48 kHz
        float lastL = 0, lastR = 0;
        std::vector<int16_t> out;
        while (running_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            UINT32 packet = 0;
            while (SUCCEEDED(cap->GetNextPacketSize(&packet)) && packet > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                auto sampleAt = [&](UINT32 f, int c) -> float {
                    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) return 0.f;
                    int cc = std::min(c, ch - 1);
                    const BYTE* p = data + (size_t(f) * ch + cc) * (bits / 8);
                    if (isFloat) return *reinterpret_cast<const float*>(p);
                    if (bits == 16) return *reinterpret_cast<const int16_t*>(p) / 32768.f;
                    if (bits == 24) return float((int32_t(p[0] << 8 | p[1] << 16 | p[2] << 24)) >> 8) / 8388608.f;
                    return *reinterpret_cast<const int32_t*>(p) / 2147483648.f;
                };
                // Linear resample to 48 kHz (identity when the mix rate is already 48 kHz).
                const double step = double(rate) / 48000.0;
                out.clear();
                while (resamplePos < frames) {
                    UINT32 i = UINT32(resamplePos);
                    double frac = resamplePos - i;
                    float l0 = i == 0 ? lastL : sampleAt(i - 1, 0), r0 = i == 0 ? lastR : sampleAt(i - 1, 1);
                    float l1 = sampleAt(i, 0), r1 = sampleAt(i, 1);
                    float l = float(l0 + (l1 - l0) * frac), r = float(r0 + (r1 - r0) * frac);
                    out.push_back(int16_t(std::clamp(l, -1.f, 1.f) * 32767));
                    out.push_back(int16_t(std::clamp(r, -1.f, 1.f) * 32767));
                    resamplePos += step;
                }
                resamplePos -= frames;
                if (frames) { lastL = sampleAt(frames - 1, 0); lastR = sampleAt(frames - 1, 1); }
                cap->ReleaseBuffer(frames);
                if (!out.empty()) fn_(out, nowUs());
            }
        }
        client->Stop();
        CoTaskMemFree(wf);
    }
    CoUninitialize();
}

namespace OutputMute {
static bool gSaved = false, gWasMuted = false;

static Com<IAudioEndpointVolume> endpoint() {
    Com<IMMDeviceEnumerator> en;
    Com<IMMDevice> dev;
    Com<IAudioEndpointVolume> vol;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(en.put()))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, dev.put())))
        dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(vol.put()));
    return vol;
}

void mute() {
    if (gSaved) return;
    auto v = endpoint();
    if (!v) return;
    BOOL m = FALSE;
    v->GetMute(&m);
    gWasMuted = m;
    gSaved = true;
    v->SetMute(TRUE, nullptr);
    qlog("PC output muted (audio goes to the Quest)");
}

void restore() {
    if (!gSaved) return;
    gSaved = false;
    if (auto v = endpoint()) v->SetMute(gWasMuted, nullptr);
    qlog("PC output restored");
}
}  // namespace OutputMute
