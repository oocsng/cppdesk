#include "network_internal.hpp"
#include "../capture/screen_blank_manager.hpp"
#include "../capture/avatar_image.hpp"

#if defined(_WIN32)
#include <mstcpip.h>
#else
#include <cerrno>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/sockios.h>
#endif
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace cppdesk {

using namespace net_detail;

// ---------------- Frame IO ----------------

void NetworkEngine::setTcpNoDelay(socket_t s) {
    if (s == INVALID_SOCKET_VAL) return;
    int flag = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&flag), sizeof(flag));

    // Scale TCP socket send and receive buffers to 2 MB (2,097,152 bytes)
    // to prevent TCP window throttling on high-bitrate video and data transfer
    int bufSize = 2 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    socket_set_nosigpipe(s);
}

#if defined(_WIN32)
// Bytes of this connection sent for the first time; 0 before Windows 10 1703, which cannot tell
static uint64_t queuedBytes(SOCKET s) {
    TCP_INFO_v0 info{};
    DWORD version = 0, got = 0;
    if (WSAIoctl(s, SIO_TCP_INFO, &version, sizeof(version), &info, sizeof(info), &got, nullptr, nullptr) != 0) return 0;
    return info.BytesOut - info.BytesRetrans;
}

// Waits until WSASend takes data without blocking, since one that times out leaves the socket unusable. A shutdown from
// another thread wakes neither WSAPoll nor WSASend, but an empty send fails after it.
static bool waitForSendRoom(SOCKET s) {
    pollfd_t pfd{};
    pfd.fd = s;
    pfd.events = POLLOUT;
    if (socketPoll(&pfd, 1, 0) != 0) return true;
    DWORD limit = 0;   // 0: none
    int len = sizeof(limit);
    getsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char*>(&limit), &len);
    uint64_t sent = queuedBytes(s);
    uint64_t deadline = nowTickMs() + limit;
    while (socketPoll(&pfd, 1, 100) == 0) {
        if (send(s, "", 0, 0) != 0) return false;
        if (!limit || nowTickMs() < deadline) continue;
        const uint64_t now = queuedBytes(s);
        if (now < sent + 1024) return false;   // probing a peer that takes nothing counts too, a byte at a time
        sent = now;
        deadline = nowTickMs() + limit;
    }
    return true;
}
#else
// Sent bytes the system still holds because the other side has not taken them yet
static int queuedBytes(socket_t s) {
    int n = 0;
#if defined(__APPLE__)
    socklen_t len = sizeof(n);
    if (getsockopt(s, SOL_SOCKET, SO_NWRITE, &n, &len) != 0) return 0;
#elif defined(__linux__)
    if (ioctl(s, SIOCOUTQ, &n) != 0) return 0;
#endif
    return n;
}
#endif

bool NetworkEngine::sendScatterGather(
    socket_t s,
    const void* hdrBuf,
    size_t hdrLen,
    const void* payloadBuf,
    size_t payloadLen)
{
    if (s == INVALID_SOCKET_VAL || (!hdrBuf && hdrLen > 0)) return false;

#if defined(_WIN32)
    WSABUF bufs[2];
    bufs[0].buf = const_cast<char*>(static_cast<const char*>(hdrBuf));
    bufs[0].len = static_cast<ULONG>(hdrLen);

    DWORD numBufs = 1;
    if (payloadBuf && payloadLen > 0) {
        bufs[1].buf = const_cast<char*>(static_cast<const char*>(payloadBuf));
        bufs[1].len = static_cast<ULONG>(payloadLen);
        numBufs = 2;
    }

    size_t totalBytes = hdrLen + ((payloadBuf && payloadLen > 0) ? payloadLen : 0);
    if (totalBytes == 0) return true;
    size_t totalSent = 0;
    DWORD curBufIdx = 0;

    while (totalSent < totalBytes) {
        DWORD bytesSent = 0;
        if (!waitForSendRoom(s)) return false;
        int res = WSASend(s, &bufs[curBufIdx], numBufs - curBufIdx, &bytesSent, 0, nullptr, nullptr);
        if (res == SOCKET_ERROR || bytesSent == 0) {
            return false;
        }

        totalSent += bytesSent;
        if (totalSent >= totalBytes) break;

        DWORD remainingSent = bytesSent;
        while (curBufIdx < numBufs && remainingSent > 0) {
            if (remainingSent >= bufs[curBufIdx].len) {
                remainingSent -= bufs[curBufIdx].len;
                bufs[curBufIdx].len = 0;
                curBufIdx++;
            } else {
                bufs[curBufIdx].buf += remainingSent;
                bufs[curBufIdx].len -= remainingSent;
                remainingSent = 0;
            }
        }
    }
    return true;
#else
    struct iovec bufs[2];
    bufs[0].iov_base = const_cast<void*>(hdrBuf);
    bufs[0].iov_len = hdrLen;

    int numBufs = 1;
    if (payloadBuf && payloadLen > 0) {
        bufs[1].iov_base = const_cast<void*>(payloadBuf);
        bufs[1].iov_len = payloadLen;
        numBufs = 2;
    }

    size_t totalBytes = hdrLen + ((payloadBuf && payloadLen > 0) ? payloadLen : 0);
    if (totalBytes == 0) return true;
    size_t totalSent = 0;
    int curBufIdx = 0;

    while (totalSent < totalBytes) {
        const int queued = queuedBytes(s);
        ssize_t bytesSent = writev(s, &bufs[curBufIdx], numBufs - curBufIdx);
        if (bytesSent <= 0) {
            if (bytesSent < 0 && (errno == EINTR)) continue;
            // Timed out, but the link is only slow: the system takes nothing new until much of its queue is out
            if (bytesSent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && queuedBytes(s) < queued) continue;
            return false;
        }

        totalSent += static_cast<size_t>(bytesSent);
        if (totalSent >= totalBytes) break;

        size_t remainingSent = static_cast<size_t>(bytesSent);
        while (curBufIdx < numBufs && remainingSent > 0) {
            if (remainingSent >= bufs[curBufIdx].iov_len) {
                remainingSent -= bufs[curBufIdx].iov_len;
                bufs[curBufIdx].iov_len = 0;
                curBufIdx++;
            } else {
                bufs[curBufIdx].iov_base = static_cast<char*>(bufs[curBufIdx].iov_base) + remainingSent;
                bufs[curBufIdx].iov_len -= remainingSent;
                remainingSent = 0;
            }
        }
    }
    return true;
#endif
}

bool NetworkEngine::sendFrame(
    uintptr_t sock,
    PacketType type,
    uint8_t flags,
    const void* payload,
    size_t payloadLen,
    std::mutex& sendMutex,
    AesGcmSessionCipher* cipher,
    uint64_t* sendSeq)
{
    SOCKET s = toWinSock(sock);
    if (s == INVALID_SOCKET || payloadLen > MAX_PACKET_PAYLOAD_SIZE) return false;

    std::lock_guard<std::mutex> lock(sendMutex);

    FrameHeader hdr{};
    hdr.magic = PROTOCOL_MAGIC;
    hdr.type = static_cast<uint8_t>(type);
    hdr.flags = flags;

    if (cipher && cipher->isInitialized() && sendSeq) {
        hdr.flags |= FLAG_ENCRYPTED;
        uint64_t seq = (*sendSeq)++;

        // Output layout: [12-byte Nonce][Ciphertext][16-byte Tag]
        hdr.payloadSize = static_cast<uint32_t>(12 + payloadLen + 16);

        thread_local std::vector<uint8_t> tl_encryptedPayload;
        // Authenticate with AAD = hdr
        if (!cipher->encrypt(payload, payloadLen, seq, &hdr, sizeof(hdr), tl_encryptedPayload)) {
            return false;
        }

        if (sendScatterGather(s, &hdr, sizeof(hdr), tl_encryptedPayload.data(), tl_encryptedPayload.size())) return true;
    } else {
        hdr.payloadSize = static_cast<uint32_t>(payloadLen);
        if (sendSeq) (*sendSeq)++;
        if (sendScatterGather(s, &hdr, sizeof(hdr), payload, payloadLen)) return true;
    }
    socket_shutdown(s);   // half a packet may be out, so nothing can follow; whoever waits to send must not wait as long again
    return false;
}

