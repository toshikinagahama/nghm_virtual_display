#include "server.h"

#include <ws2tcpip.h>

#include <algorithm>
#include <cstring>

#include "common.h"

SOCKET listenLoopback(uint16_t port) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return s;
    BOOL yes = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&yes), sizeof(yes));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // never reachable from the network
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 4) != 0) {
        qlog("cannot listen on 127.0.0.1:%u (error %d) - is another qvd-host running?", port, WSAGetLastError());
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

static bool recvAll(SOCKET s, void* buf, size_t n) {
    auto* p = static_cast<char*>(buf);
    while (n > 0) {
        int r = recv(s, p, int(std::min<size_t>(n, 1 << 20)), 0);
        if (r <= 0) return false;
        p += r;
        n -= size_t(r);
    }
    return true;
}

static bool sendAll(SOCKET s, const void* buf, size_t n) {
    auto* p = static_cast<const char*>(buf);
    while (n > 0) {
        int r = ::send(s, p, int(std::min<size_t>(n, 1 << 20)), 0);
        if (r <= 0) return false;
        p += r;
        n -= size_t(r);
    }
    return true;
}

// ---------------------------------------------------------------- QvdServer

bool QvdServer::start(uint16_t port) {
    listen_ = listenLoopback(port);
    if (listen_ == INVALID_SOCKET) return false;
    acceptThread_ = std::thread([this] { acceptLoop(); });
    sendThread_ = std::thread([this] { sendLoop(); });
    qlog("waiting for Quest on 127.0.0.1:%u  (run: adb reverse tcp:%u tcp:%u)", port, port, port);
    return true;
}

void QvdServer::acceptLoop() {
    for (;;) {
        SOCKET c = accept(listen_, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        BOOL nd = TRUE;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nd), sizeof(nd));
        int sndbuf = 4 * 1024 * 1024;
        setsockopt(c, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndbuf), sizeof(sndbuf));
        SOCKET old = client_.exchange(c);
        if (old != INVALID_SOCKET) { qlog("replacing existing client"); closesocket(old); }
        {
            std::lock_guard<std::mutex> lock(qMutex_);
            queue_.clear();
            pending_ = 0;
        }
        qlog("Quest connected");
        if (onConnect) onConnect();
        std::thread([this, c] { recvLoop(c); }).detach();
    }
}

void QvdServer::recvLoop(SOCKET s) {
    std::vector<uint8_t> payload;
    for (;;) {
        qvd::Header h{};
        if (!recvAll(s, &h, sizeof(h))) break;
        if (h.magic != qvd::kMagic || h.length > 16u * 1024 * 1024) { qlog("bad header from client"); break; }
        payload.resize(h.length);
        if (h.length && !recvAll(s, payload.data(), h.length)) break;
        auto type = static_cast<qvd::MsgType>(h.type);
        if (type == qvd::MsgType::Ping) { send(qvd::MsgType::Pong, h.channel, payload.data(), payload.size()); continue; }
        if (onMessage) onMessage(type, h.channel, payload);
    }
    dropClient(s);
}

void QvdServer::dropClient(SOCKET s) {
    SOCKET expected = s;
    if (client_.compare_exchange_strong(expected, INVALID_SOCKET)) {
        closesocket(s);
        qlog("Quest disconnected");
        if (onDisconnect) onDisconnect();
    }
}

bool QvdServer::send(qvd::MsgType type, uint8_t channel, const void* data, size_t len) {
    if (!connected()) return false;
    std::vector<uint8_t> m(sizeof(qvd::Header) + len);
    qvd::Header h = qvd::MakeHeader(type, channel, uint32_t(len));
    memcpy(m.data(), &h, sizeof(h));
    if (len) memcpy(m.data() + sizeof(h), data, len);
    {
        std::lock_guard<std::mutex> lock(qMutex_);
        pending_ += m.size();
        queue_.push_back(std::move(m));
    }
    qCv_.notify_one();
    return true;
}

void QvdServer::sendLoop() {
    for (;;) {
        std::vector<uint8_t> m;
        {
            std::unique_lock<std::mutex> lock(qMutex_);
            qCv_.wait(lock, [&] { return !queue_.empty(); });
            m = std::move(queue_.front());
            queue_.pop_front();
        }
        SOCKET c = client_.load();
        if (c != INVALID_SOCKET && !sendAll(c, m.data(), m.size())) dropClient(c);
        pending_ -= std::min(pending_.load(), m.size());
    }
}

// ---------------------------------------------------------------- HttpServer

bool HttpServer::start(uint16_t port) {
    listen_ = listenLoopback(port);
    if (listen_ == INVALID_SOCKET) return false;
    thread_ = std::thread([this] { acceptLoop(); });
    qlog("dashboard: http://127.0.0.1:%u", port);
    return true;
}

void HttpServer::acceptLoop() {
    for (;;) {
        SOCKET c = accept(listen_, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        std::thread([this, c] { serve(c); }).detach();
    }
}

void HttpServer::serve(SOCKET c) {
    std::string buf;
    char tmp[8192];
    size_t headerEnd;
    while ((headerEnd = buf.find("\r\n\r\n")) == std::string::npos) {
        int r = recv(c, tmp, sizeof(tmp), 0);
        if (r <= 0 || buf.size() > 65536) { closesocket(c); return; }
        buf.append(tmp, size_t(r));
    }
    Request req;
    size_t sp1 = buf.find(' '), sp2 = buf.find(' ', sp1 + 1);
    req.method = buf.substr(0, sp1);
    req.path = buf.substr(sp1 + 1, sp2 - sp1 - 1);
    size_t contentLength = 0;
    std::string head = buf.substr(0, headerEnd);
    for (size_t p = 0; (p = head.find("\r\n", p)) != std::string::npos;) {
        p += 2;
        std::string line = head.substr(p, head.find("\r\n", p) - p);
        std::string lower = line;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        if (lower.rfind("content-length:", 0) == 0) contentLength = size_t(atoi(line.c_str() + 15));
    }
    req.body = buf.substr(headerEnd + 4);
    while (req.body.size() < contentLength) {
        int r = recv(c, tmp, sizeof(tmp), 0);
        if (r <= 0) { closesocket(c); return; }
        req.body.append(tmp, size_t(r));
    }

    if (req.method == "GET" && req.path == "/events") {
        const char* h = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: keep-alive\r\n\r\n";
        sendAll(c, h, strlen(h));
        std::lock_guard<std::mutex> lock(sseMutex_);
        sse_.push_back(c);
        return;  // kept open; written by broadcast()
    }
    Response res = handler ? handler(req) : Response{404, "text/plain", "not found"};
    std::string out = "HTTP/1.1 " + std::to_string(res.status) + (res.status == 200 ? " OK" : " Error") +
                      "\r\nContent-Type: " + res.contentType + "\r\nContent-Length: " + std::to_string(res.body.size()) +
                      "\r\nConnection: close\r\n\r\n" + res.body;
    sendAll(c, out.data(), out.size());
    shutdown(c, SD_SEND);
    closesocket(c);
}

void HttpServer::broadcast(const std::string& json) {
    std::string msg = "data: " + json + "\n\n";
    std::lock_guard<std::mutex> lock(sseMutex_);
    for (auto it = sse_.begin(); it != sse_.end();) {
        if (!sendAll(*it, msg.data(), msg.size())) { closesocket(*it); it = sse_.erase(it); }
        else ++it;
    }
}
