// Regression tests for the host/viewer session fixes (worker H). Only worker H edits this file.

namespace {

// A peer that speaks the wire protocol by hand, so a test can go silent, stop reading or answer as a stranger.
struct FixHWire {
    uintptr_t sock = ~uintptr_t(0);
    AesGcmSessionCipher tx, rx;
    uint64_t txSeq = 0, rxSeq = 0;
    std::mutex mu;
    uint8_t perms = 0;   // what the host granted
    int result = -1;     // the AuthResultCode it sent
    const PairingKey* hostKey = nullptr;   // loginAsHost: the key it proves, none for a host from before pairing
    uint32_t iterations = CryptoUtils::kDefaultPbkdf2Iterations;   // loginAsHost: what its challenge asks for
    int sendLateMs = 0;  // loginAsViewer: send one more packet after this long, and only then read the answer
    std::string hostPassword = "pw";   // loginAsHost: what it believes the password is
    bool confirms = true;              // loginAsHost: proves it knows the password before it accepts
    std::string viewerPassword;        // loginAsViewer: logs in with it, if set
    uint8_t viewerMode = AUTH_MODE_CPACE;               // loginAsViewer: the mode number it claims for that
    std::function<void(cpace::Point&, cpace::Key&)> bend;   // loginAsViewer: changes a share and its tag before they go out
    std::string helloSeen;             // loginAsViewer: if set, the name it believes its HELLO carried
    bool confirmed = false;            // loginAsViewer: the host proved it knows the password
    uint64_t firstSeq = 0;   // loginAsHost: the number on its first encrypted frame (loginAsViewer: set txSeq)

    ~FixHWire() { close(); }
    void close() { closeSocketHandle(sock); }

    bool readable(int ms) const {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(toSocket(sock), &set);
        timeval tv{ms / 1000, (ms % 1000) * 1000};
        return select(socket_select_nfds(toSocket(sock)), &set, nullptr, nullptr, &tv) > 0;
    }
    bool send(PacketType pt, const void* data = nullptr, size_t len = 0) {
        return NetworkEngine::sendFrame(sock, pt, 0, data, len, mu, &tx, &txSeq);
    }
    bool send(PacketType pt, const std::vector<uint8_t>& p) { return send(pt, p.data(), p.size()); }
    bool recv(FrameHeader& h, std::vector<uint8_t>& p) { return NetworkEngine::recvFrame(sock, h, p, &rx, &rxSeq); }

    // Reads until a packet of this type that satisfies ok arrives; false on timeout or a closed connection.
    bool waitFor(PacketType want, int ms, std::function<bool(const std::vector<uint8_t>&)> ok = {}) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
            if (left <= 0 || !readable(static_cast<int>(left))) return false;
            FrameHeader h{};
            std::vector<uint8_t> p;
            if (!recv(h, p)) return false;
            if (h.type == static_cast<uint8_t>(want) && (!ok || ok(p))) return true;
        }
    }

    // Logs in as a viewer without a password on a host that accepts everyone, or with a reboot token.
    bool loginAsViewer(uint16_t port, uint64_t viewerId = 400000001ULL, int rcvBuf = 0, const std::string& tokenHex = {},
                       const std::string& version = CPP_DESK_VERSION) {
        socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (rcvBuf) setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvBuf), sizeof(rcvBuf));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sock = fromSocket(s);
        if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) return false;
        EcdhKeyExchange ecdh;
        if (!ecdh.initialize()) return false;
        const auto& pub = ecdh.localPublicKey();
        auto writeHello = [&](ByteWriter& to, const std::string& name) {
            to.writeU16(PROTOCOL_VERSION);
            to.writeU64(viewerId);
            to.writeString(name);
            to.writeU16(static_cast<uint16_t>(pub.size()));
            to.writeBytes(pub.data(), pub.size());
            to.writeString(version);
        };
        ByteWriter hello, believed;
        writeHello(hello, "FixHViewer");
        writeHello(believed, helloSeen.empty() ? "FixHViewer" : helloSeen);
        FrameHeader h{};
        std::vector<uint8_t> p;
        if (!NetworkEngine::sendFrame(sock, PacketType::HELLO, 0, hello.buffer().data(), hello.buffer().size(), mu)) return false;
        if (!readable(8000) || !NetworkEngine::recvFrame(sock, h, p) ||
            h.type != static_cast<uint8_t>(PacketType::AUTH_CHALLENGE)) return false;
        ByteReader r(p);
        const uint64_t hostId = r.readU64();
        (void)r.readString();
        std::array<uint8_t, 32> nonce{}, key{};
        r.readBytes(nonce.data(), nonce.size());
        r.readU8();
        const auto hostPub = r.readBytesVector(r.readU16());
        if (!ecdh.computeSharedSessionKey(hostPub.data(), hostPub.size(), hostId, viewerId, nonce, key)) return false;
        if (!tx.initialize(key, false) || !rx.initialize(key, false)) return false;
        std::vector<uint8_t> resp(33, 0);
        resp[0] = AUTH_MODE_NONE;
        if (const auto token = CryptoUtils::fromHex(tokenHex); token.size() == 32) {
            resp[0] = AUTH_MODE_REBOOT_TOKEN;
            std::memcpy(resp.data() + 1, token.data(), 32);
        }
        std::array<cpace::LoginSlot, cpace::kMaxLoginSlots> slots;
        cpace::Bytes sid;
        confirmed = false;
        if (!viewerPassword.empty()) {
            (void)r.readString();
            r.readU8();   // caps
            r.readU8();   // pair flags
            r.readBytesVector(r.readU16());
            r.readBytesVector(r.readU16());
            std::array<uint8_t, 16> salt{};
            r.readBytes(salt.data(), salt.size());
            const uint32_t iter = r.readU32();
            sid = cpace::loginSessionId(believed.buffer(), p.data(), p.size() - r.remaining());
            cpace::Key token{};
            CryptoUtils::pbkdf2Sha256(viewerPassword, salt.data(), salt.size(), iter, token);
            resp[0] = viewerMode;
            const uint8_t n = r.readU8();
            resp.push_back(n);
            for (uint8_t i = 0; i < n; ++i) {
                cpace::Point theirs{};
                r.readBytes(theirs.data(), theirs.size());
                if (!slots[i].start(false, token, hostId, viewerId, i, sid) || !slots[i].finish(theirs)) return false;
                cpace::Point share = slots[i].share();
                cpace::Key tag = slots[i].ownTag();
                if (bend) bend(share, tag);
                resp.insert(resp.end(), share.begin(), share.end());
                resp.insert(resp.end(), tag.begin(), tag.end());
            }
        }
        if (!send(PacketType::AUTH_RESPONSE, resp)) return false;
        if (sendLateMs) {
            std::this_thread::sleep_for(std::chrono::milliseconds(sendLateMs));
            send(PacketType::PING);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        for (;;) {
            if (!readable(8000) || !recv(h, p)) return false;
            if (h.type == static_cast<uint8_t>(PacketType::AUTH_CONFIRM) && p.size() == 33 && p[0] < slots.size()) {
                cpace::Key tag{};
                std::memcpy(tag.data(), p.data() + 1, tag.size());
                confirmed = slots[p[0]].verifyPeerTag(tag);
                key = cpace::loginSessionKey(key, slots[p[0]].isk(), sid);
                if (!confirmed || !tx.initialize(key, false) || !rx.initialize(key, false)) return false;
            }
            if (h.type != static_cast<uint8_t>(PacketType::AUTH_RESULT) || p.empty()) continue;
            result = p[0];
            if (p.size() > 1) perms = p[1];
            if (p[0] == static_cast<uint8_t>(AuthResultCode::Accepted)) return true;
        }
    }

    // Plays the host for a viewer that dialled in; the credential it sent lands in mode and digest.
    bool loginAsHost(uintptr_t accepted, uint64_t hostId, AuthResultCode answer, uint8_t& mode, std::string& digestHex) {
        close();
        sock = accepted;
        txSeq = firstSeq;
        rxSeq = 0;
        FrameHeader h{};
        std::vector<uint8_t> p;
        if (!readable(5000) || !NetworkEngine::recvFrame(sock, h, p) || h.type != static_cast<uint8_t>(PacketType::HELLO)) return false;
        ByteReader r(p);
        r.readU16();
        const uint64_t viewerId = r.readU64();
        (void)r.readString();
        const auto viewerPub = r.readBytesVector(r.readU16());
        EcdhKeyExchange ecdh;
        std::array<uint8_t, 32> nonce{}, key{};
        if (!ecdh.initialize() || !CryptoUtils::randomBytes(nonce.data(), nonce.size())) return false;
        const auto& pub = ecdh.localPublicKey();
        ByteWriter w;
        w.writeU64(hostId);
        w.writeString("FixHHost");
        w.writeBytes(nonce.data(), nonce.size());
        w.writeU8(1);
        w.writeU16(static_cast<uint16_t>(pub.size()));
        w.writeBytes(pub.data(), pub.size());
        w.writeString("");
        const cpace::Bytes helloBytes = p;
        w.writeU8(hostKey ? AUTH_CAP_CPACE | AUTH_CAP_PAIRING : AUTH_CAP_CPACE);
        if (hostKey) {
            PairingKey::Signature sig{};
            if (!hostKey->sign(CryptoUtils::pairingTranscript('H', hostId, viewerId, nonce, pub, viewerPub), sig)) return false;
            w.writeU8(PAIR_FLAG_ALLOW_NEW);
            w.writeU16(static_cast<uint16_t>(hostKey->publicKey().size()));
            w.writeBytes(hostKey->publicKey().data(), hostKey->publicKey().size());
            w.writeU16(static_cast<uint16_t>(sig.size()));
            w.writeBytes(sig.data(), sig.size());
        }
        const std::array<uint8_t, 16> salt{};
        w.writeBytes(salt.data(), salt.size());
        w.writeU32(iterations);
        const cpace::Bytes sid = cpace::loginSessionId(helloBytes, w.buffer().data(), w.buffer().size());
        cpace::Key token{};
        cpace::LoginSlot slot;
        if (!CryptoUtils::pbkdf2Sha256(hostPassword, salt.data(), salt.size(), iterations, token) ||
            !slot.start(true, token, hostId, viewerId, 0, sid)) return false;
        w.writeU8(1);
        w.writeBytes(slot.share().data(), slot.share().size());
        if (!NetworkEngine::sendFrame(sock, PacketType::AUTH_CHALLENGE, 0, w.buffer().data(), w.buffer().size(), mu)) return false;
        if (!ecdh.computeSharedSessionKey(viewerPub.data(), viewerPub.size(), hostId, viewerId, nonce, key)) return false;
        if (!tx.initialize(key, true) || !rx.initialize(key, true)) return false;
        if (!readable(8000) || !recv(h, p) || h.type != static_cast<uint8_t>(PacketType::AUTH_RESPONSE) || p.size() < 33) return false;
        mode = p[0];
        digestHex = CryptoUtils::toHex(p.data() + 1, 32);
        if (mode == AUTH_MODE_CPACE && confirms && answer == AuthResultCode::Accepted) {
            cpace::Point theirs{};
            if (p.size() < 34 + theirs.size() || p[33] != 1) return false;
            std::memcpy(theirs.data(), p.data() + 34, theirs.size());
            if (!slot.finish(theirs)) return false;
            const cpace::Key tag = slot.ownTag();
            std::vector<uint8_t> proof(1, 0);
            proof.insert(proof.end(), tag.begin(), tag.end());
            key = cpace::loginSessionKey(key, slot.isk(), sid);
            if (!send(PacketType::AUTH_CONFIRM, proof) || !tx.initialize(key, true) || !rx.initialize(key, true)) return false;
        }
        ByteWriter res;
        res.writeU8(static_cast<uint8_t>(answer));
        res.writeU8(PERM_ALL);
        res.writeString("");
        return send(PacketType::AUTH_RESULT, res.buffer());
    }
};