bool NetworkEngine::recvFrame(
    uintptr_t sock,
    FrameHeader& outHeader,
    std::vector<uint8_t>& outPayload,
    AesGcmSessionCipher* cipher,
    uint64_t* recvSeq,
    size_t maxPayload,
    uint64_t deadlineMs)
{
    SOCKET s = toWinSock(sock);
    if (s == INVALID_SOCKET) return false;

    if (!recvAllBytes(s, &outHeader, sizeof(outHeader), deadlineMs)) {
        return false;
    }
    const bool expectEncrypted = (cipher && cipher->isInitialized() && recvSeq);
    const size_t maxWirePayload = expectEncrypted ? (maxPayload + 28) : maxPayload;
    if (outHeader.magic != PROTOCOL_MAGIC || outHeader.payloadSize > maxWirePayload) {
        return false;
    }

    if (expectEncrypted) {
        // Post-authentication frames must carry FLAG_ENCRYPTED
        if ((outHeader.flags & FLAG_ENCRYPTED) == 0 || outHeader.payloadSize < 28) {
            return false;
        }

        thread_local std::vector<uint8_t> tl_encryptedPayload;
        tl_encryptedPayload.resize(outHeader.payloadSize);
        if (!recvAllBytes(s, tl_encryptedPayload.data(), outHeader.payloadSize, deadlineMs)) {
            return false;
        }

        uint64_t pktSeq = 0;
        // Authenticate with AAD = outHeader and decrypt directly into outPayload
        if (!cipher->decrypt(tl_encryptedPayload.data(), tl_encryptedPayload.size(), &outHeader, sizeof(outHeader), outPayload, &pktSeq) ||
            pktSeq < *recvSeq) {   // numbers only go up; a gap is a frame the sender could not send
            return false; // Authentication tag mismatch, replay or reordering
        }
        *recvSeq = pktSeq + 1;
    } else {
        outPayload.resize(outHeader.payloadSize);
        if (outHeader.payloadSize > 0) {
            if (!recvAllBytes(s, outPayload.data(), outHeader.payloadSize, deadlineMs)) {
                return false;
            }
        }
    }
    return true;
}

bool NetworkEngine::sendHostEncryptedPacket(PacketType type, uint8_t flags, const void* payload, size_t payloadLen) {
    if (!hostEncrypted_.load() || activeHostClientSock_.load() == ~uintptr_t(0)) return false;
    std::lock_guard<std::mutex> lock(hostCipherMutex_);
    if (!hostEncrypted_.load() || !hostCipher_.isInitialized()) return false;
    // Until then the caller is a stranger: it gets the login and nothing else
    if (!hostLetIn_.load() && type != PacketType::AUTH_RESULT && type != PacketType::AUTH_WAITING && type != PacketType::AUTH_CONFIRM) return false;
    uintptr_t cs = activeHostClientSock_.load();
    if (cs == ~uintptr_t(0)) return false;
    return sendFrame(cs, type, flags, payload, payloadLen, hostSendMutex_,
                     &hostCipher_, &hostSendSeq_);
}

bool NetworkEngine::sendViewerEncryptedPacket(PacketType type, uint8_t flags, const void* payload, size_t payloadLen) {
    if (!viewerEncrypted_.load() || viewerSock_.load() == ~uintptr_t(0)) return false;
    std::lock_guard<std::mutex> lock(viewerCipherMutex_);
    if (!viewerEncrypted_.load() || !viewerCipher_.isInitialized()) return false;
    // Until then the host reads only the login, and hangs up on a key, a mouse move or anything else
    if (!viewerLetIn_.load() && type != PacketType::AUTH_RESPONSE && type != PacketType::TOTP_VERIFY) return false;
    uintptr_t vs = viewerSock_.load();
    if (vs == ~uintptr_t(0)) return false;
    return sendFrame(vs, type, flags, payload, payloadLen, viewerSendMutex_,
                     &viewerCipher_, &viewerSendSeq_);
}

bool NetworkEngine::sendToSessionTarget(SessionTarget target, PacketType type, uint8_t flags, const void* payload, size_t payloadLen) {
    if (target == SessionTarget::Viewer) {
        return sendViewerEncryptedPacket(type, flags, payload, payloadLen);
    }
    if (target == SessionTarget::Host) {
        return sendHostEncryptedPacket(type, flags, payload, payloadLen);
    }
    if (viewerActive_.load() || viewerSock_.load() != ~uintptr_t(0)) {
        return sendViewerEncryptedPacket(type, flags, payload, payloadLen);
    }
    if (activeHostClientSock_.load() != ~uintptr_t(0)) {
        return sendHostEncryptedPacket(type, flags, payload, payloadLen);
    }
    return false;
}

void NetworkEngine::appendChatMessageLocked(ChatMessageEntry&& entry) {
    constexpr size_t kMaxChatEntries = 100;
    constexpr size_t kMaxTotalChatMediaBytes = 20 * 1024 * 1024;
    chatHistory_.push_back(std::move(entry));
    while (chatHistory_.size() > kMaxChatEntries) {
        chatHistory_.erase(chatHistory_.begin());
    }
    size_t totalMediaBytes = 0;
    for (const auto& m : chatHistory_) {
        totalMediaBytes += m.imageJpegData.size();
    }
    for (auto& m : chatHistory_) {
        if (totalMediaBytes <= kMaxTotalChatMediaBytes) break;
        if (!m.imageJpegData.empty()) {
            totalMediaBytes -= m.imageJpegData.size();
            m.imageJpegData.clear();
            m.imageJpegData.shrink_to_fit();
            m.hasImage = false;
        }
    }
}

// ---------------- Brute-Force IP Protection ----------------

bool NetworkEngine::isIpRateLimited(const std::string& ip) {
    std::lock_guard<std::mutex> lock(authRateMutex_);
    auto it = authRateMap_.find(ip);
    if (it == authRateMap_.end()) return false;
    uint64_t now = nowTickMs();
    if (it->second.lockedUntilMs > now) {
        return true;
    }
    if (it->second.lockedUntilMs != 0 && now >= it->second.lockedUntilMs) {
        authRateMap_.erase(it);
    }
    return false;
}

void NetworkEngine::recordAuthResultForIp(const std::string& ip, bool success) {
    std::lock_guard<std::mutex> lock(authRateMutex_);
    if (success) {
        authRateMap_.erase(ip);
        return;
    }
    uint64_t now = nowTickMs();
    // Bound authRateMap_ growth by evicting expired records when large.
    static constexpr size_t kMaxRateMapEntries = 4096;
    if (authRateMap_.size() >= 1024) {
        for (auto it = authRateMap_.begin(); it != authRateMap_.end(); ) {
            const bool lockExpired = (it->second.lockedUntilMs != 0 && now >= it->second.lockedUntilMs);
            const bool windowExpired = (it->second.lockedUntilMs == 0 && it->second.windowStartMs != 0 && now - it->second.windowStartMs > 60000);
            if (lockExpired || windowExpired) {
                it = authRateMap_.erase(it);
            } else {
                ++it;
            }
        }
        if (authRateMap_.size() >= kMaxRateMapEntries && authRateMap_.find(ip) == authRateMap_.end()) {
            auto oldest = authRateMap_.begin();
            for (auto it = authRateMap_.begin(); it != authRateMap_.end(); ++it) {
                if (it->second.windowStartMs < oldest->second.windowStartMs) {
                    oldest = it;
                }
            }
            if (oldest != authRateMap_.end()) {
                authRateMap_.erase(oldest);
            }
        }
    }
    auto& rec = authRateMap_[ip];
    if (rec.windowStartMs == 0 || (now - rec.windowStartMs > 60000)) {
        rec.windowStartMs = now;
        rec.failedCount = 1;
        rec.lockedUntilMs = 0;
    } else {
        rec.failedCount++;
        if (rec.failedCount >= 5) {
            rec.lockedUntilMs = now + 60000; // 60s lockout after 5 bad password attempts
        }
    }
}

void NetworkEngine::clearRateLimitRecords() {
    std::lock_guard<std::mutex> lock(authRateMutex_);
    authRateMap_.clear();
}

// ---------------- NetworkEngine ----------------

