// Regression tests for the security review before 1.1.0. FixHWire, FixHHost and FixHListener are in fix_tests_h.inc.

#include "../src/net/network_internal.hpp"

namespace {

// After a drop, or from a tab, the viewer dials the same PC again: only the PC the session was with may get the credentials
void fixL_ReconnectIdentity() {
    std::cout << "[FIX-L] a reconnect answered by another PC...\n" << std::flush;
    FixHHost me(4980);
    TEST_ASSERT(me.net->startViewerOnly());
    PairingKey real, other;
    TEST_ASSERT(real.generate() && other.generate());
    FixHListener l;
    FixHWire host;
    uint8_t mode = 0xFF;
    std::string digest;
    auto dial = [&](const std::optional<PairingKey::PublicKey>& expected = {}) {
        me.net->connectToRemote("127.0.0.1:" + std::to_string(l.port), "pw", 0, expected);
    };
    auto serve = [&](const PairingKey* key) {
        mode = 0xFF;
        host.hostKey = key;
        const uintptr_t s = l.accept(15000);
        return s != ~uintptr_t(0) && host.loginAsHost(s, 500000021ULL, AuthResultCode::Accepted, mode, digest);
    };
    auto connected = [&] { return fixHWait([&] { return me.net->viewerStats().state == ViewerConnectionState::Connected; }, 5000); };
    // Over at once (no more retries), and it says why
    auto refused = [&] {
        return fixHWait([&] { return !me.net->isViewerActive(); }, 2000) && me.net->viewerStats().statusMessage ==
            "Another PC answered at this address, so the connection was refused. If you reinstalled that PC, close this tab and connect again.";
    };
    const std::initializer_list<const PairingKey*> wrongOnes = {&other, nullptr};
    for (const PairingKey* wrong : wrongOnes) {
        dial();
        TEST_ASSERT(serve(&real) && mode == AUTH_MODE_PASSWORD_BOUND && connected());
        host.close();
        TEST_ASSERT(!serve(wrong) && mode == 0xFF);
        TEST_ASSERT(refused());
    }
    dial();
    TEST_ASSERT(serve(&real) && connected());
    host.close();
    TEST_ASSERT(serve(&real) && mode == AUTH_MODE_PASSWORD_BOUND && connected());
    const auto proved = me.net->viewerHostKey();
    TEST_ASSERT(proved == real.publicKey());
    for (const PairingKey* wrong : wrongOnes) {
        dial(proved);
        TEST_ASSERT(!serve(wrong) && mode == 0xFF);
        TEST_ASSERT(refused() && me.net->viewerHostKey() == proved);
    }
    dial(proved);
    TEST_ASSERT(serve(&real) && mode == AUTH_MODE_PASSWORD_BOUND && connected());
    // Nothing expected: whoever answers, as before
    dial();
    TEST_ASSERT(serve(&other) && connected() && me.net->viewerHostKey() == other.publicKey());
    dial();
    TEST_ASSERT(serve(nullptr) && connected() && !me.net->viewerHostKey());
    me.net->disconnectViewer();
}

// Before the login a stranger holds the only session: not for long, and not with much memory
void fixL_LoginLimits() {
    std::cout << "[FIX-L] a login that never ends...\n" << std::flush;
    FixHHost host(4981);
    host.net->setLoginTimeoutForTest(1500);
    TEST_ASSERT(host.net->start());
    auto slotFree = [&] { return host.net->hostSessionSlotFreeForTest(); };
    auto start = [&](FixHWire& w, uint32_t payloadSize) {
        FrameHeader h{};
        h.magic = PROTOCOL_MAGIC;
        h.type = static_cast<uint8_t>(PacketType::HELLO);
        h.payloadSize = payloadSize;
        return fixHDial(w, host.net->hostListenPort()) && ::send(toSocket(w.sock), reinterpret_cast<const char*>(&h), sizeof(h), 0) == sizeof(h);
    };
    {
        FixHWire slow;
        TEST_ASSERT(start(slow, 5000) && fixHWait([&] { return !slotFree(); }, 2000));
        std::atomic<bool> stop{false};
        std::thread trickle([&] {
            while (!stop.load() && ::send(toSocket(slow.sock), "x", 1, 0) == 1) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        });
        TEST_ASSERT(fixHWait(slotFree, 4000));
        stop = true;
        trickle.join();
    }
    TEST_ASSERT(fixHWait(slotFree, 9000));
    host.net->setLoginTimeoutForTest(6000);
    {
        FixHWire big;
        TEST_ASSERT(start(big, 1024 * 1024));
        char c;
        TEST_ASSERT(big.readable(2000) && ::recv(toSocket(big.sock), &c, 1, 0) <= 0);   // hung up on
    }
    TEST_ASSERT(fixHWait(slotFree, 9000));
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
}

// A viewer that stops reading: the first packet that cannot be sent ends the session, the ones behind it do not each wait
void fixL_StuckSends() {
    std::cout << "[FIX-L] a viewer that stopped reading...\n" << std::flush;
    FixHHost host(4982);
    host.net->setHostSendTimeoutForTest(1500);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 4096));
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
    std::vector<std::thread> senders;
    for (int i = 0; i < 8; ++i) senders.emplace_back([&] { while (host.net->sendChatMessage(std::string(2000, 'x'))) {} });
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 7000));
    for (auto& t : senders) t.join();
}

