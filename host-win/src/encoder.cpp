#include "encoder.h"

#include <codecapi.h>
#include <mferror.h>

#include <algorithm>
#include <cstring>

namespace {

/// Splits parameter-set NAL units (HEVC VPS/SPS/PPS, H.264 SPS/PPS) out of an Annex-B access unit.
std::vector<uint8_t> extractParamSets(const std::vector<uint8_t>& au, bool hevc) {
    std::vector<uint8_t> out;
    size_t i = 0, n = au.size();
    auto startAt = [&](size_t p) { return p + 3 <= n && au[p] == 0 && au[p + 1] == 0 && (au[p + 2] == 1 || (p + 4 <= n && au[p + 2] == 0 && au[p + 3] == 1)); };
    std::vector<std::pair<size_t, size_t>> nals;  // [payload start, end)
    while (i + 3 <= n) {
        if (au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1) { nals.push_back({i + 3, n}); i += 3; continue; }
        i++;
    }
    for (size_t k = 0; k < nals.size(); k++) {
        size_t s = nals[k].first, e = k + 1 < nals.size() ? nals[k + 1].first - 3 : n;
        while (e > s && au[e - 1] == 0) e--;  // trailing zero of a 4-byte start code
        if (s >= e) continue;
        int type = hevc ? (au[s] >> 1) & 0x3F : au[s] & 0x1F;
        bool param = hevc ? (type >= 32 && type <= 34) : (type == 7 || type == 8);
        if (!param) continue;
        static const uint8_t sc[4] = {0, 0, 0, 1};
        out.insert(out.end(), sc, sc + 4);
        out.insert(out.end(), au.begin() + long(s), au.begin() + long(e));
    }
    (void)startAt;
    return out;
}

void setCodecValue(ICodecAPI* api, const GUID& key, UINT32 v, const char* name) {
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = v;
    HRESULT h = api->SetValue(&key, &var);
    if (FAILED(h)) qlog("encoder: %s not supported (%s)", name, hr(h).c_str());
}

}  // namespace