NetworkEngine::NetworkEngine(IdentityManager& identity)
    : identity_(identity)
{
    ensureWinsockInitialized();
    localIp_ = detectPrimaryLocalIpv4();
    autoAcceptIncoming_.store(identity_.settings().autoAcceptIncoming);
    autoAcceptPerms_.store(identity_.settings().defaultPermissions);
    applyReceiveDirectory();
}

void NetworkEngine::applyReceiveDirectory() {
    const std::string dir = identity_.settings().receiveDir;
    fileManager_.setReceiveDirectory(dir.empty() ? FileTransferManager::defaultReceiveDirectory() : dir);
}

NetworkEngine::~NetworkEngine() {
    stop();
}

bool NetworkEngine::start() {
    if (running_.load()) return true;
    viewerOnly_.store(false);

    uint16_t basePort = net_detail::isOsAssignedPortsForTest() ? uint16_t(0) : identity_.listenPort();
    SOCKET hs = INVALID_SOCKET;
    uint16_t boundPort = basePort;

    for (uint16_t offset = 0; offset < 12; ++offset) {
        uint16_t candidate = static_cast<uint16_t>(basePort + offset);
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) continue;
#if !defined(_WIN32)
        int reuse = 1;   // a session just ended holds the port for a minute; on Windows it does not, and this would share the port
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#endif

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(candidate);

        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
            listen(s, SOMAXCONN) == 0) {
            hs = s;
            boundPort = boundPortOf(s, candidate);
            break;
        }
        closesocket(s);
    }

    if (hs == INVALID_SOCKET) {
        return false;
    }

    identity_.setListenPort(boundPort);
    hostListenSock_.store(fromWinSock(hs));

    SOCKET us = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (us != INVALID_SOCKET) {
        int broadcast = 1;
        int reuse = 1;
        setsockopt(us, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&broadcast), sizeof(broadcast));
        setsockopt(us, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        int slotOffset = std::clamp(static_cast<int>(boundPort) - static_cast<int>(DEFAULT_HOST_PORT), 0, 5);
        uint16_t udpPort = static_cast<uint16_t>(DEFAULT_DISCOVERY_PORT - slotOffset);

        sockaddr_in uaddr{};
        uaddr.sin_family = AF_INET;
        uaddr.sin_addr.s_addr = INADDR_ANY;
        uaddr.sin_port = htons(udpPort);
        if (bind(us, reinterpret_cast<sockaddr*>(&uaddr), sizeof(uaddr)) != 0) {
            uaddr.sin_port = 0;
            bind(us, reinterpret_cast<sockaddr*>(&uaddr), sizeof(uaddr));
        }
        udpSock_.store(fromWinSock(us));
    }

    if (identity_.instanceId() == 1 && identity_.settings().localRelay) {
        startLocalRelayServer(DEFAULT_RELAY_PORT);
    }

    running_.store(true);
    discoveryThread_ = std::thread(&NetworkEngine::discoveryLoop, this);
    relayRegThread_ = std::thread(&NetworkEngine::relayRegistrationLoop, this);
    hostAcceptThread_ = std::thread(&NetworkEngine::hostAcceptLoop, this);

    return true;
}

bool NetworkEngine::startViewerOnly() {
    if (running_.load()) return viewerOnly_.load();
    viewerOnly_.store(true);
    clipboardSyncEnabled_.store(false);
    running_.store(true);
    return true;
}

void NetworkEngine::stop() {
    const bool wasRunning = running_.exchange(false);

    if (wasRunning) {
        disconnectViewer();
        disconnectHostClient();

        relayReconnectRequested_.store(true);
        socket_shutdown(toWinSock(relayControlSock_.load()));
        socket_shutdown(toWinSock(hostListenSock_.load()));
        stopLocalRelayServer();

        try { if (discoveryThread_.joinable()) discoveryThread_.join(); } catch (...) {}
        try { if (relayRegThread_.joinable()) relayRegThread_.join(); } catch (...) {}
        try { if (hostAcceptThread_.joinable()) hostAcceptThread_.join(); } catch (...) {}
        {
            std::lock_guard<std::mutex> lk(hostSessionThreadMutex_);
            try { if (hostSessionThread_.joinable()) hostSessionThread_.join(); } catch (...) {}
        }

        // Close host listen socket only after hostAcceptThread_ has joined.
        {
            uintptr_t hs = hostListenSock_.exchange(~uintptr_t(0));
            closeWinSock(hs);
        }
        {
            uintptr_t rs = relayControlSock_.exchange(~uintptr_t(0));
            closeWinSock(rs);
        }

        // A viewer-only engine never hosted; the curtain and screen blanking are process-wide and belong to the host engine.
        if (!viewerOnly_.load()) {
            stopHostAudioCapture();
            stopHostTerminal();
            stopHostTunnelProxy();
            ScreenBlankManager::instance().setEmergencyWakeCallback(nullptr);
            ScreenBlankManager::instance().disengageBlanking();
            ScreenBlankManager::wakeDisplays();
        }
    }

    // Always join viewer and diagnostics threads even if start() was never called or already stopped.
    disconnectViewer();
    {
        std::lock_guard<std::mutex> lk(viewerThreadMutex_);
        try { if (viewerThread_.joinable()) viewerThread_.join(); } catch (...) {}
    }
    // Close UDP socket only after both discoveryThread_ and viewerThread_ have joined.
    {
        uintptr_t us = udpSock_.exchange(~uintptr_t(0));
        closeWinSock(us);
    }
    shutdownViewerAudioPlayback();
    stopViewerTunnelMultiplexer();
    {
        // Join outside the lock: the diagnostics thread takes it to publish its result.
        std::thread diagThread;
        {
            std::lock_guard<std::mutex> lk(netDiagMutex_);
            diagThread = std::move(netDiagThread_);
        }
        try { if (diagThread.joinable()) diagThread.join(); } catch (...) {}
    }
    fileSyncMgr_.reset();   // ends a running scan
    {
        std::lock_guard<std::mutex> lk(syncScanMutex_);
        if (syncScanThread_.joinable()) syncScanThread_.join();
    }
    commandPaletteMgr_.shutdown();
}

std::vector<DiscoveredPeer> NetworkEngine::discoveredPeers() const {
    std::lock_guard<std::mutex> lock(peersMutex_);
    uint64_t now = nowTickMs();
    std::vector<DiscoveredPeer> active;
    for (const auto& p : peers_) {
        if (now - p.lastSeenTickMs <= 12000) {
            active.push_back(p);
        }
    }
    return active;
}

void NetworkEngine::injectDiscoveredPeerForTest(const DiscoveredPeer& p) {
    std::lock_guard<std::mutex> lock(peersMutex_);
    std::erase_if(peers_, [&](const DiscoveredPeer& e) { return e.deskId == p.deskId; });
    peers_.push_back(p);
    peers_.back().lastSeenTickMs = nowTickMs();
}

void NetworkEngine::sendDiscoveryQuery(uint64_t targetDeskId) {
    SOCKET us = toWinSock(udpSock_.load());
    if (us == INVALID_SOCKET) return;

    DiscoveryBeaconPacket pkt{};
    pkt.magic = PROTOCOL_MAGIC;
    pkt.packetKind = (targetDeskId == 0) ? 1 : 2;
    pkt.deskId = identity_.deskId();
    pkt.queryId = targetDeskId;
    pkt.tcpPort = identity_.listenPort();
    std::strncpy(pkt.hostname, identity_.wireName(sizeof(pkt.hostname) - 1).c_str(), sizeof(pkt.hostname) - 1);

    for (int slot = 0; slot < 6; ++slot) {
        uint16_t port = static_cast<uint16_t>(DEFAULT_DISCOVERY_PORT - slot);

        sockaddr_in loopAddr{};
        loopAddr.sin_family = AF_INET;
        loopAddr.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &loopAddr.sin_addr);
        sendto(us, reinterpret_cast<const char*>(&pkt), sizeof(pkt), 0,
               reinterpret_cast<sockaddr*>(&loopAddr), sizeof(loopAddr));

        sockaddr_in bcastAddr{};
        bcastAddr.sin_family = AF_INET;
        bcastAddr.sin_port = htons(port);
        bcastAddr.sin_addr.s_addr = INADDR_BROADCAST;
        sendto(us, reinterpret_cast<const char*>(&pkt), sizeof(pkt), 0,
               reinterpret_cast<sockaddr*>(&bcastAddr), sizeof(bcastAddr));
    }
}