struct FixHListener {
    socket_t s = INVALID_SOCKET_VAL;
    uint16_t port = 0;
    explicit FixHListener(int rcvBuf = 0) {
        socket_init_network();
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (rcvBuf) setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvBuf), sizeof(rcvBuf));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(a);
        bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        listen(s, 5);
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
        port = ntohs(a.sin_port);
    }
    ~FixHListener() { socket_close(s); }
    uintptr_t accept(int ms) const {
        FixHWire probe;
        probe.sock = fromSocket(s);
        const bool ready = probe.readable(ms);
        probe.sock = ~uintptr_t(0);
        return ready ? fromSocket(::accept(s, nullptr, nullptr)) : ~uintptr_t(0);
    }
};

// A host that accepts everyone with full permissions; its config lives in a temp dir.
struct FixHHost {
    std::filesystem::path dir;
    IdentityManager id;
    std::unique_ptr<NetworkEngine> net;
    explicit FixHHost(int inst) : id(inst) {
        dir = std::filesystem::temp_directory_path() / ("cppdesk_fix_h_" + std::to_string(inst));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        id.setConfigPathForTest(dir / "id.ini");
        id.loadOrCreate();
        AppSettings s = id.settings();
        s.defaultPermissions = PERM_ALL;
        s.lockWorkstationOnDisconnect = false;
        id.updateSettings(s);
        net = std::make_unique<NetworkEngine>(id);
        net->setClipboardSyncEnabled(false);
        net->setAutoAcceptIncoming(true);
    }
    ~FixHHost() {
        net.reset();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::vector<uint8_t> fixHTerminalInput(const std::string& text) {
    ByteWriter w;
    w.writeU8(static_cast<uint8_t>(TerminalStreamKind::StdinInput));
    w.writeU32(static_cast<uint32_t>(text.size()));
    w.writeBytes(text.data(), text.size());
    return w.takeBuffer();
}

template <class F> bool fixHWait(F cond, int ms = 4000) {
    for (int i = 0; i < ms / 25; ++i) { if (cond()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(25)); }
    return cond();
}

template <class H> std::vector<uint8_t> fixHPacket(const H& hdr, const std::vector<uint8_t>& body = {}) {
    std::vector<uint8_t> p(sizeof(hdr) + body.size());
    std::memcpy(p.data(), &hdr, sizeof(hdr));
    if (!body.empty()) std::memcpy(p.data() + sizeof(hdr), body.data(), body.size());
    return p;
}

// net 1: input nobody reads must not hold up the session or the end of the terminal
void fixH_BusyTerminal() {
    std::cout << "[FIX-H] net 1: terminal input to a busy shell...\n" << std::flush;
    FixHHost host(4950);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));

    std::string out;
    v.send(PacketType::TERMINAL_DATA, fixHTerminalInput("echo fixh-one"));
    TEST_ASSERT(v.waitFor(PacketType::TERMINAL_DATA, 8000, [&](const std::vector<uint8_t>& p) {
        out.append(p.begin() + static_cast<std::ptrdiff_t>(std::min(p.size(), sizeof(TerminalDataHeader))), p.end());
        return out.find("fixh-one") != std::string::npos;
    }));

    const auto held = host.dir / "held.txt";
#if defined(_WIN32)
    v.send(PacketType::TERMINAL_DATA, fixHTerminalInput("ping -n 20 127.0.0.1 >\"" + held.string() + "\""));
#elif defined(__linux__)
    v.send(PacketType::TERMINAL_DATA, fixHTerminalInput("setsid sleep 20"));   // leaves the shell's process group, keeps its stdin
#else
    v.send(PacketType::TERMINAL_DATA, fixHTerminalInput("sleep 20"));
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
#if defined(_WIN32)
    TEST_ASSERT(std::filesystem::exists(held));
#endif
    const std::string filler(30000, '#');
    for (int i = 0; i < 10; ++i) v.send(PacketType::TERMINAL_DATA, fixHTerminalInput(filler));
    PingPacket ping{0x1234567890ULL, 0};
    v.send(PacketType::PING, &ping, sizeof(ping));
    TEST_ASSERT(v.waitFor(PacketType::PONG, 4000, [](const std::vector<uint8_t>& p) {
        uint64_t ts = 0;
        if (p.size() >= 8) std::memcpy(&ts, p.data(), 8);
        return ts == 0x1234567890ULL;
    }));

