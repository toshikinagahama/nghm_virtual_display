// Hardware HEVC / H.264 encoder through Media Foundation (works with NVIDIA, AMD and Intel encoders).
// BGRA desktop texture -> D3D11 video processor -> NV12 -> async hardware MFT -> Annex-B.
#pragma once
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>  // ICodecAPI
#ifdef __MINGW32__
// MinGW's headers don't attach the IID to ICodecAPI for __uuidof.
__CRT_UUID_DECL(ICodecAPI, 0x901db4c7, 0x31ce, 0x41a2, 0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda)
#endif

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common.h"

struct EncodedFrame {
    uint64_t captureUs = 0, encodeUs = 0;
    bool keyframe = false;
    std::vector<uint8_t> paramSets;  // Annex-B VPS/SPS/PPS (keyframes)
    std::vector<uint8_t> data;       // Annex-B access unit
};

class MfEncoder {
public:
    using OutputFn = std::function<void(EncodedFrame&&)>;
    ~MfEncoder() { shutdown(); }

    bool init(ID3D11Device* device, int width, int height, int fps, double mbps, bool hevc, OutputFn out);
    /// Returns false (frame dropped) when the encoder is still busy with earlier frames.
    bool encode(ID3D11Texture2D* bgra, uint64_t captureUs);
    void requestKeyframe() { forceKey_ = true; }
    void shutdown();
    std::string name() const { return name_; }
    /// Counters for the periodic log: events seen from the MFT and failures.
    std::string debugState() const {
        char b[160];
        snprintf(b, sizeof(b), "needInput=%d inEvents=%d outEvents=%d inputs=%d outputs=%d errors=%d", needInput_.load(),
                 inEvents_.load(), outEvents_.load(), inputs_.load(), outputs_.load(), errors_.load());
        return b;
    }
    bool isHevc() const { return hevc_; }

private:
    bool createTransform();
    bool setupConverter();
    void eventLoop();
    void drainOutput();

    Com<ID3D11Device> device_;
    Com<ID3D11DeviceContext> ctx_;
    Com<ID3D11VideoDevice> vdev_;
    Com<ID3D11VideoContext> vctx_;
    Com<ID3D11VideoProcessorEnumerator> vpEnum_;
    Com<ID3D11VideoProcessor> vp_;
    std::vector<Com<ID3D11Texture2D>> nv12_;  // ring: the encoder may still read the previous ones
    size_t nv12Next_ = 0;

    Com<IMFDXGIDeviceManager> devManager_;
    UINT resetToken_ = 0;
    Com<IMFTransform> mft_;
    Com<IMFMediaEventGenerator> events_;
    Com<ICodecAPI> codecApi_;
    DWORD inStream_ = 0, outStream_ = 0;
    std::string name_;
    bool hevc_ = true;
    int width_ = 0, height_ = 0, fps_ = 60;

    std::thread thread_;
    std::atomic<bool> running_{false}, forceKey_{true};
    std::atomic<int> needInput_{0};
    std::atomic<int> inEvents_{0}, outEvents_{0}, inputs_{0}, outputs_{0}, errors_{0};
    std::mutex inputMutex_;
    std::mutex timesMutex_;
    std::vector<std::pair<uint64_t, uint64_t>> inputTimes_;  // captureUs -> submit time
    OutputFn out_;
};
