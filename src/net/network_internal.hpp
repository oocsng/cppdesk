#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "network_engine.hpp"
#include "../core/win_compat.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <string>
#include <thread>

namespace cppdesk::net_detail {

inline void ensureWinsockInitialized() {
    socket_init_network();
}

inline uint64_t nowTickMs() {
#if defined(_WIN32)
    return static_cast<uint64_t>(GetTickCount64());
#else
    auto now = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
#endif
}

// Keeps what the host knows of the shared monitor true: the pointer goes where it says. True when the size or
// the monitor's number changed, which the viewer must hear about.
inline bool updateSharedMonitor(MonitorDesc& desc, const MonitorDesc& now, int w, int h) {
    const bool tellViewer = desc.width != w || desc.height != h || desc.index != now.index;
    if (tellViewer || desc.x != now.x || desc.y != now.y) {
        desc = now;
        desc.width = w;
        desc.height = h;
    }
    return tellViewer;
}

inline void setTcpNoDelay(socket_t s) {
    NetworkEngine::setTcpNoDelay(s);
}

#if defined(_WIN32)
using pollfd_t = WSAPOLLFD;
inline int socketPoll(pollfd_t* fds, size_t count, int timeoutMs) {
    if (!fds || count == 0) return 0;
    return WSAPoll(fds, static_cast<ULONG>(count), timeoutMs);
}
#else
using pollfd_t = struct pollfd;
inline int socketPoll(pollfd_t* fds, size_t count, int timeoutMs) {
    if (!fds || count == 0) return 0;
    int rc;
    do {
        rc = poll(fds, static_cast<nfds_t>(count), timeoutMs);
    } while (rc < 0 && errno == EINTR);
    return rc;
}
#endif

// Whether a file or clipboard piece can go out without waiting for the link
inline bool pieceCanGoOut(socket_t s) {
    pollfd_t pfd{};
    pfd.fd = s;
    pfd.events = POLLOUT;
    if (socketPoll(&pfd, 1, 0) <= 0 || !(pfd.revents & POLLOUT)) return false;
#if defined(__APPLE__)
    // macOS calls a socket writable at 2 KB of room, and a piece is 64 KB
    int queued = 0, size = 0;
    socklen_t queuedLen = sizeof(queued), sizeLen = sizeof(size);
    if (getsockopt(s, SOL_SOCKET, SO_NWRITE, &queued, &queuedLen) == 0 && getsockopt(s, SOL_SOCKET, SO_SNDBUF, &size, &sizeLen) == 0 &&
        queued > 0 && size - queued < 128 * 1024) return false;
#endif
    return true;
}

inline void setSocketSendTimeoutMs(socket_t s, int timeoutMs) {
#if defined(_WIN32)
    DWORD dwTimeout = static_cast<DWORD>(timeoutMs);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&dwTimeout), sizeof(dwTimeout));
#else
    struct timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

inline void setSocketTimeoutMs(socket_t s, int timeoutMs) {
#if defined(_WIN32)
    DWORD dwTimeout = static_cast<DWORD>(timeoutMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&dwTimeout), sizeof(dwTimeout));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&dwTimeout), sizeof(dwTimeout));
#else
    struct timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

// A peer that lost power or network never says goodbye: the system gives the connection up after about 30 seconds
inline void noticeDeadPeer(socket_t s) {
    const auto set = [s](int level, int name, int value) {
        setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof(value));
    };
    set(SOL_SOCKET, SO_KEEPALIVE, 1);
#if defined(__APPLE__)
    set(IPPROTO_TCP, TCP_KEEPALIVE, 15);
    set(IPPROTO_TCP, TCP_RXT_CONNDROPTIME, 30);
#else
    set(IPPROTO_TCP, TCP_KEEPIDLE, 15);
#endif
    set(IPPROTO_TCP, TCP_KEEPINTVL, 5);
    set(IPPROTO_TCP, TCP_KEEPCNT, 3);
#if defined(_WIN32)
    set(IPPROTO_TCP, TCP_MAXRT, 30);
#elif defined(__linux__)
    set(IPPROTO_TCP, TCP_USER_TIMEOUT, 30000);
#endif
}

// The goodbye waits behind what another thread is sending, minutes on a very slow link: after a second the link is cut.
// Must be gone before the session thread is joined, or it could hit a reused socket number.
class GoodbyeLimit {
public:
    explicit GoodbyeLimit(uintptr_t sock) {
        if (sock == ~uintptr_t(0)) return;
        timer_ = std::thread([s = toSocket(sock), over = over_.get_future()] {
            if (over.wait_for(std::chrono::seconds(1)) == std::future_status::timeout) socket_shutdown(s);
        });
    }
    ~GoodbyeLimit() {
        if (!timer_.joinable()) return;
        over_.set_value();
        timer_.join();
    }
    GoodbyeLimit(const GoodbyeLimit&) = delete;
    GoodbyeLimit& operator=(const GoodbyeLimit&) = delete;

private:
    std::promise<void> over_;
    std::thread timer_;
};

inline bool sendAllBytes(socket_t s, const void* buf, size_t len) {
    const char* p = static_cast<const char*>(buf);
    size_t sentTotal = 0;
    while (sentTotal < len) {
        int chunk = static_cast<int>(std::min<size_t>(len - sentTotal, 65536));
        int n = send(s, p + sentTotal, chunk, 0);
        if (n <= 0) return false;
        sentTotal += static_cast<size_t>(n);
    }
    return true;
}

#if defined(_WIN32)
inline std::wstring utf8ToWide(const std::string& str) {
    if (str.empty()) return L"";
    int req = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), nullptr, 0);
    if (req <= 0) return L"";
    std::wstring out(req, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), &out[0], req);
    return out;
}
#endif

