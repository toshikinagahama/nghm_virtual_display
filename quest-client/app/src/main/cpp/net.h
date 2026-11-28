// TCP client to the PC host. Connects to 127.0.0.1:port, which `adb reverse` forwards over USB.
#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "qvd_protocol.h"

class Connection {
public:
    using MessageFn = std::function<void(qvd::MsgType, uint8_t channel, std::vector<uint8_t>& payload)>;
    using ConnectFn = std::function<void(bool connected)>;

    ~Connection() { stop(); }

    void start(uint16_t port, MessageFn onMessage, ConnectFn onConnect);
    void stop();
    bool connected() const { return fd_.load() >= 0; }

    /// Thread-safe. Returns false when not connected.
    bool send(qvd::MsgType type, uint8_t channel, const void* data, size_t len);
    bool sendText(qvd::MsgType type, const std::string& s) { return send(type, 0, s.data(), s.size()); }

    uint64_t bytesReceived() const { return bytesRx_.load(); }
    /// Log locally and, when connected, to the PC host's log (that is what we see when debugging remotely).
    void remoteLog(const char* fmt, ...);

private:
    void run();
    bool readFull(int fd, void* buf, size_t len);

    uint16_t port_ = qvd::kDefaultPort;
    MessageFn onMessage_;
    ConnectFn onConnect_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<int> fd_{-1};
    std::mutex sendMutex_;
    std::atomic<uint64_t> bytesRx_{0};
};