#if defined(__linux__)
// A slow link may take nothing new for longer than the send timeout while it drains what the system already holds.
// macOS shows that only every few seconds, too rarely for this short timeout: testFixesI_LongClipboard covers it there.
void fixL_SlowDrain() {
    std::cout << "[FIX-L] a slow link that is still draining...\n" << std::flush;
    FixHHost host(4985);
    host.net->setHostSendTimeoutForTest(3000);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 32768));
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
    std::atomic<bool> done{false};
    std::thread reader([&] {   // about 80 KB/s
        char buf[8192];
        while (!done.load() && ::recv(toSocket(v.sock), buf, sizeof(buf), 0) > 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    });
    bool allSent = true;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    while (allSent && std::chrono::steady_clock::now() < end) allSent = host.net->sendChatMessage(std::string(2000, 'x'));
    TEST_ASSERT(allSent && host.net->hostSessionStatus().active);
    done.store(true);
    socket_shutdown(toSocket(v.sock));
    reader.join();
}
#endif

// Reads the other end at about this many bytes a second, until stop
std::thread fixL_SlowReader(const FixHWire& w, uint64_t rate, const std::atomic<bool>& stop) {
    return std::thread([&w, &stop, rate] {
        char buf[8192];
        const auto t0 = std::chrono::steady_clock::now();
        for (uint64_t got = 0; !stop.load();) {
            const int n = static_cast<int>(::recv(toSocket(w.sock), buf, sizeof(buf), 0));
            if (n <= 0) break;
            got += static_cast<uint64_t>(n);
            std::this_thread::sleep_until(t0 + std::chrono::milliseconds(got * 1000 / rate));
        }
    });
}

#if defined(_WIN32)
// Winsock times a send out although the link is still taking what is queued
void fixL_SlowDrainWindows() {
    std::cout << "[FIX-L] a slow link that is still draining...\n" << std::flush;
    FixHHost host(4986);
    host.net->setHostSendTimeoutForTest(3000);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 32768));
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
    std::atomic<bool> stop{false};
    std::thread reader = fixL_SlowReader(v, 400 * 1024, stop);   // the system counts progress in steps of up to 512 KB here
    const std::vector<uint8_t> picture(2 * 1024 * 1024, 'x');
    bool allSent = true;
    for (int i = 0; i < 4 && allSent; ++i) allSent = host.net->sendChatImage(picture, 1, 1);
    TEST_ASSERT(allSent && host.net->hostSessionStatus().active);
    stop = true;
    socket_shutdown(toSocket(v.sock));
    reader.join();
}
#endif