    auto stopped = std::async(std::launch::async, [&] { host.net->updateHostSessionPermissions(PERM_ALL & ~PERM_INPUT); });
    TEST_ASSERT(stopped.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
#if defined(_WIN32)
    std::error_code ec;   // ping keeps the file open for as long as it lives
    TEST_ASSERT(fixHWait([&] { std::filesystem::remove(held, ec); return !std::filesystem::exists(held); }, 2000));
#endif
    stopped.wait();
}

#if defined(_WIN32)
RemoteRebootConfirmPayload fixHConfirm(uint64_t viewerId, uint8_t permissions) {
    const std::atomic<uint8_t> live{permissions};
    return makeRebootConfirm(viewerId, 5, permissions, live);
}

// net 4, host side: a token that could not be stored is not handed out
void fixH_RebootTokenNotStored() {
    std::cout << "[FIX-H] net 4: reboot token that cannot be saved...\n" << std::flush;
    const auto dir = std::filesystem::temp_directory_path() / "cppdesk_fix_h_token";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);   // ordinary folder: its access list is not strict enough, as on a non-admin host
    WindowsServiceManager::setRebootTokenDirForTest(dir.wstring());
    auto confirm = fixHConfirm(777888999ULL, PERM_ALL);
    TEST_ASSERT(confirm.accepted && confirm.countdownSeconds == 5);
    TEST_ASSERT(confirm.resumeTokenHex.empty());

    std::filesystem::remove_all(dir, ec);           // the manager creates it itself, with the right access list
    confirm = fixHConfirm(777888999ULL, PERM_ALL);
    TEST_ASSERT(confirm.accepted && confirm.resumeTokenHex.size() == 64);
    TEST_ASSERT(WindowsServiceManager::validateAndConsumeRebootToken(confirm.resumeTokenHex, 777888999ULL));

    // The token brings back what the viewer had, not everything
    FixHHost host(4962);
    TEST_ASSERT(host.net->start());
    confirm = fixHConfirm(400000001ULL, PERM_INPUT);
    {
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 0, confirm.resumeTokenHex));
        TEST_ASSERT(v.perms == PERM_INPUT);
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().permissions == PERM_INPUT; }));   // set just after the answer
    }
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));

    // A file from v1.0.x ends before the permissions: nobody knows what they were, so it is refused
    confirm = fixHConfirm(400000001ULL, PERM_ALL);
    std::filesystem::resize_file(dir / "reboot_token.bin", 4 + 4 + 64 + 8 + 8, ec);
    TEST_ASSERT(!ec);
    FixHWire old;
    TEST_ASSERT(!old.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 0, confirm.resumeTokenHex));
    old.close();
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));

    // A permission taken away during the countdown does not come back, not even when the file cannot be touched
    for (const bool heldOpen : {false, true}) {
        {
            FixHWire v;
            TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
            TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
            host.net->updateHostSessionPermissions(PERM_INPUT | PERM_CLIPBOARD);
            confirm = fixHConfirm(400000001ULL, PERM_INPUT | PERM_CLIPBOARD);
            TEST_ASSERT(confirm.resumeTokenHex.size() == 64);
            host.net->updateHostSessionPermissions(PERM_ALL);   // giving more keeps the token
            TEST_ASSERT(WindowsServiceManager::hasPendingRebootToken());
            const HANDLE file = heldOpen ? CreateFileW((dir / "reboot_token.bin").c_str(), GENERIC_READ, FILE_SHARE_READ,
                                                       nullptr, OPEN_EXISTING, 0, nullptr) : INVALID_HANDLE_VALUE;
            TEST_ASSERT(heldOpen == (file != INVALID_HANDLE_VALUE));
            host.net->updateHostSessionPermissions(PERM_ALL & ~PERM_CLIPBOARD);
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        }
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));
        TEST_ASSERT(!WindowsServiceManager::hasPendingRebootToken());
        FixHWire back;
        TEST_ASSERT(!back.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 0, confirm.resumeTokenHex));
        back.close();
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));
    }

    // A new token after that works again
    confirm = fixHConfirm(400000001ULL, PERM_INPUT);
    TEST_ASSERT(WindowsServiceManager::validateAndConsumeRebootToken(confirm.resumeTokenHex, 400000001ULL));

    WindowsServiceManager::setRebootTokenDirForTest(L"");
    std::filesystem::remove_all(dir, ec);
}
#endif

#if defined(_WIN32)
// rv4 8: a host user who ends or refuses the session also ends the right to come back after the restart
void fixH_RebootTokenAfterRefusal() {
    std::cout << "[FIX-H] rv4 8: reboot token after the host user said no...\n" << std::flush;
    constexpr uint64_t viewerId = 400000001ULL;
    const auto dir = std::filesystem::temp_directory_path() / "cppdesk_fix_h_token2";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    WindowsServiceManager::setRebootTokenDirForTest(dir.wstring());
    FixHHost host(4968);
    TEST_ASSERT(host.net->start());

    // Disconnect
    {
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
        const auto confirm = fixHConfirm(viewerId, PERM_ALL);
        TEST_ASSERT(WindowsServiceManager::hasPendingRebootToken());
        host.net->endHostSession();
        TEST_ASSERT(!WindowsServiceManager::hasPendingRebootToken());
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));
        FixHWire back;
        TEST_ASSERT(!back.loginAsViewer(host.net->hostListenPort(), viewerId, 0, confirm.resumeTokenHex));
    }
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));

    // A permission taken away, or the session ended, while the token was being written
    for (const uint8_t left : {uint8_t(PERM_ALL & ~PERM_CLIPBOARD), uint8_t(0)}) {
        const std::atomic<uint8_t> live{left};
        TEST_ASSERT(makeRebootConfirm(viewerId, 5, PERM_ALL, live).resumeTokenHex.empty());
        TEST_ASSERT(!WindowsServiceManager::hasPendingRebootToken());
    }

    // Decline drops it; the app closing while it asks, as in the restart itself, does not
    host.net->setAutoAcceptIncoming(false);
    for (const bool declined : {true, false}) {
        TEST_ASSERT(fixHConfirm(viewerId, PERM_ALL).resumeTokenHex.size() == 64);
        FixHWire v;
        auto login = std::async(std::launch::async, [&] { return v.loginAsViewer(host.net->hostListenPort()); });
        TEST_ASSERT(fixHWait([&] { return host.net->pendingIncomingRequest().active; }, 8000));
        if (declined) host.net->respondToIncomingRequest(false, 0);
        else host.net->stop();
        TEST_ASSERT(!login.get());
        TEST_ASSERT(WindowsServiceManager::hasPendingRebootToken() == !declined);
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));
    }

    WindowsServiceManager::setRebootTokenDirForTest(L"");
    std::filesystem::remove_all(dir, ec);
}
#endif

bool fixHDial(FixHWire& w, uint16_t port) {
    const socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    w.sock = fromSocket(s);
    return connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
}

bool fixHHello(FixHWire& w) {
    const std::vector<uint8_t> hello(100, 0);
    return NetworkEngine::sendFrame(w.sock, PacketType::HELLO, 0, hello.data(), hello.size(), w.mu);
}

bool fixHToldBusy(FixHWire& w) {
    FrameHeader h{};
    std::vector<uint8_t> p;
    return w.readable(4000) && NetworkEngine::recvFrame(w.sock, h, p) &&
           h.type == static_cast<uint8_t>(PacketType::AUTH_RESULT) && !p.empty() &&
           p[0] == static_cast<uint8_t>(AuthResultCode::HostBusy);
}

