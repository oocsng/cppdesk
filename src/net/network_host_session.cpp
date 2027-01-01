#include "network_internal.hpp"
#include "frame_pacer.hpp"
#include "../core/cpace.hpp"
#if defined(_WIN32)
#include "../control/windows_service_manager.hpp"
#endif
#include "../capture/virtual_display_manager.hpp"
#include "../capture/screen_blank_manager.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cppdesk {

using namespace net_detail;

namespace {

void executeRemoteSystemAction(SystemActionType action) {
    InputInjector::executeSystemAction(action);
}

// After a refusal, before the close: on Windows a packet that reaches a closed socket wipes the answer the viewer has
// not read yet. Waits for the viewer to close, but not for one that stays or keeps sending: the accept loop calls this.
void finishRefusal(uintptr_t clientSock) {
    const SOCKET s = toWinSock(clientSock);
    const uint64_t end = nowTickMs() + 500;
    char unread[4096];
    for (uint64_t now = nowTickMs(); now < end; now = nowTickMs()) {
        pollfd_t pfd{};
        pfd.fd = s;
        pfd.events = POLLIN;
        if (socketPoll(&pfd, 1, static_cast<int>(end - now)) <= 0 || recv(s, unread, sizeof(unread), 0) <= 0) break;
    }
    shutdown(s, SD_SEND);   // not earlier: a relay closes the viewer's end as soon as this one is done
}

// Every version since 1.0.1 shows this text when it comes instead of the challenge
void sendRefusal(uintptr_t clientSock, AuthResultCode code, const std::string& text) {
    ByteWriter w;
    w.writeU8(static_cast<uint8_t>(code));
    w.writeU8(0);
    w.writeString(text);
    std::mutex m;
    NetworkEngine::sendFrame(clientSock, PacketType::AUTH_RESULT, 0, w.buffer().data(), w.buffer().size(), m);
    finishRefusal(clientSock);
}

} // namespace

void net_detail::refuseBusy(uintptr_t clientSock) {
    sendRefusal(clientSock, AuthResultCode::HostBusy, "Host is already in an active remote session.");
    closeWinSock(clientSock);
}

#if defined(_WIN32)
RemoteRebootConfirmPayload makeRebootConfirm(uint64_t viewerId, uint32_t countdownSeconds, uint8_t permissions,
                                             const std::atomic<uint8_t>& livePermissions) {
    RemoteRebootConfirmPayload confirm{};
    confirm.accepted = true;
    confirm.countdownSeconds = countdownSeconds;
    confirm.resumeTokenHex = WindowsServiceManager::generateRebootTokenHex();
    if (!WindowsServiceManager::saveRebootToken(confirm.resumeTokenHex, viewerId, 600, permissions)) confirm.resumeTokenHex.clear();
    if (permissions & ~livePermissions.load()) {   // one was taken away while the token was being written
        WindowsServiceManager::clearRebootToken();
        confirm.resumeTokenHex.clear();
    }
    confirm.message = "Host reboot scheduled";
    return confirm;
}
#endif

// ---------------- Host Session Server ----------------

PendingIncomingRequest NetworkEngine::pendingIncomingRequest() const {
    std::lock_guard<std::mutex> lock(approvalMutex_);
    return pendingReq_;
}

void NetworkEngine::respondToIncomingRequest(bool accept, uint8_t permissions) {
    {
        std::lock_guard<std::mutex> lock(approvalMutex_);
        if (!pendingReq_.active) return;
        approvalDecided_ = true;
        approvalAccepted_ = accept;
        approvalPermissions_ = permissions;
        pendingReq_.active = false;
    }
    approvalCv_.notify_all();
}

void NetworkEngine::setAutoAcceptIncoming(bool autoAccept, uint8_t defaultPerms) {
    autoAcceptIncoming_.store(autoAccept);
    autoAcceptPerms_.store(defaultPerms);
}

HostSessionStatus NetworkEngine::hostSessionStatus() const {
    std::lock_guard<std::mutex> lock(hostStatusMutex_);
    return hostStatus_;
}

void NetworkEngine::updateHostSessionPermissions(uint8_t newPermissions) {
    if (newPermissions & ~hostLivePermissions_.load() & PERM_CLIPBOARD) startOfClipboardSession();   // what was copied before stays here
    [[maybe_unused]] const uint8_t removed = hostLivePermissions_.exchange(newPermissions) & ~newPermissions;
#if defined(_WIN32)
    if (removed) WindowsServiceManager::clearRebootToken();   // it would bring them back after the restart
#endif
    {
        std::lock_guard<std::mutex> lock(hostStatusMutex_);
        hostStatus_.permissions = newPermissions;
    }
    ByteWriter w;
    w.writeU8(newPermissions);
    sendHostEncryptedPacket(PacketType::PERMISSION_UPDATE, 0, w.buffer().data(), w.buffer().size());

    if ((newPermissions & PERM_FILE_TRANSFER) == 0) {
        fileManager_.refuseIncoming(SessionTarget::Host, [this](PacketType t, const std::vector<uint8_t>& p) {
            return sendHostEncryptedPacket(t, 0, p.data(), p.size());
        });
    }
    if ((newPermissions & PERM_INPUT) == 0) {
        {
            std::lock_guard<std::mutex> privacyLock(hostPrivacyMutex_);
            if (isHostPrivacyModeActive()) {
                setHostPrivacyMode(false);
                tellViewerPrivacyOff();
            }
        }
        if (hostMicLive_.load()) stopVoiceIntercom(SessionTarget::Host);
        {
            // The viewer's own key-up and button-up are refused from here on.
            std::lock_guard<std::mutex> sinkLock(hostKeySinkMutex_);
            if (hostKeySink_) hostKeySink_(0, false);
            else InputInjector::releaseAllModifiers();
        }
        std::vector<uint32_t> revokedTunnels;
        {
            std::lock_guard<std::mutex> lk(tunnelMutex_);
            for (const auto& kv : hostTunnels_) {
                revokedTunnels.push_back(kv.first);
            }
        }
        stopHostTerminal();
        stopHostTunnelProxy();
        for (uint32_t tid : revokedTunnels) {
            TunnelCloseHeader tch{};
            tch.tunnelId = tid;
            tch.reasonCode = 2; // Forbidden
            ByteWriter cw;
            cw.writeBytes(&tch, sizeof(tch));
            sendHostEncryptedPacket(PacketType::TUNNEL_CLOSE, 0, cw.buffer().data(), cw.buffer().size());
        }
    }
}

void NetworkEngine::tellViewerPrivacyOff() {
    PrivacyModeConfigPayload ack{};
    ack.enable = 0;
    ack.acknowledge = 1;
    ack.blankMode = static_cast<uint8_t>(ScreenBlankManager::instance().currentBlankMode());
    sendHostEncryptedPacket(PacketType::PRIVACY_MODE_TOGGLE, 0, &ack, sizeof(ack));
}

void NetworkEngine::endHostSession() {
    hostLivePermissions_.store(0);   // a token being written right now is dropped by makeRebootConfirm
#if defined(_WIN32)
    WindowsServiceManager::clearRebootToken();
#endif
    disconnectHostClient();
}

