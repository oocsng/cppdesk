#include "network_internal.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cppdesk {

using namespace net_detail;

namespace {

void spliceSockets(socket_t a, socket_t b) {
    char buf[32768];
    while (true) {
        int n = recv(a, buf, sizeof(buf), 0);
        if (n <= 0) break;
        if (!sendAllBytes(b, buf, static_cast<size_t>(n))) break;
    }
    socket_shutdown(a);
    socket_shutdown(b);
}

} // namespace

// ---------------- RelayServer ----------------

namespace {
std::atomic<bool> g_osAssignedPorts{false};
std::atomic<uint16_t> g_relayPort{0};

} // namespace

namespace net_detail {
bool isOsAssignedPortsForTest() { return g_osAssignedPorts.load(); }
} // namespace net_detail

void setOsAssignedPortsForTest(bool on) { g_osAssignedPorts.store(on); }
void setRelayPortForTest(uint16_t port) { g_relayPort.store(port); }

RelayServer::RelayServer() = default;

RelayServer::~RelayServer() {
    stop();
}

bool RelayServer::start(uint16_t port) {
    ensureWinsockInitialized();
    if (running_.load()) return true;

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return false;

    int on = 1;
#if defined(_WIN32)
    // SO_REUSEADDR here would let any other program take the port over
    setsockopt(ls, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
#else
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(g_osAssignedPorts.load() ? g_relayPort.load() : port);

    if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(ls, SOMAXCONN) == SOCKET_ERROR) {
        socket_close(ls);
        return false;
    }

    port_ = boundPortOf(ls, port);
    listenSock_.store(fromWinSock(ls));
    running_.store(true);
    acceptThread_ = std::thread(&RelayServer::acceptLoop, this);
    return true;
}

void RelayServer::reapFinishedWorkers() {
    std::vector<std::thread> finished;
    {
        std::lock_guard<std::mutex> lk(workersMutex_);
        for (auto it = workerThreads_.begin(); it != workerThreads_.end(); ) {
            if (it->done && it->done->load()) {
                finished.push_back(std::move(it->thread));
                it = workerThreads_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& t : finished) {
        if (t.joinable()) {
            try { t.join(); } catch (...) {}
        }
    }
}

void RelayServer::stop() {
    if (!running_.exchange(false)) return;
    socket_shutdown(toWinSock(listenSock_.load()));
    try {
        if (acceptThread_.joinable()) {
            acceptThread_.join();
        }
    } catch (...) {}
    {
        uintptr_t ls = listenSock_.exchange(~uintptr_t(0));
        closeWinSock(ls);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Only wake each worker thread: it closes its own socket when it leaves, avoiding double-close races.
        for (auto& h : hosts_) {
            if (h.ctrl) socket_shutdown(toWinSock(h.ctrl->sock));
        }
        hosts_.clear();
        for (auto& b : bridges_) {
            socket_shutdown(toWinSock(b.viewerSock));
            socket_shutdown(toWinSock(b.hostSock));
        }
        for (auto& ab : activeBridges_) {
            socket_shutdown(toWinSock(ab.viewerSock));
            socket_shutdown(toWinSock(ab.hostSock));
        }
    }
    bridgeCv_.notify_all();

    std::vector<std::thread> remaining;
    {
        std::lock_guard<std::mutex> lk(workersMutex_);
        for (auto& w : workerThreads_) {
            remaining.push_back(std::move(w.thread));
        }
        workerThreads_.clear();
    }
    for (auto& t : remaining) {
        if (t.joinable()) {
            try { t.join(); } catch (...) {}
        }
    }
}

size_t RelayServer::registeredPeerCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return hosts_.size();
}

void RelayServer::setAuthKey(const std::string& authKey) {
    std::lock_guard<std::mutex> lock(mutex_);
    authKey_ = authKey;
}

std::string RelayServer::authKey() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return authKey_;
}

