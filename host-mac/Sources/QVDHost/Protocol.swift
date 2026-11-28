import Foundation

/// Mirrors protocol/qvd_protocol.h. Keep both in sync.
enum QVD {
    static let magic: UInt16 = 0x5651
    static let version = 1
    static let defaultPort: UInt16 = 47800
    static let dashboardPort: UInt16 = 47801
    static let maxDisplays = 4
    static let headerSize = 8
    static let frameFlagKeyframe: UInt32 = 1 << 0

    enum MsgType: UInt8 {
        case hello = 0x01
        case config = 0x02
        case stats = 0x03
        case ping = 0x04
        case pong = 0x05
        case keyframeReq = 0x06
        case log = 0x07
        case recenter = 0x08
        case control = 0x09
        case videoCodec = 0x10
        case videoFrame = 0x11
        case frameAck = 0x12
        case audio = 0x13
        case cursor = 0x14
        case cursorShape = 0x15
        case sensor = 0x20
    }

    enum SensorKind: UInt16 {
        case headPose = 1, headVelocity, headAccel, controllerLPose, controllerRPose, eyeGaze, handLJoints, handRJoints

        var name: String {
            switch self {
            case .headPose: return "headPose"
            case .headVelocity: return "headVelocity"
            case .headAccel: return "headAccel"
            case .controllerLPose: return "controllerLPose"
            case .controllerRPose: return "controllerRPose"
            case .eyeGaze: return "eyeGaze"
            case .handLJoints: return "handLJoints"
            case .handRJoints: return "handRJoints"
            }
        }
    }

    static func header(_ type: MsgType, channel: UInt8, length: Int) -> Data {
        var d = Data(capacity: headerSize)
        d.appendLE(magic)
        d.append(type.rawValue)
        d.append(channel)
        d.appendLE(UInt32(length))
        return d
    }
}

extension Data {
    mutating func appendLE<T: FixedWidthInteger>(_ v: T) {
        var le = v.littleEndian
        Swift.withUnsafeBytes(of: &le) { append(contentsOf: $0) }
    }

    func readLE<T: FixedWidthInteger>(_: T.Type, at offset: Int) -> T {
        var v: T = 0
        _ = Swift.withUnsafeMutableBytes(of: &v) { dst in
            copyBytes(to: dst, from: (startIndex + offset)..<(startIndex + offset + MemoryLayout<T>.size))
        }
        return T(littleEndian: v)
    }

    func readFloat(at offset: Int) -> Float {
        Float(bitPattern: readLE(UInt32.self, at: offset))
    }
}

/// Monotonic host clock in microseconds.
enum Clock {
    private static let timebase: mach_timebase_info_data_t = {
        var tb = mach_timebase_info_data_t()
        mach_timebase_info(&tb)
        return tb
    }()

    static func nowUs() -> UInt64 {
        mach_absolute_time() * UInt64(timebase.numer) / UInt64(timebase.denom) / 1000
    }
}