// A refused viewer gets the reason, also when it is slow: on Windows a packet that reaches a closed socket wipes the answer
void fixH_RefusalIsRead() {
    std::cout << "[FIX-H] a refusal read late...\n" << std::flush;
    FixHHost host(4969);
    TEST_ASSERT(host.net->start());
    {   // the login itself is refused
        FixHWire v;
        v.sendLateMs = 300;
        TEST_ASSERT(!v.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 0, std::string(64, 'a')));
        TEST_ASSERT(v.result == static_cast<int>(AuthResultCode::InvalidPassword));
    }
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));

    FixHWire active;   // from here on the host is busy
    TEST_ASSERT(active.loginAsViewer(host.net->hostListenPort()));
    for (const int helloAfterMs : {0, 150}) {
        FixHWire w;
        TEST_ASSERT(fixHDial(w, host.net->hostListenPort()));
        std::this_thread::sleep_for(std::chrono::milliseconds(helloAfterMs));
        fixHHello(w);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        TEST_ASSERT(fixHToldBusy(w));
    }

    // One that never stops sending does not keep the next one waiting
    FixHWire chatty, next;
    TEST_ASSERT(fixHDial(chatty, host.net->hostListenPort()));
    std::atomic<bool> done{false};
    std::thread chat([&] { while (!done.load() && fixHHello(chatty)) std::this_thread::sleep_for(std::chrono::milliseconds(5)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto start = std::chrono::steady_clock::now();
    TEST_ASSERT(fixHDial(next, host.net->hostListenPort()) && fixHHello(next) && fixHToldBusy(next));
    TEST_ASSERT(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    done.store(true);
    chat.join();
}

// The same through a relay, where the host must also stay free to serve the next one and to keep its registration
void fixH_RefusalThroughRelay() {
    std::cout << "[FIX-H] a refusal through a relay...\n" << std::flush;
    FixHHost host(4970);
    TEST_ASSERT(host.net->startLocalRelayServer(DEFAULT_RELAY_PORT));
    const uint16_t relayPort = host.net->localRelayPort();
    host.id.setRelayServerAddress("127.0.0.1:" + std::to_string(relayPort));
    TEST_ASSERT(host.net->start());
    TEST_ASSERT(fixHWait([&] { return host.net->localRelayPeerCount() == 1; }, 8000));
    FixHWire active;
    TEST_ASSERT(active.loginAsViewer(host.net->hostListenPort()));
    auto bridge = [&](FixHWire& w) {
        ByteWriter req;
        req.writeU64(host.id.deskId());
        FrameHeader h{};
        std::vector<uint8_t> p;
        return fixHDial(w, relayPort) &&
               NetworkEngine::sendFrame(w.sock, PacketType::RELAY_CONNECT_REQ, 0, req.buffer().data(), req.buffer().size(), w.mu) &&
               w.readable(5000) && NetworkEngine::recvFrame(w.sock, h, p) &&
               h.type == static_cast<uint8_t>(PacketType::RELAY_BRIDGE_READY) && p.size() == 1 && p[0] == 1;
    };
    for (const int helloAfterMs : {0, 150}) {
        FixHWire w;
        TEST_ASSERT(bridge(w));
        std::this_thread::sleep_for(std::chrono::milliseconds(helloAfterMs));
        fixHHello(w);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        TEST_ASSERT(fixHToldBusy(w));
    }

    {   // The relay closes both ends as soon as the host is done, so the host has to wait for the viewer first
        FixHWire w;
        TEST_ASSERT(bridge(w) && fixHToldBusy(w));
        TEST_ASSERT(!w.readable(200));
    }

    // Viewers that stay connected after the answer do not hold up the next one
    std::array<FixHWire, 6> silent;
    const auto start = std::chrono::steady_clock::now();
    for (auto& w : silent) TEST_ASSERT(bridge(w) && fixHToldBusy(w));
    TEST_ASSERT(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1500));
    TEST_ASSERT(host.net->localRelayPeerCount() == 1);
}

// rv1 1: a person who says no is asked once, however the connection was lost
void fixH_DeclinedReconnect() {
    std::cout << "[FIX-H] rv1 1: a reconnect that is declined...\n" << std::flush;
    FixHHost me(4963);
    TEST_ASSERT(me.net->startViewerOnly());
    NetworkEngine& viewer = *me.net;
    FixHListener l;
    FixHWire host;
    uint8_t mode = 0;
    std::string digest;
    auto serve = [&](AuthResultCode answer, int ms = 8000) {
        const uintptr_t s = l.accept(ms);
        return s != ~uintptr_t(0) && host.loginAsHost(s, 500000004ULL, answer, mode, digest);
    };
    auto connect = [&] {
        viewer.connectToRemote("127.0.0.1:" + std::to_string(l.port), "");
        return serve(AuthResultCode::Accepted) &&
               fixHWait([&] { return viewer.viewerStats().state == ViewerConnectionState::Connected; }, 5000);
    };
    auto gaveUp = [&] {
        return fixHWait([&] { return viewer.viewerStats().state == ViewerConnectionState::Error; }, 2000) &&
               !viewer.isRebootPending() && viewer.viewerStats().statusMessage.find("attempts") == std::string::npos;
    };

    // After a plain drop
    TEST_ASSERT(connect());
    host.close();
    TEST_ASSERT(serve(AuthResultCode::RejectedByUser));
    TEST_ASSERT(gaveUp());
    TEST_ASSERT(!serve(AuthResultCode::RejectedByUser, 4500));
    viewer.disconnectViewer();

    // After a remote reboot
    TEST_ASSERT(connect());
    TEST_ASSERT(viewer.requestRemoteReboot() && host.waitFor(PacketType::REMOTE_REBOOT_REQUEST, 4000));
    std::vector<uint8_t> buf;
    serializeRemoteRebootConfirm(RemoteRebootConfirmPayload{}, buf);
    host.send(PacketType::REMOTE_REBOOT_CONFIRM, buf);
    TEST_ASSERT(fixHWait([&] { return viewer.isRebootPending(); }));
    host.close();
    TEST_ASSERT(serve(AuthResultCode::RejectedByUser));
    TEST_ASSERT(gaveUp());
    TEST_ASSERT(!serve(AuthResultCode::RejectedByUser, 4500));
    viewer.disconnectViewer();

    // The person at the viewer cancels the 2FA question
    TEST_ASSERT(connect());
    host.close();
    TEST_ASSERT(serve(AuthResultCode::TotpRequired));
    TEST_ASSERT(fixHWait([&] { return viewer.viewerStats().state == ViewerConnectionState::WaitingTotp; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));   // the state shows just before the wait starts
    viewer.cancelViewerTotp();
    TEST_ASSERT(gaveUp());
    TEST_ASSERT(!serve(AuthResultCode::RejectedByUser, 4500));
    viewer.disconnectViewer();
}

// rv1 3: a monitor that is not there is replaced once, not on every frame
void fixH_MissingMonitor() {
    std::cout << "[FIX-H] rv1 3: a monitor that no longer exists...\n" << std::flush;
    FixHHost host(4964);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
    TEST_ASSERT(v.waitFor(PacketType::VIDEO_CONFIG, 5000));   // the one every session starts with
    ByteWriter w;
    w.writeI32(99);
    v.send(PacketType::MONITOR_SELECT, w.buffer());
    TEST_ASSERT(v.waitFor(PacketType::VIDEO_CONFIG, 5000));
    TEST_ASSERT(!v.waitFor(PacketType::VIDEO_CONFIG, 1500));
}

// rv1 6: a press that was on its way when the permission went is not carried out
void fixH_PressDuringRevoke() {
    std::cout << "[FIX-H] rv1 6: a press while the permission is taken away...\n" << std::flush;
    FixHHost host(4965);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));   // or the login could still set the permissions
    for (const bool mouse : {false, true}) {
        std::atomic<int> presses{0}, releases{0};
        std::promise<void> letGo;
        std::shared_future<void> gate = letGo.get_future().share();
        host.net->setHostKeySinkForTest([&, gate](uint16_t vk, bool down) {
            if (vk != 0 && down) ++presses;
            if (vk == 0 && releases++ == 0) gate.wait();   // holds the input lock, so the press below has to wait for it
        });
        std::thread first([&] { host.net->updateHostSessionPermissions(PERM_ALL & ~PERM_INPUT); });
        TEST_ASSERT(fixHWait([&] { return releases.load() == 1; }));
        host.net->updateHostSessionPermissions(PERM_ALL);
        ByteWriter w;
        if (mouse) {
            w.writeU8(static_cast<uint8_t>(MouseButtonId::Middle));
            w.writeU8(1);
            w.writeF32(0.5f);
            w.writeF32(0.5f);
        } else {
            w.writeU16(0x41);
            w.writeU16(0);
            w.writeU8(1);
            w.writeU8(0);
        }
        v.send(mouse ? PacketType::INPUT_MOUSE_BUTTON : PacketType::INPUT_KEY_EVENT, w.buffer());
        std::this_thread::sleep_for(std::chrono::milliseconds(500));   // the host has read it by now
        std::thread second([&] { host.net->updateHostSessionPermissions(PERM_ALL & ~PERM_INPUT); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        letGo.set_value();
        first.join();
        second.join();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        TEST_ASSERT(presses.load() == 0);
        host.net->setHostKeySinkForTest(nullptr);
        host.net->updateHostSessionPermissions(PERM_ALL);
    }
}

// rv2 4: an error in the host loop ends the session, not the app
void fixH_HostLoopError() {
    std::cout << "[FIX-H] rv2 4: an error in the host loop...\n" << std::flush;
    auto host = std::make_unique<FixHHost>(4966);
    static std::atomic<bool> fail{false};
    host->net->setHostLoopHookForTest([] { if (fail.exchange(false)) throw std::bad_alloc(); });
    TEST_ASSERT(host->net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host->net->hostListenPort()));
    TEST_ASSERT(v.waitFor(PacketType::VIDEO_CONFIG, 5000));
    fail.store(true);   // the viewer stays connected and silent
    const bool ended = fixHWait([&] { return host->net->hostSessionSlotFreeForTest(); }, 8000);
    TEST_ASSERT(ended);
    if (!ended) { (void)host.release(); return; }   // stopping it would wait for the stuck session for ever
    FixHWire next;
    TEST_ASSERT(next.loginAsViewer(host->net->hostListenPort()));
}

// The release of the Enter that starts a connection, and a mouse that moves meanwhile, wait for the login: a host
// that reads anything else before it hangs up
void fixH_InputDuringLogin() {
    std::cout << "[FIX-H] keys and mouse during the login...\n" << std::flush;
    FixHHost me(4970);
    TEST_ASSERT(me.net->startViewerOnly());
    NetworkEngine& viewer = *me.net;
    FixHListener l;
    FixHWire host;
    std::atomic<bool> stop{false};
    std::thread hands([&] {
        while (!stop.load()) {
            viewer.sendKeyEvent(0x0D, 0x1C, false, false);
            viewer.sendMouseMove(0.5f, 0.5f);
            std::this_thread::yield();
        }
    });
    viewer.connectToRemote("127.0.0.1:" + std::to_string(l.port), "pw");
    uint8_t mode = 0xFF;
    std::string digest;
    const uintptr_t s = l.accept(8000);
    TEST_ASSERT(s != ~uintptr_t(0) && host.loginAsHost(s, 500000011ULL, AuthResultCode::Accepted, mode, digest));
    TEST_ASSERT(mode == AUTH_MODE_CPACE);
    TEST_ASSERT(host.waitFor(PacketType::INPUT_KEY_EVENT, 5000));   // from here on they arrive
    stop = true;
    hands.join();
    viewer.disconnectViewer();
}

// net 4 and 5, viewer side
void fixH_RebootTokenViewer() {
    std::cout << "[FIX-H] net 4/5: which credential follows a remote reboot...\n" << std::flush;
    FixHHost me(4951);
    TEST_ASSERT(me.net->startViewerOnly());
    NetworkEngine& viewer = *me.net;
    FixHListener a, b;
    FixHWire host;
    uint8_t mode = 0xFF;
    std::string digest;
    const uint64_t idA = 500000001ULL, idOther = 500000002ULL;
    const std::string token(64, 'a');
    auto serve = [&](FixHListener& l, uint64_t id, AuthResultCode answer) {
        mode = 0xFF;
        const uintptr_t s = l.accept(8000);
        return s != ~uintptr_t(0) && host.loginAsHost(s, id, answer, mode, digest);
    };
    auto connected = [&] { return fixHWait([&] { return viewer.viewerStats().state == ViewerConnectionState::Connected; }, 5000); };
    auto confirm = [&](const std::string& tok) {
        RemoteRebootConfirmPayload c{};
        c.resumeTokenHex = tok;
        std::vector<uint8_t> buf;
        serializeRemoteRebootConfirm(c, buf);
        return host.send(PacketType::REMOTE_REBOOT_CONFIRM, buf);
    };
    auto reboot = [&](const std::string& tok) {
        return viewer.requestRemoteReboot() && host.waitFor(PacketType::REMOTE_REBOOT_REQUEST, 4000) && confirm(tok) &&
               fixHWait([&] { return viewer.isRebootPending(); });
    };

    viewer.connectToRemote("127.0.0.1:" + std::to_string(a.port), "pw");
    TEST_ASSERT(serve(a, idA, AuthResultCode::Accepted) && mode == AUTH_MODE_CPACE);
    TEST_ASSERT(connected());

    // Nobody asked for a reboot
    confirm(token);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    TEST_ASSERT(!viewer.isRebootPending() && !viewer.isAutoReconnectingWithToken());
    viewer.cancelAutoReconnection();

    // A refused token gives way to the password
    TEST_ASSERT(reboot(token));
    host.close();
    TEST_ASSERT(serve(a, idA, AuthResultCode::InvalidPassword) && mode == AUTH_MODE_REBOOT_TOKEN && digest == token);
    TEST_ASSERT(serve(a, idA, AuthResultCode::Accepted) && mode == AUTH_MODE_CPACE);
    TEST_ASSERT(connected() && !viewer.isRebootPending());
    viewer.cancelAutoReconnection();

    // Another PC answering at the same address does not get the token
    TEST_ASSERT(reboot(token));
    host.close();
    TEST_ASSERT(serve(a, idOther, AuthResultCode::Accepted) && mode == AUTH_MODE_CPACE);
    TEST_ASSERT(connected());
    viewer.cancelAutoReconnection();

    // A host that could not store a token: the password, and still the long wait for the restart
    TEST_ASSERT(reboot(""));
    TEST_ASSERT(!viewer.isAutoReconnectingWithToken());
    host.close();
    TEST_ASSERT(fixHWait([&] { return viewer.viewerStats().statusMessage.find("/40") != std::string::npos; }));
    TEST_ASSERT(serve(a, idA, AuthResultCode::Accepted) && mode == AUTH_MODE_CPACE);
    TEST_ASSERT(connected());

    // Disconnect, then dial another host
    TEST_ASSERT(reboot(token));
    viewer.disconnectViewer();
    TEST_ASSERT(!viewer.isRebootPending() && viewer.rebootResumeToken().empty());
    viewer.connectToRemote("127.0.0.1:" + std::to_string(b.port), "pw");
    TEST_ASSERT(serve(b, idOther, AuthResultCode::Accepted) && mode == AUTH_MODE_CPACE);
    viewer.disconnectViewer();
}

// net 7: the process list goes only to a viewer that may ask for it, and only after it asked
void fixH_DiagnosticsPermission() {
    std::cout << "[FIX-H] net 7: process list without permission...\n" << std::flush;
    FixHHost host(4952);
    TEST_ASSERT(host.net->start());
    {
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
        const uint8_t on = 1;
        v.send(PacketType::DIAGNOSTICS_REQ, &on, 1);
        TEST_ASSERT(v.waitFor(PacketType::SYSTEM_DIAGNOSTICS, 5000));
        host.net->updateHostSessionPermissions(PERM_ALL & ~PERM_INPUT);
        TEST_ASSERT(v.waitFor(PacketType::PERMISSION_UPDATE, 5000));
        v.waitFor(PacketType::SYSTEM_DIAGNOSTICS, 700);   // one that was already being sampled may still arrive
        TEST_ASSERT(!v.waitFor(PacketType::SYSTEM_DIAGNOSTICS, 3500));
    }
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));
    FixHWire next;
    TEST_ASSERT(next.loginAsViewer(host.net->hostListenPort()));
    TEST_ASSERT(!next.waitFor(PacketType::SYSTEM_DIAGNOSTICS, 2500));
}