// Disconnect must come back while another thread is in the middle of a send that will take minutes
void fixL_DisconnectStuck(NetworkEngine& net, const FixHWire& peer, const std::function<void()>& disconnect) {
    std::atomic<bool> stop{false};
    std::atomic<int> sent{0};
    std::thread reader = fixL_SlowReader(peer, 64 * 1024, stop);
    std::thread sender([&] {
        const std::vector<uint8_t> picture(2 * 1024 * 1024, 'x');
        while (net.sendChatImage(picture, 1, 1)) ++sent;
    });
    int last = -1;
    std::chrono::steady_clock::time_point since;
    TEST_ASSERT(fixHWait([&] {   // none has gone out for a second: the queue is full
        if (sent.load() != last) { last = sent.load(); since = std::chrono::steady_clock::now(); }
        return std::chrono::steady_clock::now() - since > std::chrono::seconds(1);
    }, 20000));
    auto done = std::async(std::launch::async, disconnect);
    TEST_ASSERT(done.wait_for(std::chrono::seconds(3)) == std::future_status::ready);
    stop = true;
    socket_shutdown(toSocket(peer.sock));   // so a failed run ends too
    done.wait();
    sender.join();
    reader.join();
}

void fixL_DisconnectStuckViewer() {
    std::cout << "[FIX-L] Disconnect on a host whose viewer is very slow...\n" << std::flush;
    FixHHost host(4987);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 32768));
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
    fixL_DisconnectStuck(*host.net, v, [&] { host.net->disconnectHostClient(); });
}

#if !defined(_WIN32)
// The side that ends a session holds the port for a minute: a host started again must still get its own port
void fixL_SamePortAgain() {
    std::cout << "[FIX-L] a host started again after ending a session...\n" << std::flush;
    FixHHost host(4988);
    TEST_ASSERT(host.net->start());
    const uint16_t port = host.net->hostListenPort();
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(port, 400000001ULL));
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
    std::thread viewer([&] {   // leaves once the host has said goodbye
        FrameHeader h{};
        std::vector<uint8_t> p;
        while (v.readable(5000) && v.recv(h, p)) {}
        v.close();
    });
    host.net->disconnectHostClient();
    viewer.join();
    host.net->stop();
    setOsAssignedPortsForTest(false);   // the saved port, as in the app
    const bool started = host.net->start();
    setOsAssignedPortsForTest(true);
    TEST_ASSERT(started && host.net->hostListenPort() == port);
}
#endif

// Logs the engine in as a viewer on a host played by hand
bool fixL_ConnectToFake(NetworkEngine& net, const FixHListener& l, FixHWire& host) {
    uint8_t mode = 0xFF;
    std::string digest;
    net.connectToRemote("127.0.0.1:" + std::to_string(l.port), "pw");
    const uintptr_t s = l.accept(15000);
    return s != ~uintptr_t(0) && host.loginAsHost(s, 500000022ULL, AuthResultCode::Accepted, mode, digest) &&
           fixHWait([&] { return net.viewerStats().state == ViewerConnectionState::Connected; }, 5000);
}

// Disconnect while other threads keep the link full: the goodbye still arrives
void fixL_Goodbye(NetworkEngine& net, FixHWire& peer, const std::function<void()>& disconnect) {
    auto goodbye = std::async(std::launch::async, [&] {   // about 8 MB/s: a backlog is queued when the end comes
        const auto t0 = std::chrono::steady_clock::now();
        FrameHeader h{};
        std::vector<uint8_t> p;
        for (uint64_t got = 0; peer.readable(5000) && peer.recv(h, p); got += p.size()) {
            if (h.type == static_cast<uint8_t>(PacketType::DISCONNECT)) return true;
            std::this_thread::sleep_until(t0 + std::chrono::milliseconds(got / 8000));
        }
        return false;
    });
    std::atomic<int> sent{0};
    std::vector<std::thread> senders;
    for (int i = 0; i < 3; ++i) senders.emplace_back([&] {
        const std::vector<uint8_t> picture(256 * 1024, 'x');
        while (net.sendChatImage(picture, 1, 1)) ++sent;
    });
    TEST_ASSERT(fixHWait([&] { return sent.load() >= 40; }, 20000));
    disconnect();
    TEST_ASSERT(goodbye.get());
    for (auto& s : senders) s.join();
}