bool MfEncoder::init(ID3D11Device* device, int width, int height, int fps, double mbps, bool hevc, OutputFn out) {
    device_ = Com<ID3D11Device>(device);
    device->AddRef();
    device->GetImmediateContext(ctx_.put());
    width_ = width & ~1;
    height_ = height & ~1;
    fps_ = fps;
    out_ = std::move(out);
    hevc_ = hevc;
    if (!setupConverter()) return false;

    QCHECK(MFCreateDXGIDeviceManager(&resetToken_, devManager_.put()));
    QCHECK(devManager_->ResetDevice(device_.get(), resetToken_));
    if (!createTransform()) {
        if (!hevc_) return false;
        qlog("encoder: no hardware HEVC encoder, trying H.264");
        hevc_ = false;
        if (!createTransform()) return false;
    }

    // Output type first (encoder rule), then input.
    Com<IMFMediaType> ot;
    QCHECK(MFCreateMediaType(ot.put()));
    ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    ot->SetGUID(MF_MT_SUBTYPE, hevc_ ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    ot->SetUINT32(MF_MT_AVG_BITRATE, UINT32(mbps * 1e6));
    MFSetAttributeSize(ot.get(), MF_MT_FRAME_SIZE, UINT32(width_), UINT32(height_));
    MFSetAttributeRatio(ot.get(), MF_MT_FRAME_RATE, UINT32(fps_), 1);
    MFSetAttributeRatio(ot.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    ot->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    ot->SetUINT32(MF_MT_MPEG2_PROFILE, hevc_ ? UINT32(eAVEncH265VProfile_Main_420_8) : UINT32(eAVEncH264VProfile_High));
    QCHECK(mft_->SetOutputType(outStream_, ot.get(), 0));

    Com<IMFMediaType> it;
    QCHECK(MFCreateMediaType(it.put()));
    it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    it->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(it.get(), MF_MT_FRAME_SIZE, UINT32(width_), UINT32(height_));
    MFSetAttributeRatio(it.get(), MF_MT_FRAME_RATE, UINT32(fps_), 1);
    MFSetAttributeRatio(it.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    it->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    QCHECK(mft_->SetInputType(inStream_, it.get(), 0));

    codecApi_ = mft_.as<ICodecAPI>();
    if (codecApi_) {
        setCodecValue(codecApi_.get(), CODECAPI_AVLowLatencyMode, TRUE, "low latency mode");
        setCodecValue(codecApi_.get(), CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR, "CBR");
        setCodecValue(codecApi_.get(), CODECAPI_AVEncCommonMeanBitRate, UINT32(mbps * 1e6), "bitrate");
        setCodecValue(codecApi_.get(), CODECAPI_AVEncMPVGOPSize, UINT32(fps_ * 10), "GOP size");
        setCodecValue(codecApi_.get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0, "no B-frames");
    }
    QCHECK(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    QCHECK(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    running_ = true;
    thread_ = std::thread([this] { eventLoop(); });
    qlog("encoder: %s %s %dx%d@%d %.0f Mbps", name_.c_str(), hevc_ ? "HEVC" : "H.264", width_, height_, fps_, mbps);
    return true;
}

bool MfEncoder::createTransform() {
    MFT_REGISTER_TYPE_INFO inInfo{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Video, hevc_ ? MFVideoFormat_HEVC : MFVideoFormat_H264};
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    HRESULT h = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &inInfo, &outInfo, &acts, &count);
    if (FAILED(h) || count == 0) { if (acts) CoTaskMemFree(acts); return false; }
    bool ok = false;
    for (UINT32 i = 0; i < count && !ok; i++) {
        WCHAR* friendly = nullptr;
        UINT32 len = 0;
        acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly, &len);
        name_ = friendly ? narrow(friendly) : "hardware encoder";
        if (friendly) CoTaskMemFree(friendly);
        mft_.reset();
        if (FAILED(acts[i]->ActivateObject(__uuidof(IMFTransform), reinterpret_cast<void**>(mft_.put())))) continue;
        Com<IMFAttributes> attrs;
        if (SUCCEEDED(mft_->GetAttributes(attrs.put()))) attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        if (FAILED(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, ULONG_PTR(devManager_.get())))) {
            qlog("encoder: %s rejected the D3D11 device", name_.c_str());
            continue;
        }
        events_ = mft_.as<IMFMediaEventGenerator>();
        DWORD ni = 0, no = 0;
        mft_->GetStreamCount(&ni, &no);
        DWORD ids[2] = {0, 0};
        if (mft_->GetStreamIDs(1, ids, 1, ids + 1) == S_OK) { inStream_ = ids[0]; outStream_ = ids[1]; }
        ok = events_.get() != nullptr;
    }
    for (UINT32 i = 0; i < count; i++) acts[i]->Release();
    CoTaskMemFree(acts);
    return ok;
}

bool MfEncoder::setupConverter() {
    vdev_ = device_.as<ID3D11VideoDevice>();
    vctx_ = ctx_.as<ID3D11VideoContext>();
    if (!vdev_ || !vctx_) { qlog("encoder: no D3D11 video device"); return false; }
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = UINT(width_);
    cd.InputHeight = UINT(height_);
    cd.OutputWidth = UINT(width_);
    cd.OutputHeight = UINT(height_);
    cd.InputFrameRate = {UINT(fps_), 1};
    cd.OutputFrameRate = {UINT(fps_), 1};
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    QCHECK(vdev_->CreateVideoProcessorEnumerator(&cd, vpEnum_.put()));
    QCHECK(vdev_->CreateVideoProcessor(vpEnum_.get(), 0, vp_.put()));
    // Screen content is full-range RGB; encode BT.709 limited range like the Mac host does.
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{}, outCs{};
    in.RGB_Range = 0;  // full
    outCs.YCbCr_Matrix = 1;  // BT.709
    outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    vctx_->VideoProcessorSetStreamColorSpace(vp_.get(), 0, &in);
    vctx_->VideoProcessorSetOutputColorSpace(vp_.get(), &outCs);
    for (int i = 0; i < 4; i++) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = UINT(width_);
        td.Height = UINT(height_);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_VIDEO_ENCODER;
        Com<ID3D11Texture2D> t;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, t.put()))) {
            td.BindFlags = D3D11_BIND_RENDER_TARGET;  // some drivers refuse VIDEO_ENCODER here
            QCHECK(device_->CreateTexture2D(&td, nullptr, t.put()));
        }
        nv12_.push_back(t);
    }
    return true;
}

bool MfEncoder::encode(ID3D11Texture2D* bgra, uint64_t captureUs) {
    std::lock_guard<std::mutex> lock(inputMutex_);
    if (!running_ || needInput_.load() <= 0) return false;

    // BGRA -> NV12 on the GPU
    ID3D11Texture2D* dst = nv12_[nv12Next_].get();
    nv12Next_ = (nv12Next_ + 1) % nv12_.size();
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    Com<ID3D11VideoProcessorInputView> iv;
    HRESULT vh = vdev_->CreateVideoProcessorInputView(bgra, vpEnum_.get(), &ivd, iv.put());
    if (FAILED(vh)) { if (errors_++ < 5) qlog("encoder: input view %s", hr(vh).c_str()); return false; }
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    Com<ID3D11VideoProcessorOutputView> ov;
    vh = vdev_->CreateVideoProcessorOutputView(dst, vpEnum_.get(), &ovd, ov.put());
    if (FAILED(vh)) { if (errors_++ < 5) qlog("encoder: output view %s", hr(vh).c_str()); return false; }
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = iv.get();
    vh = vctx_->VideoProcessorBlt(vp_.get(), ov.get(), 0, 1, &stream);
    if (FAILED(vh)) { if (errors_++ < 5) qlog("encoder: BGRA->NV12 %s", hr(vh).c_str()); return false; }

    Com<IMFMediaBuffer> buf;
    vh = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), dst, 0, FALSE, buf.put());
    if (FAILED(vh)) { if (errors_++ < 5) qlog("encoder: surface buffer %s", hr(vh).c_str()); return false; }
    Com<IMFSample> sample;
    MFCreateSample(sample.put());
    sample->AddBuffer(buf.get());
    sample->SetSampleTime(LONGLONG(captureUs) * 10);  // 100 ns units; comes back on the output
    sample->SetSampleDuration(10000000 / fps_);
    if (forceKey_.exchange(false) && codecApi_) setCodecValue(codecApi_.get(), CODECAPI_AVEncVideoForceKeyFrame, 1, "force keyframe");
    {
        std::lock_guard<std::mutex> tl(timesMutex_);
        inputTimes_.push_back({captureUs, nowUs()});
        if (inputTimes_.size() > 16) inputTimes_.erase(inputTimes_.begin());
    }
    HRESULT h = mft_->ProcessInput(inStream_, sample.get(), 0);
    if (FAILED(h)) {
        if (errors_++ < 5) qlog("encoder: ProcessInput %s", hr(h).c_str());
        return false;
    }
    if (inputs_++ == 0) qlog("encoder: first frame submitted");
    needInput_--;
    return true;
}