// Reads slowly at first, then to the end; returns how much arrived.
size_t fixHReadLate(uintptr_t s) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    FixHWire rd;
    rd.sock = s;
    std::vector<char> buf(65536);
    size_t got = 0;
    while (rd.readable(4000)) {
        const int n = static_cast<int>(::recv(toSocket(s), buf.data(), static_cast<int>(buf.size()), 0));
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    return got;
}

// rv1 7 and 8: a closed tunnel waits for a program that still reads, and only for that
void fixH_TunnelFlush() {
    std::cout << "[FIX-H] rv1 7/8: closed tunnels whose program is slow, stuck or half closed...\n" << std::flush;
    const std::vector<uint8_t> chunk(50000, 0x5A);
    const size_t total = chunk.size() * 76;
    FixHHost host(4967);
    host.net->setTunnelFlushTimeoutForTest(1500);
    TEST_ASSERT(host.net->start());
    FixHListener app(8192);
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
    std::atomic<bool> done{false};
    std::thread drain([&] {   // a viewer that reads nothing would hold up the host's tunnel loop
        FrameHeader h{};
        std::vector<uint8_t> p;
        while (!done.load()) if (v.readable(50) && !v.recv(h, p)) break;
    });
    uint32_t id = 20;
    auto fill = [&] {
        ++id;
        v.send(PacketType::TUNNEL_OPEN, fixHPacket(TunnelOpenHeader{id, app.port, 0}));
        for (size_t i = 0; i < 76; ++i) v.send(PacketType::TUNNEL_DATA, fixHPacket(TunnelDataHeader{id, 50000}, chunk));
        return app.accept(5000);
    };
    auto closeTunnel = [&] { v.send(PacketType::TUNNEL_CLOSE, fixHPacket(TunnelCloseHeader{id, 0})); };
    auto readAll = [&](uintptr_t s, int pauseMs) {
        FixHWire rd;
        rd.sock = s;
        std::vector<char> buf(262144);
        size_t got = 0;
        while (rd.readable(4000)) {
            const int n = static_cast<int>(::recv(toSocket(s), buf.data(), static_cast<int>(buf.size()), 0));
            if (n <= 0) break;
            got += static_cast<size_t>(n);
            if (pauseMs) std::this_thread::sleep_for(std::chrono::milliseconds(pauseMs));
        }
        return got;
    };

    // rv4 11: pauses for longer than the limit, then reads: gets everything
    uintptr_t s = fill();
    TEST_ASSERT(s != ~uintptr_t(0));
    closeTunnel();
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    TEST_ASSERT(host.net->hostTunnelCountForTest() == 1);
    TEST_ASSERT(readAll(s, 0) == total);
    TEST_ASSERT(fixHWait([&] { return host.net->hostTunnelCountForTest() == 0; }, 5000));

    // Never reads: given up once three quarters of the 64 tunnels are in use; the ones still open stay
    FixHWire stuck;
    stuck.sock = fill();
    TEST_ASSERT(stuck.sock != ~uintptr_t(0));
    closeTunnel();
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    TEST_ASSERT(host.net->hostTunnelCountForTest() == 1);
    std::vector<uintptr_t> idle;
    for (int i = 0; i < 47; ++i) {
        v.send(PacketType::TUNNEL_OPEN, fixHPacket(TunnelOpenHeader{++id, app.port, 0}));
        idle.push_back(app.accept(5000));
        TEST_ASSERT(idle.back() != ~uintptr_t(0));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    TEST_ASSERT(host.net->hostTunnelCountForTest() == 47);
    for (const uintptr_t i : idle) socket_close(toSocket(i));
    TEST_ASSERT(fixHWait([&] { return host.net->hostTunnelCountForTest() == 0; }, 5000));

    // Reads slowly, for longer than the limit in all: gets everything
    s = fill();
    closeTunnel();
    TEST_ASSERT(s != ~uintptr_t(0) && readAll(s, 20) == total);

    // Finishes sending while the rest is on its way to it: still gets everything, closed by the peer first or not
    for (const bool peerClosed : {true, false}) {
        s = fill();
        TEST_ASSERT(s != ~uintptr_t(0));
        if (peerClosed) closeTunnel();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        shutdown(toSocket(s), SD_SEND);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        TEST_ASSERT(readAll(s, 0) == total);
    }
    TEST_ASSERT(fixHWait([&] { return host.net->hostTunnelCountForTest() == 0; }, 5000));
    done.store(true);
    drain.join();
}

// net 10: everything sent before the close arrives, on either end of a forwarded port
void fixH_TunnelTail() {
    std::cout << "[FIX-H] net 10: the end of a forwarded connection...\n" << std::flush;
    const std::vector<uint8_t> chunk(50000, 0x5A);
    const size_t total = chunk.size() * 76;   // under the 4 MB queue limit
    {
        FixHHost host(4953);
        TEST_ASSERT(host.net->start());
        FixHListener app(8192);
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
        v.send(PacketType::TUNNEL_OPEN, fixHPacket(TunnelOpenHeader{7, app.port, 0}));
        for (size_t i = 0; i < 76; ++i) v.send(PacketType::TUNNEL_DATA, fixHPacket(TunnelDataHeader{7, 50000}, chunk));
        v.send(PacketType::TUNNEL_CLOSE, fixHPacket(TunnelCloseHeader{7, 0}));
        const uintptr_t s = app.accept(5000);
        TEST_ASSERT(s != ~uintptr_t(0));
        if (s != ~uintptr_t(0)) TEST_ASSERT(fixHReadLate(s) == total);

        // More than the queue holds: the connection ends, and the other side is told
        v.send(PacketType::TUNNEL_OPEN, fixHPacket(TunnelOpenHeader{8, app.port, 0}));
        FixHWire stalled;
        stalled.sock = app.accept(5000);
        TEST_ASSERT(stalled.sock != ~uintptr_t(0));
        for (size_t i = 0; i < 300; ++i) v.send(PacketType::TUNNEL_DATA, fixHPacket(TunnelDataHeader{8, 50000}, chunk));
        TEST_ASSERT(v.waitFor(PacketType::TUNNEL_CLOSE, 5000, [](const std::vector<uint8_t>& p) {
            TunnelCloseHeader c{};
            if (p.size() >= sizeof(c)) std::memcpy(&c, p.data(), sizeof(c));
            return c.tunnelId == 8;
        }));
    }
    {
        FixHHost me(4954);
        TEST_ASSERT(me.net->startViewerOnly());
        uint16_t localPort = 0;
        { FixHListener free; localPort = free.port; }
        me.net->addPortForwardRule(localPort, 80, "fixh");
        FixHListener l;
        FixHWire host;
        uint8_t mode = 0;
        std::string digest;
        me.net->connectToRemote("127.0.0.1:" + std::to_string(l.port), "pw");
        const uintptr_t hs = l.accept(8000);
        TEST_ASSERT(hs != ~uintptr_t(0) && host.loginAsHost(hs, 500000003ULL, AuthResultCode::Accepted, mode, digest));
        auto dial = [&]() -> uintptr_t {
            for (int i = 0; i < 40; ++i) {
                socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                const int small = 8192;
                setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&small), sizeof(small));
                sockaddr_in a{};
                a.sin_family = AF_INET;
                a.sin_port = htons(localPort);
                a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) return fromSocket(s);
                socket_close(s);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            return ~uintptr_t(0);
        };
        auto opened = [&](uint32_t& tid) {
            return host.waitFor(PacketType::TUNNEL_OPEN, 5000, [&](const std::vector<uint8_t>& p) {
                TunnelOpenHeader o{};
                if (p.size() >= sizeof(o)) std::memcpy(&o, p.data(), sizeof(o));
                tid = o.tunnelId;
                return true;
            });
        };
        const uintptr_t app = dial();
        TEST_ASSERT(app != ~uintptr_t(0));
        uint32_t tid = 0;
        TEST_ASSERT(opened(tid));
        for (size_t i = 0; i < 76; ++i) host.send(PacketType::TUNNEL_DATA, fixHPacket(TunnelDataHeader{tid, 50000}, chunk));
        host.send(PacketType::TUNNEL_CLOSE, fixHPacket(TunnelCloseHeader{tid, 0}));
        if (app != ~uintptr_t(0)) TEST_ASSERT(fixHReadLate(app) == total);

        FixHWire stalled;
        stalled.sock = dial();
        uint32_t tid2 = 0;
        TEST_ASSERT(opened(tid2) && tid2 != tid);
        for (size_t i = 0; i < 300; ++i) host.send(PacketType::TUNNEL_DATA, fixHPacket(TunnelDataHeader{tid2, 50000}, chunk));
        TEST_ASSERT(host.waitFor(PacketType::TUNNEL_CLOSE, 5000, [&](const std::vector<uint8_t>& p) {
            TunnelCloseHeader c{};
            if (p.size() >= sizeof(c)) std::memcpy(&c, p.data(), sizeof(c));
            return c.tunnelId == tid2;
        }));
        me.net->disconnectViewer();
    }
}

