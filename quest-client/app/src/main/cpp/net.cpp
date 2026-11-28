#include "net.h"

#include <android/log.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "QVD", __VA_ARGS__)

void Connection::start(uint16_t port, MessageFn onMessage, ConnectFn onConnect) {
    port_ = port;
    onMessage_ = std::move(onMessage);
    onConnect_ = std::move(onConnect);
    running_ = true;
    thread_ = std::thread([this] { run(); });
}

void Connection::stop() {
    running_ = false;
    int fd = fd_.exchange(-1);
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR);
        close(fd);
    }
    if (thread_.joinable()) thread_.join();
}

bool Connection::readFull(int fd, void* buf, size_t len) {
    auto* p = static_cast<uint8_t*>(buf);
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
        if (n <= 0) return false;
        p += n;
        len -= size_t(n);
        bytesRx_ += uint64_t(n);
    }
    return true;
}

void Connection::run() {
    std::vector<uint8_t> payload;
    while (running_) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port_);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            close(fd);
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        int rcvbuf = 8 * 1024 * 1024;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
        fd_ = fd;
        LOGI("connected to host on port %u", port_);
        if (onConnect_) onConnect_(true);

        while (running_) {
            qvd::Header h{};
            if (!readFull(fd, &h, sizeof(h))) break;
            if (h.magic != qvd::kMagic || h.length > 32 * 1024 * 1024) {
                LOGI("bad header, reconnecting");
                break;
            }
            payload.resize(h.length);
            if (h.length > 0 && !readFull(fd, payload.data(), h.length)) break;
            auto type = static_cast<qvd::MsgType>(h.type);
            if (type == qvd::MsgType::Ping) {
                send(qvd::MsgType::Pong, h.channel, payload.data(), payload.size());
                continue;
            }
            onMessage_(type, h.channel, payload);
        }

        int cur = fd_.exchange(-1);
        if (cur >= 0) close(cur);
        LOGI("disconnected from host");
        if (onConnect_) onConnect_(false);
        if (running_) std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

void Connection::remoteLog(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_print(ANDROID_LOG_WARN, "QVD", "%s", buf);
    sendText(qvd::MsgType::Log, buf);
}

bool Connection::send(qvd::MsgType type, uint8_t channel, const void* data, size_t len) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    int fd = fd_.load();
    if (fd < 0) return false;
    qvd::Header h = qvd::MakeHeader(type, channel, uint32_t(len));
    auto writeAll = [fd](const void* buf, size_t n) {
        auto* p = static_cast<const uint8_t*>(buf);
        while (n > 0) {
            ssize_t w = ::send(fd, p, n, MSG_NOSIGNAL);
            if (w <= 0) return false;
            p += w;
            n -= size_t(w);
        }
        return true;
    };
    return writeAll(&h, sizeof(h)) && (len == 0 || writeAll(data, len));
}