inline bool recvAllBytes(socket_t s, void* buf, size_t len, uint64_t deadlineMs = 0) {
    char* p = static_cast<char*>(buf);
    size_t gotTotal = 0;
    while (gotTotal < len) {
        if (deadlineMs) {
            const uint64_t now = nowTickMs();
            pollfd_t pfd{};
            pfd.fd = s;
            pfd.events = POLLIN;
            if (now >= deadlineMs || socketPoll(&pfd, 1, static_cast<int>(deadlineMs - now)) <= 0) return false;
        }
        int chunk = static_cast<int>(std::min<size_t>(len - gotTotal, 65536));
        int n = recv(s, p + gotTotal, chunk, 0);
        if (n <= 0) return false;
        gotTotal += static_cast<size_t>(n);
    }
    return true;
}

inline socket_t connectTcpWithTimeout(const std::string& host, uint16_t port, int timeoutMs) {
    ensureWinsockInitialized();

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* res = nullptr;
    std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return INVALID_SOCKET_VAL;
    }

    socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET_VAL) {
        freeaddrinfo(res);
        return INVALID_SOCKET_VAL;
    }

    socket_set_nonblocking(s, true);
    socket_set_nosigpipe(s);

    int rc = connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
    freeaddrinfo(res);

    if (rc == SOCKET_ERROR_VAL) {
        int err = socket_errno();
        if (!socket_is_wouldblock(err)) {
            socket_close(s);
            return INVALID_SOCKET_VAL;
        }

        pollfd_t pfd{};
        pfd.fd = s;
        pfd.events = POLLOUT;

        int sel = socketPoll(&pfd, 1, timeoutMs);
        if (sel <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) || !(pfd.revents & POLLOUT)) {
            socket_close(s);
            return INVALID_SOCKET_VAL;
        }

        int soErr = 0;
#if defined(_WIN32)
        int soLen = sizeof(soErr);
#else
        socklen_t soLen = sizeof(soErr);
#endif
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soLen);
        if (soErr != 0) {
            socket_close(s);
            return INVALID_SOCKET_VAL;
        }
    }

    socket_set_nonblocking(s, false);
    setTcpNoDelay(s);
    return s;
}

inline bool parseHostPort(const std::string& input, std::string& outHost, uint16_t& outPort, uint16_t defaultPort) {
    if (input.empty()) return false;
    auto colon = input.rfind(':');
    if (colon != std::string::npos) {
        outHost = input.substr(0, colon);
        std::string portStr = input.substr(colon + 1);
        if (outHost.empty() || portStr.empty()) return false;
        uint32_t portVal = 0;
        for (char c : portStr) {
            if (c < '0' || c > '9') return false;
            portVal = portVal * 10 + static_cast<uint32_t>(c - '0');
            if (portVal > 65535) return false;
        }
        if (portVal == 0) return false;
        outPort = static_cast<uint16_t>(portVal);
        return true;
    }
    outHost = input;
    outPort = defaultPort;
    return !outHost.empty();
}

inline std::string detectPrimaryLocalIpv4() {
    ensureWinsockInitialized();
    socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != INVALID_SOCKET_VAL) {
        sockaddr_in remote{};
        remote.sin_family = AF_INET;
        remote.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &remote.sin_addr);
        if (connect(s, reinterpret_cast<sockaddr*>(&remote), sizeof(remote)) == 0) {
            sockaddr_in local{};
#if defined(_WIN32)
            int len = sizeof(local);
#else
            socklen_t len = sizeof(local);
#endif
            if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) == 0) {
                char ipStr[INET_ADDRSTRLEN] = {};
                if (inet_ntop(AF_INET, &local.sin_addr, ipStr, sizeof(ipStr))) {
                    socket_close(s);
                    return std::string(ipStr);
                }
            }
        }
        socket_close(s);
    }
    return "127.0.0.1";
}

inline std::array<uint8_t, 32> pairPopDigest(
    const std::array<uint8_t, 32>& sessionKey,
    uint64_t viewerDeskId,
    const PairingKey::PublicKey& viewerKey)
{
    ByteWriter w;
    static constexpr char kTag[] = "CppDesk-PairPoP-v1";
    w.writeBytes(kTag, sizeof(kTag) - 1);
    w.writeBytes(sessionKey.data(), sessionKey.size());
    w.writeU64(viewerDeskId);
    w.writeBytes(viewerKey.data(), viewerKey.size());
    return CryptoUtils::sha256(w.buffer().data(), w.buffer().size());
}

inline uint16_t boundPortOf(SOCKET s, uint16_t fallback) {
    sockaddr_in a{};
    socklen_t len = sizeof(a);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0 && a.sin_port != 0) return ntohs(a.sin_port);
    return fallback;
}

// How many 64 KB pieces of a file a session sends per turn. It starts with a few and takes more while the round trip
// stays short, so a fast link is used and on a slow one the picture and the input do not wait behind the file.
struct FilePace {
    static constexpr int kMin = 4, kMax = 64;
    int pieces = kMin;
    void onRoundTrip(uint32_t ms) {
        shortest_ = std::min(shortest_, ms);
        if (ms > shortest_ + 30) slower();
        else pieces = std::min(kMax, slowed_ ? pieces + 1 : pieces * 2);
    }
    void slower() {
        pieces = std::max(kMin, pieces / 2);
        slowed_ = true;
    }

private:
    uint32_t shortest_ = 0xFFFFFFFFu - 30;
    bool slowed_ = false;
};

bool isOsAssignedPortsForTest();

void refuseBusy(uintptr_t clientSock);   // tells a viewer that the host is busy, then closes; takes up to 500 ms

} // namespace cppdesk::net_detail