// net 11: quitting does not wait for an unanswered request
void fixH_QuitWhileAsking() {
    std::cout << "[FIX-H] net 11: quitting while a request waits...\n" << std::flush;
    FixHHost host(4955), me(4956);
    host.net->setAutoAcceptIncoming(false);
    TEST_ASSERT(host.net->start() && me.net->startViewerOnly());
    me.net->connectToRemote("127.0.0.1:" + std::to_string(host.net->hostListenPort()), "");
    TEST_ASSERT(fixHWait([&] { return host.net->pendingIncomingRequest().active; }));
    const auto t0 = std::chrono::steady_clock::now();
    host.net->stop();
    TEST_ASSERT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));
}

// net 13: guard only, the race itself is not reproduced: the list still follows a virtual display command
void fixH_MonitorListAfterCommand() {
    std::cout << "[FIX-H] net 13: monitor list after a virtual display command...\n" << std::flush;
    FixHHost host(4957);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
    VirtualDisplayCmdPayload cmd{};
    cmd.cmd = static_cast<uint8_t>(VirtualDisplayCmdType::Destroy);
    cmd.displayId = 987654;   // no such display
    std::vector<uint8_t> buf;
    serializeVirtualDisplayCmd(cmd, buf);
    v.send(PacketType::VIRTUAL_DISPLAY_CMD, buf);
    TEST_ASSERT(v.waitFor(PacketType::VIRTUAL_DISPLAY_STATUS, 5000));
    TEST_ASSERT(v.waitFor(PacketType::MONITOR_LIST, 5000));
}

