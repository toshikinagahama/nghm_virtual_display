import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

struct EncodedFrame {
    let captureUs: UInt64
    let encodeUs: UInt64
    let isKeyframe: Bool
    let parameterSets: Data?  // Annex-B VPS/SPS/PPS, present on keyframes
    let data: Data            // Annex-B NAL units
}

/// Hardware HEVC/H.264 encoder tuned for low latency screen content.
final class VideoEncoder {
    private var session: VTCompressionSession?
    private let codec: CMVideoCodecType
    private var forceKey = true
    private let lock = NSLock()
    let onOutput: (EncodedFrame) -> Void
    private(set) var lowLatency = false

    init(width: Int, height: Int, fps: Int, bitrateMbps: Double, hevc: Bool, onOutput: @escaping (EncodedFrame) -> Void) throws {
        codec = hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264
        self.onOutput = onOutput

        // Low-latency rate control removes encoder-side frame buffering. Fall back if unsupported.
        var s: VTCompressionSession?
        let llSpec: [CFString: Any] = [
            kVTVideoEncoderSpecification_EnableLowLatencyRateControl: true,
            kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder: true,
        ]
        var status = VTCompressionSessionCreate(allocator: nil, width: Int32(width), height: Int32(height), codecType: codec,
                                                encoderSpecification: llSpec as CFDictionary, imageBufferAttributes: nil,
                                                compressedDataAllocator: nil, outputCallback: nil, refcon: nil, compressionSessionOut: &s)
        if status == noErr {
            lowLatency = true
        } else {
            let hwSpec: [CFString: Any] = [kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder: true]
            status = VTCompressionSessionCreate(allocator: nil, width: Int32(width), height: Int32(height), codecType: codec,
                                                encoderSpecification: hwSpec as CFDictionary, imageBufferAttributes: nil,
                                                compressedDataAllocator: nil, outputCallback: nil, refcon: nil, compressionSessionOut: &s)
        }
        guard status == noErr, let session = s else { throw QVDError("VTCompressionSessionCreate failed: \(status)") }
        self.session = session

        let bps = Int(bitrateMbps * 1_000_000)
        let props: [CFString: Any] = [
            kVTCompressionPropertyKey_RealTime: true,
            kVTCompressionPropertyKey_AllowFrameReordering: false,
            kVTCompressionPropertyKey_ExpectedFrameRate: fps,
            kVTCompressionPropertyKey_AverageBitRate: bps,
            // Cap bursts at 1.5x the average per second so keyframes don't stall the link.
            kVTCompressionPropertyKey_DataRateLimits: [Int(Double(bps) * 1.5 / 8), 1] as CFArray,
            kVTCompressionPropertyKey_MaxKeyFrameInterval: fps * 10,
            kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration: 10,
            kVTCompressionPropertyKey_ProfileLevel: hevc ? kVTProfileLevel_HEVC_Main_AutoLevel : kVTProfileLevel_H264_High_AutoLevel,
            kVTCompressionPropertyKey_ColorPrimaries: kCVImageBufferColorPrimaries_ITU_R_709_2,
            kVTCompressionPropertyKey_TransferFunction: kCVImageBufferTransferFunction_ITU_R_709_2,
            kVTCompressionPropertyKey_YCbCrMatrix: kCVImageBufferYCbCrMatrix_ITU_R_709_2,
        ]
        for (k, v) in props {
            let st = VTSessionSetProperty(session, key: k, value: v as CFTypeRef)
            if st != noErr { log("encoder property \(k) not supported (\(st))") }
        }
        VTCompressionSessionPrepareToEncodeFrames(session)
    }

    deinit { invalidate() }

    func invalidate() {
        lock.lock(); defer { lock.unlock() }
        if let session {
            VTCompressionSessionCompleteFrames(session, untilPresentationTimeStamp: .invalid)
            VTCompressionSessionInvalidate(session)
        }
        session = nil
    }

    func requestKeyframe() {
        lock.lock(); forceKey = true; lock.unlock()
    }

    func encode(_ pb: CVPixelBuffer, captureUs: UInt64) {
        lock.lock()
        guard let session else { lock.unlock(); return }
        let key = forceKey
        forceKey = false
        lock.unlock()

        let pts = CMTime(value: CMTimeValue(captureUs), timescale: 1_000_000)
        let frameProps: CFDictionary? = key ? [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary : nil
        let start = Clock.nowUs()
        VTCompressionSessionEncodeFrame(session, imageBuffer: pb, presentationTimeStamp: pts, duration: .invalid,
                                        frameProperties: frameProps, infoFlagsOut: nil) { [weak self] status, _, sb in
            guard let self, status == noErr, let sb else {
                if status != noErr { log("encode error \(status)") }
                return
            }
            self.handle(sb, captureUs: captureUs, encodeUs: Clock.nowUs() - start)
        }
    }

    private func handle(_ sb: CMSampleBuffer, captureUs: UInt64, encodeUs: UInt64) {
        guard let block = CMSampleBufferGetDataBuffer(sb) else { return }
        var notSync = false
        if let atts = CMSampleBufferGetSampleAttachmentsArray(sb, createIfNecessary: false) as? [[CFString: Any]],
           let first = atts.first {
            notSync = (first[kCMSampleAttachmentKey_NotSync] as? Bool) ?? false
        }
        let isKey = !notSync

        var paramSets: Data?
        if isKey, let fmt = CMSampleBufferGetFormatDescription(sb) {
            paramSets = Self.annexBParameterSets(fmt, hevc: codec == kCMVideoCodecType_HEVC)
        }

        // Convert AVCC/HVCC (4-byte length prefixes) to Annex-B start codes.
        var length = 0
        var ptr: UnsafeMutablePointer<CChar>?
        guard CMBlockBufferGetDataPointer(block, atOffset: 0, lengthAtOffsetOut: nil, totalLengthOut: &length, dataPointerOut: &ptr) == noErr,
              let ptr else { return }
        var out = Data(capacity: length + 64)
        var offset = 0
        let startCode: [UInt8] = [0, 0, 0, 1]
        ptr.withMemoryRebound(to: UInt8.self, capacity: length) { p in
            while offset + 4 <= length {
                let nalLen = Int(UInt32(p[offset]) << 24 | UInt32(p[offset + 1]) << 16 | UInt32(p[offset + 2]) << 8 | UInt32(p[offset + 3]))
                offset += 4
                guard nalLen > 0, offset + nalLen <= length else { break }
                out.append(contentsOf: startCode)
                out.append(p + offset, count: nalLen)
                offset += nalLen
            }
        }
        onOutput(EncodedFrame(captureUs: captureUs, encodeUs: encodeUs, isKeyframe: isKey, parameterSets: paramSets, data: out))
    }

    private static func annexBParameterSets(_ fmt: CMFormatDescription, hevc: Bool) -> Data? {
        var out = Data()
        var count = 0
        var index = 0
        repeat {
            var p: UnsafePointer<UInt8>?
            var size = 0
            let st: OSStatus = hevc
                ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt, parameterSetIndex: index, parameterSetPointerOut: &p,
                                                                      parameterSetSizeOut: &size, parameterSetCountOut: &count, nalUnitHeaderLengthOut: nil)
                : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, parameterSetIndex: index, parameterSetPointerOut: &p,
                                                                      parameterSetSizeOut: &size, parameterSetCountOut: &count, nalUnitHeaderLengthOut: nil)
            guard st == noErr, let p else { return out.isEmpty ? nil : out }
            out.append(contentsOf: [0, 0, 0, 1])
            out.append(p, count: size)
            index += 1
        } while index < count
        return out
    }
}
