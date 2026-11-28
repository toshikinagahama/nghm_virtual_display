// TCP server for the Quest (127.0.0.1 only; `adb reverse` forwards the headset's connection) and a
// minimal HTTP/SSE server for the dashboard.
#pragma once
#include <winsock2.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "qvd_protocol.h"

class QvdServer {
public:
    using MessageFn = std::function<void(qvd::MsgType, uint8_t channel, const std::vector<uint8_t>&)>;
    std::function<void()> onConnect, onDisconnect;
    MessageFn onMessage;

    bool start(uint16_t port);
    bool connected() const { return client_.load() != INVALID_SOCKET; }
    /// Queues a message; false when no client. Large backlogs are visible through pendingBytes().
    bool send(qvd::MsgType type, uint8_t channel, const void* data, size_t len);
    bool sendText(qvd::MsgType type, const std::string& s) { return send(type, 0, s.data(), s.size()); }
    size_t pendingBytes() const { return pending_.load(); }
    static constexpr size_t kMaxPendingBytes = 6 * 1024 * 1024;

private:
    void acceptLoop();
    void recvLoop(SOCKET s);
    void sendLoop();
    void dropClient(SOCKET s);

    SOCKET listen_ = INVALID_SOCKET;
    std::atomic<SOCKET> client_{INVALID_SOCKET};
    std::thread acceptThread_, sendThread_;
    std::mutex qMutex_;
    std::condition_variable qCv_;
    std::deque<std::vector<uint8_t>> queue_;
    std::atomic<size_t> pending_{0};
};

class HttpServer {
public:
    struct Request { std::string method, path, body; };
    struct Response { int status = 200; std::string contentType = "text/plain"; std::string body; };
    std::function<Response(const Request&)> handler;

    bool start(uint16_t port);
    void broadcast(const std::string& json);  // one Server-Sent Event to every /events client

private:
    void acceptLoop();
    void serve(SOCKET c);
    SOCKET listen_ = INVALID_SOCKET;
    std::thread thread_;
    std::mutex sseMutex_;
    std::vector<SOCKET> sse_;
};

SOCKET listenLoopback(uint16_t port);