// Without the goodbye the other side takes the end for a broken link, and a viewer dials again
void fixL_DisconnectSaysGoodbye() {
    std::cout << "[FIX-L] Disconnect while busy sending...\n" << std::flush;
    FixHHost me(4988);
    TEST_ASSERT(me.net->start());
    {
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(me.net->hostListenPort()));
        TEST_ASSERT(fixHWait([&] { return me.net->hostSessionStatus().active; }));
        fixL_Goodbye(*me.net, v, [&] { me.net->disconnectHostClient(); });
    }
    FixHListener l;
    FixHWire host;
    TEST_ASSERT(fixL_ConnectToFake(*me.net, l, host));
    fixL_Goodbye(*me.net, host, [&] { me.net->disconnectViewer(); });
}

void fixL_DisconnectStuckHost() {
    std::cout << "[FIX-L] Disconnect on a viewer whose host is very slow...\n" << std::flush;
    FixHHost me(4989);
    TEST_ASSERT(me.net->startViewerOnly());
    FixHListener l(32768);
    FixHWire host;
    TEST_ASSERT(fixL_ConnectToFake(*me.net, l, host));
    fixL_DisconnectStuck(*me.net, host, [&] { me.net->disconnectViewer(); });
}

// A PC that lost power or network answers nothing: the system notices, without waiting for the idle limit
void fixL_DeadPeerOptions() {
    std::cout << "[FIX-L] keepalive on a session...\n" << std::flush;
    FixHListener l;
    FixHWire w;
    TEST_ASSERT(fixHDial(w, l.port));
    net_detail::noticeDeadPeer(toSocket(w.sock));
    int on = 0, idle = 0;
    socklen_t len = sizeof(on);
    getsockopt(toSocket(w.sock), SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<char*>(&on), &len);
    TEST_ASSERT(on != 0);
    len = sizeof(idle);
#if defined(__APPLE__)
    getsockopt(toSocket(w.sock), IPPROTO_TCP, TCP_KEEPALIVE, &idle, &len);
#else
    getsockopt(toSocket(w.sock), IPPROTO_TCP, TCP_KEEPIDLE, reinterpret_cast<char*>(&idle), &len);
#endif
    TEST_ASSERT(idle > 0 && idle <= 15);
}

// Turned off in Settings, the relay stays off after a restart
void fixL_RelayStaysOff() {
    std::cout << "[FIX-L] the relay on this desk...\n" << std::flush;
    FixHHost host(1);   // only the first instance runs a relay; its config is still in a temp dir
    TEST_ASSERT(host.net->start() && host.net->isLocalRelayRunning());
    host.net->stop();
    AppSettings s = host.id.settings();
    s.localRelay = false;
    host.id.updateSettings(s);
    IdentityManager again(1);
    again.setConfigPathForTest(host.dir / "id.ini");
    again.loadOrCreate();
    TEST_ASSERT(!again.settings().localRelay);
    NetworkEngine net(again);
    TEST_ASSERT(net.start() && !net.isLocalRelayRunning());
}