void NetworkEngine::discoveryLoop() {
    uint64_t lastBroadcast = 0;

    while (running_.load()) {
        SOCKET us = toWinSock(udpSock_.load());
        if (us == INVALID_SOCKET) break;

        uint64_t now = nowTickMs();
        if (now - lastBroadcast >= 1500) {
            sendDiscoveryQuery(0);
            lastBroadcast = now;
        }

        pollfd_t pfd{};
        pfd.fd = us;
        pfd.events = POLLIN;
        int sel = socketPoll(&pfd, 1, 150);
        if (sel > 0 && (pfd.revents & POLLIN)) {
            sockaddr_in fromAddr{};
            socklen_t fromLen = sizeof(fromAddr);
            DiscoveryBeaconPacket pkt{};
            int n = recvfrom(us, reinterpret_cast<char*>(&pkt), sizeof(pkt), 0,
                             reinterpret_cast<sockaddr*>(&fromAddr), &fromLen);
            if (n == sizeof(DiscoveryBeaconPacket) && pkt.magic == PROTOCOL_MAGIC) {
                if (pkt.deskId != identity_.deskId() && pkt.deskId >= 100000000ULL) {
                    char ipStr[INET_ADDRSTRLEN] = {};
                    inet_ntop(AF_INET, &fromAddr.sin_addr, ipStr, sizeof(ipStr));
                    std::string senderIp = ipStr;

                    pkt.hostname[sizeof(pkt.hostname) - 1] = '\0';

                    {
                        constexpr size_t kMaxDiscoveredPeers = 256;
                        const uint64_t seenAt = nowTickMs();
                        std::lock_guard<std::mutex> lock(peersMutex_);
                        peers_.erase(
                            std::remove_if(peers_.begin(), peers_.end(), [&](const DiscoveredPeer& p) {
                                return seenAt - p.lastSeenTickMs > 12000;
                            }),
                            peers_.end()
                        );
                        bool updated = false;
                        for (auto& p : peers_) {
                            if (p.deskId == pkt.deskId) {
                                p.hostname = pkt.hostname;
                                p.ip = senderIp;
                                p.port = pkt.tcpPort;
                                p.lastSeenTickMs = seenAt;
                                p.viaRelay = false;
                                updated = true;
                                break;
                            }
                        }
                        if (!updated && peers_.size() < kMaxDiscoveredPeers) {
                            DiscoveredPeer np;
                            np.deskId = pkt.deskId;
                            np.hostname = pkt.hostname;
                            np.ip = senderIp;
                            np.port = pkt.tcpPort;
                            np.lastSeenTickMs = seenAt;
                            np.viaRelay = false;
                            peers_.push_back(np);
                        }
                    }

                    if (pkt.packetKind == 2 && (pkt.queryId == 0 || pkt.queryId == identity_.deskId())) {
                        DiscoveryBeaconPacket reply{};
                        reply.magic = PROTOCOL_MAGIC;
                        reply.packetKind = 1;
                        reply.deskId = identity_.deskId();
                        reply.queryId = 0;
                        reply.tcpPort = identity_.listenPort();
                        std::strncpy(reply.hostname, identity_.wireName(sizeof(reply.hostname) - 1).c_str(), sizeof(reply.hostname) - 1);
                        sendto(us, reinterpret_cast<const char*>(&reply), sizeof(reply), 0,
                               reinterpret_cast<sockaddr*>(&fromAddr), sizeof(fromAddr));
                    }
                }
            }
        }
    }
}

