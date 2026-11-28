#include "audio.h"

#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>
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
                if (!out.empty()) {
                    int16_t pk = 0;
                    for (int16_t v : out) pk = std::max<int16_t>(pk, int16_t(v < 0 ? -(v + 1) : v));
                    peak_ = std::max<int>(peak_.load(), pk);
                    fn_(out, nowUs());
                }
            }
        }
        client->Stop();
        CoTaskMemFree(wf);
    }
    CoUninitialize();
}

namespace OutputMute {
// Every active render endpoint (speakers, headphones, monitor audio...) -> its mute state before we muted it.
struct SavedState { std::wstring id; BOOL muted; float volume; };
static std::vector<SavedState> gSaved;
static bool gMuted = false;

static Com<IMMDeviceCollection> renderDevices(Com<IMMDeviceEnumerator>& en) {
    Com<IMMDeviceCollection> col;
    HRESULT h = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                 reinterpret_cast<void**>(en.put()));
    if (FAILED(h)) { qlog("mute: device enumerator %s", hr(h).c_str()); return col; }
    h = en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, col.put());
    if (FAILED(h)) qlog("mute: EnumAudioEndpoints %s", hr(h).c_str());
    return col;
}

static Com<IAudioEndpointVolume> volumeOf(IMMDevice* dev) {
    Com<IAudioEndpointVolume> vol;
    dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(vol.put()));
    return vol;
}

void mute() {
    if (gMuted) return;
    gMuted = true;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // may run on any thread
    Com<IMMDeviceEnumerator> en;
    auto col = renderDevices(en);
    UINT n = 0;
    if (col) col->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        Com<IMMDevice> dev;
        if (FAILED(col->Item(i, dev.put()))) continue;
        LPWSTR id = nullptr;
        dev->GetId(&id);
        std::wstring wid = id ? id : L"?";
        if (id) CoTaskMemFree(id);
        auto vol = volumeOf(dev.get());
        if (!vol) { qlog("mute: output %u has no volume control", i); continue; }
        BOOL was = FALSE, now = FALSE;
        float level = 0, nowLevel = 0;
        vol->GetMute(&was);
        vol->GetMasterVolumeLevelScalar(&level);
        // Some drivers (seen on a Surface) ignore the mute flag, so also take the volume to 0.
        HRESULT h = vol->SetMute(TRUE, nullptr);
        HRESULT hv = vol->SetMasterVolumeLevelScalar(0.0f, nullptr);
        vol->GetMute(&now);
        vol->GetMasterVolumeLevelScalar(&nowLevel);
        gSaved.push_back({wid, was, level});
        qlog("mute: output %u %s: was muted=%d vol=%.0f%% -> SetMute %s, SetVolume %s, now muted=%d vol=%.0f%%", i,
             narrow(wid).c_str(), int(was), level * 100, hr(h).c_str(), hr(hv).c_str(), int(now), nowLevel * 100);
    }
    qlog("PC outputs muted (%u device(s)); audio goes to the Quest", n);
}

void restore() {
    if (!gMuted) return;
    gMuted = false;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Com<IMMDeviceEnumerator> en;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(en.put()));
    for (auto& st : gSaved) {
        Com<IMMDevice> dev;
        if (en && SUCCEEDED(en->GetDevice(st.id.c_str(), dev.put())))
            if (auto vol = volumeOf(dev.get())) {
                vol->SetMasterVolumeLevelScalar(st.volume, nullptr);
                vol->SetMute(st.muted, nullptr);
            }
    }
    gSaved.clear();
    qlog("PC outputs restored");
}

std::string checkAndEnforce() {
    if (!gMuted) return "not muted";
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Com<IMMDeviceEnumerator> en;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(en.put()));
    std::string out;
    for (auto& st : gSaved) {
        Com<IMMDevice> dev;
        if (!en || FAILED(en->GetDevice(st.id.c_str(), dev.put()))) { out += "[gone]"; continue; }
        auto vol = volumeOf(dev.get());
        if (!vol) continue;
        BOOL m = FALSE;
        float v = 0;
        vol->GetMute(&m);
        vol->GetMasterVolumeLevelScalar(&v);
        char b[96];
        snprintf(b, sizeof(b), "[muted=%d vol=%.0f%%]", int(m), v * 100);
        out += b;
        if (!m || v > 0.001f) {
            vol->SetMute(TRUE, nullptr);
            vol->SetMasterVolumeLevelScalar(0.0f, nullptr);
            out += " (was turned back up -> re-muted)";
        }
    }
    return out;
}
}  // namespace OutputMute