// A relay key saved in Settings applies to the relay already running on this desk
void fixL_RelayKeySaved() {
    std::cout << "[FIX-L] a relay key saved while the relay runs...\n" << std::flush;
    FixHHost host(4994);
    TEST_ASSERT(host.net->startLocalRelayServer());
    const uint16_t port = host.net->localRelayPort();
    auto accepted = [&](FixHWire& w, uint64_t deskId, const std::string& key) {
        ByteWriter reg;
        reg.writeU64(deskId);
        reg.writeString("Desk");
        reg.writeString("127.0.0.1");
        reg.writeU16(1);
        std::vector<uint8_t> body = reg.buffer();
        uint8_t flags = 0;
        if (!key.empty()) {
            const auto tag = relayowner::computeAuthTag(key, static_cast<uint8_t>(PacketType::RELAY_REGISTER), body.data(), body.size());
            body.insert(body.end(), tag.begin(), tag.end());
            flags = relayowner::FLAG_RELAY_AUTH;
        }
        FrameHeader h{};
        std::vector<uint8_t> p;
        return fixHDial(w, port) && NetworkEngine::sendFrame(w.sock, PacketType::RELAY_REGISTER, flags, body.data(), body.size(), w.mu) &&
               w.readable(5000) && NetworkEngine::recvFrame(w.sock, h, p) &&
               h.type == static_cast<uint8_t>(PacketType::RELAY_REGISTER_ACK) && p.size() == 1 && p[0] == 1;
    };
    FixHWire before, without, with;
    TEST_ASSERT(accepted(before, 500000001ULL, ""));
    AppSettings s = host.id.settings();
    s.relayAuthKey = "fixl-relay-key";
    host.id.updateSettings(s);
    host.net->setRelayAddressAndReconnect("127.0.0.1:" + std::to_string(port));   // what Save & Apply does
    TEST_ASSERT(!accepted(without, 500000002ULL, ""));
    TEST_ASSERT(accepted(with, 500000003ULL, s.relayAuthKey));
    TEST_ASSERT(host.net->localRelayPeerCount() == 2);   // the desk that was already there stays
}

// "Reset all settings" leaves the relay on this desk switched as the user had it
void fixL_ResetKeepsRelaySwitch() {
    std::cout << "[FIX-L] reset and the relay switch...\n" << std::flush;
    FixHHost host(4995);
    for (const bool on : {false, true}) {
        AppSettings s = host.id.settings();
        s.localRelay = on;
        host.id.updateSettings(s);
        host.id.resetSettingsToDefault();
        IdentityManager again(4995);
        again.setConfigPathForTest(host.dir / "id.ini");
        again.loadOrCreate();
        TEST_ASSERT(again.settings().localRelay == on);
    }
}