void RelayServer::acceptLoop() {
    while (running_.load()) {
        reapFinishedWorkers();
        SOCKET ls = toWinSock(listenSock_.load());
        if (ls == INVALID_SOCKET) break;

        pollfd_t pfd{};
        pfd.fd = ls;
        pfd.events = POLLIN;
        int pr = socketPoll(&pfd, 1, 150);
        if (pr <= 0) continue;
        if (!running_.load()) break;

        sockaddr_in clientAddr{};
        socklen_t addrLen = sizeof(clientAddr);
        SOCKET cs = accept(ls, reinterpret_cast<sockaddr*>(&clientAddr), &addrLen);
        if (cs == INVALID_SOCKET) {
            if (!running_.load()) break;
            continue;
        }
        setTcpNoDelay(cs);

        char ipStr[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &clientAddr.sin_addr, ipStr, sizeof(ipStr));
        std::string peerIp = ipStr;

        if (!connLimiter_->tryAcquire(peerIp)) {
            uintptr_t rejected = fromWinSock(cs);
            closeWinSock(rejected);
            continue;
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        std::lock_guard<std::mutex> lk(workersMutex_);
        if (!running_.load()) {
            connLimiter_->release(peerIp);
            uintptr_t rejected = fromWinSock(cs);
            closeWinSock(rejected);
            break;
        }
        workerThreads_.push_back({
            std::thread([this, limiter = connLimiter_, sock = fromWinSock(cs), peerIp, done]() {
                bool releaseLimiter = true;
                handleClientSocket(sock, peerIp, releaseLimiter);
                if (releaseLimiter) {
                    limiter->release(peerIp);
                }
                done->store(true);
            }),
            done
        });
    }
}

void RelayServer::handleClientSocket(uintptr_t sock, std::string peerIp, bool& releaseLimiter) {
    FrameHeader hdr{};
    std::vector<uint8_t> payload;

    setSocketTimeoutMs(toWinSock(sock), 8000);

    if (!recvAllBytes(toWinSock(sock), &hdr, sizeof(hdr)) ||
        hdr.magic != PROTOCOL_MAGIC || hdr.payloadSize > 65536) {
        closeWinSock(sock);
        return;
    }
    payload.resize(hdr.payloadSize);
    if (hdr.payloadSize > 0 && !recvAllBytes(toWinSock(sock), payload.data(), hdr.payloadSize)) {
        closeWinSock(sock);
        return;
    }

    PacketType pt = static_cast<PacketType>(hdr.type);
    const std::string configuredAuthKey = authKey();
    if (!relayowner::stripAndVerifyAuthTag(configuredAuthKey, hdr.type, hdr.flags, payload)) {
        if (pt == PacketType::RELAY_REGISTER) {
            ByteWriter aw;
            aw.writeU8(0);
            FrameHeader ackHdr{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_REGISTER_ACK), 0, static_cast<uint32_t>(aw.buffer().size()) };
            sendAllBytes(toWinSock(sock), &ackHdr, sizeof(ackHdr));
            sendAllBytes(toWinSock(sock), aw.buffer().data(), aw.buffer().size());
        } else if (pt == PacketType::RELAY_LOOKUP) {
            ByteWriter w;
            w.writeU8(0);
            w.writeString("");
            w.writeU16(0);
            w.writeString("");
            FrameHeader respHdr{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_LOOKUP_RESP), 0, static_cast<uint32_t>(w.buffer().size()) };
            sendAllBytes(toWinSock(sock), &respHdr, sizeof(respHdr));
            sendAllBytes(toWinSock(sock), w.buffer().data(), w.buffer().size());
        } else if (pt == PacketType::RELAY_CONNECT_REQ) {
            ByteWriter w;
            w.writeU8(0);
            FrameHeader rh{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_BRIDGE_READY), 0, static_cast<uint32_t>(w.buffer().size()) };
            sendAllBytes(toWinSock(sock), &rh, sizeof(rh));
            sendAllBytes(toWinSock(sock), w.buffer().data(), w.buffer().size());
        }
        closeWinSock(sock);
        return;
    }

    if (pt == PacketType::RELAY_REGISTER) {
        auto ctrl = std::make_shared<HostControl>();
        ctrl->sock = sock;
        bool registered = false;
        try {
            ByteReader r(payload);
            uint64_t deskId = r.readU64();
            std::string hostname = r.readString();
            std::string reportedIp = r.readString();
            uint16_t tcpPort = r.readU16();

            std::string effectiveIp = (peerIp == "127.0.0.1" && !reportedIp.empty()) ? reportedIp : peerIp;
            // Hosts from before ownership proofs end the frame here.
            const bool ownerCapable = r.remaining() >= 1 && r.readU8() == relayowner::OWNER_CAP;

            auto sendAck = [&](uint8_t accepted) {
                ByteWriter aw;
                aw.writeU8(accepted);
                FrameHeader ackHdr{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_REGISTER_ACK), 0, static_cast<uint32_t>(aw.buffer().size()) };
                std::lock_guard<std::mutex> wlk(ctrl->writeMutex);
                if (!ctrl->closed) {
                    sendAllBytes(toWinSock(ctrl->sock), &ackHdr, sizeof(ackHdr));
                    sendAllBytes(toWinSock(ctrl->sock), aw.buffer().data(), aw.buffer().size());
                }
            };

            // An ID that has an owner is only ever taken over by a host that proves it.
            if (ownerCapable) {
                relayowner::Nonce nonce{};
                CryptoUtils::randomBytes(nonce.data(), nonce.size());
                const bool enrolling = !owners_.hasOwner(deskId, nowTickMs());
                ByteWriter cw;
                cw.writeU8(enrolling ? relayowner::MODE_ENROLL : relayowner::MODE_PROVE);
                cw.writeBytes(nonce.data(), nonce.size());
                FrameHeader chHdr{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_REGISTER_CHALLENGE), 0, static_cast<uint32_t>(cw.buffer().size()) };
                sendAllBytes(toWinSock(sock), &chHdr, sizeof(chHdr));
                sendAllBytes(toWinSock(sock), cw.buffer().data(), cw.buffer().size());

                FrameHeader pHdr{};
                relayowner::Proof proof{};
                bool proven = recvAllBytes(toWinSock(sock), &pHdr, sizeof(pHdr)) &&
                              pHdr.magic == PROTOCOL_MAGIC &&
                              pHdr.type == static_cast<uint8_t>(PacketType::RELAY_REGISTER_PROOF) &&
                              pHdr.payloadSize == proof.size() &&
                              recvAllBytes(toWinSock(sock), proof.data(), proof.size());
                if (proven) {
                    proven = enrolling ? owners_.enroll(deskId, nonce, proof, nowTickMs())
                                       : owners_.verify(deskId, nonce, proof, nowTickMs());
                }
                if (!proven) {
                    sendAck(0);
                    closeWinSock(sock);
                    return;
                }
            } else if (owners_.hasOwner(deskId, nowTickMs())) {
                sendAck(0);
                closeWinSock(sock);
                return;
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                hosts_.erase(
                    std::remove_if(hosts_.begin(), hosts_.end(), [&](RegisteredHost& h) {
                        if (h.deskId == deskId) {
                            // Wake the old registration's thread but leave the close to it: closing here too would hit
                            // whatever connection has reused that handle number by the time the thread wakes.
                            if (h.ctrl) socket_shutdown(toWinSock(h.ctrl->sock));
                            return true;
                        }
                        return false;
                    }),
                    hosts_.end()
                );
                RegisteredHost rh;
                rh.deskId = deskId;
                rh.hostname = hostname;
                rh.ip = effectiveIp;
                rh.tcpPort = tcpPort;
                rh.ctrl = ctrl;
                rh.lastSeenMs = nowTickMs();
                hosts_.push_back(std::move(rh));
                registered = true;
            }

            sendAck(1);

            setSocketTimeoutMs(toWinSock(sock), 30000);
            while (running_.load()) {
                FrameHeader chdr{};
                if (!recvAllBytes(toWinSock(sock), &chdr, sizeof(chdr)) ||
                    chdr.magic != PROTOCOL_MAGIC ||
                    chdr.payloadSize > 65536) {
                    break;
                }
                std::vector<uint8_t> cpay(chdr.payloadSize);
                if (chdr.payloadSize > 0 && !recvAllBytes(toWinSock(sock), cpay.data(), chdr.payloadSize)) {
                    break;
                }
                if (ownerCapable) owners_.touch(deskId, nowTickMs());
                if (static_cast<PacketType>(chdr.type) == PacketType::PING) {
                    FrameHeader pong{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::PONG), 0, 0 };
                    std::lock_guard<std::mutex> wlk(ctrl->writeMutex);
                    if (!ctrl->closed) {
                        sendAllBytes(toWinSock(ctrl->sock), &pong, sizeof(pong));
                    }
                }
            }

            if (ownerCapable) owners_.touch(deskId, nowTickMs());
        } catch (...) {}

        if (registered) {
            std::lock_guard<std::mutex> lock(mutex_);
            hosts_.erase(
                std::remove_if(hosts_.begin(), hosts_.end(), [&](const RegisteredHost& h) {
                    return h.ctrl == ctrl;
                }),
                hosts_.end()
            );
        }
        socket_shutdown(toWinSock(ctrl->sock));
        {
            std::lock_guard<std::mutex> wlk(ctrl->writeMutex);
            ctrl->closed = true;
            closeWinSock(ctrl->sock);
        }
        return;
    }

    if (pt == PacketType::RELAY_LOOKUP) {
        try {
            ByteReader r(payload);
            uint64_t targetId = r.readU64();

            bool found = false;
            std::string hostIp, hostName;
            uint16_t hostPort = 0;

            {
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& h : hosts_) {
                    if (h.deskId == targetId) {
                        found = true;
                        hostIp = h.ip;
                        hostPort = h.tcpPort;
                        hostName = h.hostname;
                        break;
                    }
                }
            }

            ByteWriter w;
            w.writeU8(found ? 1 : 0);
            w.writeString(hostIp);
            w.writeU16(hostPort);
            w.writeString(hostName);

            FrameHeader respHdr{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_LOOKUP_RESP), 0, static_cast<uint32_t>(w.buffer().size()) };
            sendAllBytes(toWinSock(sock), &respHdr, sizeof(respHdr));
            sendAllBytes(toWinSock(sock), w.buffer().data(), w.buffer().size());
        } catch (...) {}
        closeWinSock(sock);
        return;
    }

    if (pt == PacketType::RELAY_CONNECT_REQ) {
        uintptr_t matchedHostSock = ~uintptr_t(0);
        std::string matchedHostPeerIp;
        uint64_t token = 0;
        bool bridgeInserted = false;
        auto releaseMatchedHost = [&]() {
            if (matchedHostSock != ~uintptr_t(0)) {
                closeWinSock(matchedHostSock);
            }
            if (!matchedHostPeerIp.empty()) {
                connLimiter_->release(matchedHostPeerIp);
                matchedHostPeerIp.clear();
            }
        };
        try {
            ByteReader r(payload);
            uint64_t targetId = r.readU64();

            std::shared_ptr<HostControl> hostCtrl;
            CryptoUtils::randomBytes(&token, sizeof(token));

            {
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& h : hosts_) {
                    if (h.deskId == targetId && h.ctrl) {
                        hostCtrl = h.ctrl;
                        break;
                    }
                }
                if (hostCtrl) {
                    PendingBridge pb;
                    pb.token = token;
                    pb.viewerSock = sock;
                    pb.ready = false;
                    bridges_.push_back(std::move(pb));
                    bridgeInserted = true;
                }
            }

            if (!hostCtrl) {
                ByteWriter w;
                w.writeU8(0);
                FrameHeader rh{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_BRIDGE_READY), 0, static_cast<uint32_t>(w.buffer().size()) };
                sendAllBytes(toWinSock(sock), &rh, sizeof(rh));
                sendAllBytes(toWinSock(sock), w.buffer().data(), w.buffer().size());
                closeWinSock(sock);
                return;
            }

            {
                ByteWriter reqW;
                reqW.writeU64(token);
                FrameHeader reqH{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_INCOMING_REQ), 0, static_cast<uint32_t>(reqW.buffer().size()) };
                std::lock_guard<std::mutex> wlk(hostCtrl->writeMutex);
                if (!hostCtrl->closed) {
                    sendAllBytes(toWinSock(hostCtrl->sock), &reqH, sizeof(reqH));
                    sendAllBytes(toWinSock(hostCtrl->sock), reqW.buffer().data(), reqW.buffer().size());
                }
            }

            {
                std::unique_lock<std::mutex> lock(mutex_);
                bridgeCv_.wait_for(lock, std::chrono::milliseconds(3500), [&]() {
                    for (const auto& b : bridges_) {
                        if (b.token == token && b.ready) return true;
                    }
                    return !running_.load();
                });
                for (auto it = bridges_.begin(); it != bridges_.end(); ++it) {
                    if (it->token == token) {
                        if (it->ready) {
                            matchedHostSock = it->hostSock;
                            matchedHostPeerIp = std::move(it->hostPeerIp);
                        }
                        bridges_.erase(it);
                        bridgeInserted = false;
                        break;
                    }
                }
            }

            if (matchedHostSock == ~uintptr_t(0) || !running_.load()) {
                if (running_.load()) {
                    ByteWriter w;
                    w.writeU8(0);
                    FrameHeader rh{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_BRIDGE_READY), 0, static_cast<uint32_t>(w.buffer().size()) };
                    sendAllBytes(toWinSock(sock), &rh, sizeof(rh));
                    sendAllBytes(toWinSock(sock), w.buffer().data(), w.buffer().size());
                }
                releaseMatchedHost();
                closeWinSock(sock);
                return;
            }

            setSocketTimeoutMs(toWinSock(sock), 0);
            setSocketTimeoutMs(toWinSock(matchedHostSock), 0);

            ByteWriter w;
            w.writeU8(1);
            FrameHeader rh{ PROTOCOL_MAGIC, static_cast<uint8_t>(PacketType::RELAY_BRIDGE_READY), 0, static_cast<uint32_t>(w.buffer().size()) };
            sendAllBytes(toWinSock(sock), &rh, sizeof(rh));
            sendAllBytes(toWinSock(sock), w.buffer().data(), w.buffer().size());

            {
                std::lock_guard<std::mutex> lock(mutex_);
                activeBridges_.push_back({ sock, matchedHostSock });
            }

            std::thread t(spliceSockets, toWinSock(sock), toWinSock(matchedHostSock));
            spliceSockets(toWinSock(matchedHostSock), toWinSock(sock));
            if (t.joinable()) t.join();

            {
                std::lock_guard<std::mutex> lock(mutex_);
                activeBridges_.erase(
                    std::remove_if(activeBridges_.begin(), activeBridges_.end(), [&](const ActiveBridge& ab) {
                        return ab.viewerSock == sock && ab.hostSock == matchedHostSock;
                    }),
                    activeBridges_.end()
                );
            }

            releaseMatchedHost();
            closeWinSock(sock);
            return;
        } catch (...) {
            if (bridgeInserted) {
                std::lock_guard<std::mutex> lock(mutex_);
                for (auto it = bridges_.begin(); it != bridges_.end(); ++it) {
                    if (it->token == token) {
                        if (it->ready) {
                            matchedHostSock = it->hostSock;
                            matchedHostPeerIp = std::move(it->hostPeerIp);
                        }
                        bridges_.erase(it);
                        break;
                    }
                }
            }
            releaseMatchedHost();
            closeWinSock(sock);
            return;
        }
    }

    if (pt == PacketType::RELAY_BRIDGE_ACCEPT) {
        try {
            ByteReader r(payload);
            uint64_t token = r.readU64();
            bool matched = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                for (auto& b : bridges_) {
                    if (b.token == token && !b.ready) {
                        b.hostSock = sock;
                        b.hostPeerIp = peerIp;
                        b.ready = true;
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) {
                // Lease now belongs to the RELAY_CONNECT_REQ thread for the bridged socket's lifetime.
                releaseLimiter = false;
                bridgeCv_.notify_all();
                return;
            }
        } catch (...) {}
        closeWinSock(sock);
        return;
    }

    closeWinSock(sock);
}

