#include "network_internal.hpp"
#include "../core/cpace.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cppdesk {

using namespace net_detail;

// ---------------- Viewer Session Client ----------------

std::optional<PairingKey::PublicKey> NetworkEngine::viewerHostKey() const {
    std::lock_guard<std::mutex> lock(viewerStatsMutex_);
    return viewerSessionHostKey_;
}

bool NetworkEngine::connectToRemote(const std::string& targetIdOrAddr, const std::string& password, uint64_t requirePairedDeskId,
                                    const std::optional<PairingKey::PublicKey>& expectedHostKey) {
    disconnectViewer();
    std::lock_guard<std::mutex> vlk(viewerThreadMutex_);
    try {
        if (viewerThread_.joinable()) {
            viewerThread_.join();
        }
    } catch (...) {}

    viewerActive_.store(true);
    viewerEncrypted_.store(false);
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        viewerStats_ = ViewerSessionStats{};
        viewerSessionHostKey_ = expectedHostKey;
        pairingState_.store(PairingRequestState::Idle);
        viewerStats_.state = ViewerConnectionState::ResolvingId;
        viewerStats_.statusMessage = "Resolving address...";
        viewerStats_.qualityPreset = identity_.settings().defaultQuality;
        viewerStats_.targetFps = clampTargetFps(identity_.settings().targetFps);
        viewerStats_.effectiveFpsCap = viewerStats_.targetFps;
        viewerStats_.adaptiveFps = identity_.settings().adaptiveFps;
    }

    viewerThread_ = std::thread(&NetworkEngine::runViewerSession, this, targetIdOrAddr, password, requirePairedDeskId);
    return true;
}

void NetworkEngine::disconnectViewer() {
    {
        const GoodbyeLimit limit(viewerSock_.load());
        stopVoiceIntercom(SessionTarget::Viewer);
    }
    // The goodbye goes first: the session thread closes the socket as soon as it sees viewerActive_ false
    if (const uintptr_t live = viewerSock_.load(); live != ~uintptr_t(0) && viewerEncrypted_.load()) {
        const GoodbyeLimit limit(live);
        std::lock_guard<std::mutex> lock(viewerCipherMutex_);
        if (viewerEncrypted_.load() && viewerCipher_.isInitialized()) {
            sendFrame(live, PacketType::DISCONNECT, 0, nullptr, 0, viewerSendMutex_,
                      &viewerCipher_, &viewerSendSeq_);
        }
        viewerEncrypted_.store(false);
    }
    viewerActive_.store(false);
    viewerTunnelActive_.store(false);
    viewerPrivacyModeActive_.store(false);
    whiteboardMgr_.clearAllStrokes();
    clipFileMgr_.reset(SessionTarget::Viewer);
    uintptr_t s = viewerSock_.exchange(~uintptr_t(0));
    if (s != ~uintptr_t(0)) {
        viewerEncrypted_.store(false);
        socket_t sock = toSocket(s);
        if (sock != INVALID_SOCKET_VAL) {
            // The viewer session thread exclusively owns closing its socket once woken.
            socket_shutdown(sock);
        }
    }
    fileManager_.abortActiveTransfers(SessionTarget::Viewer);
    {
        std::lock_guard<std::mutex> lock(viewerTotpMutex_);
        viewerTotpCancelled_ = true;
        viewerTotpSubmitted_ = false;
        viewerTotpCv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lk(viewerThreadMutex_);
        if (viewerThread_.joinable()) {
            if (std::this_thread::get_id() != viewerThread_.get_id()) {
                viewerThread_.join();
            }
        }
    }
    cancelAutoReconnection();   // a reboot token is for the host just left, never for the next one dialled
    shutdownViewerAudioPlayback();
    stopViewerTunnelMultiplexer();
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        viewerStats_ = ViewerSessionStats{};
        viewerStats_.state = ViewerConnectionState::Disconnected;
        viewerStats_.statusMessage = "Disconnected";
    }
    {
        std::lock_guard<std::mutex> lock(viewerFrameMutex_);
        viewerCanvasBgra_.clear();
        viewerCanvasBgra_.shrink_to_fit();
        viewerCanvasW_ = 0;
        viewerCanvasH_ = 0;
        viewerFrameSeq_ = 0;
        viewerLastConsumedSeq_ = 0;
        viewerFullCanvasDirty_ = true;
        viewerDirtyBounds_ = RECT{0, 0, 0, 0};
    }
}

void NetworkEngine::submitViewerTotpCode(const std::string& code) {
    {   // before the code goes out, so "Incorrect" is always about this one
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        if (viewerStats_.state == ViewerConnectionState::WaitingTotp) viewerStats_.statusMessage = "Checking the code...";
    }
    std::lock_guard<std::mutex> lock(viewerTotpMutex_);
    viewerTotpCode_ = code;
    viewerTotpSubmitted_ = true;
    viewerTotpCancelled_ = false;
    viewerTotpCv_.notify_all();
}

void NetworkEngine::cancelViewerTotp() {
    std::lock_guard<std::mutex> lock(viewerTotpMutex_);
    viewerTotpCancelled_ = true;
    viewerTotpSubmitted_ = false;
    viewerTotpCv_.notify_all();
}

bool NetworkEngine::isWaitingForTotp() const {
    std::lock_guard<std::mutex> lock(viewerStatsMutex_);
    return viewerStats_.state == ViewerConnectionState::WaitingTotp;
}

bool NetworkEngine::requestPairing() {
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        if (viewerStats_.state != ViewerConnectionState::Connected || !viewerStats_.offerPairing) return false;
    }
    const PairingKey& key = identity_.pairingKey();
    if (!key.isValid()) return false;
    PairingRequestState idleOrDone = pairingState_.load();
    if (idleOrDone == PairingRequestState::Pending || idleOrDone == PairingRequestState::Paired) return false;

    std::array<uint8_t, 32> sessionKeyCopy{};
    {
        std::lock_guard<std::mutex> lock(viewerCipherMutex_);
        if (!viewerEncrypted_.load()) return false;
        sessionKeyCopy = viewerSessionKey_;
    }
    PairingKey::Signature popSig{};
    const bool signedOk = CryptoUtils::isUsableKey(sessionKeyCopy) &&
        key.sign(pairPopDigest(sessionKeyCopy, identity_.deskId(), key.publicKey()), popSig);
    CryptoUtils::secureZero(sessionKeyCopy.data(), sessionKeyCopy.size());
    if (!signedOk) return false;

    ByteWriter w;
    w.writeU16(static_cast<uint16_t>(key.publicKey().size()));
    w.writeBytes(key.publicKey().data(), key.publicKey().size());
    w.writeString(identity_.wireName());
    w.writeU16(static_cast<uint16_t>(popSig.size()));
    w.writeBytes(popSig.data(), popSig.size());
    pairingState_.store(PairingRequestState::Pending);   // before the send: the answer may beat us back
    if (!sendViewerEncryptedPacket(PacketType::PAIR_REQUEST, 0, w.buffer().data(), w.buffer().size())) {
        pairingState_.store(PairingRequestState::Idle);
        return false;
    }
    return true;
}

ViewerSessionStats NetworkEngine::viewerStats() const {
    std::lock_guard<std::mutex> lock(viewerStatsMutex_);
    ViewerSessionStats s = viewerStats_;
    s.privacyModeEngaged = viewerPrivacyModeActive_.load();
    s.audioMuted = audioMuted_.load();
    s.audioVolume = audioVolumePercent_.load();
    return s;
}

bool NetworkEngine::copyLatestViewerFrame(
    uint64_t& inOutSeq,
    std::vector<uint8_t>& outBgra,
    int& outW,
    int& outH,
    CursorState& outCursor,
    RECT* outDirtyBounds) const
{
    std::lock_guard<std::mutex> lock(viewerFrameMutex_);
    outCursor = viewerCursor_;
    if (viewerFrameSeq_ == 0 || viewerCanvasW_ <= 0 || viewerCanvasH_ <= 0) {
        return false;
    }
    if (viewerFrameSeq_ == inOutSeq && outW == viewerCanvasW_ && outH == viewerCanvasH_) {
        return false;
    }

    bool missedFrames = (inOutSeq > 0 && inOutSeq != viewerLastConsumedSeq_);
    bool resChanged = (outW != viewerCanvasW_ || outH != viewerCanvasH_ || outBgra.size() != viewerCanvasBgra_.size());
    inOutSeq = viewerFrameSeq_;
    outW = viewerCanvasW_;
    outH = viewerCanvasH_;

    if (resChanged || viewerFullCanvasDirty_ || missedFrames) {
        outBgra = viewerCanvasBgra_;
        if (outDirtyBounds) {
            *outDirtyBounds = RECT{0, 0, static_cast<LONG>(outW), static_cast<LONG>(outH)};
        }
        viewerFullCanvasDirty_ = false;
        viewerDirtyBounds_ = RECT{0, 0, 0, 0};
    } else {
        RECT r = viewerDirtyBounds_;
        r.left = std::clamp<LONG>(r.left, 0, static_cast<LONG>(outW));
        r.right = std::clamp<LONG>(r.right, 0, static_cast<LONG>(outW));
        r.top = std::clamp<LONG>(r.top, 0, static_cast<LONG>(outH));
        r.bottom = std::clamp<LONG>(r.bottom, 0, static_cast<LONG>(outH));
        if (r.right > r.left && r.bottom > r.top) {
            int stride = outW * 4;
            int copyBytes = (r.right - r.left) * 4;
            for (int y = r.top; y < r.bottom; ++y) {
                const uint8_t* srcRow = viewerCanvasBgra_.data() + static_cast<size_t>(y) * stride + static_cast<size_t>(r.left) * 4;
                uint8_t* dstRow = outBgra.data() + static_cast<size_t>(y) * stride + static_cast<size_t>(r.left) * 4;
                std::memcpy(dstRow, srcRow, static_cast<size_t>(copyBytes));
            }
        }
        if (outDirtyBounds) {
            *outDirtyBounds = r;
        }
        viewerDirtyBounds_ = RECT{0, 0, 0, 0};
    }
    viewerLastConsumedSeq_ = viewerFrameSeq_;
    return true;
}