// Another program can hold the relay's port while the app starts: the relay comes up once the port is free
void fixL_RelayComesUp() {
    std::cout << "[FIX-L] the relay's port is taken at start...\n" << std::flush;
    socket_init_network();
    const socket_t taken = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;   // every address, as the relay binds
    socklen_t len = sizeof(a);
    TEST_ASSERT(bind(taken, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && listen(taken, 5) == 0 &&
                getsockname(taken, reinterpret_cast<sockaddr*>(&a), &len) == 0);
    const uint16_t port = ntohs(a.sin_port);
    setRelayPortForTest(port);
    {
        FixHHost host(1);
        host.id.setRelayServerAddress("127.0.0.1:" + std::to_string(port));
        TEST_ASSERT(host.net->start() && !host.net->isLocalRelayRunning());
        socket_close(taken);
        TEST_ASSERT(fixHWait([&] { return host.net->isLocalRelayRunning(); }, 30000));
        TEST_ASSERT(fixHWait([&] { return host.net->localRelayPeerCount() == 1; }, 30000));
        // Switched off it stays off: the switch saves the setting, then stops the relay
        AppSettings s = host.id.settings();
        s.localRelay = false;
        host.id.updateSettings(s);
        host.net->stopLocalRelayServer();
        std::this_thread::sleep_for(std::chrono::seconds(8));
        TEST_ASSERT(!host.net->isLocalRelayRunning());
    }
    setRelayPortForTest(0);
}

#if defined(_WIN32)
// Another program cannot take over the relay's port
void fixL_RelayPort() {
    std::cout << "[FIX-L] the relay's port...\n" << std::flush;
    RelayServer relay;
    TEST_ASSERT(relay.start());
    const uint16_t port = relay.port();
    for (const uint32_t ip : {uint32_t(INADDR_ANY), uint32_t(INADDR_LOOPBACK)}) {
        const socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        const int on = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(ip);
        a.sin_port = htons(port);
        TEST_ASSERT(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0);
        socket_close(s);
    }
    FixHWire w;
    TEST_ASSERT(fixHDial(w, port));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    relay.stop();
    setOsAssignedPortsForTest(false);
    TEST_ASSERT(relay.start(port));   // off and on again in Settings
    setOsAssignedPortsForTest(true);
}

// The portable app often runs from Downloads: a cmd.exe lying next to it is not the one that is started
void fixL_SystemPrograms() {
    std::cout << "[FIX-L] programs next to the app...\n" << std::flush;
    wchar_t self[MAX_PATH] = {}, sys[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    GetSystemDirectoryW(sys, MAX_PATH);
    const auto planted = std::filesystem::path(self).parent_path() / "cmd.exe";
    TEST_ASSERT(!std::filesystem::exists(planted));
    if (std::filesystem::exists(planted)) return;
    std::error_code ec;
    std::filesystem::copy_file(std::filesystem::path(sys) / "hostname.exe", planted, ec);
    TEST_ASSERT(!ec);
    int32_t code = -1;
    std::string out;
    TEST_ASSERT(CommandPaletteManager::executeSync("cmd.exe /c echo fixl-real", code, out));
    TEST_ASSERT(out.find("fixl-real") != std::string::npos);
    TEST_ASSERT(CommandPaletteManager::executeSync("cmd.exe /c cd", code, out));   // cmd looks in its own folder first
    TEST_ASSERT(_stricmp(out.substr(0, out.find_first_of("\r\n")).c_str(), std::filesystem::path(sys).string().c_str()) == 0);
    {
        FixHHost host(4984);
        TEST_ASSERT(host.net->start());
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
        v.send(PacketType::TERMINAL_DATA, fixHTerminalInput("if /i \"%CD%\"==\"%USERPROFILE%\" echo fixl-term"));
        std::string term;
        TEST_ASSERT(v.waitFor(PacketType::TERMINAL_DATA, 5000, [&](const std::vector<uint8_t>& p) {
            term.append(p.begin() + static_cast<std::ptrdiff_t>(std::min(p.size(), sizeof(TerminalDataHeader))), p.end());
            return term.find("fixl-term") != std::string::npos;
        }));
    }
    TEST_ASSERT(fixHWait([&] { std::filesystem::remove(planted, ec); return !std::filesystem::exists(planted); }, 5000));

    const std::wstring dir = sys;
    TEST_ASSERT(systemProgram(L"taskmgr") == dir + L"\\taskmgr.exe");
    TEST_ASSERT(systemProgram(L"powershell.exe") == dir + L"\\WindowsPowerShell\\v1.0\\powershell.exe");
    TEST_ASSERT(withSystemProgram(L"cmd.exe /c dir") == L"\"" + dir + L"\\cmd.exe\" /c dir");
    for (const wchar_t* asIs : {L"no-such-program-here /x", L"\"C:\\a b\\cmd.exe\" /c dir", L"C:\\x\\cmd.exe", L".\\cmd.exe", L""})
        TEST_ASSERT(withSystemProgram(asIs) == asIs);
}
#endif

// The viewer answers a challenge only if it asks for the work every released host asks for
void fixL_ChallengeFloor() {
    std::cout << "[FIX-L] a challenge with less work than any host sends...\n" << std::flush;
    FixHHost me(4996);
    TEST_ASSERT(me.net->startViewerOnly());
    FixHListener l;
    FixHWire host;
    uint8_t mode = 0xFF;
    std::string digest;
    auto serve = [&](uint32_t iterations) {
        mode = 0xFF;
        host.iterations = iterations;
        me.net->connectToRemote("127.0.0.1:" + std::to_string(l.port), "pw");
        const uintptr_t s = l.accept(15000);
        return s != ~uintptr_t(0) && host.loginAsHost(s, 500000023ULL, AuthResultCode::Accepted, mode, digest);
    };
    for (const uint32_t low : {CryptoUtils::kMinPbkdf2Iterations, 199999u}) {
        TEST_ASSERT(!serve(low) && mode == 0xFF);
        TEST_ASSERT(fixHWait([&] { return me.net->viewerStats().state == ViewerConnectionState::Error; }));
    }
    TEST_ASSERT(serve(200000) && mode == AUTH_MODE_PASSWORD_BOUND);
    me.net->disconnectViewer();
}

// A caller who is not let in yet gets the login and nothing else
void fixL_CallerNotLetIn() {
    std::cout << "[FIX-L] sends while a caller is not let in...\n" << std::flush;
    FixHHost host(4997);
    host.net->setAutoAcceptIncoming(false);
    TEST_ASSERT(host.net->start());
    const uint16_t port = host.net->hostListenPort();
    auto nothingGoesOut = [&] {
        TEST_ASSERT(!host.net->sendChatMessage("private"));
        TEST_ASSERT(!host.net->sendChatImage({1, 2, 3}, 1, 1));
        TEST_ASSERT(!host.net->sendScratchpadText("private", 0, SessionTarget::Host));
    };
    {
        FixHWire stranger;   // says hello and never logs in
        EcdhKeyExchange ecdh;
        TEST_ASSERT(ecdh.initialize() && fixHDial(stranger, port));
        const auto& pub = ecdh.localPublicKey();
        ByteWriter hello;
        hello.writeU16(PROTOCOL_VERSION);
        hello.writeU64(400000003ULL);
        hello.writeString("Stranger");
        hello.writeU16(static_cast<uint16_t>(pub.size()));
        hello.writeBytes(pub.data(), pub.size());
        hello.writeString(CPP_DESK_VERSION);
        FrameHeader h{};
        std::vector<uint8_t> p;
        TEST_ASSERT(NetworkEngine::sendFrame(stranger.sock, PacketType::HELLO, 0, hello.buffer().data(), hello.buffer().size(), stranger.mu));
        TEST_ASSERT(stranger.readable(8000) && NetworkEngine::recvFrame(stranger.sock, h, p) &&
                    h.type == static_cast<uint8_t>(PacketType::AUTH_CHALLENGE));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));   // the host has the session key by now
        nothingGoesOut();
        host.net->updateHostSessionPermissions(PERM_ALL);
        TEST_ASSERT(!stranger.readable(300));
        // The chat box says so
        FakeShell shell;
        AppUi app(host.id, *host.net, shell, "");
        app.restoreFromTray(NotificationType::ChatMessage);
        app.onText("private");
        app.onText("\r");
        TEST_ASSERT(drawK(app).find("|Not sent: the caller has not been let in yet") != std::string::npos);
    }
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 15000));
    FixHWire v;
    auto login = std::async(std::launch::async, [&] { return v.loginAsViewer(port, 400000004ULL); });
    TEST_ASSERT(fixHWait([&] { return host.net->pendingIncomingRequest().active; }));
    nothingGoesOut();
    host.net->respondToIncomingRequest(true, PERM_ALL);
    TEST_ASSERT(login.get());
    TEST_ASSERT(v.waitFor(PacketType::PROFILE_PICTURE, 5000));
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
    TEST_ASSERT(host.net->sendChatMessage("hello"));
    TEST_ASSERT(v.waitFor(PacketType::CHAT_MESSAGE, 5000));
}

} // namespace

void testFixesL() {
    std::cout << "[TEST FIXES L] Security review...\n" << std::flush;
    fixL_ReconnectIdentity();
    fixL_ChallengeFloor();
    fixL_CallerNotLetIn();
    fixL_LoginLimits();
    fixL_StuckSends();
#if defined(__linux__)
    fixL_SlowDrain();
#endif
#if defined(_WIN32)
    fixL_SlowDrainWindows();
#endif
    fixL_DisconnectStuckViewer();
#if !defined(_WIN32)
    fixL_SamePortAgain();
#endif
    fixL_DisconnectSaysGoodbye();
    fixL_DisconnectStuckHost();
    fixL_DeadPeerOptions();
    fixL_RelayStaysOff();
    fixL_RelayKeySaved();
    fixL_ResetKeepsRelaySwitch();
    fixL_RelayComesUp();
#if defined(_WIN32)
    fixL_RelayPort();
    fixL_SystemPrograms();
#endif
}