void NetworkEngine::relayRegistrationLoop() {
    std::vector<std::future<void>> refusals;   // beside this loop, which must keep pinging the relay and serving requests
    // Another program's connection can hold the relay's port while the app starts, so it is tried again
    auto retryLocalRelay = [this] {
        std::lock_guard<std::mutex> lock(localRelayMutex_);
        if (localRelay_.isRunning() || !running_.load() || identity_.instanceId() != 1 || !identity_.settings().localRelay) return;
        localRelay_.setAuthKey(identity_.settings().relayAuthKey);
        localRelay_.start(DEFAULT_RELAY_PORT);
    };
    while (running_.load()) {
        retryLocalRelay();
        std::string relayAddr = identity_.relayServerAddress();
        std::string rHost;
        uint16_t rPort = DEFAULT_RELAY_PORT;
        if (!parseHostPort(relayAddr, rHost, rPort, DEFAULT_RELAY_PORT)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            continue;
        }

        SOCKET rs = connectTcpWithTimeout(rHost, rPort, 1200);
        if (rs == INVALID_SOCKET) {
            for (int i = 0; i < 15 && running_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            continue;
        }

        uintptr_t localRelaySock = fromWinSock(rs);
        relayReconnectRequested_.store(false);
        relayControlSock_.store(localRelaySock);

        ByteWriter w;
        w.writeU64(identity_.deskId());
        w.writeString(identity_.wireName());
        w.writeString(localIp_);
        w.writeU16(identity_.listenPort());
        w.writeU8(relayowner::OWNER_CAP);

        const std::string relayAuthKey = identity_.settings().relayAuthKey;

        auto sendRelayFrame = [&](uintptr_t targetSock, PacketType type, const std::vector<uint8_t>& body, std::mutex& mu) {
            if (relayAuthKey.empty()) {
                return sendFrame(targetSock, type, 0, body.data(), body.size(), mu);
            }
            std::vector<uint8_t> tagged = body;
            relayowner::Key tag = relayowner::computeAuthTag(relayAuthKey, static_cast<uint8_t>(type), body.data(), body.size());
            tagged.insert(tagged.end(), tag.begin(), tag.end());
            return sendFrame(targetSock, type, relayowner::FLAG_RELAY_AUTH, tagged.data(), tagged.size(), mu);
        };

        std::mutex regMutex;
        if (!sendRelayFrame(localRelaySock, PacketType::RELAY_REGISTER, w.buffer(), regMutex)) {
            uintptr_t expected = localRelaySock;
            relayControlSock_.compare_exchange_strong(expected, ~uintptr_t(0));
            closeWinSock(localRelaySock);
            continue;
        }

        bool awaitingRegisterAck = true;
        bool challengeAnswered = false;
        while (running_.load() && !relayReconnectRequested_.load()) {
            retryLocalRelay();   // a session with another relay stays in this loop
            SOCKET s = toWinSock(localRelaySock);
            if (s == INVALID_SOCKET) break;

            pollfd_t pfd{};
            pfd.fd = s;
            pfd.events = POLLIN;
            int sel = socketPoll(&pfd, 1, 2000);
            if (!running_.load() || relayReconnectRequested_.load()) break;
            if (sel == 0) {
                if (!sendFrame(localRelaySock, PacketType::PING, 0, nullptr, 0, regMutex)) {
                    break;
                }
                continue;
            }
            if (sel < 0) break;

            FrameHeader hdr{};
            std::vector<uint8_t> pay;
            if (!recvFrame(localRelaySock, hdr, pay)) {
                break;
            }

            PacketType pt = static_cast<PacketType>(hdr.type);
            if (pt == PacketType::RELAY_REGISTER_CHALLENGE) {
                if (!awaitingRegisterAck || challengeAnswered || pay.size() != 1 + relayowner::NONCE_LEN) break;
                challengeAnswered = true;
                relayowner::Nonce nonce{};
                std::copy(pay.begin() + 1, pay.end(), nonce.begin());
                // Enrolling or proving, the answer is the same: our public key and a signature over the challenge.
                relayowner::Proof reply{};
                if (!relayowner::makeProof(identity_.pairingKey(), identity_.deskId(), nonce, reply)) break;
                if (!sendFrame(localRelaySock, PacketType::RELAY_REGISTER_PROOF, 0, reply.data(), reply.size(), regMutex)) break;
                continue;
            }
            if (pt == PacketType::RELAY_REGISTER_ACK) {
                if (!awaitingRegisterAck || pay.empty() || pay[0] != 1) break;
                awaitingRegisterAck = false;
                continue;
            }
            if (pt == PacketType::RELAY_INCOMING_REQ) {
                if (awaitingRegisterAck) continue;
                try {
                    ByteReader r(pay);
                    uint64_t bridgeToken = r.readU64();

                    SOCKET bs = connectTcpWithTimeout(rHost, rPort, 1500);
                    if (bs != INVALID_SOCKET) {
                        ByteWriter bw;
                        bw.writeU64(bridgeToken);
                        std::mutex bm;
                        uintptr_t bSock = fromWinSock(bs);
                        if (!sendRelayFrame(bSock, PacketType::RELAY_BRIDGE_ACCEPT, bw.buffer(), bm)) {
                            closeWinSock(bSock);
                        } else if (!tryStartHostSession(bSock, "Relay-Bridge")) {
                            std::erase_if(refusals, [](auto& f) {
                                return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                            });
                            if (running_.load() && refusals.size() < 16) {
                                refusals.push_back(std::async(std::launch::async, refuseBusy, bSock));
                            } else {
                                closeWinSock(bSock);
                            }
                        }
                    }
                } catch (...) {}
            }
        }

        {
            uintptr_t expected = localRelaySock;
            relayControlSock_.compare_exchange_strong(expected, ~uintptr_t(0));
            closeWinSock(localRelaySock);
        }
        if (relayReconnectRequested_.exchange(false)) {
            continue;
        }
        for (int i = 0; i < 10 && running_.load() && !relayReconnectRequested_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }
}

bool NetworkEngine::startLocalRelayServer(uint16_t port) {
    std::lock_guard<std::mutex> lock(localRelayMutex_);
    localRelay_.setAuthKey(identity_.settings().relayAuthKey);
    return localRelay_.start(port);
}

void NetworkEngine::stopLocalRelayServer() {
    std::lock_guard<std::mutex> lock(localRelayMutex_);
    localRelay_.stop();
}

// ---------------- Viewer Action Senders ----------------

void NetworkEngine::sendMouseMove(float normX, float normY) {
    float coords[2] = { normX, normY };
    sendViewerEncryptedPacket(PacketType::INPUT_MOUSE_MOVE, 0, coords, sizeof(coords));
}

void NetworkEngine::sendMouseButton(MouseButtonId button, bool isDown, float normX, float normY) {
#pragma pack(push, 1)
    struct MouseButtonPayload {
        uint8_t button;
        uint8_t isDown;
        float normX;
        float normY;
    } p{ static_cast<uint8_t>(button), static_cast<uint8_t>(isDown ? 1 : 0), normX, normY };
#pragma pack(pop)
    sendViewerEncryptedPacket(PacketType::INPUT_MOUSE_BUTTON, 0, &p, sizeof(p));
}

void NetworkEngine::sendMouseWheel(int32_t verticalDelta, int32_t horizontalDelta) {
    int32_t deltas[2] = { verticalDelta, horizontalDelta };
    sendViewerEncryptedPacket(PacketType::INPUT_MOUSE_WHEEL, 0, deltas, sizeof(deltas));
}

void NetworkEngine::sendKeyEvent(uint16_t vkCode, uint16_t scanCode, bool isDown, bool isExtended) {
#pragma pack(push, 1)
    struct KeyEventPayload {
        uint16_t vk;
        uint16_t sc;
        uint8_t isDown;
        uint8_t isExt;
    } p{ vkCode, scanCode, static_cast<uint8_t>(isDown ? 1 : 0), static_cast<uint8_t>(isExtended ? 1 : 0) };
#pragma pack(pop)
    sendViewerEncryptedPacket(PacketType::INPUT_KEY_EVENT, 0, &p, sizeof(p));
}

void NetworkEngine::sendReleaseAllModifiers() {
    sendViewerEncryptedPacket(PacketType::INPUT_RELEASE_ALL, 0, nullptr, 0);
}

void NetworkEngine::sendSystemAction(SystemActionType action) {
    ByteWriter w;
    w.writeU8(static_cast<uint8_t>(action));
    sendViewerEncryptedPacket(PacketType::SYSTEM_ACTION, 0, w.buffer().data(), w.buffer().size());
}

bool NetworkEngine::requestRemoteReboot(bool safeMode, uint32_t countdownSeconds) {
    if (!viewerActive_.load()) return false;
    RemoteRebootRequestPayload req{};
    req.rebootMode = safeMode ? 1 : 0;
    req.countdownSeconds = countdownSeconds;
    std::vector<uint8_t> buf;
    serializeRemoteRebootRequest(req, buf);
    rebootRequested_.store(true);
    return sendViewerEncryptedPacket(PacketType::REMOTE_REBOOT_REQUEST, 0, buf.data(), buf.size());
}

std::string NetworkEngine::rebootResumeToken() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(rebootTokenMutex_));
    return rebootResumeToken_;
}

void NetworkEngine::cancelAutoReconnection() {
    autoReconnectingWithToken_.store(false);
    rebootPending_.store(false);
    rebootRequested_.store(false);
    std::lock_guard<std::mutex> lock(rebootTokenMutex_);
    rebootResumeToken_.clear();
}

void NetworkEngine::requestVideoSettings(QualityPreset preset, int monitorIndex, bool forceKeyframe, uint8_t targetFps, int adaptiveFps) {
    uint8_t sendFps = 30;
    uint8_t sendAdap = 1;
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        viewerStats_.qualityPreset = preset;
        if (targetFps > 0) {
            viewerStats_.targetFps = clampTargetFps(targetFps);
        }
        if (adaptiveFps >= 0) {
            viewerStats_.adaptiveFps = (adaptiveFps != 0);
        }
        viewerStats_.effectiveFpsCap = computeAdaptiveFpsCap(
            viewerStats_.targetFps,
            viewerStats_.adaptiveFps,
            viewerStats_.rttMs,
            0.0f
        );
        viewerStats_.networkThrottled = (viewerStats_.effectiveFpsCap < viewerStats_.targetFps);
        viewerStats_.connectionProfile = inferConnectionProfile(
            viewerStats_.qualityPreset,
            viewerStats_.targetFps,
            viewerStats_.adaptiveFps
        );
        sendFps = viewerStats_.targetFps;
        sendAdap = viewerStats_.adaptiveFps ? 1 : 0;
    }
    ByteWriter w;
    w.writeU8(static_cast<uint8_t>(preset));
    w.writeI32(monitorIndex);
    w.writeU8(forceKeyframe ? 1 : 0);
    w.writeU8(sendFps);
    w.writeU8(sendAdap);
    sendViewerEncryptedPacket(PacketType::VIDEO_CONTROL_REQ, 0, w.buffer().data(), w.buffer().size());
}

void NetworkEngine::setSessionFpsConfig(uint8_t targetFps, bool adaptiveFps) {
    QualityPreset curPreset = QualityPreset::Balanced;
    int curMon = 0;
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        curPreset = viewerStats_.qualityPreset;
        curMon = viewerStats_.activeMonitorIndex;
    }
    requestVideoSettings(curPreset, curMon, false, clampTargetFps(targetFps), adaptiveFps ? 1 : 0);
}

void NetworkEngine::selectRemoteMonitor(int monitorIndex) {
    if (viewerSock_.load() == ~uintptr_t(0)) return;
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        viewerStats_.activeMonitorIndex = monitorIndex;
    }
    ByteWriter w;
    w.writeI32(monitorIndex);
    sendViewerEncryptedPacket(PacketType::MONITOR_SELECT, 0, w.buffer().data(), w.buffer().size());
}

bool NetworkEngine::requestCreateVirtualDisplay(uint32_t width, uint32_t height, uint32_t refreshRate, bool preferIddCx) {
    if (viewerSock_.load() == ~uintptr_t(0)) return false;
    VirtualDisplayCmdPayload cmd{};
    cmd.cmd = static_cast<uint8_t>(VirtualDisplayCmdType::Create);
    cmd.displayId = 0;
    cmd.width = (width > 0) ? width : 1920;
    cmd.height = (height > 0) ? height : 1080;
    cmd.refreshRate = (refreshRate > 0) ? refreshRate : 60;
    cmd.flags = preferIddCx ? 0x01 : 0x02;

    std::vector<uint8_t> buf;
    serializeVirtualDisplayCmd(cmd, buf);
    return sendViewerEncryptedPacket(PacketType::VIRTUAL_DISPLAY_CMD, 0, buf.data(), buf.size());
}