void NetworkEngine::injectViewerFrameForTest(const std::vector<uint8_t>& bgra, int width, int height) {
    std::lock_guard<std::mutex> lock(viewerFrameMutex_);
    viewerCanvasBgra_ = bgra;
    viewerCanvasW_ = width;
    viewerCanvasH_ = height;
    ++viewerFrameSeq_;
    viewerFullCanvasDirty_ = true;
    viewerDirtyBounds_ = RECT{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
}

void NetworkEngine::markViewerCanvasFullDirty() {
    std::lock_guard<std::mutex> lock(viewerFrameMutex_);
    viewerFullCanvasDirty_ = true;
    if (viewerCanvasW_ > 0 && viewerCanvasH_ > 0) {
        viewerDirtyBounds_ = RECT{0, 0, static_cast<LONG>(viewerCanvasW_), static_cast<LONG>(viewerCanvasH_)};
    }
}

void NetworkEngine::setOnFrameDecodedCallback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lk(onFrameDecodedMutex_);
    onFrameDecoded_ = std::move(cb);
}

void NetworkEngine::runViewerSession(std::string targetInput, std::string password, uint64_t requirePairedDeskId) {
    auto setStatus = [&](ViewerConnectionState st, const std::string& msg, bool retryHelps = true) {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        viewerStats_.state = st;
        viewerStats_.statusMessage = msg;
        viewerStats_.retryHelps = retryHelps;
    };

    while (!targetInput.empty() && (targetInput.front() == ' ' || targetInput.front() == '\t')) targetInput.erase(targetInput.begin());
    while (!targetInput.empty() && (targetInput.back() == ' ' || targetInput.back() == '\t')) targetInput.pop_back();

    uint64_t targetDeskId = CryptoUtils::parseDeskId(targetInput);
    std::string resolvedIp;
    uint16_t resolvedPort = DEFAULT_HOST_PORT;
    uintptr_t activeVSock = ~uintptr_t(0);

    bool refused = false;   // a person said no, or another PC answered: asking again is no use
    uint64_t viewerRecvSeq = 0;   // one count from the login packets through the session
    auto doConnectAndAuth = [&](bool isReconnecting) -> bool {
        setNotesDesk(SessionTarget::Viewer, 0);
        SOCKET connectedSock = INVALID_SOCKET;

        if (targetDeskId > 0) {
            if (isReconnecting && !resolvedIp.empty() && resolvedIp.rfind("Relay:", 0) != 0) {
                connectedSock = connectTcpWithTimeout(resolvedIp, resolvedPort, 1200);
            }

            if (connectedSock == INVALID_SOCKET) {
                resolvedIp.clear();
                resolvedPort = DEFAULT_HOST_PORT;
                if (targetDeskId == identity_.deskId()) {
                    resolvedIp = "127.0.0.1";
                    resolvedPort = identity_.listenPort();
                    connectedSock = connectTcpWithTimeout(resolvedIp, resolvedPort, 1500);
                }
            }

            if (connectedSock == INVALID_SOCKET) {
                resolvedIp.clear();
                resolvedPort = DEFAULT_HOST_PORT;
                sendDiscoveryQuery(targetDeskId);
                for (int waitStep = 0; waitStep < (isReconnecting ? 4 : 6) && viewerActive_.load(); ++waitStep) {
                    const uint64_t now = nowTickMs();
                    {
                        std::lock_guard<std::mutex> lock(peersMutex_);
                        for (const auto& p : peers_) {
                            if (p.deskId == targetDeskId && (now - p.lastSeenTickMs <= 12000)) {
                                resolvedIp = p.ip;
                                resolvedPort = p.port;
                                break;
                            }
                        }
                    }
                    if (!resolvedIp.empty()) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                }

                if (!resolvedIp.empty()) {
                    if (!isReconnecting) {
                        setStatus(ViewerConnectionState::ConnectingTcp, "Connecting on LAN (" + resolvedIp + ":" + std::to_string(resolvedPort) + ")...");
                    }
                    connectedSock = connectTcpWithTimeout(resolvedIp, resolvedPort, 1500);
                }
            }

            if (connectedSock == INVALID_SOCKET && viewerActive_.load()) {
                resolvedIp.clear();
                resolvedPort = DEFAULT_HOST_PORT;
                std::string rHost;
                uint16_t rPort = DEFAULT_RELAY_PORT;
                if (parseHostPort(identity_.relayServerAddress(), rHost, rPort, DEFAULT_RELAY_PORT)) {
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

                    if (!isReconnecting) {
                        setStatus(ViewerConnectionState::ResolvingId, "Contacting the relay server (" + rHost + ":" + std::to_string(rPort) + ")...");
                    }
                    bool relayLookupFound = false;
                    SOCKET ls = connectTcpWithTimeout(rHost, rPort, 1500);
                    if (ls != INVALID_SOCKET) {
                        setSocketTimeoutMs(ls, 5000);
                        uintptr_t lSock = fromWinSock(ls);
                        viewerSock_.store(lSock);
                        ByteWriter lw;
                        lw.writeU64(targetDeskId);
                        std::mutex lm;
                        if (sendRelayFrame(lSock, PacketType::RELAY_LOOKUP, lw.buffer(), lm)) {
                            FrameHeader lhdr{};
                            std::vector<uint8_t> lpay;
                            if (recvFrame(lSock, lhdr, lpay) && static_cast<PacketType>(lhdr.type) == PacketType::RELAY_LOOKUP_RESP) {
                                try {
                                    ByteReader lr(lpay);
                                    uint8_t found = lr.readU8();
                                    std::string peerIp = lr.readString();
                                    uint16_t peerPort = lr.readU16();
                                    if (found && !peerIp.empty()) {
                                        resolvedIp = peerIp;
                                        resolvedPort = peerPort;
                                        relayLookupFound = true;
                                    }
                                } catch (...) {}
                            }
                        }
                        viewerSock_.store(~uintptr_t(0));
                        closeWinSock(lSock);
                    }

                    if (relayLookupFound && !resolvedIp.empty()) {
                        if (!isReconnecting) {
                            setStatus(ViewerConnectionState::ConnectingTcp, "Connecting to " + resolvedIp + ":" + std::to_string(resolvedPort) + "...");
                        }
                        connectedSock = connectTcpWithTimeout(resolvedIp, resolvedPort, 1500);
                    }

                    if (connectedSock == INVALID_SOCKET && viewerActive_.load()) {
                        if (!isReconnecting) {
                            setStatus(ViewerConnectionState::ConnectingTcp, "Connecting through the relay server...");
                        }
                        SOCKET bs = connectTcpWithTimeout(rHost, rPort, 1500);
                        if (bs != INVALID_SOCKET) {
                            setSocketTimeoutMs(bs, 5000);
                            uintptr_t bSock = fromWinSock(bs);
                            viewerSock_.store(bSock);
                            ByteWriter bw;
                            bw.writeU64(targetDeskId);
                            std::mutex bm;
                            if (sendRelayFrame(bSock, PacketType::RELAY_CONNECT_REQ, bw.buffer(), bm)) {
                                FrameHeader bhdr{};
                                std::vector<uint8_t> bpay;
                                if (recvFrame(bSock, bhdr, bpay) && static_cast<PacketType>(bhdr.type) == PacketType::RELAY_BRIDGE_READY) {
                                    ByteReader br(bpay);
                                    if (br.hasRemaining(1) && br.readU8() == 1) {
                                        connectedSock = bs;
                                        resolvedIp = "Relay:" + rHost;
                                        resolvedPort = rPort;
                                    }
                                }
                            }
                            if (connectedSock == INVALID_SOCKET) {
                                viewerSock_.store(~uintptr_t(0));
                                closeWinSock(bSock);
                            }
                        }
                    }
                }
            }
        } else {
            if (!parseHostPort(targetInput, resolvedIp, resolvedPort, DEFAULT_HOST_PORT)) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, "Enter a valid desk ID or IP:port address.", false);
                }
                return false;
            }
            if (!isReconnecting) {
                setStatus(ViewerConnectionState::ConnectingTcp, "Connecting to " + resolvedIp + ":" + std::to_string(resolvedPort) + "...");
            }
            connectedSock = connectTcpWithTimeout(resolvedIp, resolvedPort, 2500);
        }

        if (connectedSock == INVALID_SOCKET) {
            if (!isReconnecting) {
                setStatus(ViewerConnectionState::Error, "Couldn't reach the remote desk (" + targetInput + "). Check that it's on and online.");
            }
            return false;
        }

        uintptr_t vSock = fromWinSock(connectedSock);
        setSocketTimeoutMs(connectedSock, 8000);
        viewerSock_.store(vSock);
        viewerEncrypted_.store(false);

        auto abortHandshake = [&]() {
            viewerEncrypted_.store(false);
            {
                std::lock_guard<std::mutex> lock(viewerCipherMutex_);
                viewerCipher_.reset();
                viewerRecvCipher_.reset();
                CryptoUtils::secureZero(viewerSessionKey_.data(), viewerSessionKey_.size());
            }
            closeWinSock(vSock);
            viewerSock_.store(~uintptr_t(0));
        };

        // On Windows a shutdown does not wake a thread that is receiving: leaving would wait for a desk that says nothing more
        int answerLimitMs = 8000;
        auto answerCame = [&]() {
            pollfd_t pfd{};
            pfd.fd = toWinSock(vSock);
            pfd.events = POLLIN;
            const uint64_t end = nowTickMs() + answerLimitMs;
            while (viewerActive_.load() && nowTickMs() < end) {
                if (socketPoll(&pfd, 1, 100) != 0) return true;
            }
            return false;
        };

        try {
            if (!isReconnecting) {
                setStatus(ViewerConnectionState::Authenticating, "Securing the connection...");
            }

            // Initialize Ephemeral ECDH (NIST P-256) for forward secrecy
            EcdhKeyExchange viewerEcdh;
            if (!viewerEcdh.initialize() || viewerEcdh.localPublicKey().empty()) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, "Couldn't start the encrypted connection. Try again.");
                }
                abortHandshake();
                return false;
            }

            // 1. Send HELLO
            cpace::Bytes helloBytes;
            {
                ByteWriter w;
                w.writeU16(PROTOCOL_VERSION);
                w.writeU64(identity_.deskId());
                w.writeString(identity_.wireName());
                w.writeU16(static_cast<uint16_t>(viewerEcdh.localPublicKey().size()));
                if (!viewerEcdh.localPublicKey().empty()) {
                    w.writeBytes(viewerEcdh.localPublicKey().data(), viewerEcdh.localPublicKey().size());
                }
                w.writeString(CPP_DESK_VERSION);
                helloBytes = w.buffer();
                if (!sendFrame(vSock, PacketType::HELLO, 0, w.buffer().data(), w.buffer().size(), viewerSendMutex_)) {
                    FrameHeader ehdr{};
                    std::vector<uint8_t> epay;
                    if (recvFrame(vSock, ehdr, epay) && static_cast<PacketType>(ehdr.type) == PacketType::AUTH_RESULT) {
                        ByteReader r(epay);
                        const auto code = static_cast<AuthResultCode>(r.readU8());
                        r.readU8();
                        std::string msg = r.readString();
                        if (!isReconnecting) {
                            setStatus(ViewerConnectionState::Error, msg.empty() ? "The remote desk is busy. Wait a minute and try again." : msg,
                                      code != AuthResultCode::ProtocolError);
                        }
                    } else if (!isReconnecting) {
                        setStatus(ViewerConnectionState::Error, "The connection closed before it was secured. Try again.");
                    }
                    abortHandshake();
                    return false;
                }
            }

            // 2. Receive AUTH_CHALLENGE
            FrameHeader hdr{};
            std::vector<uint8_t> payload;
            if (!answerCame() || !recvFrame(vSock, hdr, payload)) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, std::string("The remote desk didn't respond. If it has an older version, update CppDesk there to ") + CPP_DESK_VERSION + ".");
                }
                abortHandshake();
                return false;
            }

            if (static_cast<PacketType>(hdr.type) == PacketType::AUTH_RESULT) {
                ByteReader r(payload);
                const auto code = static_cast<AuthResultCode>(r.readU8());
                r.readU8();
                std::string msg = r.readString();
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, msg.empty() ? "The remote desk is busy. Wait a minute and try again." : msg,
                              code != AuthResultCode::ProtocolError);
                }
                abortHandshake();
                return false;
            }

            if (static_cast<PacketType>(hdr.type) != PacketType::AUTH_CHALLENGE) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, "The remote desk sent an unexpected reply.");
                }
                abortHandshake();
                return false;
            }

            ByteReader chalReader(payload);
            uint64_t remoteId = chalReader.readU64();
            std::string remoteHost = chalReader.readString();
            std::array<uint8_t, 32> nonce{};
            chalReader.readBytes(nonce.data(), nonce.size());
            /*uint8_t unattendedAllowed =*/ chalReader.readU8();
            std::vector<uint8_t> hostPubBlob;
            if (chalReader.hasRemaining(2)) {
                uint16_t pubLen = chalReader.readU16();
                if (chalReader.hasRemaining(pubLen)) {
                    hostPubBlob = chalReader.readBytesVector(pubLen);
                }
            }
            std::string hostAppVersion;
            if (chalReader.hasRemaining(2)) {
                hostAppVersion = chalReader.readString();
            }
            {
                std::lock_guard<std::mutex> lk(peerVersionMutex_);
                remotePeerAppVersion_ = hostAppVersion;
                hostTakesLongText_.store(peerTakesLongClipboardText(hostAppVersion));
            }
            // Missing capability byte or missing AUTH_CAP_CPACE must fail closed, never downgrade.
            if (!chalReader.hasRemaining(1)) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, "The remote desk didn't offer the required security. Connection refused.", false);
                }
                abortHandshake();
                return false;
            }
            const uint8_t hostAuthCaps = chalReader.readU8();
            if ((hostAuthCaps & AUTH_CAP_CPACE) == 0) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, "The remote desk doesn't support secure sign-in. Update CppDesk on it.", false);
                }
                abortHandshake();
                return false;
            }

            // Pairing: check the host's key and session signature before sending any credential.
            const bool hostAdvertisesPairing = (hostAuthCaps & AUTH_CAP_PAIRING) != 0;
            uint8_t pairFlags = 0;
            viewerHostPairingKey_ = {};
            viewerHostKeyVerified_ = false;
            if (hostAdvertisesPairing && chalReader.hasRemaining(1 + 2 + 64 + 2 + 64)) {
                PairingKey::Signature hostSig{};
                pairFlags = chalReader.readU8();
                bool lengthsOk = chalReader.readU16() == viewerHostPairingKey_.size();
                chalReader.readBytes(viewerHostPairingKey_.data(), viewerHostPairingKey_.size());
                lengthsOk = chalReader.readU16() == hostSig.size() && lengthsOk;
                chalReader.readBytes(hostSig.data(), hostSig.size());
                viewerHostKeyVerified_ = lengthsOk && PairingKey::verify(viewerHostPairingKey_,
                    CryptoUtils::pairingTranscript('H', remoteId, identity_.deskId(), nonce,
                                                   hostPubBlob, viewerEcdh.localPublicKey()),
                    hostSig);
            }
            // Read mandatory PBKDF2 salt + iteration count from AUTH_CHALLENGE.
            std::array<uint8_t, 16> challengeSalt{};
            uint32_t challengeIterations = 0;
            if (!chalReader.hasRemaining(challengeSalt.size() + sizeof(challengeIterations))) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, "The remote desk sent incomplete password security settings.");
                }
                abortHandshake();
                return false;
            }
            chalReader.readBytes(challengeSalt.data(), challengeSalt.size());
            challengeIterations = chalReader.readU32();
            if (challengeIterations < CryptoUtils::kViewerMinPbkdf2Iterations ||
                challengeIterations > CryptoUtils::kMaxPbkdf2Iterations) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, "The remote desk sent invalid password security settings.");
                }
                abortHandshake();
                return false;
            }
            const cpace::Bytes loginSid = cpace::loginSessionId(helloBytes, payload.data(), payload.size() - chalReader.remaining());
            std::array<cpace::Point, cpace::kMaxLoginSlots> hostShares{};
            const size_t slotCount = std::min<size_t>(chalReader.readU8(), hostShares.size());   // each slot is one guess for a fake host
            for (size_t i = 0; i < slotCount; ++i) chalReader.readBytes(hostShares[i].data(), hostShares[i].size());

            // A dialled desk ID is resolved over unauthenticated discovery: if it is pinned, the PC that answers must
            // claim that same ID, or a rogue could answer for it under another ID and dodge the pin.
            const bool pinnedIdAnsweredByOther =
                targetDeskId > 0 && remoteId != targetDeskId && identity_.findPairedHost(targetDeskId).has_value();
            ViewerPairingDecision pairing = pinnedIdAnsweredByOther
                ? ViewerPairingDecision::RefuseIdentityChanged
                : decideViewerPairing(hostAdvertisesPairing, viewerHostKeyVerified_,
                                      identity_.findPairedHost(remoteId), viewerHostPairingKey_);
            // A required paired PC (dialled by a spoofable ip:port) must be exactly that PC, logged in with its keys.
            if (requirePairedDeskId != 0 && (remoteId != requirePairedDeskId || pairing == ViewerPairingDecision::Legacy))
                pairing = ViewerPairingDecision::RefuseIdentityChanged;
            // A reconnect or a tab sends the password or the restart token by itself: only to the PC it was with
            const bool otherPc = viewerSessionHostKey_ &&
                !(viewerHostKeyVerified_ && viewerHostPairingKey_ == *viewerSessionHostKey_);
            if (otherPc) pairing = ViewerPairingDecision::RefuseIdentityChanged;
            if (pairing == ViewerPairingDecision::RefuseIdentityChanged ||
                pairing == ViewerPairingDecision::RefuseNoPairingSupport) {
                if (otherPc) {
                    refused = true;
                    cancelAutoReconnection();   // before "Error" shows
                    setStatus(ViewerConnectionState::Error, "Another PC answered at this address, so the connection was refused. If you reinstalled that PC, close this tab and connect again.", false);
                } else if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, pairing == ViewerPairingDecision::RefuseIdentityChanged
                        ? "This PC's identity doesn't match the one you paired with, so the connection was refused. If it was reinstalled, forget the pairing and pair again."
                        : "This PC no longer offers pairing, so the connection was refused. Forget the pairing to connect with a password.", false);
                }
                abortHandshake();
                return false;
            }

            // Activate mandatory AES-256-GCM encryption before sending AUTH_RESPONSE, reboot tokens, or TOTP codes.
            if (hostPubBlob.empty() ||
                !viewerEcdh.computeSharedSessionKey(
                    hostPubBlob.data(), hostPubBlob.size(),
                    remoteId, identity_.deskId(), nonce, viewerSessionKey_) ||
                !CryptoUtils::isUsableKey(viewerSessionKey_)) {
                if (!isReconnecting) {
                    setStatus(ViewerConnectionState::Error, "Couldn't secure the connection. Try again.");
                }
                abortHandshake();
                return false;
            }
            std::string sasFingerprint;
            {
                std::lock_guard<std::mutex> lock(viewerCipherMutex_);
                if (!viewerCipher_.initialize(viewerSessionKey_, /*isHost=*/false) ||
                    !viewerRecvCipher_.initialize(viewerSessionKey_, /*isHost=*/false)) {
                    abortHandshake();
                    return false;
                }
                viewerSendSeq_ = 0;
                viewerLetIn_.store(false);
                viewerEncrypted_.store(true);
                sasFingerprint = CryptoUtils::sessionFingerprintHex(viewerSessionKey_);
            }
            viewerRecvSeq = 0;
            bool sentRebootToken = false;
            std::array<cpace::LoginSlot, cpace::kMaxLoginSlots> slots;
            bool hostMustProve = false;   // the password went out: the host has to show it knows it too

            // 3. Compute & send AUTH_RESPONSE (encrypted)
            {
                ByteWriter w;
                std::string tokenCopy;
                {
                    std::lock_guard<std::mutex> lock(rebootTokenMutex_);
                    if (autoReconnectingWithToken_.load() && remoteId == rebootResumeDeskId_) {
                        tokenCopy = rebootResumeToken_;
                    }
                }
                if (pairing == ViewerPairingDecision::UsePaired) {
                    // A pinned host overrides a typed password: the password is never sent to it.
                    PairingKey::Signature sig{};
                    if (!identity_.pairingKey().sign(
                            CryptoUtils::pairingTranscript('V', remoteId, identity_.deskId(), nonce,
                                                           hostPubBlob, viewerEcdh.localPublicKey()), sig)) {
                        if (!isReconnecting) {
                            setStatus(ViewerConnectionState::Error, "Couldn't secure the connection. Try again.");
                        }
                        abortHandshake();
                        return false;
                    }
                    w.writeU8(AUTH_MODE_PAIRED);
                    std::array<uint8_t, 32> zero{};
                    w.writeBytes(zero.data(), zero.size());
                    w.writeU16(static_cast<uint16_t>(sig.size()));
                    w.writeBytes(sig.data(), sig.size());
                } else if (!tokenCopy.empty()) {
                    w.writeU8(AUTH_MODE_REBOOT_TOKEN);
                    sentRebootToken = true;
                    auto tokenBytes = CryptoUtils::fromHex(tokenCopy);
                    if (tokenBytes.size() == 32) {
                        w.writeBytes(tokenBytes.data(), 32);
                    } else {
                        std::array<uint8_t, 32> tb{};
                        std::memcpy(tb.data(), tokenBytes.data(), std::min<size_t>(32, tokenBytes.size()));
                        w.writeBytes(tb.data(), 32);
                    }
                    CryptoUtils::secureZero(tokenCopy.data(), tokenCopy.size());
                    if (!tokenBytes.empty()) CryptoUtils::secureZero(tokenBytes.data(), tokenBytes.size());
                } else if (!password.empty()) {
                    cpace::Key token{};
                    bool ready = CryptoUtils::pbkdf2Sha256(password, challengeSalt.data(), challengeSalt.size(), challengeIterations, token);
                    w.writeU8(AUTH_MODE_CPACE);
                    const std::array<uint8_t, 32> zero{};
                    w.writeBytes(zero.data(), zero.size());
                    w.writeU8(static_cast<uint8_t>(slotCount));
                    for (size_t i = 0; i < slotCount && ready; ++i) {
                        ready = slots[i].start(false, token, remoteId, identity_.deskId(), static_cast<uint8_t>(i), loginSid) &&
                                slots[i].finish(hostShares[i]);
                        if (!ready) break;
                        const cpace::Key tag = slots[i].ownTag();
                        w.writeBytes(slots[i].share().data(), slots[i].share().size());
                        w.writeBytes(tag.data(), tag.size());
                    }
                    CryptoUtils::secureZero(token.data(), token.size());
                    if (!ready) {
                        if (!isReconnecting) {
                            setStatus(ViewerConnectionState::Error, "Couldn't secure the connection. Try again.");
                        }
                        abortHandshake();
                        return false;
                    }
                    hostMustProve = true;
                } else {
                    w.writeU8(AUTH_MODE_NONE);
                    std::array<uint8_t, 32> zero{};
                    w.writeBytes(zero.data(), zero.size());
                }
                writeWirePicture(w, ownPicture());   // trailing field: 1.0 hosts stop reading before it
                if (!sendViewerEncryptedPacket(PacketType::AUTH_RESPONSE, 0, w.buffer().data(), w.buffer().size())) {
                    if (!isReconnecting) {
                        setStatus(ViewerConnectionState::Error, "Couldn't send the sign-in response. Try again.");
                    }
                    abortHandshake();
                    return false;
                }
            }

            // 4. Receive AUTH_WAITING and/or AUTH_RESULT (encrypted)
            while (viewerActive_.load()) {
                if (!answerCame() || !recvFrame(vSock, hdr, payload, &viewerRecvCipher_, &viewerRecvSeq)) {
                    if (!isReconnecting) {
                        setStatus(ViewerConnectionState::Error, "The connection closed before access was granted.");
                    }
                    abortHandshake();
                    return false;
                }
                PacketType pt = static_cast<PacketType>(hdr.type);
                if (pt == PacketType::AUTH_WAITING) {
                    setSocketTimeoutMs(toWinSock(vSock), answerLimitMs = 50000);
                    setStatus(ViewerConnectionState::WaitingApproval,
                              "Waiting for " + remoteHost + " (" + CryptoUtils::formatDeskId(remoteId) + ") to click Accept...");
                    continue;
                }
                if (pt == PacketType::AUTH_CONFIRM && hostMustProve) {
                    ByteReader r(payload);
                    const size_t slot = r.readU8();
                    cpace::Key tag{};
                    r.readBytes(tag.data(), tag.size());
                    if (slot < slotCount && slots[slot].verifyPeerTag(tag)) {
                        std::lock_guard<std::mutex> lock(viewerCipherMutex_);
                        viewerSessionKey_ = cpace::loginSessionKey(viewerSessionKey_, slots[slot].isk(), loginSid);
                        if (viewerCipher_.initialize(viewerSessionKey_, /*isHost=*/false) &&
                            viewerRecvCipher_.initialize(viewerSessionKey_, /*isHost=*/false)) {
                            sasFingerprint = CryptoUtils::sessionFingerprintHex(viewerSessionKey_);
                            hostMustProve = false;
                        }
                    }
                    continue;   // without the proof, no result below lets the session start
                }
                if (pt == PacketType::AUTH_RESULT) {
                    ByteReader r(payload);
                    AuthResultCode code = static_cast<AuthResultCode>(r.readU8());
                    uint8_t perms = r.readU8();
                    std::string msg = r.readString();

                    if (hostMustProve && (code == AuthResultCode::Accepted || code == AuthResultCode::TotpRequired || code == AuthResultCode::TotpInvalid)) {
                        refused = true;   // dialling again would only give a fake host more tries
                        cancelAutoReconnection();   // before "Error" shows
                        setStatus(ViewerConnectionState::Error, "The remote desk couldn't prove that it knows the password. Connection refused.");
                        abortHandshake();
                        return false;
                    }

                    if (code == AuthResultCode::TotpRequired || code == AuthResultCode::TotpInvalid) {
                        setSocketTimeoutMs(toWinSock(vSock), answerLimitMs = 50000);
                        while (viewerActive_.load()) {
                            {   // before the dialog can answer
                                std::lock_guard<std::mutex> lock(viewerTotpMutex_);
                                viewerTotpSubmitted_ = false;
                                viewerTotpCancelled_ = false;
                                viewerTotpCode_.clear();
                            }
                            setStatus(ViewerConnectionState::WaitingTotp,
                                      (code == AuthResultCode::TotpInvalid)
                                          ? "Incorrect code. Try again."
                                          : "Enter the 6-digit two-factor code.");

                            // Wait for user input via modal dialog
                            std::string codeToSend;
                            {
                                std::unique_lock<std::mutex> lock(viewerTotpMutex_);
                                bool signaled = viewerTotpCv_.wait_for(lock, std::chrono::seconds(45), [&]() {
                                    return viewerTotpSubmitted_ || viewerTotpCancelled_ || !viewerActive_.load();
                                });
                                if (!signaled || viewerTotpCancelled_ || !viewerActive_.load()) {
                                    refused = viewerTotpCancelled_;
                                    if (refused) cancelAutoReconnection();   // before "Error" shows
                                    setStatus(ViewerConnectionState::Error, "Two-factor verification was cancelled or timed out.");
                                    abortHandshake();
                                    return false;
                                }
                                codeToSend = viewerTotpCode_;
                            }

                            // Send PacketType::TOTP_VERIFY (encrypted over active AES-GCM session)
                            ByteWriter tw;
                            tw.writeString(codeToSend);
                            if (!sendViewerEncryptedPacket(PacketType::TOTP_VERIFY, 0, tw.buffer().data(), tw.buffer().size())) {
                                setStatus(ViewerConnectionState::Error, "Couldn't send the two-factor code. Try again.");
                                abortHandshake();
                                return false;
                            }

                            // Receive next result packet (encrypted)
                            const bool answered = answerCame() && recvFrame(vSock, hdr, payload, &viewerRecvCipher_, &viewerRecvSeq);
                            {   // cancelled while the code was checked: a right code no longer lets them in
                                std::lock_guard<std::mutex> lock(viewerTotpMutex_);
                                refused = viewerTotpCancelled_;
                            }
                            if (refused) {
                                cancelAutoReconnection();   // before "Error" shows
                                setStatus(ViewerConnectionState::Error, "Two-factor verification was cancelled or timed out.");
                                abortHandshake();
                                return false;
                            }
                            if (!answered) {
                                setStatus(ViewerConnectionState::Error, "The connection closed during two-factor verification.");
                                abortHandshake();
                                return false;
                            }

                            if (static_cast<PacketType>(hdr.type) == PacketType::AUTH_RESULT) {
                                ByteReader r2(payload);
                                code = static_cast<AuthResultCode>(r2.readU8());
                                perms = r2.readU8();
                                msg = r2.readString();

                                if (code == AuthResultCode::Accepted) {
                                    // Successfully verified! Break out and proceed to connected state
                                    break;
                                } else if (code == AuthResultCode::TotpInvalid) {
                                    // Code was wrong, loop again to prompt user with error caption
                                    continue;
                                } else {
                                    // Locked out, rate-limited, or host error
                                    setStatus(ViewerConnectionState::Error, msg.empty() ? "Two-factor verification failed." : msg);
                                    abortHandshake();
                                    return false;
                                }
                            }
                        }
                    }

                    if (code != AuthResultCode::Accepted) {
                        if (sentRebootToken && code == AuthResultCode::InvalidPassword) {
                            autoReconnectingWithToken_.store(false);   // it will not work later either: the password is next
                        }
                        refused = code == AuthResultCode::RejectedByUser;
                        if (refused) cancelAutoReconnection();   // before "Error" shows
                        if (!isReconnecting || refused) {
                            setStatus(ViewerConnectionState::Error, msg.empty() ? "The remote desk refused the connection." : msg,
                                      code != AuthResultCode::InvalidPassword && code != AuthResultCode::ProtocolError);
                        }
                        abortHandshake();
                        return false;
                    }

                    viewerLetIn_.store(true);
                    if (viewerHostKeyVerified_) {
                        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                        viewerSessionHostKey_ = viewerHostPairingKey_;
                    }
                    // Clear handshake timeout once connected; AES-256-GCM cipher is already active.
                    setSocketTimeoutMs(toWinSock(vSock), 0);
                    setSocketSendTimeoutMs(toWinSock(vSock), static_cast<int>(viewerSendTimeoutMs_.load()));

                    // Before "Connected" shows: what is typed from then on is for this host
                    setNotesDesk(SessionTarget::Viewer, remoteId,
                                 viewerHostKeyVerified_ ? ScratchpadManager::DeskKey(viewerHostPairingKey_) : std::nullopt);
                    if (!isReconnecting) startOfClipboardSession();   // before "Connected" shows, as what is copied then is for this host
                    cancelAutoReconnection();   // before "Connected" shows, so it cannot wipe a reboot asked for right after
                    int activeMonIdx = 0;
                    {
                        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                        viewerStats_.state = ViewerConnectionState::Connected;
                        viewerStats_.statusMessage = isReconnecting ? ("Reconnected to " + remoteHost) : ("Connected to " + remoteHost);
                        viewerStats_.reconnectAttempt = 0;
                        viewerStats_.remoteDeskId = remoteId;
                        viewerStats_.remoteHostname = remoteHost;
                        viewerStats_.remoteAddress = resolvedIp + ":" + std::to_string(resolvedPort);
                        viewerStats_.securityFingerprint = sasFingerprint;
                        if (!isReconnecting) {
                            viewerStats_.connectedSinceTickMs = nowTickMs();
                        }
                        viewerStats_.grantedPermissions = perms;
                        viewerStats_.pairedSession = (pairing == ViewerPairingDecision::UsePaired);
                        viewerStats_.hostAllowsNewPairing = hostAdvertisesPairing && (pairFlags & PAIR_FLAG_ALLOW_NEW);
                        viewerStats_.offerPairing = viewerStats_.hostAllowsNewPairing && viewerHostKeyVerified_ &&
                            (perms & PERM_INPUT) != 0 &&
                            !viewerStats_.pairedSession && !identity_.findPairedHost(remoteId);
                        pairingState_.store(PairingRequestState::Idle);
                        activeMonIdx = viewerStats_.activeMonitorIndex;
                    }
                    // Viewer-only engines share one identity across threads; its recents list and save() are unlocked.
                    if (!viewerOnly_.load()) {
                        identity_.addOrUpdateRecentSession(remoteId, remoteHost, targetInput);
                        initViewerAudioPlayback();
                    }
                    syncAudioControl();   // the host learns this viewer's mute and volume now, and again after a reconnect
                    startViewerTunnelMultiplexer();

                    requestVideoSettings(
                        identity_.settings().defaultQuality,
                        activeMonIdx,
                        true,
                        clampTargetFps(identity_.settings().targetFps),
                        identity_.settings().adaptiveFps ? 1 : 0
                    );

                    if (!hostAppVersion.empty()) {
                        auto viewerVer = SemanticVersion::parse(CPP_DESK_VERSION);
                        auto hostVer = SemanticVersion::parse(hostAppVersion);
                        if (viewerVer < hostVer) {
                            localIsOutdated_.store(true);
                            std::function<void(const std::string&, const std::string&)> cb;
                            {
                                std::lock_guard<std::mutex> lk(peerVersionMutex_);
                                cb = onVersionMismatch_;
                            }
                            if (cb) {
                                cb(hostAppVersion, CPP_DESK_VERSION);
                            }
                        } else if (viewerVer > hostVer) {
                            remoteIsOutdated_.store(true);
                            VersionUpgradeNoticePayload notice;
                            notice.senderVersion = CPP_DESK_VERSION;
                            notice.minimumVersion = CPP_DESK_VERSION;
                            notice.downloadUrl = "https://github.com/oocsng/cppdesk/releases/latest";
                            notice.message = "Connected viewer is running CppDesk " + std::string(CPP_DESK_VERSION) + ". Host update recommended.";
                            std::vector<uint8_t> noticeBuf;
                            serializeVersionUpgradeNotice(notice, noticeBuf);
                            sendViewerEncryptedPacket(PacketType::VERSION_UPGRADE_NOTICE, 0, noticeBuf.data(), noticeBuf.size());
                        }
                    }
                    activeVSock = vSock;
                    return true;
                }
            }
        } catch (...) {}

        abortHandshake();
        return false;
    };

    bool isReconnecting = false;

    while (viewerActive_.load() && running_.load()) {
        if (!isReconnecting) {
            if (!doConnectAndAuth(false)) {
                viewerActive_.store(false);
                break;
            }
        } else {
            bool recovered = false;
            uint32_t maxAttempts = rebootPending_.load() ? 40 : 3;
            for (uint32_t attempt = 1; attempt <= maxAttempts && viewerActive_.load() && running_.load(); ++attempt) {
                {
                    std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                    viewerStats_.state = ViewerConnectionState::Reconnecting;
                    viewerStats_.reconnectAttempt = attempt;
                    if (rebootPending_.load()) {
                        viewerStats_.statusMessage = "The remote desk is restarting. Reconnecting (" + std::to_string(attempt) + "/" + std::to_string(maxAttempts) + ")...";
                    } else {
                        viewerStats_.statusMessage = "Connection lost. Reconnecting (attempt " + std::to_string(attempt) + "/3)...";
                    }
                }
                uint32_t backoffMs = rebootPending_.load() ? 2500 : ((attempt == 1) ? 1000 : (attempt == 2) ? 3000 : 5000);
                for (uint32_t waited = 0; waited < backoffMs && viewerActive_.load() && running_.load(); waited += 100) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                if (!viewerActive_.load() || !running_.load()) break;

                if (doConnectAndAuth(true)) {
                    recovered = true;
                    break;
                }
                if (refused) break;
            }

            if (!recovered) {
                if (viewerActive_.load()) {
                    cancelAutoReconnection();
                    if (!refused) setStatus(ViewerConnectionState::Error, "Connection lost. Couldn't reconnect after 3 attempts.");
                    viewerActive_.store(false);
                }
                break;
            }
        }

        uintptr_t vSock = activeVSock;
        if (vSock == ~uintptr_t(0)) break;

        // 5. Connected! Receive encrypted video tiles, cursor updates, clipboard, files, and chat
        uint64_t lastMetricTick = nowTickMs();
        uint64_t lastPingTick = 0, lastClipboardTick = 0, lastFileTick = 0;
        FilePace filePace;
        ClipboardTextSender outgoingText;
        ClipboardTextAssembler incomingText;
        uint32_t framesInWindow = 0;
        uint64_t bytesInWindow = 0;
        bool socketDropped = false;

        auto sendPacketHelper = [&](PacketType pt, const std::vector<uint8_t>& buf) -> bool {
            return sendViewerEncryptedPacket(pt, 0, buf.data(), buf.size());
        };

        try {
            while (viewerActive_.load() && running_.load()) {
                uint64_t now = nowTickMs();

                if (fileManager_.hasActiveTransfers()) lastFileTick = now;
                const bool filesMoving = now - lastFileTick < 2000;
                if (!filesMoving) filePace = {};
                if (now - lastPingTick >= (filesMoving ? 200u : 1000u)) {   // both sides set their file pace by the round trip
                    lastPingTick = now;
                    uint32_t curRtt = 0;
                    {
                        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                        curRtt = viewerStats_.rttMs;
                    }
                    PingPacket pp{ now, curRtt };
                    sendViewerEncryptedPacket(PacketType::PING, 0, &pp, sizeof(pp));
                }

                if (now - lastClipboardTick >= viewerClipboardLookMs_.load()) {
                    lastClipboardTick = now;
                    std::string newClip;
                    if (clipboardSyncEnabled_.load() && clipboardManager_.pollLocalChange(newClip) &&
                        peerCanTakeText(newClip, hostTakesLongText_)) {
                        outgoingText = { std::move(newClip), ++clipboardTextId_, clipboardManager_.copies() };
                    }
                    if (clipboardSyncEnabled_.load()) {
                        clipFileMgr_.pollLocalClipboardFiles([this](PacketType t, const std::vector<uint8_t>& p) {
                            return sendViewerEncryptedPacket(t, 0, p.data(), p.size());
                        }, SessionTarget::Viewer);
                    }
                }

                // Only when it can go out at once: a send that waits for a slow link would hold up the picture
                if (outgoingText.pending() && pieceCanGoOut(toWinSock(vSock))) {
                    uint8_t granted = 0;
                    {
                        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                        granted = viewerStats_.grantedPermissions;
                    }
                    if (auto packet = nextClipboardPacket(outgoingText, granted)) {
                        sendViewerEncryptedPacket(PacketType::CLIPBOARD_TEXT, 0, packet->data(), packet->size());
                    }
                }

                fileManager_.pumpOutgoingChunks(sendPacketHelper, 0, SessionTarget::Viewer);   // cancels go out at once
                for (int sent = 0; sent < filePace.pieces; ++sent) {
                    // A piece that waits for a slow link would hold up the picture, and so would all of them in a row
                    if (!pieceCanGoOut(toWinSock(vSock))) break;
                    pollfd_t arrived{};
                    arrived.fd = toWinSock(vSock);
                    arrived.events = POLLIN;
                    if (sent >= 16 && socketPoll(&arrived, 1, 0) != 0) break;
                    const bool file = fileManager_.pumpOutgoingChunks(sendPacketHelper, 1, SessionTarget::Viewer);
                    const bool sync = fileSyncMgr_.pumpOutgoingSync(sendPacketHelper, 1);
                    if (!file && !sync) break;
                    lastFileTick = now;
                }
                if (fileSyncMgr_.checkTimeout(GetTickCount64())) sendSyncAbort(SessionTarget::Viewer);

                SOCKET ws = toWinSock(vSock);
                if (ws == INVALID_SOCKET) {
                    socketDropped = true;
                    break;
                }

                pollfd_t pfd{};
                pfd.fd = ws;
                pfd.events = POLLIN;
                int sel = socketPoll(&pfd, 1, 20);
                if (sel < 0) {
                    socketDropped = true;
                    break;
                }
                if (sel == 0) continue;

                FrameHeader hdr{};
                std::vector<uint8_t> payload;
                if (!recvFrame(vSock, hdr, payload, &viewerRecvCipher_, &viewerRecvSeq)) {
                    socketDropped = true;
                    break;
                }

                bytesInWindow += sizeof(FrameHeader) + payload.size();
                PacketType pt = static_cast<PacketType>(hdr.type);

                try {
                    ByteReader r(payload);
                    switch (pt) {
                        case PacketType::VIDEO_CONFIG: {
                            int32_t monIdx = r.readI32();
                            int32_t fw = r.readI32();
                            int32_t fh = r.readI32();
                            if (fw < 32 || fw > 8192 || fh < 32 || fh > 8192) {
                                break;
                            }
                            uint16_t mcount = r.readU16();
                            std::vector<MonitorDesc> mons;
                            for (uint16_t i = 0; i < mcount; ++i) {
                                MonitorDesc m;
                                m.index = r.readI32();
                                m.x = r.readI32();
                                m.y = r.readI32();
                                m.width = r.readI32();
                                m.height = r.readI32();
                                m.isPrimary = (r.readU8() != 0);
                                m.name = r.readString();
                                if (r.hasRemaining(1 + 4)) {
                                    m.isVirtual = (r.readU8() != 0);
                                    m.virtualId = r.readU32();
                                }
                                mons.push_back(m);
                            }
                            std::optional<bool> controlsPc;
                            if (r.hasRemaining(1)) controlsPc = r.readU8() != 0;
                            {
                                std::lock_guard<std::mutex> lock(viewerFrameMutex_);


                                std::vector<uint8_t> fresh(static_cast<size_t>(fw) * fh * 4, 0);
                                viewerCanvasBgra_.swap(fresh);
                                viewerCanvasW_ = fw;
                                viewerCanvasH_ = fh;
    
    
                                viewerFullCanvasDirty_ = true;
                                viewerDirtyBounds_ = RECT{0, 0, static_cast<LONG>(fw), static_cast<LONG>(fh)};
                                viewerFrameSeq_++;
                            }
                            {
                                std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                viewerStats_.activeMonitorIndex = monIdx;
                                viewerStats_.monitorCount = std::max<int>(1, static_cast<int>(mons.size()));
                                viewerStats_.monitors = std::move(mons);
                                viewerStats_.hostControlsPc = controlsPc;
                                viewerStats_.frameWidth = fw;
                                viewerStats_.frameHeight = fh;
                            }
                            break;
                        }
                        case PacketType::MONITOR_LIST: {
                            std::vector<MonitorDesc> mons;
                            if (deserializeMonitorList(payload.data(), payload.size(), mons)) {
                                std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                viewerStats_.monitors = std::move(mons);
                                viewerStats_.monitorCount = std::max<int>(1, static_cast<int>(viewerStats_.monitors.size()));
                            }
                            break;
                        }
                        case PacketType::VIRTUAL_DISPLAY_STATUS: {
                            VirtualDisplayStatusPayload status{};
                            if (deserializeVirtualDisplayStatus(payload.data(), payload.size(), status)) {
                                std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                viewerStats_.lastVirtualDisplayStatus = status;
                                if (!status.message.empty()) {
                                    viewerStats_.statusMessage = status.message;
                                }
                            }
                            break;
                        }
                        case PacketType::VIDEO_FRAME_TILES: {
                            uint16_t fw = r.readU16();
                            uint16_t fh = r.readU16();
                            uint16_t tileCount = r.readU16();
                            if (fw < 32 || fw > 8192 || fh < 32 || fh > 8192) break;

                            auto decStart = std::chrono::steady_clock::now();
                            {
                                std::lock_guard<std::mutex> lock(viewerFrameMutex_);
                                bool resChanged = (viewerCanvasW_ != fw || viewerCanvasH_ != fh);
                                if (resChanged) {
    
    
                                    std::vector<uint8_t> fresh(static_cast<size_t>(fw) * fh * 4, 0);
                                viewerCanvasBgra_.swap(fresh);
                                viewerCanvasW_ = fw;
                                viewerCanvasH_ = fh;
    
    
                                    viewerFullCanvasDirty_ = true;
                                    viewerDirtyBounds_ = RECT{0, 0, static_cast<LONG>(fw), static_cast<LONG>(fh)};
                                }
                                if (tileCount > 0) {
                                    thread_local std::vector<TileThreadPool::DecodeTask> decodeTasks;
                                    decodeTasks.clear();
                                    if (decodeTasks.capacity() < tileCount) {
                                        decodeTasks.reserve(tileCount);
                                    }
                                    const size_t maxFramePixels = static_cast<size_t>(fw) * fh;
                                    size_t totalTilePixels = 0;
                                    int minX = fw, minY = fh, maxX = 0, maxY = 0;
                                    for (uint16_t i = 0; i < tileCount; ++i) {
                                        if (!r.hasRemaining(sizeof(TileHeader))) break;
                                        TileHeader th{};
                                        r.readBytes(&th, sizeof(th));
                                        if (!r.hasRemaining(th.dataSize)) break;
                                        const uint8_t* tileDataPtr = r.currentPtr();
                                        r.skip(th.dataSize);

                                        if (th.width == 0 || th.height == 0 ||
                                            th.width > 1024 || th.height > 1024 ||
                                            static_cast<int>(th.x) + th.width > fw ||
                                            static_cast<int>(th.y) + th.height > fh) {
                                            continue;
                                        }
                                        const size_t tilePixels = static_cast<size_t>(th.width) * th.height;
                                        if (tilePixels > maxFramePixels - totalTilePixels) {
                                            continue;
                                        }
                                        totalTilePixels += tilePixels;

                                        TileThreadPool::DecodeTask dt;
                                        dt.rx = th.x;
                                        dt.ry = th.y;
                                        dt.rw = th.width;
                                        dt.rh = th.height;
                                        dt.encoding = static_cast<TileEncoding>(th.encoding);
                                        dt.data = tileDataPtr;
                                        dt.dataSize = th.dataSize;
                                        dt.canvasBgra = viewerCanvasBgra_.data();
                                        dt.canvasW = viewerCanvasW_;
                                        dt.canvasH = viewerCanvasH_;
                                        if (dt.encoding == TileEncoding::Copy) {   // now and in turn: it reads the picture as it was
                                            TileCodec::decodeTileIntoCanvas(dt.rx, dt.ry, dt.rw, dt.rh, dt.encoding, dt.data, dt.dataSize,
                                                                            dt.canvasBgra, dt.canvasW, dt.canvasH);
                                        } else {
                                            decodeTasks.push_back(dt);
                                        }

                                        minX = std::min(minX, static_cast<int>(th.x));
                                        minY = std::min(minY, static_cast<int>(th.y));
                                        maxX = std::max(maxX, static_cast<int>(th.x + th.width));
                                        maxY = std::max(maxY, static_cast<int>(th.y + th.height));
                                    }

                                    // Detect overlapping tiles via sorted-X sweep; decode sequentially if any overlap
                                    // to prevent concurrent writes to the same viewerCanvasBgra_ pixels.
                                    bool hasOverlap = false;
                                    if (decodeTasks.size() > 1) {
                                        thread_local std::vector<size_t> order;
                                        order.resize(decodeTasks.size());
                                        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
                                        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                                            return decodeTasks[a].rx < decodeTasks[b].rx;
                                        });
                                        for (size_t i = 0; i < order.size() && !hasOverlap; ++i) {
                                            const auto& a = decodeTasks[order[i]];
                                            int aRight = static_cast<int>(a.rx) + a.rw;
                                            int aBottom = static_cast<int>(a.ry) + a.rh;
                                            for (size_t j = i + 1; j < order.size(); ++j) {
                                                const auto& b = decodeTasks[order[j]];
                                                if (static_cast<int>(b.rx) >= aRight) break;
                                                int bBottom = static_cast<int>(b.ry) + b.rh;
                                                if (static_cast<int>(a.ry) < bBottom && static_cast<int>(b.ry) < aBottom) {
                                                    hasOverlap = true;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    if (hasOverlap) {
                                        for (const auto& t : decodeTasks) {
                                            TileCodec::decodeTileIntoCanvas(
                                                t.rx, t.ry, t.rw, t.rh,
                                                t.encoding, t.data, t.dataSize,
                                                t.canvasBgra, t.canvasW, t.canvasH);
                                        }
                                    } else {
                                        TileThreadPool::instance().parallelDecode(decodeTasks);
                                    }
                                    if (!resChanged) {
                                        if (viewerFullCanvasDirty_) {
                                            viewerDirtyBounds_ = RECT{0, 0, static_cast<LONG>(fw), static_cast<LONG>(fh)};
                                        } else {
                                            if (maxX > minX && maxY > minY) {
                                                LONG nLeft = static_cast<LONG>(std::clamp(minX, 0, static_cast<int>(fw)));
                                                LONG nTop = static_cast<LONG>(std::clamp(minY, 0, static_cast<int>(fh)));
                                                LONG nRight = static_cast<LONG>(std::clamp(maxX, 0, static_cast<int>(fw)));
                                                LONG nBottom = static_cast<LONG>(std::clamp(maxY, 0, static_cast<int>(fh)));
                                                if (viewerDirtyBounds_.right > viewerDirtyBounds_.left && viewerDirtyBounds_.bottom > viewerDirtyBounds_.top) {
                                                    viewerDirtyBounds_.left = std::min(viewerDirtyBounds_.left, nLeft);
                                                    viewerDirtyBounds_.top = std::min(viewerDirtyBounds_.top, nTop);
                                                    viewerDirtyBounds_.right = std::max(viewerDirtyBounds_.right, nRight);
                                                    viewerDirtyBounds_.bottom = std::max(viewerDirtyBounds_.bottom, nBottom);
                                                } else {
                                                    viewerDirtyBounds_ = RECT{ nLeft, nTop, nRight, nBottom };
                                                }
                                            } else if (viewerDirtyBounds_.right <= viewerDirtyBounds_.left) {
                                                viewerDirtyBounds_ = RECT{0, 0, 0, 0};
                                            }
                                        }
                                    }
                                }
                                viewerFrameSeq_++;
                            }
                            auto decEnd = std::chrono::steady_clock::now();
                            float decMs = std::chrono::duration<float, std::milli>(decEnd - decStart).count();
                            {
                                std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                viewerStats_.decodeLatencyMs = decMs;
                                viewerStats_.deltaTilesCount = tileCount;
                            }

                            std::function<void()> frameCb;
                            {
                                std::lock_guard<std::mutex> lk(onFrameDecodedMutex_);
                                frameCb = onFrameDecoded_;
                            }
                            if (frameCb) {
                                frameCb();
                            }

                            framesInWindow++;
                            uint64_t tNow = nowTickMs();
                            if (tNow - lastMetricTick >= 500) {
                                double sec = static_cast<double>(tNow - lastMetricTick) / 1000.0;
                                std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                viewerStats_.frameWidth = fw;
                                viewerStats_.frameHeight = fh;
                                viewerStats_.fps = static_cast<float>(framesInWindow / sec);
                                viewerStats_.kbps = static_cast<float>((bytesInWindow / 1024.0) / sec);
                                framesInWindow = 0;
                                bytesInWindow = 0;
                                lastMetricTick = tNow;
                            }
                            break;
                        }
                        case PacketType::PERFORMANCE_HUD_METRICS: {
                            PerformanceHudPayload p{};
                            if (deserializePerformanceHud(payload.data(), payload.size(), p)) {
                                std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                viewerStats_.captureLatencyMs = p.captureLatencyMs;
                                viewerStats_.encodeLatencyMs = p.encodeLatencyMs;
                                viewerStats_.deltaTilesCount = p.dirtyTilesCount;
                                if (p.compressionRatio > 0.0f) {
                                    viewerStats_.compressionRatio = p.compressionRatio;
                                }
                            }
                            break;
                        }
                        case PacketType::REMOTE_REBOOT_CONFIRM: {
                            RemoteRebootConfirmPayload c{};
                            if (deserializeRemoteRebootConfirm(payload.data(), payload.size(), c) &&
                                rebootRequested_.exchange(false) && c.accepted) {
                                uint64_t hostDeskId = 0;
                                {
                                    std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                    hostDeskId = viewerStats_.remoteDeskId;
                                }
                                std::lock_guard<std::mutex> lock(rebootTokenMutex_);
                                rebootResumeToken_ = c.resumeTokenHex;
                                rebootResumeDeskId_ = hostDeskId;
                                rebootResumeTargetInput_ = targetInput;
                                autoReconnectingWithToken_.store(!c.resumeTokenHex.empty());
                                rebootPending_.store(true);
                                rebootCountdown_.store(c.countdownSeconds);
                            }
                            break;
                        }
                        case PacketType::CURSOR_UPDATE: {
                            if (r.hasRemaining(sizeof(CursorUpdatePacket))) {
                                CursorUpdatePacket cp{};
                                r.readBytes(&cp, sizeof(cp));
                                float cx = cp.normX;
                                float cy = cp.normY;
                                bool cvis = (cp.visible != 0);
                                {
                                    std::lock_guard<std::mutex> lock(viewerFrameMutex_);
                                    viewerCursor_.normX = cx;
                                    viewerCursor_.normY = cy;
                                    viewerCursor_.visible = cvis;
                                    viewerFrameSeq_++;
                                }
                                {
                                    std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                    viewerStats_.remoteCursor = { cx, cy, cvis };
                                }
                                std::function<void()> frameCb;
                                {
                                    std::lock_guard<std::mutex> lk(onFrameDecodedMutex_);
                                    frameCb = onFrameDecoded_;
                                }
                                if (frameCb) {
                                    frameCb();
                                }
                            }
                            break;
                        }
                        case PacketType::PAIR_RESULT: {
                            if (pairingState_.load() != PairingRequestState::Pending) break;   // nothing was asked
                            bool stored = false;
                            try {
                                PairingKey::PublicKey hostKey{};
                                const bool accepted = r.readU8() != 0;
                                const bool keyLen = r.readU16() == hostKey.size() && r.hasRemaining(hostKey.size());
                                if (accepted && keyLen) {
                                    r.readBytes(hostKey.data(), hostKey.size());
                                    // Only the key this host proved in the handshake is ever stored.
                                    if (viewerHostKeyVerified_ && hostKey == viewerHostPairingKey_) {
                                        uint64_t pairedId = 0;
                                        std::string pairedName;
                                        {
                                            std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                            pairedId = viewerStats_.remoteDeskId;
                                            pairedName = viewerStats_.remoteHostname;
                                        }
                                        identity_.addPairedHost({pairedId, pairedName, hostKey, static_cast<uint64_t>(std::time(nullptr))});
                                        stored = true;
                                    }
                                }
                            } catch (...) {}
                            if (stored) {
                                std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                viewerStats_.offerPairing = false;
                            }
                            pairingState_.store(stored ? PairingRequestState::Paired : PairingRequestState::Refused);
                            break;
                        }
                        case PacketType::PERMISSION_UPDATE: {
                            uint8_t newPerms = r.readU8();
                            if ((newPerms & PERM_FILE_TRANSFER) == 0) {
                                fileSyncMgr_.failSync("The other desk does not allow file transfers.");
                            }
                            std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                            viewerStats_.grantedPermissions = newPerms;
                            break;
                        }
                        case PacketType::PONG: {
                            uint64_t sentTs = r.readU64();
                            uint64_t rtt = nowTickMs() - sentTs;
                            filePace.onRoundTrip(static_cast<uint32_t>(rtt));
                            std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                            viewerStats_.rttMs = static_cast<uint32_t>(rtt);
                            viewerStats_.rttHistory.push_back(static_cast<float>(rtt));
                            if (viewerStats_.rttHistory.size() > 30) {
                                viewerStats_.rttHistory.erase(viewerStats_.rttHistory.begin());
                            }
                            uint8_t effCap = computeAdaptiveFpsCap(
                                viewerStats_.targetFps,
                                viewerStats_.adaptiveFps,
                                viewerStats_.rttMs,
                                0.0f
                            );
                            viewerStats_.effectiveFpsCap = effCap;
                            viewerStats_.networkThrottled = (effCap < viewerStats_.targetFps);
                            break;
                        }
                        case PacketType::CLIPBOARD_TEXT: {
                            std::string txt = incomingText.read(r);
                            if (clipboardSyncEnabled_.load()) {
                                clipboardManager_.applyRemoteClipboard(txt, SessionTarget::Viewer);
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_FILE_LIST: {
                            uint32_t tid = 0;
                            std::vector<VirtualFileEntry> files;
                            // Viewer-only: the host's copied files never take over this PC's clipboard.
                            if (!clipboardSyncEnabled_.load() || ClipboardManager::syncPaused()) {
                                // The peer has replaced the files it listed before: a paste of them ends instead of waiting
                                clipFileMgr_.handleFileCancel(clipFileMgr_.activeTransferId(), 1, SessionTarget::Viewer);
                            } else if (!viewerOnly_.load() && deserializeClipboardFileList(r.currentPtr(), r.remaining(), tid, files)) {
                                clipFileMgr_.handleRemoteFileList(tid, files, [this](PacketType t, const std::vector<uint8_t>& p) {
                                    return sendViewerEncryptedPacket(t, 0, p.data(), p.size());
                                }, SessionTarget::Viewer);
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_FILE_REQUEST: {
                            if (r.hasRemaining(sizeof(ClipboardFileRequestHeader))) {
                                ClipboardFileRequestHeader reqHdr{};
                                r.readBytes(&reqHdr, sizeof(reqHdr));
                                const auto reply = [this](PacketType t, const std::vector<uint8_t>& p) {
                                    return sendViewerEncryptedPacket(t, 0, p.data(), p.size());
                                };
                                if (!clipboardSyncEnabled_.load()) ClipboardFileTransferManager::refuseRequest(reqHdr.transferId, reply);
                                else clipFileMgr_.handleFileRequest(reqHdr.transferId, reqHdr.fileIndex, reqHdr.offset, reqHdr.length,
                                    reply, SessionTarget::Viewer);
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_FILE_CHUNK: {
                            if (r.hasRemaining(sizeof(ClipboardFileChunkHeader))) {
                                ClipboardFileChunkHeader chkHdr{};
                                r.readBytes(&chkHdr, sizeof(chkHdr));
                                if (r.hasRemaining(chkHdr.dataLength)) {
                                    clipFileMgr_.handleFileChunk(chkHdr.transferId, chkHdr.fileIndex, chkHdr.offset,
                                        r.currentPtr(), chkHdr.dataLength, chkHdr.sha256, SessionTarget::Viewer);
                                }
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_FILE_CANCEL: {
                            if (r.hasRemaining(sizeof(ClipboardFileCancelHeader))) {
                                ClipboardFileCancelHeader cnlHdr{};
                                r.readBytes(&cnlHdr, sizeof(cnlHdr));
                                clipFileMgr_.handleFileCancel(cnlHdr.transferId, cnlHdr.reasonCode, SessionTarget::Viewer);
                            }
                            break;
                        }
                        case PacketType::FILE_OFFER: {
                            // Viewer-only (Fleet) engines never accept unsolicited host file drops, and
                            // interactive viewers always save into the sandboxed downloads directory (never Desktop).
                            if (!viewerOnly_.load()) {
                                uint32_t tid = r.readU32();
                                uint64_t fsz = r.readU64();
                                std::string fname = r.readString();
                                // the offer's remote target hint and drop point are ignored: a viewer always saves into the receive dir
                                fileManager_.handleFileOffer(tid, fsz, fname, {}, sendPacketHelper, SessionTarget::Viewer);
                            } else {
                                FileTransferManager::sendRefusal(r.readU32(), sendPacketHelper);
                            }
                            break;
                        }
                        case PacketType::FILE_CHUNK: {
                            if (!viewerOnly_.load()) {
                                uint32_t tid = r.readU32();
                                uint64_t off = r.readU64();
                                uint32_t clen = r.readU32();
                                if (r.hasRemaining(clen)) {
                                    fileManager_.handleFileChunk(tid, off, r.currentPtr(), clen, sendPacketHelper, SessionTarget::Viewer);
                                }
                            }
                            break;
                        }
                        case PacketType::FILE_COMPLETE: {
                            if (!viewerOnly_.load()) {
                                uint32_t tid = r.readU32();
                                std::string sha = r.readString();
                                fileManager_.handleFileComplete(tid, sha, sendPacketHelper, SessionTarget::Viewer);
                            }
                            break;
                        }
                        case PacketType::FILE_CANCEL: {
                            // Viewer-only engines too: they send files, and must learn that one was refused
                            uint32_t tid = r.readU32();
                            const bool refused = r.hasRemaining(1) && r.readU8() == 1;
                            fileManager_.handleFileCancel(tid, refused, SessionTarget::Viewer);
                            break;
                        }
                        case PacketType::CHAT_MESSAGE: {
                            std::string sender = r.readString();
                            std::string msg = r.readString();
                            if (!msg.empty()) {
                                {
                                    std::lock_guard<std::mutex> cl(chatMutex_);
                                    appendChatMessageLocked({ sender, msg, false, nowTickMs() });
                                }
                                unreadChatCount_.fetch_add(1);
                            }
                            break;
                        }
                        case PacketType::CHAT_MEDIA_MESSAGE: {
                            ChatMediaPayload p{};
                            if (deserializeChatMedia(payload.data(), payload.size(), p) &&
                                p.jpegData.size() <= 2 * 1024 * 1024) {
                                {
                                    std::lock_guard<std::mutex> cl(chatMutex_);
                                    appendChatMessageLocked({ p.senderName, p.captionText, false, p.timestampMs, true, std::move(p.jpegData), p.imgWidth, p.imgHeight });
                                }
                                unreadChatCount_.fetch_add(1);
                            }
                            break;
                        }
                        case PacketType::AUDIO_STREAM_CHUNK: {
                            if (!viewerOnly_.load()) enqueueViewerAudioChunk(payload.data(), payload.size());
                            break;
                        }
                        case PacketType::VOICE_INTERCOM_CHUNK: {
                            handleIncomingVoiceChunk(payload.data(), payload.size(), SessionTarget::Viewer);
                            break;
                        }
                        case PacketType::PRIVACY_MODE_TOGGLE: {
                            if (payload.size() >= sizeof(PrivacyModePayload)) {
                                PrivacyModePayload ack{};
                                std::memcpy(&ack, payload.data(), sizeof(ack));
                                viewerPrivacyModeActive_.store(ack.enable != 0);
                                {
                                    std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                    viewerStats_.privacyModeEngaged = (ack.enable != 0);
                                    ++viewerStats_.privacyAnswers;
                                }
                            }
                            break;
                        }
                        case PacketType::SYSTEM_DIAGNOSTICS: {
                            SystemDiagnosticsPayload diag;
                            if (deserializeSystemDiagnostics(payload.data(), payload.size(), diag)) {
                                std::lock_guard<std::mutex> lk(diagnosticsMutex_);
                                latestDiagnostics_ = std::move(diag);
                            }
                            break;
                        }
                        case PacketType::TUNNEL_DATA: {
                            if (payload.size() >= sizeof(TunnelDataHeader)) {
                                TunnelDataHeader tdh{};
                                std::memcpy(&tdh, payload.data(), sizeof(tdh));
                                const uint8_t* tdata = payload.data() + sizeof(tdh);
                                size_t tlen = payload.size() - sizeof(tdh);
                                if (tlen > 0) {
                                    std::lock_guard<std::mutex> lk(tunnelMutex_);
                                    auto it = viewerTunnels_.find(tdh.tunnelId);
                                    if (it != viewerTunnels_.end()) {
                                        size_t sentNow = 0;
                                        enqueueTunnelWriteLocked(it->second, tdata, tlen, sentNow);
                                        if (sentNow > 0) {
                                            uint32_t rId = it->second.ruleId;
                                            for (auto& r : tunnelRules_) {
                                                if (r.ruleId == rId) {
                                                    r.bytesTransferredIn += sentNow;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            break;
                        }
                        case PacketType::TUNNEL_CLOSE: {
                            if (payload.size() >= sizeof(TunnelCloseHeader)) {
                                TunnelCloseHeader tch{};
                                std::memcpy(&tch, payload.data(), sizeof(tch));
                                std::lock_guard<std::mutex> lk(tunnelMutex_);
                                auto it = viewerTunnels_.find(tch.tunnelId);
                                if (it != viewerTunnels_.end()) {
                                    closeTunnelAfterFlushLocked(it->second);
                                }
                            }
                            break;
                        }
                        case PacketType::TERMINAL_DATA: {
                            if (payload.size() >= sizeof(TerminalDataHeader)) {
                                TerminalDataHeader tdh{};
                                std::memcpy(&tdh, payload.data(), sizeof(tdh));
                                const char* ttext = reinterpret_cast<const char*>(payload.data() + sizeof(tdh));
                                size_t tlen = payload.size() - sizeof(tdh);
                                if (tlen > 0) {
                                    std::lock_guard<std::mutex> lk(terminalMutex_);
                                    if (terminalLines_.empty()) {
                                        terminalLines_.push_back("");
                                    }
                                    constexpr size_t kMaxTerminalLineBytes = 4096;
                                    for (size_t i = 0; i < tlen; ++i) {
                                        char ch = ttext[i];
                                        if (ch == '\r') {
                                            continue;
                                        }
                                        if (ch == '\n') {
                                            terminalLines_.push_back("");
                                            if (terminalLines_.size() > 500) {
                                                terminalLines_.erase(terminalLines_.begin());
                                            }
                                        } else {
                                            if (terminalLines_.back().size() >= kMaxTerminalLineBytes) {
                                                terminalLines_.push_back("");
                                                if (terminalLines_.size() > 500) {
                                                    terminalLines_.erase(terminalLines_.begin());
                                                }
                                            }
                                            terminalLines_.back() += ch;
                                        }
                                    }
                                }
                            }
                            break;
                        }
                        case PacketType::WHITEBOARD_PACKET: {
                            AnnotationStroke stroke{};
                            if (WhiteboardManager::deserializeStroke(payload.data(), payload.size(), stroke)) {
                                whiteboardMgr_.applyRemoteStroke(stroke);
                            }
                            break;
                        }
                        case PacketType::SYNC_SCAN_RESP: {
                            SyncScanRespPayload resp;
                            if (deserializeSyncScanResp(payload.data(), payload.size(), resp)) {
                                fileSyncMgr_.handleScanResp(resp);
                                fileSyncMgr_.generateDiffPlan();
                            }
                            break;
                        }
                        case PacketType::SYNC_HASH_RESP: {
                            SyncHashRespPayload resp;
                            if (deserializeSyncHashResp(payload.data(), payload.size(), resp)) {
                                fileSyncMgr_.handleHashResp(resp);
                            }
                            break;
                        }
                        case PacketType::SYNC_DELTA_BLOCK: {
                            SyncDeltaBlockPayload block;
                            if (deserializeSyncDeltaBlock(payload.data(), payload.size(), block)) {
                                fileSyncMgr_.handleDeltaBlock(block);
                            }
                            break;
                        }
                        case PacketType::SYNC_STATUS_UPDATE: {
                            SyncStatusUpdatePayload status;
                            if (deserializeSyncStatusUpdate(payload.data(), payload.size(), status)) {
                                fileSyncMgr_.handleStatusUpdate(status);
                            }
                            break;
                        }
                        case PacketType::SYNC_ACTION_RESP: {
                            SyncActionRespPayload resp;
                            if (deserializeSyncActionResp(payload.data(), payload.size(), resp)) {
                                fileSyncMgr_.handleActionResp(resp);
                            }
                            break;
                        }
                        case PacketType::VERSION_UPGRADE_NOTICE: {
                            VersionUpgradeNoticePayload notice;
                            if (deserializeVersionUpgradeNotice(payload.data(), payload.size(), notice)) {
                                std::function<void(const VersionUpgradeNoticePayload&)> cb;
                                {
                                    std::lock_guard<std::mutex> lk(peerVersionMutex_);
                                    cb = onVersionUpgradeNotice_;
                                }
                                if (cb) {
                                    cb(notice);
                                }
                            }
                            break;
                        }
                        case PacketType::SCRATCHPAD_UPDATE:
                            handleScratchpadPacket(viewerNotesDesk_.load(), payload);
                            break;
                        case PacketType::COMMAND_PALETTE_OUTPUT: {
                            CommandPaletteOutputPayload outPayload{};
                            if (deserializeCommandPaletteOutput(payload.data(), payload.size(), outPayload)) {
                                std::function<void(const CommandPaletteOutputPayload&)> cb;
                                {
                                    std::lock_guard<std::mutex> lk(commandPaletteCbMutex_);
                                    cb = onCommandPaletteOutput_;
                                }
                                if (cb) cb(outPayload);
                            }
                            break;
                        }
                        case PacketType::PROCESS_LAUNCH_RESP: {
                            ProcessLaunchRespPayload resp{};
                            if (deserializeProcessLaunchResp(payload.data(), payload.size(), resp)) {
                                std::lock_guard<std::mutex> lk(processLaunchMutex_);
                                latestProcessLaunchResp_ = std::move(resp);
                                hasNewProcessLaunchResp_ = true;
                            }
                            break;
                        }
                        case PacketType::FILE_BROWSER_LIST_RESP: {
                            FileBrowserListRespPayload resp{};
                            if (deserializeFileBrowserListResp(payload.data(), payload.size(), resp)) {
                                std::lock_guard<std::mutex> lk(fileBrowserMutex_);
                                latestRemoteFileList_ = std::move(resp);
                                hasNewRemoteFileList_ = true;
                            }
                            break;
                        }
                        case PacketType::FILE_BROWSER_ACTION_RESP: {
                            FileBrowserActionRespPayload resp{};
                            if (deserializeFileBrowserActionResp(payload.data(), payload.size(), resp)) {
                                std::lock_guard<std::mutex> lk(fileBrowserMutex_);
                                latestRemoteFileAction_ = std::move(resp);
                                hasNewRemoteFileAction_ = true;
                            }
                            break;
                        }
                        case PacketType::PROFILE_PICTURE:
                            if (auto pic = readWirePicture(r)) {
                                uint64_t hostDeskId = 0;
                                {
                                    std::lock_guard<std::mutex> lock(viewerStatsMutex_);
                                    hostDeskId = viewerStats_.remoteDeskId;
                                }
                                storePeerPicture(hostDeskId, *pic);
                            }
                            break;
                        case PacketType::DISCONNECT:
                            // The host may say why it ended the session (an older host sends nothing).
                            if (!payload.empty()) {
                                try {
                                    const std::string why = r.readString();
                                    if (!why.empty()) setStatus(ViewerConnectionState::Error, why);
                                } catch (...) {}
                            }
                            viewerActive_.store(false);
                            break;
                        default:
                            break;
                    }
                } catch (...) {}
            }
        } catch (...) {}

        fileSyncMgr_.failSync("The connection ended.");
        viewerEncrypted_.store(false);
        viewerSock_.store(~uintptr_t(0));
        closeWinSock(activeVSock);
        {
            std::lock_guard<std::mutex> lock(viewerCipherMutex_);
            viewerCipher_.reset();
            viewerRecvCipher_.reset();
        }
        {
            std::lock_guard<std::mutex> lk(peerVersionMutex_);
            remotePeerAppVersion_.clear();
            hostTakesLongText_.store(false);
        }
        localIsOutdated_.store(false);
        remoteIsOutdated_.store(false);
        // The host forgot its half of these with the connection, so a reconnect cannot carry them on
        fileManager_.abortActiveTransfers(SessionTarget::Viewer);
        clipFileMgr_.reset(SessionTarget::Viewer);

        if (socketDropped && viewerActive_.load() && running_.load()) {
            isReconnecting = true;
            viewerPrivacyModeActive_.store(false);   // the host ends it with the link
            continue;
        } else {
            break;
        }
    }

    viewerEncrypted_.store(false);
    viewerSock_.store(~uintptr_t(0));
    closeWinSock(activeVSock);
    shutdownViewerAudioPlayback();
    stopViewerTunnelMultiplexer();
    viewerPrivacyModeActive_.store(false);
    whiteboardMgr_.clearAllStrokes();
    {
        std::lock_guard<std::mutex> lock(viewerCipherMutex_);
        viewerCipher_.reset();
        viewerRecvCipher_.reset();
        CryptoUtils::secureZero(viewerSessionKey_.data(), viewerSessionKey_.size());
    }
    viewerActive_.store(false);
    fileManager_.abortActiveTransfers(SessionTarget::Viewer);
    clipboardManager_.endOfSession(SessionTarget::Viewer);
    {
        std::lock_guard<std::mutex> lock(viewerStatsMutex_);
        if (viewerStats_.state != ViewerConnectionState::Error) {
            viewerStats_.state = ViewerConnectionState::Disconnected;
            viewerStats_.statusMessage = "Session ended.";
        }
    }
}

} // namespace cppdesk