// ---------------- Relay & STUN Network Diagnostics (v3.2.0) ----------------

StunNatResult NetworkEngine::queryStunServer(const std::string& hostPort, uint32_t timeoutMs) {
    ensureWinsockInitialized();
    StunNatResult result;
    result.success = false;
    result.rttMs = -1;

    std::string stunHost;
    uint16_t stunPort = 19302;
    if (!parseHostPort(hostPort, stunHost, stunPort, 19302)) {
        result.natTypeDescription = "The STUN server address is invalid";
        return result;
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    addrinfo* res = nullptr;
    std::string portStr = std::to_string(stunPort);
    if (getaddrinfo(stunHost.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        result.natTypeDescription = "Couldn't find the STUN server";
        return result;
    }

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(res);
        result.natTypeDescription = "Couldn't open a network connection";
        return result;
    }

    #pragma pack(push, 1)
    struct StunHeader {
        uint16_t msgType;
        uint16_t msgLen;
        uint32_t magic;
        uint8_t  transId[12];
    };
    #pragma pack(pop)

    StunHeader req{};
    req.msgType = htons(0x0001); // Binding Request
    req.msgLen  = htons(0x0000); // 0 bytes payload
    req.magic   = htonl(0x2112A442);
    CryptoUtils::randomBytes(req.transId, 12);

    uint64_t t0 = nowTickMs();
#if defined(_WIN32)
    int sent = sendto(s, reinterpret_cast<const char*>(&req), sizeof(req), 0, res->ai_addr, static_cast<int>(res->ai_addrlen));
#else
    // A connected UDP socket reports "port unreachable" at once, as Winsock does for an unconnected one,
    // instead of leaving the caller to wait out the whole timeout.
    int sent = (connect(s, res->ai_addr, static_cast<socklen_t>(res->ai_addrlen)) == 0)
        ? static_cast<int>(send(s, reinterpret_cast<const char*>(&req), sizeof(req), 0))
        : -1;
#endif
    freeaddrinfo(res);

    if (sent != sizeof(req)) {
        closesocket(s);
        result.natTypeDescription = "Couldn't contact the STUN server";
        return result;
    }

    pollfd_t pfd{};
    pfd.fd = s;
    pfd.events = POLLIN;

    int sel = socketPoll(&pfd, 1, static_cast<int>(timeoutMs));
    if (sel <= 0 || !(pfd.revents & POLLIN)) {
        closesocket(s);
        result.natTypeDescription = "The STUN server didn't respond";
        return result;
    }

    uint8_t recvBuf[1024] = {};
    sockaddr_in fromAddr{};
    socklen_t fromLen = sizeof(fromAddr);
    int nRecv = recvfrom(s, reinterpret_cast<char*>(recvBuf), sizeof(recvBuf), 0, reinterpret_cast<sockaddr*>(&fromAddr), &fromLen);
    uint64_t t1 = nowTickMs();
    closesocket(s);

    if (nRecv < static_cast<int>(sizeof(StunHeader))) {
        result.natTypeDescription = "The STUN server sent an invalid reply";
        return result;
    }

    const auto* respHdr = reinterpret_cast<const StunHeader*>(recvBuf);
    if (ntohl(respHdr->magic) != 0x2112A442) {
        result.natTypeDescription = "The STUN server sent an invalid reply";
        return result;
    }
    if (std::memcmp(respHdr->transId, req.transId, 12) != 0) {
        result.natTypeDescription = "The STUN server sent an invalid reply";
        return result;
    }
    if (ntohs(respHdr->msgType) != 0x0101) {
        result.natTypeDescription = "The STUN server returned an error";
        return result;
    }

    result.rttMs = std::max<int>(1, static_cast<int>(t1 - t0));

    uint16_t bodyLen = ntohs(respHdr->msgLen);
    size_t offset = sizeof(StunHeader);
    size_t maxOffset = std::min<size_t>(static_cast<size_t>(nRecv), sizeof(StunHeader) + bodyLen);

    while (offset + 4 <= maxOffset) {
        uint16_t attrType = 0;
        uint16_t attrLen = 0;
        std::memcpy(&attrType, recvBuf + offset, sizeof(attrType));
        std::memcpy(&attrLen, recvBuf + offset + 2, sizeof(attrLen));
        attrType = ntohs(attrType);
        attrLen = ntohs(attrLen);
        const uint8_t* val = recvBuf + offset + 4;

        if (offset + 4 + attrLen > maxOffset) break;

        if (attrType == 0x0020 && attrLen >= 8) { // XOR-MAPPED-ADDRESS
            uint8_t family = val[1];
            if (family == 0x01) { // IPv4
                uint16_t xorPort = 0;
                uint32_t xorIp = 0;
                std::memcpy(&xorPort, val + 2, sizeof(xorPort));
                std::memcpy(&xorIp, val + 4, sizeof(xorIp));
                uint16_t port = ntohs(xorPort) ^ 0x2112;
                uint32_t ip = ntohl(xorIp) ^ 0x2112A442;

                in_addr in{};
                in.s_addr = htonl(ip);
                char ipStr[INET_ADDRSTRLEN] = {};
                inet_ntop(AF_INET, &in, ipStr, sizeof(ipStr));

                result.publicIp = ipStr;
                result.publicPort = port;
                result.success = true;
                result.natTypeDescription = "Public address (" + result.publicIp + ":" + std::to_string(result.publicPort) + ")";
                break;
            }
        } else if (attrType == 0x0001 && attrLen >= 8 && !result.success) { // MAPPED-ADDRESS
            uint8_t family = val[1];
            if (family == 0x01) { // IPv4
                uint16_t port = 0;
                uint32_t ip = 0;
                std::memcpy(&port, val + 2, sizeof(port));
                std::memcpy(&ip, val + 4, sizeof(ip));
                port = ntohs(port);
                ip = ntohl(ip);

                in_addr in{};
                in.s_addr = htonl(ip);
                char ipStr[INET_ADDRSTRLEN] = {};
                inet_ntop(AF_INET, &in, ipStr, sizeof(ipStr));

                result.publicIp = ipStr;
                result.publicPort = port;
                result.success = true;
                result.natTypeDescription = "Public address (" + result.publicIp + ":" + std::to_string(result.publicPort) + ")";
            }
        }

        offset += 4 + ((attrLen + 3) & ~3);
    }

    if (!result.success) {
        result.natTypeDescription = "The STUN server sent no public address";
    }
    return result;
}

RelayProbeResult NetworkEngine::probeRelayServer(const std::string& hostPort, uint32_t timeoutMs) {
    ensureWinsockInitialized();
    RelayProbeResult res;
    std::string host;
    uint16_t port = DEFAULT_RELAY_PORT;
    if (!parseHostPort(hostPort, host, port, DEFAULT_RELAY_PORT)) {
        res.reachable = false;
        res.rttMs = -1;
        res.message = "Invalid relay address";
        return res;
    }

    uint64_t t0 = nowTickMs();
    SOCKET s = connectTcpWithTimeout(host, port, timeoutMs);
    if (s == INVALID_SOCKET) {
        res.reachable = false;
        res.rttMs = -1;
        res.message = "Unreachable";
        return res;
    }

    uint64_t t1 = nowTickMs();
    res.reachable = true;
    res.rttMs = std::max<int>(1, static_cast<int>(t1 - t0));
    res.message = "Online (" + std::to_string(res.rttMs) + " ms)";
    closesocket(s);
    return res;
}

void NetworkEngine::setRelayAddressAndReconnect(const std::string& newAddr) {
    identity_.setRelayServerAddress(newAddr);
    AppSettings s = identity_.settings();
    s.relayServer = newAddr;
    identity_.updateSettings(s);
    {
        std::lock_guard<std::mutex> lock(localRelayMutex_);
        localRelay_.setAuthKey(s.relayAuthKey);   // the relay on this desk takes a saved key at once, not at its next start
    }

    relayReconnectRequested_.store(true);
    uintptr_t rs = relayControlSock_.load();
    if (rs != ~uintptr_t(0)) {
        socket_shutdown(toWinSock(rs));
    }
}

void NetworkEngine::startNetworkDiagnostics(const std::string& relayAddr, const std::string& stunAddr) {
    {
        std::lock_guard<std::mutex> lock(netDiagMutex_);
        if (netDiagResult_.running) {
            return;
        }
    }
    // A finished thread is joined with the lock released: it takes the lock to publish its result.
    std::thread finished;
    {
        std::lock_guard<std::mutex> lock(netDiagMutex_);
        finished = std::move(netDiagThread_);
    }
    if (finished.joinable()) {
        try { finished.join(); } catch (...) {}
    }

    std::lock_guard<std::mutex> lock(netDiagMutex_);
    if (netDiagResult_.running) {
        return;
    }
    netDiagResult_.running = true;
    netDiagResult_.completed = false;
    netDiagResult_.relay = RelayProbeResult{};
    netDiagResult_.stun = StunNatResult{};

    netDiagThread_ = std::thread([this, relayAddr, stunAddr]() {
        RelayProbeResult rProbe = probeRelayServer(relayAddr, 2500);
        StunNatResult sProbe = queryStunServer(stunAddr, 2500);

        std::lock_guard<std::mutex> lk(netDiagMutex_);
        netDiagResult_.relay = rProbe;
        netDiagResult_.stun = sProbe;
        netDiagResult_.running = false;
        netDiagResult_.completed = true;
    });
}

bool NetworkEngine::isNetworkDiagnosticRunning() const {
    std::lock_guard<std::mutex> lock(netDiagMutex_);
    return netDiagResult_.running;
}

bool NetworkEngine::getNetworkDiagnosticResult(RelayProbeResult& outRelay, StunNatResult& outStun) const {
    std::lock_guard<std::mutex> lock(netDiagMutex_);
    if (!netDiagResult_.completed) return false;
    outRelay = netDiagResult_.relay;
    outStun = netDiagResult_.stun;
    return true;
}


} // namespace cppdesk