void MfEncoder::eventLoop() {
    while (running_) {
        Com<IMFMediaEvent> ev;
        if (FAILED(events_->GetEvent(0, ev.put()))) break;
        MediaEventType type;
        ev->GetType(&type);
        if (type == METransformNeedInput) {
            if (inEvents_++ == 0) qlog("encoder: first NeedInput event");
            needInput_++;
        } else if (type == METransformHaveOutput) {
            if (outEvents_++ == 0) qlog("encoder: first HaveOutput event");
            drainOutput();
        } else if (type == METransformDrainComplete) {
            break;
        } else {
            HRESULT st = S_OK;
            ev->GetStatus(&st);
            qlog("encoder: event %lu status %s", (unsigned long)type, hr(st).c_str());
            if (FAILED(st)) errors_++;
        }
    }
}

void MfEncoder::drainOutput() {
    MFT_OUTPUT_STREAM_INFO si{};
    mft_->GetOutputStreamInfo(outStream_, &si);
    MFT_OUTPUT_DATA_BUFFER ob{};
    ob.dwStreamID = outStream_;
    Com<IMFSample> own;
    if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
        MFCreateSample(own.put());
        Com<IMFMediaBuffer> b;
        MFCreateMemoryBuffer(std::max<DWORD>(si.cbSize, DWORD(width_ * height_)), b.put());
        own->AddBuffer(b.get());
        ob.pSample = own.get();
    }
    DWORD status = 0;
    HRESULT h = mft_->ProcessOutput(0, 1, &ob, &status);
    if (ob.pEvents) ob.pEvents->Release();
    if (h == MF_E_TRANSFORM_STREAM_CHANGE) {
        // Renegotiate the output type the encoder proposes.
        Com<IMFMediaType> t;
        if (SUCCEEDED(mft_->GetOutputAvailableType(outStream_, 0, t.put()))) mft_->SetOutputType(outStream_, t.get(), 0);
        return;
    }
    Com<IMFSample> sample(ob.pSample != own.get() ? ob.pSample : nullptr);  // takes ownership if MFT allocated it
    if (sample.get() == nullptr && own) { sample = own; }
    if (FAILED(h) || !sample) {
        if (FAILED(h) && errors_++ < 5) qlog("encoder: ProcessOutput %s", hr(h).c_str());
        return;
    }
    if (outputs_++ == 0) qlog("encoder: first encoded frame");

    Com<IMFMediaBuffer> buf;
    if (FAILED(sample->ConvertToContiguousBuffer(buf.put()))) return;
    BYTE* p = nullptr;
    DWORD len = 0;
    if (FAILED(buf->Lock(&p, nullptr, &len))) return;
    EncodedFrame f;
    f.data.assign(p, p + len);
    buf->Unlock();
    LONGLONG t = 0;
    sample->GetSampleTime(&t);
    f.captureUs = uint64_t(t / 10);
    UINT32 clean = 0;
    f.keyframe = SUCCEEDED(sample->GetUINT32(MFSampleExtension_CleanPoint, &clean)) && clean;
    {
        std::lock_guard<std::mutex> tl(timesMutex_);
        for (auto& [c, s] : inputTimes_) if (c == f.captureUs) { f.encodeUs = nowUs() - s; break; }
    }
    if (f.keyframe) f.paramSets = extractParamSets(f.data, hevc_);
    out_(std::move(f));
}

void MfEncoder::shutdown() {
    if (!running_.exchange(false)) return;
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    }
    // Shutting the MFT down makes the blocking GetEvent() in eventLoop return, so the join can't hang.
    if (auto sh = mft_.as<IMFShutdown>()) sh->Shutdown();
    if (thread_.joinable()) thread_.join();
    mft_.reset();
}