bool NetworkEngine::requestDestroyVirtualDisplay(uint32_t displayId) {
    if (viewerSock_.load() == ~uintptr_t(0)) return false;
    VirtualDisplayCmdPayload cmd{};
    cmd.cmd = static_cast<uint8_t>(VirtualDisplayCmdType::Destroy);
    cmd.displayId = displayId;
    cmd.width = 0;
    cmd.height = 0;
    cmd.refreshRate = 0;
    cmd.flags = 0;

    std::vector<uint8_t> buf;
    serializeVirtualDisplayCmd(cmd, buf);
    return sendViewerEncryptedPacket(PacketType::VIRTUAL_DISPLAY_CMD, 0, buf.data(), buf.size());
}

bool NetworkEngine::requestSetVirtualDisplayMode(uint32_t displayId, uint32_t width, uint32_t height, uint32_t refreshRate) {
    if (viewerSock_.load() == ~uintptr_t(0)) return false;
    VirtualDisplayCmdPayload cmd{};
    cmd.cmd = static_cast<uint8_t>(VirtualDisplayCmdType::SetMode);
    cmd.displayId = displayId;
    cmd.width = (width > 0) ? width : 1920;
    cmd.height = (height > 0) ? height : 1080;
    cmd.refreshRate = (refreshRate > 0) ? refreshRate : 60;
    cmd.flags = 0;

    std::vector<uint8_t> buf;
    serializeVirtualDisplayCmd(cmd, buf);
    return sendViewerEncryptedPacket(PacketType::VIRTUAL_DISPLAY_CMD, 0, buf.data(), buf.size());
}

void NetworkEngine::updateQualitySettings(QualityPreset preset, uint8_t targetFps, bool adaptiveFps) {
    if (viewerSock_.load() == ~uintptr_t(0)) return;
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        viewerStats_.qualityPreset = preset;
        viewerStats_.targetFps = clampTargetFps(targetFps);
        viewerStats_.adaptiveFps = adaptiveFps;
        viewerStats_.effectiveFpsCap = computeAdaptiveFpsCap(
            viewerStats_.targetFps,
            viewerStats_.adaptiveFps,
            viewerStats_.rttMs,
            0.0f
        );
        viewerStats_.networkThrottled = (viewerStats_.effectiveFpsCap < viewerStats_.targetFps);
        viewerStats_.connectionProfile = inferConnectionProfile(
            viewerStats_.qualityPreset,
            viewerStats_.targetFps,
            viewerStats_.adaptiveFps
        );
    }
    ByteWriter w;
    w.writeU8(static_cast<uint8_t>(preset));
    w.writeU8(targetFps);
    w.writeU8(adaptiveFps ? 1 : 0);
    sendViewerEncryptedPacket(PacketType::QUALITY_UPDATE, 0, w.buffer().data(), w.buffer().size());
}

void NetworkEngine::applyConnectionProfile(ConnectionProfile profile) {
    QualityPreset qp = QualityPreset::Balanced;
    uint8_t fps = 30;
    bool adaptive = true;
    getProfileSettings(profile, qp, fps, adaptive);

    int activeMon = 0;
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        viewerStats_.connectionProfile = profile;
        viewerStats_.qualityPreset = qp;
        viewerStats_.targetFps = fps;
        viewerStats_.adaptiveFps = adaptive;
        viewerStats_.effectiveFpsCap = computeAdaptiveFpsCap(
            viewerStats_.targetFps,
            viewerStats_.adaptiveFps,
            viewerStats_.rttMs,
            0.0f
        );
        viewerStats_.networkThrottled = (viewerStats_.effectiveFpsCap < viewerStats_.targetFps);
        activeMon = viewerStats_.activeMonitorIndex;
    }

    if (viewerSock_.load() != ~uintptr_t(0)) {
        requestVideoSettings(qp, activeMon, true, fps, adaptive ? 1 : 0);
    }
}

uint32_t NetworkEngine::sendFile(const std::string& filePath, FileOfferTarget targetHint, float dropNx, float dropNy, SessionTarget target) {
    return sendFilePath(std::filesystem::path(filePath), targetHint, dropNx, dropNy, target);
}

uint32_t NetworkEngine::sendFilePath(const std::filesystem::path& filePath, FileOfferTarget targetHint, float dropNx, float dropNy, SessionTarget target) {
    SessionTarget resolved = target;
    if (resolved == SessionTarget::Auto) {
        if (viewerSock_.load() != ~uintptr_t(0)) resolved = SessionTarget::Viewer;
        else if (activeHostClientSock_.load() != ~uintptr_t(0)) resolved = SessionTarget::Host;
        else return 0;
    }
    if (resolved == SessionTarget::Viewer && viewerSock_.load() != ~uintptr_t(0)) {
        return fileManager_.startOutgoingFile(filePath, [this](PacketType pt, const std::vector<uint8_t>& buf) {
            return sendViewerEncryptedPacket(pt, 0, buf.data(), buf.size());
        }, targetHint, dropNx, dropNy, resolved);
    } else if (resolved == SessionTarget::Host && activeHostClientSock_.load() != ~uintptr_t(0)) {
        return fileManager_.startOutgoingFile(filePath, [this](PacketType pt, const std::vector<uint8_t>& buf) {
            return sendHostEncryptedPacket(pt, 0, buf.data(), buf.size());
        }, targetHint, dropNx, dropNy, resolved);
    }
    return 0;
}

int NetworkEngine::sendDropPath(const std::string& path, FileOfferTarget targetHint, float dropNx, float dropNy, SessionTarget target) {
    SessionTarget resolved = target;
    if (resolved == SessionTarget::Auto) {
        if (viewerSock_.load() != ~uintptr_t(0)) resolved = SessionTarget::Viewer;
        else if (activeHostClientSock_.load() != ~uintptr_t(0)) resolved = SessionTarget::Host;
        else return 0;
    }
    if (resolved == SessionTarget::Viewer && viewerSock_.load() != ~uintptr_t(0)) {
        return fileManager_.startOutgoingPath(path, [this](PacketType pt, const std::vector<uint8_t>& buf) {
            return sendViewerEncryptedPacket(pt, 0, buf.data(), buf.size());
        }, targetHint, dropNx, dropNy, resolved);
    } else if (resolved == SessionTarget::Host && activeHostClientSock_.load() != ~uintptr_t(0)) {
        return fileManager_.startOutgoingPath(path, [this](PacketType pt, const std::vector<uint8_t>& buf) {
            return sendHostEncryptedPacket(pt, 0, buf.data(), buf.size());
        }, targetHint, dropNx, dropNy, resolved);
    }
    return 0;
}

bool NetworkEngine::cancelFileTransfer(uint32_t transferId, SessionTarget target) {
    return fileManager_.cancelTransfer(transferId, [this, target](PacketType pt, const std::vector<uint8_t>& buf) {
        return sendToSessionTarget(target, pt, 0, buf.data(), buf.size());
    }, target);
}

bool NetworkEngine::offerClipboardFilesNow() {
    if (!clipboardSyncEnabled_.load()) return false;   // requests for the files would be refused
    if (viewerSock_.load() != ~uintptr_t(0)) {
        if (!(viewerStats().grantedPermissions & PERM_CLIPBOARD)) return false;
        return clipFileMgr_.pollLocalClipboardFiles([this](PacketType t, const std::vector<uint8_t>& p) {
            return sendViewerEncryptedPacket(t, 0, p.data(), p.size());
        }, SessionTarget::Viewer, true);
    }
    if (activeHostClientSock_.load() == ~uintptr_t(0) || !(hostLivePermissions_.load() & PERM_CLIPBOARD)) return false;
    return clipFileMgr_.pollLocalClipboardFiles([this](PacketType t, const std::vector<uint8_t>& p) {
        return sendHostEncryptedPacket(t, 0, p.data(), p.size());
    }, SessionTarget::Host, true);
}