void NetworkEngine::disconnectHostClient() {
    {
        const GoodbyeLimit limit(activeHostClientSock_.load());
        stopVoiceIntercom(SessionTarget::Host);
    }
    displayManager_.restoreResolution();
    clipFileMgr_.reset(SessionTarget::Host);
    // The goodbye goes first: the session's threads cut the link as soon as they see the session ending
    if (const uintptr_t live = activeHostClientSock_.load(); live != ~uintptr_t(0) && hostEncrypted_.load()) {
        const GoodbyeLimit limit(live);
        std::lock_guard<std::mutex> lock(hostCipherMutex_);
        if (hostEncrypted_.load() && hostCipher_.isInitialized()) {
            sendFrame(live, PacketType::DISCONNECT, 0, nullptr, 0, hostSendMutex_,
                      &hostCipher_, &hostSendSeq_);
        }
        hostEncrypted_.store(false);
    }
    uintptr_t cs = activeHostClientSock_.exchange(~uintptr_t(0));
    if (cs != ~uintptr_t(0)) {
        hostEncrypted_.store(false);
        socket_t sock = toSocket(cs);
        if (sock != INVALID_SOCKET_VAL) {
            // The host session thread exclusively owns closing clientSock after its worker threads join.
            socket_shutdown(sock);
        }
    }
    respondToIncomingRequest(false, 0);   // before the join: the session thread may be waiting for this answer
    {
        std::lock_guard<std::mutex> lk(hostSessionThreadMutex_);
        if (hostSessionThread_.joinable()) {
            if (std::this_thread::get_id() != hostSessionThread_.get_id()) {
                hostSessionThread_.join();
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(hostStatusMutex_);
        hostStatus_ = HostSessionStatus{};
    }
}

bool NetworkEngine::tryStartHostSession(uintptr_t clientSock, std::string clientIp) {
    if (!running_.load()) return false;
    uintptr_t expected = ~uintptr_t(0);
    if (!activeHostClientSock_.compare_exchange_strong(expected, clientSock)) {
        return false;
    }
    std::lock_guard<std::mutex> slk(hostSessionThreadMutex_);
    if (!running_.load()) {
        uintptr_t cur = clientSock;
        activeHostClientSock_.compare_exchange_strong(cur, ~uintptr_t(0));
        return false;
    }
    try {
        if (hostSessionThread_.joinable()) {
            hostSessionThread_.join();
        }
        hostSessionThread_ = std::thread(&NetworkEngine::runHostSession, this, clientSock, std::move(clientIp));
    } catch (...) {
        uintptr_t cur = clientSock;
        activeHostClientSock_.compare_exchange_strong(cur, ~uintptr_t(0));
        return false;
    }
    return true;
}

void NetworkEngine::hostAcceptLoop() {
    while (running_.load()) {
        SOCKET ls = toWinSock(hostListenSock_.load());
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
        std::string clientIp = ipStr;

        uintptr_t clientSock = fromWinSock(cs);

        // Enforce per-IP brute-force lockout before spawning session thread
        if (isIpRateLimited(clientIp)) {
            ByteWriter w;
            w.writeU8(static_cast<uint8_t>(AuthResultCode::RateLimited));
            w.writeU8(0);
            w.writeString("Too many failed attempts. Try again in 60 seconds.");
            std::mutex m;
            sendFrame(clientSock, PacketType::AUTH_RESULT, 0, w.buffer().data(), w.buffer().size(), m);
            finishRefusal(clientSock);
            closeWinSock(clientSock);
            continue;
        }

        if (!tryStartHostSession(clientSock, clientIp)) refuseBusy(clientSock);
    }
}

void NetworkEngine::runHostSession(uintptr_t clientSock, std::string clientIp) {
    hostSessionGen_.fetch_add(1);
    hostEncrypted_.store(false);
    setNotesDesk(SessionTarget::Host, 0);

    auto cleanup = [&]() {
        stopHostAudioCapture();
        voiceOpenFailed_.store(false);
        if (hostMicLive_.exchange(false)) {   // the viewer's voice opened the microphone: it closes with the session
            voiceIntercom_.stopCapture();
            voiceIntercom_.stopPlayback();
        }
        ScreenBlankManager::instance().setEmergencyWakeCallback(nullptr);
        ScreenBlankManager::instance().disengageBlanking();
        ScreenBlankManager::wakeDisplays();
        stopHostTerminal();
        stopHostTunnelProxy();
        whiteboardMgr_.hideHostOverlay();
        whiteboardMgr_.clearAllStrokes();
        displayManager_.restoreResolution();
        InputInjector::releaseAllModifiers();
        fileManager_.abortActiveTransfers(SessionTarget::Host);
        clipFileMgr_.reset(SessionTarget::Host);
        clipboardManager_.endOfSession(SessionTarget::Host);
        hostEncrypted_.store(false);
        {
            std::lock_guard<std::mutex> lock(hostCipherMutex_);
            hostCipher_.reset();
            hostRecvCipher_.reset();
            CryptoUtils::secureZero(hostSessionKey_.data(), hostSessionKey_.size());
        }
        {
            uintptr_t expected = clientSock;
            activeHostClientSock_.compare_exchange_strong(expected, ~uintptr_t(0));
            closeWinSock(clientSock);
        }
        {
            std::lock_guard<std::mutex> lock(approvalMutex_);
            pendingReq_.active = false;
        }
        {
            std::lock_guard<std::mutex> lock(hostStatusMutex_);
            hostStatus_ = HostSessionStatus{};
        }
        {
            std::lock_guard<std::mutex> lk(peerVersionMutex_);
            remotePeerAppVersion_.clear();
            viewerTakesLongText_.store(false);
        }
        localIsOutdated_.store(false);
        remoteIsOutdated_.store(false);
        VirtualDisplayManager::instance().destroyAllSessionDisplays();
        if (!viewerActive_.load()) clipboardManager_.history().clear();   // it goes with the last session
    };

    if (activeHostClientSock_.load() != clientSock || !running_.load()) {
        cleanup();
        return;
    }

    try {
        // Until the login is through the caller is a stranger holding the only session: little time, little memory
        setSocketTimeoutMs(toWinSock(clientSock), static_cast<int>(loginTimeoutMs_.load()));
        constexpr size_t kMaxLoginPayload = 64 * 1024;   // a profile picture and some names
        const auto loginDeadline = [this] { return nowTickMs() + loginTimeoutMs_.load(); };

        // Initialize Ephemeral ECDH (NIST P-256) for forward secrecy
        EcdhKeyExchange hostEcdh;
        if (!hostEcdh.initialize() || hostEcdh.localPublicKey().empty()) {
            cleanup();
            return;
        }

        // 1. Receive HELLO
        FrameHeader hdr{};
        std::vector<uint8_t> handshakePayload;
        if (!recvFrame(clientSock, hdr, handshakePayload, nullptr, nullptr, kMaxLoginPayload, loginDeadline()) || static_cast<PacketType>(hdr.type) != PacketType::HELLO) {
            cleanup();
            return;
        }

        ByteReader helloReader(handshakePayload);
        uint16_t protoVer = helloReader.readU16();
        uint64_t viewerId = helloReader.readU64();
        std::string viewerHostname = helloReader.readString();
        std::vector<uint8_t> viewerPubBlob;
        if (helloReader.hasRemaining(2)) {
            uint16_t pubLen = helloReader.readU16();
            if (helloReader.hasRemaining(pubLen)) {
                viewerPubBlob = helloReader.readBytesVector(pubLen);
            }
        }
        std::string viewerAppVersion;
        if (helloReader.hasRemaining(2)) {
            viewerAppVersion = helloReader.readString();
        }
        {
            std::lock_guard<std::mutex> lk(peerVersionMutex_);
            remotePeerAppVersion_ = viewerAppVersion;
            viewerTakesLongText_.store(peerTakesLongClipboardText(viewerAppVersion));
        }
        if (protoVer != PROTOCOL_VERSION || viewerPubBlob.empty()) {
            if (protoVer != PROTOCOL_VERSION) {
                sendRefusal(clientSock, AuthResultCode::ProtocolError, std::string("The remote desk has CppDesk ") + CPP_DESK_VERSION +
                            (protoVer < PROTOCOL_VERSION ? ". Update CppDesk on this PC to connect." : ", which is too old. Update it to connect."));
            }
            cleanup();
            return;
        }

        // 2. Send AUTH_CHALLENGE (including Host Ephemeral ECDH Public Key and PBKDF2 params)
        std::array<uint8_t, 32> nonce{};
        if (!CryptoUtils::randomBytes(nonce.data(), nonce.size())) {
            cleanup();
            return;
        }
        std::array<uint8_t, 16> challengeSalt{};
        uint32_t challengeIterations = CryptoUtils::kDefaultPbkdf2Iterations;
        identity_.getAuthKdfParams(challengeSalt, challengeIterations);
        std::array<cpace::LoginSlot, cpace::kMaxLoginSlots> slots;
        size_t slotCount = 0;
        cpace::Bytes loginSid;

        {
            ByteWriter w;
            w.writeU64(identity_.deskId());
            w.writeString(identity_.wireName());
            w.writeBytes(nonce.data(), nonce.size());
            w.writeU8(identity_.unattendedEnabled() ? 1 : 0);
            w.writeU16(static_cast<uint16_t>(hostEcdh.localPublicKey().size()));
            if (!hostEcdh.localPublicKey().empty()) {
                w.writeBytes(hostEcdh.localPublicKey().data(), hostEcdh.localPublicKey().size());
            }
            w.writeString(CPP_DESK_VERSION);
            w.writeU8(AUTH_CAP_CPACE | AUTH_CAP_PAIRING);
            // Signed over this session (nonce + both ECDH keys) so a pinned viewer knows it reached the real PC.
            const PairingKey& pk = identity_.pairingKey();
            PairingKey::Signature hostSig{};
            pk.sign(CryptoUtils::pairingTranscript('H', identity_.deskId(), viewerId, nonce,
                                                   hostEcdh.localPublicKey(), viewerPubBlob), hostSig);
            w.writeU8(identity_.settings().allowPairing ? PAIR_FLAG_ALLOW_NEW : 0);
            w.writeU16(static_cast<uint16_t>(pk.publicKey().size()));
            w.writeBytes(pk.publicKey().data(), pk.publicKey().size());
            w.writeU16(static_cast<uint16_t>(hostSig.size()));
            w.writeBytes(hostSig.data(), hostSig.size());
            w.writeBytes(challengeSalt.data(), challengeSalt.size());
            w.writeU32(challengeIterations);
            // The shares cover all of the above and the HELLO, so a change to either on the way fails the login
            loginSid = cpace::loginSessionId(handshakePayload, w.buffer().data(), w.buffer().size());
            if (!isIpRateLimited(clientIp)) {   // a relayed caller that is locked out costs no key derivation
                auto tokens = identity_.loginTokens(challengeSalt, challengeIterations);
                bool started = tokens.size() <= slots.size();
                for (size_t i = 0; i < tokens.size() && started; ++i)
                    started = slots[i].start(true, tokens[i], identity_.deskId(), viewerId, static_cast<uint8_t>(i), loginSid);
                slotCount = tokens.size();
                for (auto& t : tokens) CryptoUtils::secureZero(t.data(), t.size());
                if (!started) {
                    cleanup();
                    return;
                }
            }
            w.writeU8(static_cast<uint8_t>(slotCount));
            for (size_t i = 0; i < slotCount; ++i) w.writeBytes(slots[i].share().data(), slots[i].share().size());
            if (!sendFrame(clientSock, PacketType::AUTH_CHALLENGE, 0, w.buffer().data(), w.buffer().size(), hostSendMutex_)) {
                cleanup();
                return;
            }
        }

        // Derive ECDH session key and enable AES-256-GCM before receiving AUTH_RESPONSE, reboot tokens, or TOTP codes.
        if (!hostEcdh.computeSharedSessionKey(
                viewerPubBlob.data(), viewerPubBlob.size(),
                identity_.deskId(), viewerId, nonce, hostSessionKey_) ||
            !CryptoUtils::isUsableKey(hostSessionKey_)) {
            cleanup();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(hostCipherMutex_);
            if (!hostCipher_.initialize(hostSessionKey_, /*isHost=*/true) ||
                !hostRecvCipher_.initialize(hostSessionKey_, /*isHost=*/true)) {
                cleanup();
                return;
            }
            hostSendSeq_ = 0;
            hostLetIn_.store(false);
            hostEncrypted_.store(true);
        }
        uint64_t hostRecvSeq = 0;

        // 3. Receive AUTH_RESPONSE (encrypted)
        if (!recvFrame(clientSock, hdr, handshakePayload, &hostRecvCipher_, &hostRecvSeq, kMaxLoginPayload, loginDeadline()) ||
            static_cast<PacketType>(hdr.type) != PacketType::AUTH_RESPONSE) {
            cleanup();
            return;
        }

        ByteReader authReader(handshakePayload);
        uint8_t hasPassword = authReader.readU8();
        std::array<uint8_t, 32> clientDigest{};
        authReader.readBytes(clientDigest.data(), clientDigest.size());
        PairingKey::Signature viewerSig{};
        const bool sigPresent = hasPassword == AUTH_MODE_PAIRED &&
            authReader.hasRemaining(2 + viewerSig.size()) && authReader.readU16() == viewerSig.size();
        if (sigPresent) authReader.readBytes(viewerSig.data(), viewerSig.size());
        std::array<cpace::Point, cpace::kMaxLoginSlots> viewerShares{};
        std::array<cpace::Key, cpace::kMaxLoginSlots> viewerTags{};
        const size_t answered = hasPassword == AUTH_MODE_CPACE ? authReader.readU8() : 0;
        for (size_t i = 0; i < answered && i < slotCount; ++i) {
            authReader.readBytes(viewerShares[i].data(), viewerShares[i].size());
            authReader.readBytes(viewerTags[i].data(), viewerTags[i].size());
        }
        const auto viewerPicture = readWirePicture(authReader);   // after the mode fields; 1.0 viewers send none

        // Relayed sessions share clientIp == "Relay-Bridge", so they share one lockout. viewerId is chosen by the
        // peer, so keying on it would let an attacker dodge the lockout with a fresh id per guess.
        const std::string& rateKey = clientIp;

        bool accepted = false;
        bool pairedLogin = false;
        uint8_t grantedPerms = PERM_ALL;
        AuthResultCode resultCode = AuthResultCode::RejectedByUser;
        std::string resultMsg;

        if (isIpRateLimited(rateKey)) {
            accepted = false;
            resultCode = AuthResultCode::RateLimited;
            resultMsg = "Too many failed attempts. Try again in 60 seconds.";
        } else if (hasPassword == AUTH_MODE_REBOOT_TOKEN) {
            std::string tokenHex = CryptoUtils::toHex(clientDigest.data(), clientDigest.size());
#if defined(_WIN32)
            if (WindowsServiceManager::validateAndConsumeRebootToken(tokenHex, viewerId, &grantedPerms)) {
#else
            if (false) {
#endif
                recordAuthResultForIp(rateKey, true);
                accepted = true;
                resultCode = AuthResultCode::Accepted;
                resultMsg = "Authenticated via Reboot Resume Token";
            } else {
                recordAuthResultForIp(rateKey, false);
                accepted = false;
                resultCode = AuthResultCode::InvalidPassword;
                resultMsg = "Couldn't reconnect automatically after the restart. Connect with a password.";
            }
            CryptoUtils::secureZero(tokenHex.data(), tokenHex.size());
        } else if (hasPassword == AUTH_MODE_PAIRED) {
            // Must stay before the password branch: a paired login never falls through to password checks.
            const auto peer = identity_.findPairedViewer(viewerId);
            const bool pairedOk = sigPresent && peer && !viewerPubBlob.empty() &&
                PairingKey::verify(peer->publicKey,
                                   CryptoUtils::pairingTranscript('V', identity_.deskId(), viewerId, nonce,
                                                                  hostEcdh.localPublicKey(), viewerPubBlob),
                                   viewerSig);
            recordAuthResultForIp(rateKey, pairedOk);
            if (pairedOk) {
                accepted = true;
                pairedLogin = true;
                grantedPerms = identity_.settings().defaultPermissions;
                resultCode = AuthResultCode::Accepted;
                resultMsg = "Authenticated via pairing";
            } else {
                accepted = false;
                resultCode = AuthResultCode::InvalidPassword;
                resultMsg = "This PC is not paired with the host.";
            }
        } else if (hasPassword == AUTH_MODE_CPACE) {
            size_t matched = slotCount;
            for (size_t i = 0; i < slotCount && answered == slotCount; ++i)
                if (slots[i].finish(viewerShares[i]) && slots[i].verifyPeerTag(viewerTags[i])) matched = i;
            if (matched < slotCount) {
                // The viewer proved the password. Prove it back, then go on with keys that need the password to make.
                ByteWriter proof;
                const cpace::Key tag = slots[matched].ownTag();
                proof.writeU8(static_cast<uint8_t>(matched));
                proof.writeBytes(tag.data(), tag.size());
                if (!sendHostEncryptedPacket(PacketType::AUTH_CONFIRM, 0, proof.buffer().data(), proof.buffer().size())) {
                    cleanup();
                    return;
                }
                bool rekeyed = false;
                {
                    std::lock_guard<std::mutex> lock(hostCipherMutex_);
                    hostSessionKey_ = cpace::loginSessionKey(hostSessionKey_, slots[matched].isk(), loginSid);
                    rekeyed = hostCipher_.initialize(hostSessionKey_, /*isHost=*/true) &&
                              hostRecvCipher_.initialize(hostSessionKey_, /*isHost=*/true);
                }
                if (!rekeyed) {   // outside the lock, which cleanup takes
                    cleanup();
                    return;
                }
                if (identity_.settings().totpEnabled && !identity_.totpManager().isConfigured()) {
                    // The key is gone (a config from another PC): no code can be right, and letting the caller in would turn it off
                    accepted = false;
                    resultCode = AuthResultCode::RejectedByUser;
                    resultMsg = "The remote desk can't read its two-factor key. Set up two-factor authentication on it again.";
                } else if (identity_.settings().totpEnabled) {
                    // Host requires Two-Factor Authentication (encrypted over active AES-GCM session)
                    bool totpVerified = false;
                    int totpAttempts = 0;
                    const int maxTotpAttempts = 3;

                    // Send initial AUTH_RESULT with TotpRequired (encrypted)
                    {
                        ByteWriter w;
                        w.writeU8(static_cast<uint8_t>(AuthResultCode::TotpRequired));
                        w.writeU8(0);
                        w.writeString("Two-factor code required");
                        if (!sendHostEncryptedPacket(PacketType::AUTH_RESULT, 0, w.buffer().data(), w.buffer().size())) {
                            cleanup();
                            return;
                        }
                    }

                    // Set 45-second socket timeout for TOTP verification
                    setSocketTimeoutMs(toWinSock(clientSock), 45000);

                    while (totpAttempts < maxTotpAttempts && running_.load()) {
                        if (!recvFrame(clientSock, hdr, handshakePayload, &hostRecvCipher_, &hostRecvSeq, kMaxLoginPayload, nowTickMs() + 45000)) {
                            recordAuthResultForIp(rateKey, false);
                            cleanup();
                            return;
                        }
                        if (static_cast<PacketType>(hdr.type) != PacketType::TOTP_VERIFY) {
                            recordAuthResultForIp(rateKey, false);
                            cleanup();
                            return;
                        }

                        ByteReader totpReader(handshakePayload);
                        std::string codeStr = totpReader.readString();
                        uint64_t currentUnixTime = static_cast<uint64_t>(std::time(nullptr));

                        if (identity_.totpManager().verifyCode(codeStr, currentUnixTime, 1)) {
                            totpVerified = true;
                            break;
                        } else {
                            totpAttempts++;
                            recordAuthResultForIp(rateKey, false);
                            if (isIpRateLimited(rateKey)) {
                                break;
                            }
                            if (totpAttempts < maxTotpAttempts) {
                                ByteWriter w;
                                w.writeU8(static_cast<uint8_t>(AuthResultCode::TotpInvalid));
                                w.writeU8(0);
                                w.writeString("Incorrect two-factor code. Try again.");
                                if (!sendHostEncryptedPacket(PacketType::AUTH_RESULT, 0, w.buffer().data(), w.buffer().size())) {
                                    cleanup();
                                    return;
                                }
                            }
                        }
                    }

                    if (totpVerified) {
                        recordAuthResultForIp(rateKey, true);
                        accepted = true;
                        grantedPerms = identity_.settings().defaultPermissions;
                        resultCode = AuthResultCode::Accepted;
                        resultMsg = "Authenticated via Unattended Password and TOTP 2FA";
                    } else {
                        accepted = false;
                        resultCode = isIpRateLimited(rateKey) ? AuthResultCode::RateLimited : AuthResultCode::InvalidPassword;
                        resultMsg = (resultCode == AuthResultCode::RateLimited)
                            ? "Too many failed attempts. Try again in 60 seconds."
                            : "Two-factor verification failed.";
                    }
                } else {
                    // Standard unattended access without 2FA
                    recordAuthResultForIp(rateKey, true);
                    accepted = true;
                    grantedPerms = identity_.settings().defaultPermissions;
                    resultCode = AuthResultCode::Accepted;
                    resultMsg = "Authenticated via password";
                }
            } else {
                recordAuthResultForIp(rateKey, false);
                accepted = false;
                resultCode = isIpRateLimited(rateKey) ? AuthResultCode::RateLimited : AuthResultCode::InvalidPassword;
                resultMsg = (resultCode == AuthResultCode::RateLimited)
                    ? "Too many failed attempts. Try again in 60 seconds."
                    : "Incorrect password or code.";
            }
        } else if (hasPassword != AUTH_MODE_NONE) {
            recordAuthResultForIp(rateKey, false);
            accepted = false;
            resultCode = AuthResultCode::ProtocolError;
            resultMsg = "Unsupported authentication mode";
        } else if (autoAcceptIncoming_.load() || identity_.settings().autoAcceptIncoming) {
            accepted = true;
            grantedPerms = identity_.settings().defaultPermissions;
            resultCode = AuthResultCode::Accepted;
            resultMsg = "Accepted automatically";
        } else {
            // Interactive approval via UI popup modal!
            setSocketTimeoutMs(toWinSock(clientSock), 0);
            sendHostEncryptedPacket(PacketType::AUTH_WAITING, 0, nullptr, 0);

            {
                std::lock_guard<std::mutex> lock(approvalMutex_);
                pendingReq_.active = true;
                pendingReq_.callerDeskId = viewerId;
                pendingReq_.callerHostname = viewerHostname;
                pendingReq_.callerIp = clientIp;
                pendingReq_.proposedPermissions = identity_.settings().defaultPermissions;
                pendingReq_.callerPicture = viewerPicture.value_or(std::vector<uint8_t>{});
                approvalDecided_ = false;
                approvalAccepted_ = false;
                approvalPermissions_ = identity_.settings().defaultPermissions;
            }

            {
                std::unique_lock<std::mutex> lock(approvalMutex_);
                approvalCv_.wait_for(lock, std::chrono::seconds(45), [&]() {
                    return approvalDecided_ || !running_.load() || activeHostClientSock_.load() == ~uintptr_t(0);
                });
                pendingReq_.active = false;
                if (approvalDecided_ && approvalAccepted_) {
                    accepted = true;
                    grantedPerms = approvalPermissions_;
                    resultCode = AuthResultCode::Accepted;
                    resultMsg = "Accepted by Host user";
                } else {
#if defined(_WIN32)
                    // Declined by the user, not a timeout or the app closing for the restart.
                    if (approvalDecided_ && running_.load()) WindowsServiceManager::clearRebootToken();
#endif
                    accepted = false;
                    resultCode = AuthResultCode::RejectedByUser;
                    resultMsg = "The request was declined or timed out.";
                }
            }
        }

        // 4. Send AUTH_RESULT (encrypted)
        if (accepted) startOfClipboardSession();   // before the viewer knows: what is copied from then on is for this session
        {
            ByteWriter w;
            w.writeU8(static_cast<uint8_t>(resultCode));
            w.writeU8(grantedPerms);
            w.writeString(resultMsg);
            if (!sendHostEncryptedPacket(PacketType::AUTH_RESULT, 0, w.buffer().data(), w.buffer().size())) {
                cleanup();
                return;
            }
        }

        if (!accepted) {
            finishRefusal(clientSock);
            cleanup();
            return;
        }
        hostLetIn_.store(true);   // after the answer, which must be the first thing the viewer reads

        // From here the reader watches for a viewer that vanished; this timeout covers one that stops mid-packet.
        const uint32_t idleLimitMs = hostIdleTimeoutMs_.load();
        setSocketTimeoutMs(toWinSock(clientSock), static_cast<int>(idleLimitMs));
        setSocketSendTimeoutMs(toWinSock(clientSock), static_cast<int>(hostSendTimeoutMs_.load()));
        noticeDeadPeer(toWinSock(clientSock));
        std::string sasFingerprint = CryptoUtils::sessionFingerprintHex(hostSessionKey_);

        hostLivePermissions_.store(grantedPerms);
        hostDiagnosticsStreamActive_.store(false);   // the last viewer's request is not this one's
        {
            std::lock_guard<std::mutex> lock(hostStatusMutex_);
            hostStatus_.active = true;
            hostStatus_.viewerDeskId = viewerId;
            hostStatus_.viewerHostname = viewerHostname;
            hostStatus_.viewerIp = clientIp;
            hostStatus_.permissions = grantedPerms;
            hostStatus_.connectedSinceTickMs = nowTickMs();
            hostStatus_.securityFingerprint = sasFingerprint;
            hostStatus_.viewerAppVersion = viewerAppVersion;
            hostStatus_.paired = pairedLogin;
        }
        if (viewerPicture) storePeerPicture(viewerId, *viewerPicture);
        {
            ByteWriter w;
            writeWirePicture(w, ownPicture());
            sendHostEncryptedPacket(PacketType::PROFILE_PICTURE, 0, w.buffer().data(), w.buffer().size());
        }
        const auto pairedViewer = pairedLogin ? identity_.findPairedViewer(viewerId) : std::nullopt;
        setNotesDesk(SessionTarget::Host, viewerId, pairedViewer ? ScratchpadManager::DeskKey(pairedViewer->publicKey) : std::nullopt);

        // Auto-provision virtual display if host is headless
        if (identity_.settings().autoVirtualDisplay && VirtualDisplayManager::isHostHeadless()) {
            VirtualDisplayManager::instance().ensureHeadlessDisplay(1920, 1080, 60);
        }

        // Register emergency wake callback for local physical interruptions
        ScreenBlankManager::instance().setEmergencyWakeCallback([this]() {
            std::lock_guard<std::mutex> privacyLock(hostPrivacyMutex_);
            tellViewerPrivacyOff();
        });

        // 5. Initialize ScreenCapturer & send encrypted VIDEO_CONFIG
        ScreenCapturer capturer;
        capturer.setAutoHeadless(identity_.settings().autoVirtualDisplay);
        capturer.setRestoreToken(shareHub_.restoreToken());
        uint64_t appliedCloakGen = privacyCloakGen_.load(std::memory_order_acquire);
        applyPrivacyCloakConfig(capturer.privacyCloak());
#if defined(__APPLE__)
        // The screen stream carries the Mac's sound; a source supplied by a test replaces it.
        if (!sourceFactory_) capturer.setSoundSink([this](const int16_t* pcm, size_t frames) { sendHostSoundChunk(pcm, frames); });
#endif
        shareHub_.setNotice({});   // the last session's notice is old news
        struct ShareNoticeReset {   // the notice belongs to this session, except a share that was refused or ended: the host keeps seeing why
            wayland::ShareHub& hub;
            ~ShareNoticeReset() { if (!wayland::isShareEnd(hub.notice().state)) hub.setNotice({}); }
        } shareNoticeReset{shareHub_};
        capturer.enumerateMonitors();
        capturer.selectMonitor(0);

        auto videoConfig = [&]() -> std::vector<uint8_t> {
            MonitorDesc cur = capturer.currentMonitor();
            const auto& monitors = capturer.monitors();
            ByteWriter w;
            w.writeI32(cur.index);
            w.writeI32(cur.width);
            w.writeI32(cur.height);
            w.writeU16(static_cast<uint16_t>(monitors.size()));
            for (const auto& m : monitors) {
                w.writeI32(m.index);
                w.writeI32(m.x);
                w.writeI32(m.y);
                w.writeI32(m.width);
                w.writeI32(m.height);
                w.writeU8(m.isPrimary ? 1 : 0);
                w.writeString(m.name);
                w.writeU8(m.isVirtual ? 1 : 0);
                w.writeU32(m.virtualId);
            }
            // Last, where 1.0.4 viewers never look: whether this PC can lock, restart and blank itself (Windows only).
#if defined(_WIN32)
            w.writeU8(1);
#else
            w.writeU8(0);
#endif
            return w.takeBuffer();
        };

        auto broadcastMonitorList = [&]() -> bool {
            std::vector<uint8_t> monPayload;
            serializeMonitorList(capturer.enumerateMonitors(), monPayload);
            return sendHostEncryptedPacket(PacketType::MONITOR_LIST, 0, monPayload.data(), monPayload.size());
        };

        if (const auto cfg = videoConfig(); !sendHostEncryptedPacket(PacketType::VIDEO_CONFIG, 0, cfg.data(), cfg.size())) {
            cleanup();
            return;
        }

        hostAudioSuspended_.store(false);   // a new session starts with sound, whatever the last viewer chose
        startHostAudioCapture();
        if (grantedPerms & PERM_INPUT) {
            startHostTerminal(false);
            startHostTunnelProxy();
        }

        std::atomic<bool> sessionAlive{true};
        std::atomic<uint8_t> requestedQuality{static_cast<uint8_t>(identity_.settings().defaultQuality)};
        std::atomic<uint8_t> requestedTargetFps{clampTargetFps(identity_.settings().targetFps)};
        std::atomic<bool> adaptiveFpsEnabled{identity_.settings().adaptiveFps};
        std::atomic<uint32_t> hostMeasuredRttMs{0};
        std::atomic<bool> newRoundTrip{false};
        std::atomic<int> requestedMonitor{0};
        std::atomic<bool> forceKeyframeFlag{true};
        std::atomic<float> avgSendMs{4.0f};
        std::atomic<bool> monitorListRequested{false};
        std::atomic<bool> sendBusy{false};
        std::atomic<uint64_t> lastPeerSignMs{nowTickMs()};   // last time the viewer sent something or made room for more
        MonitorDesc currentMonDesc = capturer.currentMonitor();
        std::mutex monDescMutex;

        struct HostOutboxItem {
            PacketType type;
            uint8_t flags;
            std::vector<uint8_t> payload;
            bool isVideoTile = false;
        };

        std::mutex outboxMutex;
        std::condition_variable outboxCv;
        std::deque<HostOutboxItem> outbox;
        size_t outboxBytes = 0;
        std::vector<std::vector<uint8_t>> outboxBufferPool; // Recycled payload buffers
        uint64_t totalBytesSent = 0;
        constexpr size_t MAX_OUTBOX_ITEMS = 256;
        constexpr size_t MAX_OUTBOX_BYTES = 16 * 1024 * 1024;

        auto enqueueHostPacketMove = [&](PacketType pt, uint8_t flags, std::vector<uint8_t>&& payload, bool isVideo) {
            std::lock_guard<std::mutex> lk(outboxMutex);
            if (!sessionAlive.load()) return;
            const bool coalescableTelemetry =
                (pt == PacketType::PERFORMANCE_HUD_METRICS || pt == PacketType::CURSOR_UPDATE);
            if (coalescableTelemetry) {
                for (auto it = outbox.begin(); it != outbox.end(); ++it) {
                    if (it->type == pt) {
                        outboxBytes -= it->payload.size();
                        outbox.erase(it);
                        break;
                    }
                }
            }
            if (outbox.size() >= MAX_OUTBOX_ITEMS || outboxBytes + payload.size() > MAX_OUTBOX_BYTES) {
                if (isVideo || coalescableTelemetry) {
                    if (isVideo) forceKeyframeFlag.store(true);   // its tiles would not be sent again
                    return;
                }
                // Non-droppable packets cannot queue further; peer is stalled, tear down the session.
                sessionAlive.store(false);
                outboxCv.notify_all();
                return;
            }
            outboxBytes += payload.size();
            outbox.push_back({ pt, flags, std::move(payload), isVideo });
            outboxCv.notify_one();
        };

        auto enqueueHostPacketRaw = [&](PacketType pt, uint8_t flags, const void* data, size_t size, bool isVideo) {
            std::vector<uint8_t> payload;
            {
                std::lock_guard<std::mutex> lk(outboxMutex);
                if (!outboxBufferPool.empty()) {
                    payload = std::move(outboxBufferPool.back());
                    outboxBufferPool.pop_back();
                }
            }
            payload.resize(size);
            if (size > 0 && data) {
                std::memcpy(payload.data(), data, size);
            }
            enqueueHostPacketMove(pt, flags, std::move(payload), isVideo);
        };

        auto enqueueHostPacket = [&](PacketType pt, uint8_t flags, const std::vector<uint8_t>& payload, bool isVideo) {
            enqueueHostPacketRaw(pt, flags, payload.data(), payload.size(), isVideo);
        };

        auto sendPacketHelper = [&](PacketType pt, const std::vector<uint8_t>& buf) -> bool {
            enqueueHostPacket(pt, 0, buf, false);
            return true;
        };

        std::condition_variable syncCv;

        auto endSession = [&]() {
            {
                std::lock_guard<std::mutex> lk(outboxMutex);   // or the send worker could miss the wake-up
                sessionAlive.store(false);
            }
            hostEncrypted_.store(false);
            outboxCv.notify_all();
            syncCv.notify_all();
            // Wake readerThread and sendWorkerThread without closing yet; cleanup() closes clientSock once after joins.
            uintptr_t expected = clientSock;
            activeHostClientSock_.compare_exchange_strong(expected, ~uintptr_t(0));
            socket_shutdown(toSocket(clientSock));
        };
        // For an exception on the way: a thread left joinable would end the app, and one not told to stop would never join.
        struct ScopedThreadJoiner {
            std::thread& t;
            std::function<void()> stop;
            ~ScopedThreadJoiner() {
                if (t.joinable()) {
                    try { stop(); t.join(); } catch (...) {}
                }
            }
        };

        // Stage 3: Dedicated Network Send Worker Thread (Option 3A)
        std::thread sendWorkerThread([&]() {
            while (sessionAlive.load() && running_.load()) {
                HostOutboxItem item;
                {
                    std::unique_lock<std::mutex> lock(outboxMutex);
                    outboxCv.wait(lock, [&]() {
                        return !sessionAlive.load() || !running_.load() || !outbox.empty();
                    });
                    if (!sessionAlive.load() || !running_.load()) break;
                    item = std::move(outbox.front());
                    outboxBytes -= item.payload.size();
                    outbox.pop_front();
                }

                uint64_t sendT0 = nowTickMs();
                sendBusy.store(true);
                if (!sendHostEncryptedPacket(item.type, item.flags, item.payload.data(), item.payload.size())) {
                    sessionAlive.store(false);
                    break;
                }
                if (nowTickMs() - sendT0 > 500) lastPeerSignMs.store(nowTickMs());   // it had to wait, and the viewer drained it
                sendBusy.store(false);

                totalBytesSent += item.payload.size();

                if (item.isVideoTile) {
                    float sendDur = static_cast<float>(nowTickMs() - sendT0);
                    float cur = avgSendMs.load();
                    avgSendMs.store(cur * 0.78f + sendDur * 0.22f);
                }

                // Recycle payload buffer back to outboxBufferPool to avoid heap allocator thrashing
                if (item.payload.capacity() >= 256) {
                    item.payload.clear();
                    std::lock_guard<std::mutex> lock(outboxMutex);
                    if (outboxBufferPool.size() < 4) {
                        outboxBufferPool.push_back(std::move(item.payload));
                    }
                }
            }
        });
        ScopedThreadJoiner joinSend{sendWorkerThread, endSession};

        // Folder sync has its own worker, so a long scan or hash never holds up input. This manager belongs to the
        // session: it knows only settings().syncFolder, never a folder this desk picked as a viewer.
        FileSyncManager hostSyncMgr;
        hostSyncMgr.setKeepGoing([&]() {
            return sessionAlive.load() && running_.load() && (hostLivePermissions_.load() & PERM_FILE_TRANSFER) != 0;
        });
        std::mutex syncMutex;
        std::deque<std::pair<PacketType, std::vector<uint8_t>>> syncQueue;
        constexpr size_t MAX_SYNC_QUEUE = 128;   // a viewer keeps less than this on its way (MAX_UNANSWERED_BYTES)
        std::thread syncThread([&]() {
            while (sessionAlive.load() && running_.load()) {
                std::pair<PacketType, std::vector<uint8_t>> item;
                bool haveItem = false;
                {
                    std::unique_lock<std::mutex> lock(syncMutex);
                    syncCv.wait_for(lock, std::chrono::milliseconds(100), [&]() { return !sessionAlive.load() || !syncQueue.empty(); });
                    if (!syncQueue.empty()) {
                        item = std::move(syncQueue.front());
                        syncQueue.pop_front();
                        haveItem = true;
                    }
                }
                try {
                    const bool allowed = (hostLivePermissions_.load() & PERM_FILE_TRANSFER) != 0;
                    const std::string folder = allowed ? identity_.settings().syncFolder : std::string();
                    hostSyncMgr.setHostFolder(folder,
                        !allowed ? "The other desk does not allow file transfers." :
                        folder.empty() ? "The other desk has not chosen a shared sync folder." : "", sendPacketHelper);
                    if (haveItem) hostSyncMgr.serveHost(item.first, item.second, sendPacketHelper);
                } catch (...) {}
            }
        });
        ScopedThreadJoiner joinSync{syncThread, endSession};

        auto watchedVirtualId = [&]() {
            std::lock_guard<std::mutex> ml(monDescMutex);
            return currentMonDesc.virtualId;
        };

        // Spawn reader thread for low-latency encrypted input/control handling on Host
        std::thread readerThread([&]() {
            FrameHeader rhdr{};
            std::vector<uint8_t> rpay;
            ClipboardTextAssembler incomingText;
            while (sessionAlive.load() && running_.load()) {
                pollfd_t pfd{};
                pfd.fd = toWinSock(clientSock);
                pfd.events = POLLIN;
                if (socketPoll(&pfd, 1, 500) == 0) {
                    // Every viewer pings once a second, except while it is busy reading one large packet from us.
                    if (!sendBusy.load() && lastPeerSignMs.load() + idleLimitMs < nowTickMs()) {
                        sessionAlive.store(false);
                        break;
                    }
                    continue;
                }
                lastPeerSignMs.store(nowTickMs());
                if (!recvFrame(clientSock, rhdr, rpay, &hostRecvCipher_, &hostRecvSeq)) {
                    sessionAlive.store(false);
                    break;
                }

                PacketType rpt = static_cast<PacketType>(rhdr.type);
                uint8_t perms = hostLivePermissions_.load();
                // The file browser does what someone at the desk could, so it needs mouse and keyboard as well
                const bool mayBrowse = (perms & PERM_FILE_TRANSFER) && (perms & PERM_INPUT);

                try {
                    ByteReader r(rpay);
                    switch (rpt) {
                        case PacketType::PING: {
                            uint64_t ts = r.readU64();
                            if (r.hasRemaining(4)) {
                                hostMeasuredRttMs.store(r.readU32());
                                newRoundTrip.store(true);
                            }
                            sendHostEncryptedPacket(PacketType::PONG, 0, &ts, sizeof(ts));
                            break;
                        }
                        case PacketType::INPUT_MOUSE_MOVE: {
                            if (perms & PERM_INPUT) {
                                float nx = r.readF32();
                                float ny = r.readF32();
                                MonitorDesc md;
                                {
                                    std::lock_guard<std::mutex> ml(monDescMutex);
                                    md = currentMonDesc;
                                }
                                InputInjector::injectMouseMove(nx, ny, md);
                            }
                            break;
                        }
                        case PacketType::INPUT_MOUSE_BUTTON: {
                            if (perms & PERM_INPUT) {
                                uint8_t btn = r.readU8();
                                uint8_t isDown = r.readU8();
                                float nx = r.readF32();
                                float ny = r.readF32();
                                MonitorDesc md;
                                {
                                    std::lock_guard<std::mutex> ml(monDescMutex);
                                    md = currentMonDesc;
                                }
                                std::lock_guard<std::mutex> sinkLock(hostKeySinkMutex_);
                                if ((hostLivePermissions_.load() & PERM_INPUT) == 0) break;   // taken away while this was on its way
                                if (hostKeySink_) hostKeySink_(btn == 3 ? 4 : btn, isDown != 0);   // VK_LBUTTON, VK_RBUTTON, VK_MBUTTON
                                else InputInjector::injectMouseButton(static_cast<MouseButtonId>(btn), isDown != 0, nx, ny, md);
                            }
                            break;
                        }
                        case PacketType::INPUT_MOUSE_WHEEL: {
                            if (perms & PERM_INPUT) {
                                int32_t dy = r.readI32();
                                int32_t dx = r.readI32();
                                InputInjector::injectMouseWheel(dy, dx);
                            }
                            break;
                        }
                        case PacketType::INPUT_KEY_EVENT: {
                            if (perms & PERM_INPUT) {
                                uint16_t vk = r.readU16();
                                uint16_t sc = r.readU16();
                                uint8_t isDown = r.readU8();
                                uint8_t isExt = r.readU8();
                                std::lock_guard<std::mutex> sinkLock(hostKeySinkMutex_);
                                if ((hostLivePermissions_.load() & PERM_INPUT) == 0) break;   // taken away while this was on its way
                                if (hostKeySink_) hostKeySink_(vk, isDown != 0);
                                else InputInjector::injectKeyEvent(vk, sc, isDown != 0, isExt != 0);
                            }
                            break;
                        }
                        case PacketType::INPUT_RELEASE_ALL: {
                            if (perms & PERM_INPUT) {
                                std::lock_guard<std::mutex> sinkLock(hostKeySinkMutex_);
                                if (hostKeySink_) hostKeySink_(0, false);
                                else InputInjector::releaseAllModifiers();
                            }
                            break;
                        }
                        case PacketType::SYSTEM_ACTION: {
                            if (perms & PERM_INPUT) {
                                uint8_t act = r.readU8();
                                executeRemoteSystemAction(static_cast<SystemActionType>(act));
                            }
                            break;
                        }
                        case PacketType::REMOTE_REBOOT_REQUEST: {
                            RemoteRebootRequestPayload req{};
                            if ((perms & PERM_INPUT) && deserializeRemoteRebootRequest(r.currentPtr(), r.remaining(), req)) {
#if defined(_WIN32)
                                const RemoteRebootConfirmPayload confirm = makeRebootConfirm(viewerId, req.countdownSeconds, perms, hostLivePermissions_);

                                std::vector<uint8_t> cBuf;
                                serializeRemoteRebootConfirm(confirm, cBuf);
                                sendHostEncryptedPacket(PacketType::REMOTE_REBOOT_CONFIRM, 0, cBuf.data(), cBuf.size());

                                WindowsServiceManager::initiateHostReboot(req.countdownSeconds, req.rebootMode != 0);
#else
                                RemoteRebootConfirmPayload failConfirm{};
                                failConfirm.accepted = false;
                                failConfirm.message = "The remote desk doesn't support remote restart";
                                std::vector<uint8_t> cBuf;
                                serializeRemoteRebootConfirm(failConfirm, cBuf);
                                sendHostEncryptedPacket(PacketType::REMOTE_REBOOT_CONFIRM, 0, cBuf.data(), cBuf.size());
#endif
                            } else {
                                RemoteRebootConfirmPayload failConfirm{};
                                failConfirm.accepted = false;
                                failConfirm.message = "Permission denied or invalid payload";
                                std::vector<uint8_t> cBuf;
                                serializeRemoteRebootConfirm(failConfirm, cBuf);
                                sendHostEncryptedPacket(PacketType::REMOTE_REBOOT_CONFIRM, 0, cBuf.data(), cBuf.size());
                            }
                            break;
                        }
                        case PacketType::VIRTUAL_DISPLAY_CMD: {
                            VirtualDisplayCmdPayload cmd{};
                            if (deserializeVirtualDisplayCmd(rpay.data(), rpay.size(), cmd)) {
                                VirtualDisplayStatusPayload status{};
                                status.displayId = cmd.displayId;
                                status.width = cmd.width;
                                status.height = cmd.height;
                                status.refreshRate = cmd.refreshRate;
                                status.isVirtual = 1;
                                status.isHeadlessFallback = 0;
                                status.driverBackend = 0;

                                if ((perms & PERM_INPUT) == 0) {
                                    status.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::PermissionDenied);
                                    status.message = "Virtual displays need mouse and keyboard permission";
                                    std::vector<uint8_t> stBytes;
                                    serializeVirtualDisplayStatus(status, stBytes);
                                    sendHostEncryptedPacket(PacketType::VIRTUAL_DISPLAY_STATUS, 0, stBytes.data(), stBytes.size());
                                    break;
                                }

                                if (cmd.cmd == static_cast<uint8_t>(VirtualDisplayCmdType::Create)) {
                                    uint32_t newId = 0;
                                    bool ok = VirtualDisplayManager::instance().createVirtualDisplay(
                                        cmd.width, cmd.height, cmd.refreshRate,
                                        (cmd.flags & 0x01) != 0,
                                        &newId
                                    );
                                    if (ok) {
                                        status.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::Success);
                                        status.displayId = newId;
                                        VirtualDisplayInfo vinfo;
                                        if (VirtualDisplayManager::instance().getDisplayInfo(newId, vinfo)) {
                                            status.driverBackend = static_cast<uint8_t>(vinfo.backend);
                                            status.width = vinfo.width;
                                            status.height = vinfo.height;
                                            status.refreshRate = vinfo.refreshRate;
                                        }
                                        status.message = "Virtual display added";
                                    } else {
                                        status.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::FailedGeneric);
                                        status.message = "Couldn't create the virtual display";
                                    }
                                } else if (cmd.cmd == static_cast<uint8_t>(VirtualDisplayCmdType::Destroy)) {
                                    bool ok = VirtualDisplayManager::instance().destroyVirtualDisplay(cmd.displayId);
                                    if (ok) {
                                        status.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::Success);
                                        status.message = "Virtual display removed";
                                        if (watchedVirtualId() == cmd.displayId) {
                                            requestedMonitor.store(0);
                                            forceKeyframeFlag.store(true);
                                        }
                                    } else {
                                        status.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::NotFound);
                                        status.message = "Virtual display not found";
                                    }
                                } else if (cmd.cmd == static_cast<uint8_t>(VirtualDisplayCmdType::SetMode)) {
                                    bool ok = VirtualDisplayManager::instance().setVirtualDisplayMode(
                                        cmd.displayId, cmd.width, cmd.height, cmd.refreshRate
                                    );
                                    if (ok) {
                                        status.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::Success);
                                        status.message = "Virtual display mode updated";
                                        if (watchedVirtualId() == cmd.displayId) {
                                            forceKeyframeFlag.store(true);
                                        }
                                    } else {
                                        status.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::NotFound);
                                        status.message = "Virtual display not found";
                                    }
                                }

                                std::vector<uint8_t> stBytes;
                                serializeVirtualDisplayStatus(status, stBytes);
                                sendHostEncryptedPacket(PacketType::VIRTUAL_DISPLAY_STATUS, 0, stBytes.data(), stBytes.size());
                                monitorListRequested.store(true);   // the main loop owns the capturer and the list
                            }
                            break;
                        }
                        case PacketType::MONITOR_SELECT: {
                            int32_t monIdx = r.readI32();
                            if (monIdx >= -1) {
                                requestedMonitor.store(monIdx);
                                forceKeyframeFlag.store(true);
                            }
                            break;
                        }
                        case PacketType::QUALITY_UPDATE: {
                            uint8_t q = r.readU8();
                            uint8_t fps = r.readU8();
                            uint8_t adap = r.readU8();
                            requestedQuality.store(q > 3 ? 0 : q);
                            if (fps > 0) requestedTargetFps.store(clampTargetFps(fps));
                            adaptiveFpsEnabled.store(adap != 0);
                            forceKeyframeFlag.store(true);
                            break;
                        }
                        case PacketType::VIDEO_CONTROL_REQ: {
                            uint8_t q = r.readU8();
                            int32_t monIdx = r.readI32();
                            uint8_t reqKf = r.readU8();
                            requestedQuality.store(q > 3 ? 0 : q);
                            if (monIdx >= -1) requestedMonitor.store(monIdx);
                            if (reqKf != 0) forceKeyframeFlag.store(true);
                            if (r.hasRemaining(1)) {
                                uint8_t fpsReq = r.readU8();
                                if (fpsReq > 0) requestedTargetFps.store(clampTargetFps(fpsReq));
                            }
                            if (r.hasRemaining(1)) {
                                uint8_t adapReq = r.readU8();
                                adaptiveFpsEnabled.store(adapReq != 0);
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_TEXT: {
                            if (perms & PERM_CLIPBOARD) {
                                std::string txt = incomingText.read(r);
                                if (clipboardSyncEnabled_.load()) {
                                    clipboardManager_.applyRemoteClipboard(txt, SessionTarget::Host);
                                }
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_FILE_LIST: {
                            if (perms & PERM_CLIPBOARD) {
                                uint32_t tid = 0;
                                std::vector<VirtualFileEntry> files;
                                if (!clipboardSyncEnabled_.load() || ClipboardManager::syncPaused()) {
                                    // The peer has replaced the files it listed before: a paste of them ends instead of waiting
                                    clipFileMgr_.handleFileCancel(clipFileMgr_.activeTransferId(), 1, SessionTarget::Host);
                                } else if (deserializeClipboardFileList(r.currentPtr(), r.remaining(), tid, files)) {
                                    clipFileMgr_.handleRemoteFileList(tid, files, [this](PacketType t, const std::vector<uint8_t>& p) {
                                        // Kept for pastes that may come after this session: nothing local to it may be captured
                                        return sendHostEncryptedPacket(t, 0, p.data(), p.size());
                                    }, SessionTarget::Host);
                                }
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_FILE_REQUEST: {
                            if (perms & PERM_CLIPBOARD) {
                                if (r.hasRemaining(sizeof(ClipboardFileRequestHeader))) {
                                    ClipboardFileRequestHeader reqHdr{};
                                    r.readBytes(&reqHdr, sizeof(reqHdr));
                                    const auto reply = [this, &enqueueHostPacket](PacketType t, const std::vector<uint8_t>& p) {
                                        enqueueHostPacket(t, 0, p, false);
                                        return true;
                                    };
                                    if (!clipboardSyncEnabled_.load()) ClipboardFileTransferManager::refuseRequest(reqHdr.transferId, reply);
                                    else clipFileMgr_.handleFileRequest(reqHdr.transferId, reqHdr.fileIndex, reqHdr.offset, reqHdr.length,
                                        reply, SessionTarget::Host);
                                }
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_FILE_CHUNK: {
                            if (perms & PERM_CLIPBOARD) {
                                if (r.hasRemaining(sizeof(ClipboardFileChunkHeader))) {
                                    ClipboardFileChunkHeader chkHdr{};
                                    r.readBytes(&chkHdr, sizeof(chkHdr));
                                    if (r.hasRemaining(chkHdr.dataLength)) {
                                        clipFileMgr_.handleFileChunk(chkHdr.transferId, chkHdr.fileIndex, chkHdr.offset,
                                            r.currentPtr(), chkHdr.dataLength, chkHdr.sha256, SessionTarget::Host);
                                    }
                                }
                            }
                            break;
                        }
                        case PacketType::CLIPBOARD_FILE_CANCEL: {
                            if (perms & PERM_CLIPBOARD) {
                                if (r.hasRemaining(sizeof(ClipboardFileCancelHeader))) {
                                    ClipboardFileCancelHeader cnlHdr{};
                                    r.readBytes(&cnlHdr, sizeof(cnlHdr));
                                    clipFileMgr_.handleFileCancel(cnlHdr.transferId, cnlHdr.reasonCode, SessionTarget::Host);
                                }
                            }
                            break;
                        }
                        case PacketType::FILE_OFFER: {
                            if (perms & PERM_FILE_TRANSFER) {
                                uint32_t tid = r.readU32();
                                uint64_t fsz = r.readU64();
                                std::string fname = r.readString();
                                FileOfferTarget targetHint = FileOfferTarget::DefaultDownloads;
                                float dropNx = 0.0f, dropNy = 0.0f;
                                if (r.hasRemaining(1)) {
                                    targetHint = static_cast<FileOfferTarget>(r.readU8());
                                }
                                if (r.hasRemaining(8)) {
                                    dropNx = r.readF32();
                                    dropNy = r.readF32();
                                }
                                std::filesystem::path dropFolder;
#if defined(_WIN32)
                                // A canvas drop: find the Explorer folder or desktop under the drop point on the streamed monitor
                                if (targetHint == FileOfferTarget::Desktop && std::isfinite(dropNx) && std::isfinite(dropNy)) {
                                    MonitorDesc md;
                                    {
                                        std::lock_guard<std::mutex> ml(monDescMutex);
                                        md = currentMonDesc;
                                    }
                                    const int sx = static_cast<int>(std::lround(md.x + std::clamp(dropNx, 0.0f, 1.0f) * std::max(1, md.width - 1)));
                                    const int sy = static_cast<int>(std::lround(md.y + std::clamp(dropNy, 0.0f, 1.0f) * std::max(1, md.height - 1)));
                                    dropFolder = resolveDropFolder(sx, sy).value_or(std::filesystem::path{});
                                }
#else
                                (void)targetHint; (void)dropNx; (void)dropNy;   // folder detection is Windows-only
#endif
                                fileManager_.handleFileOffer(tid, fsz, fname, dropFolder, sendPacketHelper, SessionTarget::Host);
                            } else {
                                FileTransferManager::sendRefusal(r.readU32(), sendPacketHelper);
                            }
                            break;
                        }
                        case PacketType::FILE_CHUNK: {
                            if (perms & PERM_FILE_TRANSFER) {
                                uint32_t tid = r.readU32();
                                uint64_t off = r.readU64();
                                uint32_t clen = r.readU32();
                                if (r.hasRemaining(clen)) {
                                    fileManager_.handleFileChunk(tid, off, r.currentPtr(), clen, sendPacketHelper, SessionTarget::Host);
                                }
                            }
                            break;
                        }
                        case PacketType::FILE_COMPLETE: {
                            if (perms & PERM_FILE_TRANSFER) {
                                uint32_t tid = r.readU32();
                                std::string sha = r.readString();
                                fileManager_.handleFileComplete(tid, sha, sendPacketHelper, SessionTarget::Host);
                            } else {   // the permission went away while the file was being sent
                                FileTransferManager::sendRefusal(r.readU32(), sendPacketHelper);
                                fileManager_.refuseIncoming(SessionTarget::Host, sendPacketHelper);   // one accepted at that very moment
                            }
                            break;
                        }
                        case PacketType::FILE_CANCEL: {
                            if (perms & PERM_FILE_TRANSFER) {
                                uint32_t tid = r.readU32();
                                const bool refused = r.hasRemaining(1) && r.readU8() == 1;
                                fileManager_.handleFileCancel(tid, refused, SessionTarget::Host);
                            }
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
                            if (deserializeChatMedia(rpay.data(), rpay.size(), p) &&
                                p.jpegData.size() <= 2 * 1024 * 1024) {
                                {
                                    std::lock_guard<std::mutex> cl(chatMutex_);
                                    appendChatMessageLocked({ p.senderName, p.captionText, false, p.timestampMs, true, std::move(p.jpegData), p.imgWidth, p.imgHeight });
                                }
                                unreadChatCount_.fetch_add(1);
                            }
                            break;
                        }
                        case PacketType::PRIVACY_MODE_TOGGLE: {
                            std::lock_guard<std::mutex> privacyLock(hostPrivacyMutex_);
                            if (hostLivePermissions_.load() & PERM_INPUT) {   // read under the lock: it may just have been taken away
                                if (r.hasRemaining(sizeof(PrivacyModeConfigPayload))) {
                                    PrivacyModeConfigPayload cp{};
                                    r.readBytes(&cp, sizeof(cp));
                                    cp.customNotice[sizeof(cp.customNotice) - 1] = '\0';
                                    cp.brandName[sizeof(cp.brandName) - 1] = '\0';
                                    ScreenBlankMode bm = static_cast<ScreenBlankMode>(cp.blankMode);
                                    setHostPrivacyMode(cp.enable != 0, cp.customNotice, cp.brandName, cp.showDeskId != 0, bm);

                                    PrivacyModeConfigPayload ack{};
                                    ack.enable = isHostPrivacyModeActive() ? 1 : 0;
                                    ack.acknowledge = 1;
                                    ack.showDeskId = cp.showDeskId;
                                    ack.blankMode = static_cast<uint8_t>(ScreenBlankManager::instance().currentBlankMode());
                                    std::snprintf(ack.customNotice, sizeof(ack.customNotice), "%s", cp.customNotice);
                                    std::snprintf(ack.brandName, sizeof(ack.brandName), "%s", cp.brandName);
                                    ByteWriter w;
                                    w.writeBytes(&ack, sizeof(ack));
                                    sendHostEncryptedPacket(PacketType::PRIVACY_MODE_TOGGLE, 0, w.buffer().data(), w.buffer().size());
                                } else if (r.hasRemaining(sizeof(PrivacyModePayload))) {
                                    PrivacyModePayload p{};
                                    r.readBytes(&p, sizeof(p));
                                    setHostPrivacyMode(p.enable != 0);

                                    PrivacyModePayload ack{};
                                    ack.enable = isHostPrivacyModeActive() ? 1 : 0;
                                    ack.acknowledge = 1;
                                    ByteWriter w;
                                    w.writeBytes(&ack, sizeof(ack));
                                    sendHostEncryptedPacket(PacketType::PRIVACY_MODE_TOGGLE, 0, w.buffer().data(), w.buffer().size());
                                }
                            }
                            break;
                        }
                        case PacketType::AUDIO_CONTROL: {
                            // Only decides whether this viewer is sent sound, so it needs no permission.
                            if (r.hasRemaining(sizeof(AudioControlPayload))) {
                                AudioControlPayload p{};
                                r.readBytes(&p, sizeof(p));
                                hostAudioSuspended_.store(p.isMuted != 0);
                            }
                            break;
                        }
                        case PacketType::VOICE_INTERCOM_CHUNK: {
                            if (perms & PERM_INPUT) {
                                handleIncomingVoiceChunk(rpay.data(), rpay.size(), SessionTarget::Host);
                            }
                            break;
                        }
                        case PacketType::TUNNEL_OPEN: {
                            if (r.hasRemaining(sizeof(TunnelOpenHeader))) {
                                TunnelOpenHeader toh{};
                                r.readBytes(&toh, sizeof(toh));

                                bool permitted = (perms & PERM_INPUT) != 0;
                                bool duplicateId = false;
                                bool ok = false;
                                if (permitted) {
                                    bool atLimit = false;
                                    {
                                        std::lock_guard<std::mutex> lk(tunnelMutex_);
                                        auto it = hostTunnels_.find(toh.tunnelId);
                                        if (it != hostTunnels_.end() && !it->second.closeRequested) {
                                            duplicateId = true;
                                        } else if (hostTunnels_.size() >= MAX_ACTIVE_TUNNELS) {
                                            atLimit = true;
                                        }
                                    }
                                    if (!duplicateId && !atLimit) {
                                        if (!hostTunnelActive_.load()) {
                                            startHostTunnelProxy();
                                        }
                                        SOCKET ts = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                                        if (ts != INVALID_SOCKET) {
                                            socket_set_nonblocking(ts, true);
                                            socket_set_nosigpipe(ts);
                                            sockaddr_in targetAddr{};
                                            targetAddr.sin_family = AF_INET;
                                            targetAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                                            targetAddr.sin_port = htons(toh.targetPort);
                                            int rc = connect(ts, reinterpret_cast<sockaddr*>(&targetAddr), sizeof(targetAddr));
                                            const bool inProgress = (rc == SOCKET_ERROR && socket_is_wouldblock(socket_errno()));
                                            if (rc == 0 || inProgress) {
                                                std::lock_guard<std::mutex> lk(tunnelMutex_);
                                                auto it = hostTunnels_.find(toh.tunnelId);
                                                if (it != hostTunnels_.end()) {
                                                    duplicateId = true;
                                                    socket_close(ts);
                                                } else if (hostTunnels_.size() >= MAX_ACTIVE_TUNNELS) {
                                                    socket_close(ts);
                                                } else {
                                                    ActiveTunnel at;
                                                    at.tunnelId = toh.tunnelId;
                                                    at.ruleId = 0;
                                                    at.sock = ts;
                                                    at.targetPort = toh.targetPort;
                                                    at.connecting = inProgress;
                                                    at.connectStartMs = nowTickMs();
                                                    hostTunnels_.emplace(toh.tunnelId, std::move(at));
                                                    ok = true;
                                                }
                                            } else {
                                                socket_close(ts);
                                            }
                                        }
                                    }
                                }
                                if (!ok && !duplicateId) {
                                    TunnelCloseHeader tch{};
                                    tch.tunnelId = toh.tunnelId;
                                    tch.reasonCode = permitted ? 1 : 2; // Refused / Forbidden
                                    ByteWriter w;
                                    w.writeBytes(&tch, sizeof(tch));
                                    sendHostEncryptedPacket(PacketType::TUNNEL_CLOSE, 0, w.buffer().data(), w.buffer().size());
                                }
                            }
                            break;
                        }
                        case PacketType::TUNNEL_DATA: {
                            if (perms & PERM_INPUT) {
                                if (r.hasRemaining(sizeof(TunnelDataHeader))) {
                                    TunnelDataHeader tdh{};
                                    r.readBytes(&tdh, sizeof(tdh));
                                    if (r.hasRemaining(tdh.dataLen)) {
                                        size_t sentNow = 0;
                                        std::lock_guard<std::mutex> lk(tunnelMutex_);
                                        auto it = hostTunnels_.find(tdh.tunnelId);
                                        if (it != hostTunnels_.end()) {
                                            enqueueTunnelWriteLocked(it->second, r.currentPtr(), tdh.dataLen, sentNow);
                                        }
                                    }
                                }
                            }
                            break;
                        }
                        case PacketType::TUNNEL_CLOSE: {
                            if (r.hasRemaining(sizeof(TunnelCloseHeader))) {
                                TunnelCloseHeader tch{};
                                r.readBytes(&tch, sizeof(tch));
                                std::lock_guard<std::mutex> lk(tunnelMutex_);
                                auto it = hostTunnels_.find(tch.tunnelId);
                                if (it != hostTunnels_.end()) {
                                    closeTunnelAfterFlushLocked(it->second);
                                }
                            }
                            break;
                        }
                        case PacketType::TERMINAL_DATA: {
                            if (perms & PERM_INPUT) {
                                if (r.hasRemaining(sizeof(TerminalDataHeader))) {
                                    TerminalDataHeader tdh{};
                                    r.readBytes(&tdh, sizeof(tdh));
                                    if (tdh.streamKind == static_cast<uint8_t>(TerminalStreamKind::StdinInput)) {
                                        if (r.hasRemaining(tdh.textLen)) {
                                            if (!hostTerminalActive_.load()) {
                                                startHostTerminal(false);
                                            }
                                            std::string input(reinterpret_cast<const char*>(r.currentPtr()), tdh.textLen);
                                            injectHostTerminalStdin(input);
                                        }
                                    } else if (tdh.streamKind == static_cast<uint8_t>(TerminalStreamKind::ResetShell)) {
                                        startHostTerminal(false);
                                    } else if (tdh.streamKind == static_cast<uint8_t>(TerminalStreamKind::SwitchShell)) {
                                        startHostTerminal(true);
                                    }
                                }
                            }
                            break;
                        }
                        case PacketType::WHITEBOARD_PACKET: {
                            if (perms & PERM_INPUT) {
                                AnnotationStroke stroke{};
                                if (WhiteboardManager::deserializeStroke(r.currentPtr(), r.remaining(), stroke)) {
                                    whiteboardMgr_.showHostOverlay();
                                    whiteboardMgr_.applyRemoteStroke(stroke);
                                }
                            }
                            break;
                        }
                        case PacketType::DIAGNOSTICS_REQ: {
                            if ((perms & PERM_INPUT) == 0) { hostDiagnosticsStreamActive_.store(false); break; }
                            uint8_t act = r.readU8();
                            hostDiagnosticsStreamActive_.store(act != 0);
                            if (act != 0) {
                                auto diag = sampleHostDiagnostics();
                                std::vector<uint8_t> payload;
                                serializeSystemDiagnostics(diag, payload);
                                sendHostEncryptedPacket(PacketType::SYSTEM_DIAGNOSTICS, FLAG_ENCRYPTED, payload.data(), payload.size());
                            }
                            break;
                        }
                        case PacketType::PROCESS_KILL: {
                            uint32_t pid = r.readU32();
                            if (executeProcessKill(pid, perms)) {
                                auto diag = sampleHostDiagnostics();
                                std::vector<uint8_t> payload;
                                serializeSystemDiagnostics(diag, payload);
                                sendHostEncryptedPacket(PacketType::SYSTEM_DIAGNOSTICS, FLAG_ENCRYPTED, payload.data(), payload.size());
                            }
                            break;
                        }
                        case PacketType::PROCESS_LAUNCH_REQ: {
                            ProcessLaunchReqPayload req;
                            if (deserializeProcessLaunchReq(rpay.data(), rpay.size(), req)) {
                                ProcessLaunchRespPayload resp;
                                resp.launchId = req.launchId;
                                uint32_t outPid = 0;
                                std::string outErr;
                                bool ok = executeProcessLaunch(req.commandLine, req.workingDir, perms, outPid, outErr);
                                resp.success = ok ? 1 : 0;
                                resp.pid = outPid;
                                resp.statusMessage = ok ? ("Launched PID " + std::to_string(outPid)) : outErr;
                                std::vector<uint8_t> respBuf;
                                serializeProcessLaunchResp(resp, respBuf);
                                sendPacketHelper(PacketType::PROCESS_LAUNCH_RESP, respBuf);
                            }
                            break;
                        }
                        case PacketType::FILE_BROWSER_LIST_REQ: {
                            if (mayBrowse) {
                                FileBrowserListReqPayload req;
                                if (deserializeFileBrowserListReq(rpay.data(), rpay.size(), req)) {
                                    FileBrowserListRespPayload resp;
                                    resp.requestId = req.requestId;
                                    std::string outCanon, outErr;
                                    bool ok = RemoteFileBrowserManager::listLocalDirectory(req.path, resp.entries, outCanon, outErr);
                                    resp.statusCode = ok ? 0 : 1;
                                    resp.currentPath = outCanon;
                                    resp.errorMessage = outErr;
                                    std::vector<uint8_t> respBuf;
                                    serializeFileBrowserListResp(resp, respBuf);
                                    sendPacketHelper(PacketType::FILE_BROWSER_LIST_RESP, respBuf);
                                }
                            } else {
                                // Answer a denied request so the viewer's pane does not wait on it forever.
                                FileBrowserListReqPayload req;
                                if (deserializeFileBrowserListReq(rpay.data(), rpay.size(), req)) {
                                    FileBrowserListRespPayload resp;
                                    resp.requestId = req.requestId;
                                    resp.statusCode = 1;
                                    resp.currentPath = req.path;
                                    resp.errorMessage = "File access is not allowed in this session";
                                    std::vector<uint8_t> respBuf;
                                    serializeFileBrowserListResp(resp, respBuf);
                                    sendPacketHelper(PacketType::FILE_BROWSER_LIST_RESP, respBuf);
                                }
                            }
                            break;
                        }
                        case PacketType::FILE_BROWSER_ACTION_REQ: {
                            if (mayBrowse) {
                                FileBrowserActionReqPayload req;
                                if (deserializeFileBrowserActionReq(rpay.data(), rpay.size(), req)) {
                                    FileBrowserActionRespPayload resp;
                                    resp.actionId = req.actionId;
                                    resp.actionType = req.actionType;
                                    std::string outErr;
                                    bool ok = false;
                                    if (req.actionType == 1) { // CreateDir
                                        ok = RemoteFileBrowserManager::createLocalDirectory(req.targetPath, outErr);
                                    } else if (req.actionType == 2) { // Delete
                                        ok = RemoteFileBrowserManager::deleteLocalItem(req.targetPath, outErr);
                                    } else if (req.actionType == 3) { // Rename
                                        ok = RemoteFileBrowserManager::renameLocalItem(req.targetPath, req.newOrDestName, outErr);
                                    }
                                    resp.statusCode = ok ? 0 : 1;
                                    resp.message = ok ? "Success" : outErr;
                                    std::vector<uint8_t> respBuf;
                                    serializeFileBrowserActionResp(resp, respBuf);
                                    sendPacketHelper(PacketType::FILE_BROWSER_ACTION_RESP, respBuf);
                                }
                            } else {
                                FileBrowserActionReqPayload req;
                                if (deserializeFileBrowserActionReq(rpay.data(), rpay.size(), req)) {
                                    FileBrowserActionRespPayload resp;
                                    resp.actionId = req.actionId;
                                    resp.actionType = req.actionType;
                                    resp.statusCode = 1;
                                    resp.message = "File access is not allowed in this session";
                                    std::vector<uint8_t> respBuf;
                                    serializeFileBrowserActionResp(resp, respBuf);
                                    sendPacketHelper(PacketType::FILE_BROWSER_ACTION_RESP, respBuf);
                                }
                            }
                            break;
                        }
                        case PacketType::FILE_BROWSER_DOWNLOAD_REQ: {
                            FileBrowserDownloadReqPayload req;
                            if (deserializeFileBrowserDownloadReq(rpay.data(), rpay.size(), req)) {
                                FileBrowserActionRespPayload resp;
                                resp.actionId = req.requestId;
                                resp.actionType = 0;
                                resp.statusCode = 1;
                                if (!mayBrowse) {
                                    resp.message = "File access is not allowed in this session";
                                } else {
#if defined(_WIN32)
                                    std::filesystem::path dlPath(utf8ToWide(req.remoteFilePath));
#else
                                    std::filesystem::path dlPath(req.remoteFilePath);
#endif
                                    uint32_t tid = fileManager_.startOutgoingFile(dlPath, [&](PacketType pt, const std::vector<uint8_t>& pbuf) {
                                        return sendPacketHelper(pt, pbuf);
                                    }, FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, SessionTarget::Host);
                                    if (tid != 0) resp.statusCode = 0;
                                    else resp.message = "Cannot send '" + req.remoteFilePath + "' (not a regular file, too large, or unreadable)";
                                }
                                // Success is signalled by the FILE_OFFER itself; only failures need an answer.
                                if (resp.statusCode != 0) {
                                    std::vector<uint8_t> respBuf;
                                    serializeFileBrowserActionResp(resp, respBuf);
                                    sendPacketHelper(PacketType::FILE_BROWSER_ACTION_RESP, respBuf);
                                }
                            }
                            break;
                        }
                        case PacketType::RESOLUTION_CHANGE_REQ: {
                            handleIncomingResolutionChangeReq(r.currentPtr(), r.remaining(), perms);
                            break;
                        }
                        case PacketType::SYNC_SCAN_REQ:
                        case PacketType::SYNC_HASH_REQ:
                        case PacketType::SYNC_DELTA_BLOCK:
                        case PacketType::SYNC_ACTION_REQ: {
                            if (!FileSyncManager::hostTakes(rpt, rpay.size(), (perms & PERM_FILE_TRANSFER) != 0)) break;
                            std::lock_guard<std::mutex> lock(syncMutex);
                            if (syncQueue.size() >= MAX_SYNC_QUEUE) break;   // never wait here: input and pings come next
                            syncQueue.emplace_back(rpt, rpay);
                            syncCv.notify_all();
                            break;
                        }
                        case PacketType::VERSION_UPGRADE_NOTICE: {
                            VersionUpgradeNoticePayload notice;
                            if (deserializeVersionUpgradeNotice(rpay.data(), rpay.size(), notice)) {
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
                            handleScratchpadPacket(viewerId, rpay);
                            break;
                        case PacketType::COMMAND_PALETTE_EXEC: {
                            if (perms & PERM_INPUT) {
                                CommandPaletteExecPayload execReq{};
                                if (deserializeCommandPaletteExec(rpay.data(), rpay.size(), execReq)) {
                                    uint32_t cmdId = execReq.commandId;
                                    uint64_t sessionGen = hostSessionGen_.load();
                                    std::string runCmd = execReq.customCommand.empty() ? execReq.commandKey : execReq.customCommand;
                                    commandPaletteMgr_.executeAsync(runCmd, [this, cmdId, sessionGen](int32_t exitCode, const std::string& output) {
                                        if (!running_.load() || hostSessionGen_.load() != sessionGen) {
                                            return;
                                        }
                                        CommandPaletteOutputPayload outPayload{};
                                        outPayload.commandId = cmdId;
                                        outPayload.exitCode = exitCode;
                                        outPayload.isCompleted = true;
                                        outPayload.stdoutData = output;
                                        std::vector<uint8_t> outBuf;
                                        serializeCommandPaletteOutput(outPayload, outBuf);
                                        sendHostEncryptedPacket(PacketType::COMMAND_PALETTE_OUTPUT, FLAG_ENCRYPTED, outBuf.data(), outBuf.size());
                                    });
                                }
                            }
                            break;
                        }
                        case PacketType::PAIR_REQUEST: {
                            // Reached only after login. The viewer offers its key + proof of possession;
                            // view-only or reduced-permission viewers cannot escalate via pairing.
                            PairingKey::PublicKey viewerKey{};
                            PairingKey::Signature popSig{};
                            std::string viewerName;
                            bool wellFormed = false;
                            try {
                                wellFormed = r.readU16() == viewerKey.size() && r.hasRemaining(viewerKey.size());
                                if (wellFormed) {
                                    r.readBytes(viewerKey.data(), viewerKey.size());
                                    viewerName = r.readString();
                                    wellFormed = viewerName.size() <= 255 &&
                                                 r.hasRemaining(2) &&
                                                 r.readU16() == popSig.size() &&
                                                 r.hasRemaining(popSig.size());
                                    if (wellFormed) {
                                        r.readBytes(popSig.data(), popSig.size());
                                    }
                                }
                            } catch (...) { wellFormed = false; }
                            std::array<uint8_t, 32> sessionKeyCopy{};
                            {
                                std::lock_guard<std::mutex> lock(hostCipherMutex_);
                                sessionKeyCopy = hostSessionKey_;
                            }
                            const bool popValid = wellFormed &&
                                CryptoUtils::isUsableKey(sessionKeyCopy) &&
                                PairingKey::verify(viewerKey, pairPopDigest(sessionKeyCopy, viewerId, viewerKey), popSig);
                            CryptoUtils::secureZero(sessionKeyCopy.data(), sessionKeyCopy.size());

                            const bool allowed = identity_.settings().allowPairing;   // checked now, not at login
                            const uint8_t requiredPerms = static_cast<uint8_t>(identity_.settings().defaultPermissions | PERM_INPUT);
                            const bool hasPerms = (perms & requiredPerms) == requiredPerms;
                            // viewerId is only a claim in a password login: it must not overwrite another PC's pinned key.
                            const auto existing = identity_.findPairedViewer(viewerId);
                            const bool replacesOtherKey = popValid && !pairedLogin && existing && existing->publicKey != viewerKey;
                            const bool accept = popValid && hasPerms && allowed && !replacesOtherKey;
                            if (accept) {
                                identity_.addPairedViewer({viewerId, viewerName, viewerKey, static_cast<uint64_t>(std::time(nullptr))});
                            }
                            ByteWriter pw;
                            pw.writeU8(accept ? 1 : 0);
                            if (accept) {
                                const auto& hostKey = identity_.pairingKey().publicKey();
                                pw.writeU16(static_cast<uint16_t>(hostKey.size()));
                                pw.writeBytes(hostKey.data(), hostKey.size());
                            } else {
                                pw.writeU16(0);
                            }
                            pw.writeString(accept ? "Paired" : (!allowed ? "This PC is not accepting new pairings."
                                : !hasPerms ? "Insufficient session permissions to pair."
                                : replacesOtherKey ? "Already paired; forget it on the host first." : "Invalid pairing request."));
                            enqueueHostPacket(PacketType::PAIR_RESULT, 0, pw.buffer(), false);
                            break;
                        }
                        case PacketType::PROFILE_PICTURE:
                            if (auto pic = readWirePicture(r)) storePeerPicture(viewerId, *pic);
                            break;
                        case PacketType::DISCONNECT:
                            sessionAlive.store(false);
                            break;
                        default:
                            break;
                    }
                } catch (...) {}
            }
            endSession();   // now, not after the next picture: the viewer may come straight back, and must not find itself in the way
        });

        ScopedThreadJoiner joinReader{readerThread, endSession};

        // Main capture & streaming loop with 15 / 30 / 60 FPS pacing + Automatic Network Congestion FPS Drop
        FramePacer pacer;
        uint64_t lastClipboardCheck = 0;
        ClipboardTextSender outgoingText;
        uint64_t lastDiagnosticsSend = 0;
        uint64_t lastHudSend = 0;
        CursorState prevCursor{};
        FilePace filePace;
        uint64_t lastFileTick = 0;
        std::vector<EncodedTile> dirtyTiles;
        dirtyTiles.reserve(64);

        while (sessionAlive.load() && running_.load() && activeHostClientSock_.load() != ~uintptr_t(0)) {
            uint64_t frameStart = nowTickMs();
            if (hostLoopHook_) hostLoopHook_();

            if (hostDiagnosticsStreamActive_.load() && (hostLivePermissions_.load() & PERM_INPUT)) {
                if (frameStart - lastDiagnosticsSend >= 1500) {
                    lastDiagnosticsSend = frameStart;
                    auto diag = sampleHostDiagnostics();
                    std::vector<uint8_t> payload;
                    serializeSystemDiagnostics(diag, payload);
                    sendHostEncryptedPacket(PacketType::SYSTEM_DIAGNOSTICS, FLAG_ENCRYPTED, payload.data(), payload.size());
                }
            }

            if (monitorListRequested.exchange(false)) broadcastMonitorList();

            int targetMon = requestedMonitor.load();
            if (targetMon != capturer.currentMonitorIndex()) {
                capturer.selectMonitor(targetMon);
                // A monitor that is gone gives another one; asking for it again would restart the capture on every frame.
                requestedMonitor.compare_exchange_strong(targetMon, capturer.currentMonitorIndex());
                {
                    std::lock_guard<std::mutex> ml(monDescMutex);
                    currentMonDesc = capturer.currentMonitor();
                }
                {   // a waiting picture shows the old monitor
                    std::lock_guard<std::mutex> lk(outboxMutex);
                    std::erase_if(outbox, [&](const HostOutboxItem& i) {
                        if (i.isVideoTile) outboxBytes -= i.payload.size();
                        return i.isVideoTile;
                    });
                }
                enqueueHostPacketMove(PacketType::VIDEO_CONFIG, 0, videoConfig(), false);   // queued: after a picture already going out
                forceKeyframeFlag.store(true);
            }

            uint8_t userFps = requestedTargetFps.load();
            bool adaptiveOn = adaptiveFpsEnabled.load();
            uint8_t effectiveFps = computeAdaptiveFpsCap(userFps, adaptiveOn, hostMeasuredRttMs.load(), avgSendMs.load());

            QualityPreset preset = static_cast<QualityPreset>(requestedQuality.load());
            if (adaptiveOn && effectiveFps == 15 && userFps > 15 && preset == QualityPreset::Ultra) {
                preset = QualityPreset::Balanced;
            }
            // One picture waits at a time. A newer one must not replace it: its tiles count as sent and would not come
            // again. Capturing later picks up everything that changed meanwhile, without a keyframe.
            bool pictureWaiting;
            {
                std::lock_guard<std::mutex> lk(outboxMutex);
                pictureWaiting = std::any_of(outbox.begin(), outbox.end(), [](const HostOutboxItem& i) { return i.isVideoTile; });
            }
            bool wantKf = !pictureWaiting && forceKeyframeFlag.exchange(false);

            dirtyTiles.clear();
            bool isKf = false;
            CursorState curState{};

            const uint64_t curCloakGen = privacyCloakGen_.load(std::memory_order_acquire);
            if (curCloakGen != appliedCloakGen) {
                appliedCloakGen = curCloakGen;
                applyPrivacyCloakConfig(capturer.privacyCloak());
            }
            int sharedMon = capturer.currentMonitorIndex();
            const bool gotFrame = !pictureWaiting && capturer.captureDirtyTiles(wantKf, preset, dirtyTiles, isKf, curState);
            // The shared monitor got another number (one before it was unplugged): that is no wish for a different one
            if (const int now = capturer.currentMonitorIndex(); now != sharedMon) requestedMonitor.compare_exchange_strong(sharedMon, now);
            if (capturer.takeMonitorsChange()) monitorListRequested.store(true);
            if (wantKf && !gotFrame) forceKeyframeFlag.store(true);   // still owed: moves count on the viewer having it
            shareHub_.setNotice(capturer.shareNotice());
            if (std::string shareToken; capturer.takeRestoreTokenChange(shareToken)) shareHub_.pushToken(shareToken);
            if (const wayland::ShareNotice ended = capturer.shareNotice(); wayland::isShareEnd(ended.state)) {
                // Refused, or ended on this desktop: tell the viewer why and end the session. A viewer that is merely
                // cut off would reconnect and ask this desktop's question again.
                ByteWriter bye;
                bye.writeString(wayland::endMessageForViewer(ended.state));
                sendHostEncryptedPacket(PacketType::DISCONNECT, 0, bye.buffer().data(), bye.buffer().size());
                break;
            }
            if (gotFrame) {
                // Detect dynamic desktop resolution change mid-session
                bool tellViewer;
                {
                    std::lock_guard<std::mutex> ml(monDescMutex);
                    tellViewer = updateSharedMonitor(currentMonDesc, capturer.currentMonitor(), capturer.frameWidth(), capturer.frameHeight());
                }
                if (tellViewer) enqueueHostPacketMove(PacketType::VIDEO_CONFIG, 0, videoConfig(), false);

                if (!dirtyTiles.empty()) {
                    size_t estCap = 6;
                    for (const auto& t : dirtyTiles) {
                        estCap += sizeof(TileHeader) + t.data.size();
                    }
                    std::vector<uint8_t> recycledBuf;
                    {
                        std::lock_guard<std::mutex> lk(outboxMutex);
                        if (!outboxBufferPool.empty()) {
                            recycledBuf = std::move(outboxBufferPool.back());
                            outboxBufferPool.pop_back();
                        }
                    }
                    ByteWriter w(std::move(recycledBuf));
                    w.reserve(estCap);
                    w.writeU16(static_cast<uint16_t>(capturer.frameWidth()));
                    w.writeU16(static_cast<uint16_t>(capturer.frameHeight()));
                    w.writeU16(static_cast<uint16_t>(dirtyTiles.size()));
                    for (const auto& t : dirtyTiles) {
                        TileHeader th{};
                        th.x = t.x;
                        th.y = t.y;
                        th.width = t.width;
                        th.height = t.height;
                        th.encoding = static_cast<uint8_t>(t.encoding);
                        th.dataSize = static_cast<uint32_t>(t.data.size());
                        w.writeBytes(&th, sizeof(th));
                        if (!t.data.empty()) {
                            w.writeBytes(t.data.data(), t.data.size());
                        }
                    }
                    uint8_t flags = isKf ? FLAG_KEYFRAME : FLAG_NONE;
                    enqueueHostPacketMove(PacketType::VIDEO_FRAME_TILES, flags, w.takeBuffer(), true);

                    // Send real-time Performance HUD telemetry (throttled to 250ms)
                    if (frameStart - lastHudSend >= 250) {
                        lastHudSend = frameStart;
                        PerformanceHudPayload hudPayload;
                        hudPayload.captureLatencyMs = capturer.lastCaptureLatencyMs();
                        hudPayload.encodeLatencyMs = capturer.lastEncodeLatencyMs();
                        hudPayload.dirtyTilesCount = static_cast<uint32_t>(std::min<size_t>(dirtyTiles.size(), 0xFFFFFFFFULL));
                        size_t rawBytes = 0;
                        size_t compBytes = 0;
                        for (const auto& t : dirtyTiles) {
                            rawBytes += static_cast<size_t>(t.width) * t.height * 4;
                            compBytes += t.data.size();
                        }
                        hudPayload.compressionRatio = (compBytes > 0) ? (static_cast<float>(rawBytes) / static_cast<float>(compBytes)) : 1.0f;
                        hudPayload.hostFps = static_cast<float>(effectiveFps);
                        std::vector<uint8_t> hudBytes;
                        serializePerformanceHud(hudPayload, hudBytes);
                        enqueueHostPacketMove(PacketType::PERFORMANCE_HUD_METRICS, 0, std::move(hudBytes), false);
                    }
                } else {
                    float cur = avgSendMs.load();
                    avgSendMs.store(cur * 0.92f);
                }

                if (std::abs(curState.normX - prevCursor.normX) > 0.001f ||
                    std::abs(curState.normY - prevCursor.normY) > 0.001f ||
                    curState.visible != prevCursor.visible) {
                    prevCursor = curState;
                    CursorUpdatePacket cp{ curState.normX, curState.normY, static_cast<uint8_t>(curState.visible ? 1 : 0) };
                    enqueueHostPacketRaw(PacketType::CURSOR_UPDATE, 0, &cp, sizeof(cp), false);
                }
            }

            // A full outbox ends the session, so file data waits while a slow link drains it
            constexpr size_t kMaxQueuedBeforeFileData = 8;
            constexpr size_t kMaxQueuedForMoreFileData = 4 * 1024 * 1024;
            constexpr size_t kMaxItemsBeforeMoreFiles = 96;   // small files take three packets each; the folder sync fits after them
            bool outboxHasRoom = false, roomForMore = false, textQueued = false;
            {
                std::lock_guard<std::mutex> lk(outboxMutex);
                outboxHasRoom = outbox.size() < kMaxQueuedBeforeFileData;
                roomForMore = outboxBytes < kMaxQueuedForMoreFileData;
                for (const auto& item : outbox) textQueued = textQueued || item.type == PacketType::CLIPBOARD_TEXT;
            }
            const bool maySendFiles = outboxHasRoom && (hostLivePermissions_.load() & PERM_FILE_TRANSFER);
            if (frameStart - lastFileTick >= 2000) filePace = {};
            if (newRoundTrip.exchange(false)) filePace.onRoundTrip(hostMeasuredRttMs.load());
            if (!outboxHasRoom) filePace.slower();
            const int pieces = roomForMore ? filePace.pieces : FilePace::kMin;
            auto queueIsShort = [&] {
                std::lock_guard<std::mutex> lk(outboxMutex);
                return outbox.size() < kMaxItemsBeforeMoreFiles;
            };
            bool filesSent = fileManager_.pumpOutgoingChunks(sendPacketHelper, 0, SessionTarget::Host);   // cancels go out at once
            for (int sent = 0; maySendFiles && sent < pieces && queueIsShort(); ++sent) {
                if (!fileManager_.pumpOutgoingChunks(sendPacketHelper, 1, SessionTarget::Host)) break;
                filesSent = true;
            }
            if (maySendFiles && hostSyncMgr.pumpOutgoingSync(sendPacketHelper, pieces)) filesSent = true;
            if (filesSent) lastFileTick = frameStart;

            if (clipboardSyncEnabled_.load() && (hostLivePermissions_.load() & PERM_CLIPBOARD) && (frameStart - lastClipboardCheck >= hostClipboardLookMs_.load())) {
                lastClipboardCheck = frameStart;
                std::string newClip;
                if (clipboardManager_.pollLocalChange(newClip) && peerCanTakeText(newClip, viewerTakesLongText_)) {
                    outgoingText = { std::move(newClip), ++clipboardTextId_, clipboardManager_.copies() };
                }
                clipFileMgr_.pollLocalClipboardFiles([&enqueueHostPacket](PacketType t, const std::vector<uint8_t>& p) {
                    enqueueHostPacket(t, 0, p, false);
                    return true;
                }, SessionTarget::Host);
            }
            if (outboxHasRoom && !textQueued) {   // one piece at a time, so the picture does not wait behind them
                if (auto packet = nextClipboardPacket(outgoingText, hostLivePermissions_.load())) {
                    enqueueHostPacketMove(PacketType::CLIPBOARD_TEXT, 0, std::move(*packet), false);
                }
            }

            sleepUntilFrame(pacer.nextWake(std::chrono::steady_clock::now(), effectiveFps));
        }

        endSession();
        if (sendWorkerThread.joinable()) {
            try { sendWorkerThread.join(); } catch (...) {}
        }
        if (readerThread.joinable()) {
            try { readerThread.join(); } catch (...) {}
        }
        if (syncThread.joinable()) {
            try { syncThread.join(); } catch (...) {}
        }
        hostSyncMgr.reset();   // removes unfinished temporary files

        if (identity_.settings().lockWorkstationOnDisconnect) {
#if defined(_WIN32)
            LockWorkStation();
#endif
        }
    } catch (...) {}

    cleanup();
}

} // namespace cppdesk