// net 14: a silent viewer gives the slot back, one that pings keeps it
void fixH_VanishedViewer() {
    std::cout << "[FIX-H] net 14: a viewer that vanished...\n" << std::flush;
    FixHHost host(4958);
    host.net->setHostIdleTimeoutForTest(1500);
    host.net->setHostSendTimeoutForTest(2000);   // it may vanish in the middle of a picture
    TEST_ASSERT(host.net->start());
    {
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
        FrameHeader h{};
        std::vector<uint8_t> p;
        for (int i = 0; i < 40; ++i) {
            PingPacket ping{1, 0};
            v.send(PacketType::PING, &ping, sizeof(ping));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            while (v.readable(0) && v.recv(h, p)) {}
        }
        TEST_ASSERT(host.net->hostSessionStatus().active);
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000));   // the socket stays open
    }
}

// A viewer that left and comes straight back is let in, however slow this desk is at its next picture
void fixH_BackAtOnce() {
    std::cout << "[FIX-H] a viewer that comes straight back...\n" << std::flush;
    FixHHost host(4971);
    host.net->setHostLoopHookForTest([] { std::this_thread::sleep_for(std::chrono::milliseconds(1500)); });
    TEST_ASSERT(host.net->start());
    for (int i = 0; i < 3; ++i) {
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
        TEST_ASSERT(v.waitFor(PacketType::VIDEO_CONFIG, 8000));   // the picture loop runs
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        v.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
}

// net 15: the host's microphone closes with the permission that opened it
void fixH_MicrophonePermission() {
    std::cout << "[FIX-H] net 15: microphone after input permission is removed...\n" << std::flush;
    FixHHost host(4959);
    host.net->setHostMicLiveForTest(true);
    host.net->updateHostSessionPermissions(PERM_ALL);
    TEST_ASSERT(host.net->isHostMicLive());
    host.net->updateHostSessionPermissions(PERM_ALL & ~PERM_INPUT);
    TEST_ASSERT(!host.net->isHostMicLive());
}

// app 9: what the peer still held is let go
void fixH_HeldInput() {
    std::cout << "[FIX-H] app 9: keys and buttons still held at the end...\n" << std::flush;
#if defined(_WIN32)
    // F24 only: a real desktop is listening. The mouse part is tested on X11.
    InputInjector::injectKeyEvent(VK_F24, 0, true, false);
    if (fixHWait([] { return (GetAsyncKeyState(VK_F24) & 0x8000) != 0; }, 1000)) {
        InputInjector::releaseAllModifiers();
        TEST_ASSERT(fixHWait([] { return (GetAsyncKeyState(VK_F24) & 0x8000) == 0; }, 1000));
        InputInjector::injectKeyEvent(VK_F24, 0, false, false);
    } else {
        std::cout << "[FIX-H] app 9 skipped: this desktop takes no injected input\n";
    }
#elif defined(__linux__)
    std::map<std::string, std::string> saved;
    for (const char* name : {"WAYLAND_DISPLAY", "XDG_SESSION_TYPE"}) {
        if (const char* v = std::getenv(name)) saved[name] = v;
        unsetenv(name);
    }
    Display* dpy = XOpenDisplay(nullptr);
    TEST_ASSERT(dpy != nullptr);
    if (dpy) {
        auto keyDown = [&](KeySym sym) {
            char keys[32] = {};
            XQueryKeymap(dpy, keys);
            const KeyCode kc = XKeysymToKeycode(dpy, sym);
            return (keys[kc / 8] & (1 << (kc % 8))) != 0;
        };
        auto buttons = [&] {
            Window r, c;
            int rx, ry, x, y;
            unsigned int mask = 0;
            XQueryPointer(dpy, DefaultRootWindow(dpy), &r, &c, &rx, &ry, &x, &y, &mask);
            return mask & (Button1Mask | Button2Mask | Button3Mask);
        };
        MonitorDesc md{};
        md.width = 1920;
        md.height = 1080;
        InputInjector::injectMouseButton(MouseButtonId::Left, true, 0.9f, 0.9f, md);
        InputInjector::injectMouseButton(MouseButtonId::Middle, true, 0.9f, 0.9f, md);
        InputInjector::injectKeyEvent(0x41, 0, true, false);
        TEST_ASSERT(fixHWait([&] { return buttons() == (Button1Mask | Button2Mask) && keyDown(XK_a); }, 1000));
        InputInjector::releaseAllModifiers();
        TEST_ASSERT(fixHWait([&] { return buttons() == 0; }, 1000));
        TEST_ASSERT(fixHWait([&] { return !keyDown(XK_a); }, 1000));
        InputInjector::injectMouseButton(MouseButtonId::Left, false, 0.9f, 0.9f, md);
        InputInjector::injectMouseButton(MouseButtonId::Middle, false, 0.9f, 0.9f, md);
        InputInjector::injectKeyEvent(0x41, 0, false, false);
        XCloseDisplay(dpy);
    }
    for (const auto& [name, value] : saved) setenv(name.c_str(), value.c_str(), 1);
#endif
    // Taking the permission away leaves nothing pressed either: the viewer's own key-up is refused from then on
    FixHHost host(4960);
    std::atomic<int> releases{0};
    host.net->setHostKeySinkForTest([&](uint16_t vk, bool down) { if (vk == 0 && !down) ++releases; });
    host.net->updateHostSessionPermissions(PERM_ALL & ~PERM_INPUT);
    TEST_ASSERT(releases.load() == 1);
}

#if defined(__linux__)
// net 2: on a link that cannot keep up, what changed once is still shown in the end, without a burst of keyframes.
// net 14: a viewer that is busy reading a slow picture counts as present.
void fixH_SlowLinkPicture() {
    std::cout << "[FIX-H] net 2: picture over a slow link...\n" << std::flush;
    std::map<std::string, std::string> saved;
    for (const char* name : {"WAYLAND_DISPLAY", "XDG_SESSION_TYPE"}) {
        if (const char* v = std::getenv(name)) saved[name] = v;
        unsetenv(name);
    }
    Display* dpy = XOpenDisplay(nullptr);
    TEST_ASSERT(dpy != nullptr);
    if (!dpy) return;
    const int W = 1280, H = 768;
    XSetWindowAttributes at{};
    at.override_redirect = True;
    Window win = XCreateWindow(dpy, DefaultRootWindow(dpy), 0, 0, W, H, 0, CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect, &at);
    XMapRaised(dpy, win);
    GC gc = XCreateGC(dpy, win, 0, nullptr);
    auto marker = [&](unsigned long rgb) {
        XSetForeground(dpy, gc, rgb);
        XFillRectangle(dpy, win, gc, 0, 0, 128, 64);
        XSync(dpy, False);
    };
    std::vector<uint32_t> px(static_cast<size_t>(W) * (H - 64));
    XImage* img = XCreateImage(dpy, DefaultVisual(dpy, DefaultScreen(dpy)), DefaultDepth(dpy, DefaultScreen(dpy)), ZPixmap, 0,
                               reinterpret_cast<char*>(px.data()), W, H - 64, 32, 0);
    std::mt19937 rng(7);
    auto noise = [&] {
        for (auto& p : px) p = rng();
        XPutImage(dpy, win, gc, img, 0, 0, 0, 64, W, H - 64);
        XSync(dpy, False);
    };
    XSync(dpy, False);
    marker(0x0000FF);

    FixHHost host(4961);
    host.net->setHostIdleTimeoutForTest(1500);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 65536));

    std::vector<uint8_t> canvas;
    int cw = 0, ch = 0, keyframes = 0, configs = 0, stale = 0;
    bool switched = false;
    auto readFor = [&](int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        auto lastPing = std::chrono::steady_clock::time_point{};
        while (std::chrono::steady_clock::now() < end) {
            if (std::chrono::steady_clock::now() - lastPing > std::chrono::milliseconds(300)) {
                lastPing = std::chrono::steady_clock::now();
                PingPacket ping{1, 0};
                v.send(PacketType::PING, &ping, sizeof(ping));
            }
            FrameHeader h{};
            std::vector<uint8_t> p;
            if (!v.readable(50)) continue;
            if (!v.recv(h, p)) return false;
            if (h.type == static_cast<uint8_t>(PacketType::VIDEO_CONFIG)) { ++configs; switched = true; }
            if (h.type != static_cast<uint8_t>(PacketType::VIDEO_FRAME_TILES)) continue;
            if (h.flags & FLAG_KEYFRAME) ++keyframes;
            else if (switched) ++stale;
            switched = false;
            ByteReader r(p);
            const int fw = r.readU16(), fh = r.readU16();
            if (fw != cw || fh != ch) { cw = fw; ch = fh; canvas.assign(static_cast<size_t>(cw) * ch * 4, 0); }
            for (int n = r.readU16(); n > 0; --n) {
                TileHeader t{};
                r.readBytes(&t, sizeof(t));
                TileCodec::decodeTileIntoCanvas(t.x, t.y, t.width, t.height, static_cast<TileEncoding>(t.encoding),
                                                r.currentPtr(), t.dataSize, canvas.data(), cw, ch);
                r.skip(t.dataSize);
            }
        }
        return true;
    };
    auto markerIs = [&](int bgraChannel) {
        if (canvas.empty()) return false;
        const uint8_t* p = &canvas[(static_cast<size_t>(32) * cw + 32) * 4];
        return p[bgraChannel] > 180 && p[1] < 80 && p[2 - bgraChannel] < 80;
    };
    TEST_ASSERT(readFor(1500));
    TEST_ASSERT(markerIs(0));   // blue
    keyframes = 0;

    // The viewer reads nothing for a while; the marker changes once in the middle of constant motion
    for (int i = 0; i < 40; ++i) {
        noise();
        if (i == 25) marker(0xFF0000);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    TEST_ASSERT(readFor(4000));
    TEST_ASSERT(markerIs(2));   // red
    TEST_ASSERT(keyframes == 0);

    // rv1 5: a switch while a picture waits; the first picture after it is a whole one, never a piece of the old monitor
    configs = 0;
    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < 20; ++i) { noise(); std::this_thread::sleep_for(std::chrono::milliseconds(40)); }
        ByteWriter w;
        w.writeI32(round % 2 == 0 ? -1 : 0);
        v.send(PacketType::MONITOR_SELECT, w.buffer());
        for (int i = 0; i < 6; ++i) { noise(); std::this_thread::sleep_for(std::chrono::milliseconds(40)); }
        TEST_ASSERT(readFor(1500));
    }
    TEST_ASSERT(configs == 3);
    TEST_ASSERT(stale == 0);

    // Far longer than the idle limit without a ping, but the picture keeps trickling out
    std::atomic<bool> moving{true};
    std::thread motion([&] { while (moving.load()) { noise(); std::this_thread::sleep_for(std::chrono::milliseconds(50)); } });
    std::vector<char> raw(16384);
    bool open = true;
    for (int i = 0; i < 60 && open; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (v.readable(0)) open = ::recv(toSocket(v.sock), raw.data(), raw.size(), 0) > 0;
    }
    TEST_ASSERT(open && host.net->hostSessionStatus().active);
    moving.store(false);
    motion.join();

    v.close();
    img->data = nullptr;
    XDestroyImage(img);
    XFreeGC(dpy, gc);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    for (const auto& [name, value] : saved) setenv(name.c_str(), value.c_str(), 1);
}
#endif

} // namespace

void testFixesH() {
    std::cout << "[TEST FIXES H] Host and viewer session...\n" << std::flush;
    fixH_MicrophonePermission();
    fixH_HeldInput();
#if defined(_WIN32)
    fixH_RebootTokenNotStored();
    fixH_RebootTokenAfterRefusal();
#endif
    fixH_RebootTokenViewer();
    fixH_InputDuringLogin();
    fixH_RefusalIsRead();
    fixH_RefusalThroughRelay();
    fixH_DeclinedReconnect();
    fixH_DiagnosticsPermission();
    fixH_MissingMonitor();
    fixH_PressDuringRevoke();
    fixH_TunnelTail();
    fixH_TunnelFlush();
    fixH_MonitorListAfterCommand();
    fixH_VanishedViewer();
    fixH_BackAtOnce();
#if defined(__linux__)
    fixH_SlowLinkPicture();
#endif
    fixH_BusyTerminal();
    fixH_QuitWhileAsking();
    fixH_HostLoopError();
}