bool NetworkEngine::pushLocalClipboardNow(std::string txt, std::optional<bool> isPassword) {
    if (txt.empty()) return true;
    if (ClipboardManager::isKey(txt)) {
        clipboardManager_.noteTextNotSent(TextNotSent::Key);
        return false;
    }
    if (txt.size() > MAX_CLIPBOARD_TEXT) {
        clipboardManager_.noteTextNotSent(TextNotSent::TooLong);
        return false;
    }

    const bool viewing = viewerSock_.load() != ~uintptr_t(0);
    const bool viewed = activeHostClientSock_.load() != ~uintptr_t(0);
    const bool toHost = viewing && peerCanTakeText(txt, hostTakesLongText_);
    const bool toViewer = viewed && peerCanTakeText(txt, viewerTakesLongText_);
    if (toHost || toViewer) {
        clipboardManager_.noteSentByHand(txt, isPassword ? *isPassword : ClipboardManager::holdsPassword());
        // All of it here and now: a paste may follow this call, and the text has to arrive first
        ClipboardTextSender out{ std::move(txt), ++clipboardTextId_ };
        while (out.pending()) {
            const std::vector<uint8_t> packet = out.next();
            if (toHost) sendViewerEncryptedPacket(PacketType::CLIPBOARD_TEXT, 0, packet.data(), packet.size());
            if (toViewer) sendHostEncryptedPacket(PacketType::CLIPBOARD_TEXT, 0, packet.data(), packet.size());
        }
    }
    return toHost == viewing && toViewer == viewed;
}

std::optional<std::vector<uint8_t>> NetworkEngine::nextClipboardPacket(ClipboardTextSender& waiting, uint8_t permissions) {
    if (!clipboardSyncEnabled_.load() || ClipboardManager::syncPaused() || !(permissions & PERM_CLIPBOARD) ||
        waiting.copy != clipboardManager_.copies()) waiting = {};
    if (!waiting.pending()) return std::nullopt;
    return waiting.next();
}

bool NetworkEngine::peerCanTakeText(const std::string& text, const std::atomic<bool>& peerTakesLongText) {
    if (text.size() <= MAX_SHORT_CLIPBOARD_TEXT || peerTakesLongText.load()) return true;
    clipboardManager_.noteTextNotSent(TextNotSent::PeerOutdated);
    return false;
}

bool NetworkEngine::requestRemoteScan(const std::string& remotePath, SessionTarget target) {
    fileSyncMgr_.setRemoteRoot(remotePath);
    SyncScanReqPayload req;
    req.scanId = fileSyncMgr_.previewId();
    req.rootPath = remotePath;
    req.flags = 0x01 | SYNC_SCAN_FLAG_CHECKED; // Recursive
    std::vector<uint8_t> buf;
    serializeSyncScanReq(req, buf);
    return sendToSessionTarget(target, PacketType::SYNC_SCAN_REQ, 0, buf.data(), buf.size());
}

bool NetworkEngine::requestRemoteBlockHashes(const std::string& relativePath, SessionTarget target) {
    SyncHashReqPayload req;
    req.syncId = 1;
    req.fileId = 1;
    req.relativePath = relativePath;
    std::vector<uint8_t> buf;
    serializeSyncHashReq(req, buf);
    return sendToSessionTarget(target, PacketType::SYNC_HASH_REQ, 0, buf.data(), buf.size());
}

bool NetworkEngine::previewFolderSync(const std::string& localPath, const std::string& remotePath, SyncMode mode, bool purge) {
    const uint32_t id = fileSyncMgr_.beginPreview(localPath, remotePath, mode, purge);
    if (id == 0) return false;   // a sync is running
    const ViewerSessionStats stats = viewerStats();
    if (stats.state != ViewerConnectionState::Connected) {
        fileSyncMgr_.failSync("Connect to a desk first.");
        return false;
    }
    if ((stats.grantedPermissions & PERM_FILE_TRANSFER) == 0) {
        fileSyncMgr_.failSync("The other desk does not allow file transfers.");
        return false;
    }
    if (!requestRemoteScan(remotePath)) {
        fileSyncMgr_.failSync("The connection ended.");
        return false;
    }
    std::lock_guard<std::mutex> lk(syncScanMutex_);
    if (syncScanThread_.joinable()) syncScanThread_.join();   // quick: beginPreview stopped the older scan
    syncScanThread_ = std::thread([this, id]() { fileSyncMgr_.runLocalScan(id); });
    return true;
}

bool NetworkEngine::startFolderSync(const std::string& localPath, const std::string& remotePath, SyncMode mode, bool purge) {
    if (!fileSyncMgr_.planMatches(localPath, remotePath, mode, purge)) {
        fileSyncMgr_.invalidatePlan();
        return false;
    }
    return fileSyncMgr_.startSync();
}

void NetworkEngine::cancelFolderSync(SessionTarget target) {
    const SyncState state = fileSyncMgr_.syncState();
    if (state != SyncState::Scanning && state != SyncState::Syncing) return;
    fileSyncMgr_.cancelSync();
    sendSyncAbort(target);
}

void NetworkEngine::sendSyncAbort(SessionTarget target) {
    SyncActionReqPayload req;
    req.actionId = static_cast<uint32_t>(GetTickCount64());
    req.actionType = static_cast<uint8_t>(SyncActionType::AbortSync);
    std::vector<uint8_t> buf;
    serializeSyncActionReq(req, buf);
    sendToSessionTarget(target, PacketType::SYNC_ACTION_REQ, 0, buf.data(), buf.size());
}

bool NetworkEngine::sendChatMessage(const std::string& text) {
    if (text.empty() || text.size() > 2048) return false;

    ByteWriter w;
    w.writeString(identity_.wireName());
    w.writeString(text);

    bool sent = false;
    if (viewerSock_.load() != ~uintptr_t(0)) {
        if (sendViewerEncryptedPacket(PacketType::CHAT_MESSAGE, 0, w.buffer().data(), w.buffer().size())) {
            sent = true;
        }
    }
    if (activeHostClientSock_.load() != ~uintptr_t(0)) {
        if (sendHostEncryptedPacket(PacketType::CHAT_MESSAGE, 0, w.buffer().data(), w.buffer().size())) {
            sent = true;
        }
    }

    if (sent) {
        std::lock_guard<std::mutex> lock(chatMutex_);
        appendChatMessageLocked({ "You (" + (identity_.displayName().empty() ? identity_.hostname() : identity_.displayName()) + ")", text, true, nowTickMs() });
    }
    return sent;
}

void writeWirePicture(ByteWriter& w, const std::vector<uint8_t>& jpeg) {
    w.writeU16(static_cast<uint16_t>(jpeg.size()));
    if (!jpeg.empty()) w.writeBytes(jpeg.data(), jpeg.size());
}

std::optional<std::vector<uint8_t>> readWirePicture(ByteReader& r) {
    if (!r.hasRemaining(2)) return std::nullopt;
    const uint16_t len = r.readU16();
    if (len == 0) return std::vector<uint8_t>{};
    if (len > avatar::kMaxWireBytes || !r.hasRemaining(len)) return std::nullopt;
    auto jpeg = r.readBytesVector(len);
    if (!avatar::validateWireJpeg(jpeg)) return std::nullopt;
    return jpeg;
}

static std::vector<uint8_t> readPictureFile(const std::filesystem::path& path, size_t cap) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > cap) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    std::ifstream f(path, std::ios::binary);
    if (!f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return {};
    return bytes;
}

std::vector<uint8_t> NetworkEngine::ownPicture() const {
    return readPictureFile(identity_.ownPicturePath(), 0xFFFF);   // the u16 wire length; the receiver enforces the real cap
}

std::vector<uint8_t> NetworkEngine::peerPicture(uint64_t deskId) const {
    {
        std::lock_guard<std::mutex> lk(peerPictureMutex_);
        auto it = peerPictures_.find(deskId);
        if (it != peerPictures_.end()) return it->second;
    }
    auto bytes = readPictureFile(identity_.peerPicturePath(deskId), avatar::kMaxWireBytes);
    return avatar::validateWireJpeg(bytes) ? bytes : std::vector<uint8_t>{};
}

void NetworkEngine::storePeerPicture(uint64_t deskId, const std::vector<uint8_t>& jpeg) {
    const auto path = identity_.peerPicturePath(deskId);
    {
        std::lock_guard<std::mutex> lk(peerPictureMutex_);
        std::error_code ec;
        if (jpeg.empty()) {
            peerPictures_.erase(deskId);
            std::filesystem::remove(path, ec);
        } else {
            peerPictures_[deskId] = jpeg;
            std::filesystem::create_directories(path.parent_path(), ec);
            std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
        }
    }
    peerPictureGeneration_.fetch_add(1);
}

