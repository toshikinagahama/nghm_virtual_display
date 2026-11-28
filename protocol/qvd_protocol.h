// QVD protocol v1 — shared by the Quest client and the Windows host.
// The Mac host mirrors these constants in host-mac/Sources/QVDHost/Protocol.swift.
// See PROTOCOL.md for the full specification.
#pragma once
#include <cstdint>
#include <cstring>

namespace qvd {

constexpr uint16_t kMagic = 0x5651;  // "QV"
constexpr uint16_t kVersion = 1;
constexpr uint16_t kDefaultPort = 47800;
constexpr uint16_t kDashboardPort = 47801;
constexpr int kMaxDisplays = 4;

enum class MsgType : uint8_t {
    Hello = 0x01,
    Config = 0x02,
    Stats = 0x03,
    Ping = 0x04,
    Pong = 0x05,
    KeyframeReq = 0x06,
    Log = 0x07,
    Recenter = 0x08,
    Control = 0x09,
    VideoCodec = 0x10,
    VideoFrame = 0x11,
    FrameAck = 0x12,
    Audio = 0x13,
    Cursor = 0x14,       // binary CursorState, channel = display; drawn by the Quest over the video
    CursorShape = 0x15,  // binary CursorShapeHeader + premultiplied RGBA (R,G,B,A bytes), channel = display
    Sensor = 0x20,
};

#pragma pack(push, 1)
struct Header {
    uint16_t magic;
    uint8_t type;
    uint8_t channel;
    uint32_t length;
};
static_assert(sizeof(Header) == 8, "header must be 8 bytes");

struct VideoFrameHeader {
    uint64_t captureTimeUs;
    uint32_t flags;  // bit0 = keyframe
};
static_assert(sizeof(VideoFrameHeader) == 12, "video frame header must be 12 bytes");

struct FrameAck {
    uint64_t captureTimeUs;  // echoed from VideoFrameHeader
    uint32_t decodeUs;
};
static_assert(sizeof(FrameAck) == 12, "frame ack must be 12 bytes");

// The host captures without the pointer and sends it separately, so it skips encode/decode latency.
struct CursorState {
    int32_t x, y;      // hotspot position in the display's stream pixels
    uint8_t visible;   // 0 = pointer is not on this display
};
static_assert(sizeof(CursorState) == 9, "cursor state must be 9 bytes");

struct CursorShapeHeader {
    uint16_t w, h;        // bitmap size in stream pixels (at most 256)
    uint16_t hotX, hotY;  // hotspot within the bitmap
};
static_assert(sizeof(CursorShapeHeader) == 8, "cursor shape header must be 8 bytes");

struct SensorSampleHeader {
    uint16_t kind;
    uint16_t n;
    uint64_t timestampNs;
    // followed by float values[n]
};
static_assert(sizeof(SensorSampleHeader) == 12, "sensor sample header must be 12 bytes");
#pragma pack(pop)

constexpr uint32_t kFrameFlagKeyframe = 1u << 0;

enum class SensorKind : uint16_t {
    HeadPose = 1,
    HeadVelocity = 2,
    HeadAccel = 3,
    ControllerLPose = 4,
    ControllerRPose = 5,
    EyeGaze = 6,
    HandLJoints = 7,
    HandRJoints = 8,
};

inline Header MakeHeader(MsgType type, uint8_t channel, uint32_t length) {
    return Header{kMagic, static_cast<uint8_t>(type), channel, length};
}

}  // namespace qvd