void NetworkEngine::injectPeerPictureForTest(uint64_t deskId, const std::vector<uint8_t>& jpeg) {
    {
        std::lock_guard<std::mutex> lk(peerPictureMutex_);
        if (jpeg.empty()) peerPictures_.erase(deskId); else peerPictures_[deskId] = jpeg;
    }
    peerPictureGeneration_.fetch_add(1);
}

void NetworkEngine::sendProfilePicture() {
    ByteWriter w;
    writeWirePicture(w, ownPicture());
    bool hostAccepted = false, viewerConnected = false;
    {
        std::lock_guard<std::mutex> lock(hostStatusMutex_);
        hostAccepted = hostStatus_.active;
    }
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        viewerConnected = viewerStats_.state == ViewerConnectionState::Connected;
    }
    // Never before accept: a host mid-handshake would also drop the session on an unexpected packet.
    if (hostAccepted) sendHostEncryptedPacket(PacketType::PROFILE_PICTURE, 0, w.buffer().data(), w.buffer().size());
    if (viewerConnected) sendViewerEncryptedPacket(PacketType::PROFILE_PICTURE, 0, w.buffer().data(), w.buffer().size());
    peerPictureGeneration_.fetch_add(1);
}

bool NetworkEngine::sendChatImage(const std::vector<uint8_t>& jpegData, uint32_t w, uint32_t h, const std::string& caption) {
    if (jpegData.empty() || jpegData.size() > 2 * 1024 * 1024) return false;

    ChatMediaPayload p;
    p.senderName = identity_.wireName();
    p.captionText = caption;
    p.imgWidth = w;
    p.imgHeight = h;
    p.timestampMs = nowTickMs();
    p.jpegData = jpegData;

    std::vector<uint8_t> payload;
    serializeChatMedia(p, payload);

    bool sent = false;
    if (viewerSock_.load() != ~uintptr_t(0)) {
        if (sendViewerEncryptedPacket(PacketType::CHAT_MEDIA_MESSAGE, 0, payload.data(), payload.size())) {
            sent = true;
        }
    }
    if (activeHostClientSock_.load() != ~uintptr_t(0)) {
        if (sendHostEncryptedPacket(PacketType::CHAT_MEDIA_MESSAGE, 0, payload.data(), payload.size())) {
            sent = true;
        }
    }

    if (sent) {
        std::lock_guard<std::mutex> lock(chatMutex_);
        appendChatMessageLocked({ "You (" + (identity_.displayName().empty() ? identity_.hostname() : identity_.displayName()) + ")", caption, true, p.timestampMs, true, jpegData, w, h });
    }
    return sent;
}

std::vector<ChatMessageEntry> NetworkEngine::chatMessages() const {
    std::lock_guard<std::mutex> lock(chatMutex_);
    return chatHistory_;
}

std::string NetworkEngine::remotePeerAppVersion() const {
    std::lock_guard<std::mutex> lk(peerVersionMutex_);
    return remotePeerAppVersion_;
}

bool NetworkEngine::isLocalVersionOutdated() const {
    return localIsOutdated_.load();
}

bool NetworkEngine::isRemoteVersionOutdated() const {
    return remoteIsOutdated_.load();
}

void NetworkEngine::setOnVersionUpgradeNoticeCallback(std::function<void(const VersionUpgradeNoticePayload&)> cb) {
    std::lock_guard<std::mutex> lk(peerVersionMutex_);
    onVersionUpgradeNotice_ = std::move(cb);
}

void NetworkEngine::setOnVersionMismatchCallback(std::function<void(const std::string& hostVer, const std::string& viewerVer)> cb) {
    std::lock_guard<std::mutex> lk(peerVersionMutex_);
    onVersionMismatch_ = std::move(cb);
}

void NetworkEngine::setOnScratchpadUpdateCallback(std::function<void(const ScratchpadUpdatePayload&)> cb) {
    std::lock_guard<std::mutex> lk(scratchpadCbMutex_);
    onScratchpadUpdate_ = std::move(cb);
}

ScratchpadManager& NetworkEngine::scratchpadManager(uint64_t deskId) {
    std::lock_guard<std::mutex> lk(scratchpadsMutex_);
    return scratchpads_[deskId];
}

bool NetworkEngine::sendScratchpadText(uint64_t deskId, const std::string& text) {
    std::lock_guard<std::mutex> lk(scratchpadSendMutex_);
    if (scratchpadManager(deskId).unread()) return false;
    std::vector<uint8_t> buf;
    serializeScratchpadUpdate(scratchpadManager(deskId).updateLocalText(text, static_cast<uint32_t>(identity_.deskId())), buf);
    if (deskId == 0) return false;
    return (viewerNotesDesk_.load() == deskId && sendViewerEncryptedPacket(PacketType::SCRATCHPAD_UPDATE, FLAG_ENCRYPTED, buf.data(), buf.size())) ||
           (hostNotesDesk_.load() == deskId && sendHostEncryptedPacket(PacketType::SCRATCHPAD_UPDATE, FLAG_ENCRYPTED, buf.data(), buf.size()));
}

void NetworkEngine::setNotesDesk(SessionTarget side, uint64_t deskId, const ScratchpadManager::DeskKey& key) {
    std::unique_lock<std::mutex> lk(scratchpadSendMutex_);
    (side == SessionTarget::Viewer ? viewerNotesDesk_ : hostNotesDesk_).store(deskId);
    if (deskId == 0) return;
    // Older versions accept a jump of up to 1000000 and add 1 per edit, so seconds stay ahead of what was typed elsewhere.
    // shortcut: starts over every 10 days; a desk that ran an older version all through that refuses edits until it types itself.
    const uint32_t floor = 100000u + static_cast<uint32_t>(std::time(nullptr) % 899999);
    ScratchpadManager& pad = scratchpadManager(deskId);
    const bool host = side == SessionTarget::Viewer;   // the desk on that connection
    const bool aside = (host || key) && pad.checkKey(key, host);
    pad.startSession(floor);
    std::vector<uint8_t> buf;
    serializeScratchpadUpdate(pad.current(), buf);
    sendToSessionTarget(side, PacketType::SCRATCHPAD_UPDATE, FLAG_ENCRYPTED, buf.data(), buf.size());
    lk.unlock();
    if (aside) notesChanged(pad.current());
}

void NetworkEngine::handleScratchpadPacket(uint64_t deskId, const std::vector<uint8_t>& payload) {
    ScratchpadUpdatePayload pad{};
    if (deskId == 0 || !deserializeScratchpadUpdate(payload.data(), payload.size(), pad)) return;
    if (scratchpadManager(deskId).handleRemoteUpdate(pad)) notesChanged(pad);
}

void NetworkEngine::notesChanged(const ScratchpadUpdatePayload& pad) {
    std::function<void(const ScratchpadUpdatePayload&)> cb;
    {
        std::lock_guard<std::mutex> lk(scratchpadCbMutex_);
        cb = onScratchpadUpdate_;
    }
    if (cb) cb(pad);
}

void NetworkEngine::setOnCommandPaletteOutputCallback(std::function<void(const CommandPaletteOutputPayload&)> cb) {
    std::lock_guard<std::mutex> lk(commandPaletteCbMutex_);
    onCommandPaletteOutput_ = std::move(cb);
}

bool NetworkEngine::sendCommandPaletteExec(const std::string& commandLine, uint32_t execId) {
    if (execId == 0) {
        execId = nextExecId_.fetch_add(1);
    }
    CommandPaletteExecPayload payload;
    payload.commandId = execId;
    payload.commandKey = commandLine;
    payload.customCommand = commandLine;
    std::vector<uint8_t> buf;
    serializeCommandPaletteExec(payload, buf);
    if (viewerActive_.load()) {
        return sendViewerEncryptedPacket(PacketType::COMMAND_PALETTE_EXEC, FLAG_ENCRYPTED, buf.data(), buf.size());
    }
    return false;
}

} // namespace cppdesk

