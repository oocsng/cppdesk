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
        TEST_ASSERT(serve(&real) && mode == AUTH_MODE_CPACE && connected());
        host.close();
        TEST_ASSERT(!serve(wrong) && mode == 0xFF);
        TEST_ASSERT(refused());
    }
    dial();
    TEST_ASSERT(serve(&real) && connected());
    host.close();
    TEST_ASSERT(serve(&real) && mode == AUTH_MODE_CPACE && connected());
    const auto proved = me.net->viewerHostKey();
    TEST_ASSERT(proved == real.publicKey());
    for (const PairingKey* wrong : wrongOnes) {
        dial(proved);
        TEST_ASSERT(!serve(wrong) && mode == 0xFF);
        TEST_ASSERT(refused() && me.net->viewerHostKey() == proved);
    }
    dial(proved);
    TEST_ASSERT(serve(&real) && mode == AUTH_MODE_CPACE && connected());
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
    // Usually one or two send timeouts, a few more on a busy PC; eight would mean that each sender waited its own
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 11000));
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
    AppSettings s = host.id.settings();
    s.localRelay = true;
    host.id.updateSettings(s);
    TEST_ASSERT(host.net->start() && host.net->isLocalRelayRunning());
    host.net->stop();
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
        AppSettings s = host.id.settings();
        s.localRelay = true;
        host.id.updateSettings(s);
        TEST_ASSERT(host.net->start() && !host.net->isLocalRelayRunning());
        socket_close(taken);
        TEST_ASSERT(fixHWait([&] { return host.net->isLocalRelayRunning(); }, 30000));
        TEST_ASSERT(fixHWait([&] { return host.net->localRelayPeerCount() == 1; }, 30000));
        // Switched off it stays off: the switch saves the setting, then stops the relay
        s.localRelay = false;
        host.id.updateSettings(s);
        host.net->stopLocalRelayServer();
        std::this_thread::sleep_for(std::chrono::seconds(8));
        TEST_ASSERT(!host.net->isLocalRelayRunning());
    }
    setRelayPortForTest(0);
}

// The screen a host describes ends with whether that PC can lock, restart and blank itself
void fixL_HostSaysWhatItCanDo() {
    std::cout << "[FIX-L] what a host says it can do...\n" << std::flush;
    FixHHost host(4985);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
    std::vector<uint8_t> cfg;
    TEST_ASSERT(v.waitFor(PacketType::VIDEO_CONFIG, 8000, [&](const std::vector<uint8_t>& p) { cfg = p; return true; }));
    ByteReader r(cfg);
    r.readI32(); r.readI32(); r.readI32();
    for (uint16_t i = 0, n = r.readU16(); i < n; ++i) {
        for (int k = 0; k < 5; ++k) r.readI32();
        r.readU8();
        (void)r.readString();
        r.readU8();
        r.readU32();
    }
#if defined(_WIN32)
    constexpr uint8_t can = 1;
#else
    constexpr uint8_t can = 0;
#endif
    TEST_ASSERT(r.hasRemaining(1) && r.readU8() == can);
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
    wchar_t win[MAX_PATH] = {};
    GetSystemWindowsDirectoryW(win, MAX_PATH);
    const std::wstring windir = win;
    TEST_ASSERT(systemProgram(L"explorer.exe") == windir + L"\\explorer.exe");
    TEST_ASSERT(systemProgram(L"regedit") == windir + L"\\regedit.exe");
    if (std::filesystem::exists(dir + L"\\notepad.exe"))   // in both folders: System32 first
        TEST_ASSERT(systemProgram(L"notepad") == dir + L"\\notepad.exe");
    TEST_ASSERT(withSystemProgram(L"\"cmd.exe\" /k dir") == L"\"" + dir + L"\\cmd.exe\" /k dir");
    TEST_ASSERT(withSystemProgram(L"\"explorer\"") == L"\"" + windir + L"\\explorer.exe\"");
    for (const wchar_t* asIs : {L"\"C:\\a b\\cmd.exe\" /c dir", L"C:\\x\\cmd.exe", L".\\cmd.exe"})
        TEST_ASSERT(withSystemProgram(asIs) == asIs);
    for (const wchar_t* none : {L"no-such-program-here /x", L"\"no-such-program-here\" /x", L"\"cmd.exe /c dir", L"\"", L"\"\" x", L"  ", L""})
        TEST_ASSERT(withSystemProgram(none).empty());
}

// A bare name is found over PATH only: Windows would also take one lying in the app's folder or the current one
void fixL_ProgramsOnPath() {
    std::cout << "[FIX-L] programs by bare name...\n" << std::flush;
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const auto appDir = std::filesystem::path(self).parent_path();
    const auto planted = appDir / "fixl-program.exe";
    TEST_ASSERT(!std::filesystem::exists(planted));
    if (std::filesystem::exists(planted)) return;
    const auto dir = std::filesystem::temp_directory_path() / ("cppdesk_fix_l_path_" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(dir);
    const auto harmless = std::filesystem::path(systemDirectory()) / "hostname.exe";
    std::error_code ec;
    std::filesystem::copy_file(harmless, planted, ec);
    TEST_ASSERT(!ec);
    const std::wstring path = _wgetenv(L"PATH");
    _wputenv_s(L"PATH", (L".;;relative;" + appDir.wstring()).c_str());

    int32_t code = -1;
    std::string out, err;
    uint32_t pid = 0;
    TEST_ASSERT(!CommandPaletteManager::executeSync("fixl-program", code, out));
    TEST_ASSERT(out.find("not found") != std::string::npos);
    IdentityManager id;
    id.setConfigPathForTest(dir / "id.ini");
    NetworkEngine net(id);
    TEST_ASSERT(!net.executeProcessLaunch("\"fixl-program.exe\" /x", "", PERM_INPUT, pid, err) && pid == 0);
    TEST_ASSERT(err.find("not found") != std::string::npos);

    std::filesystem::copy_file(harmless, dir / "fixl-program.exe", ec);
    TEST_ASSERT(!ec);
    std::ofstream(dir / "fixl-batch.cmd") << "@exit /b 0\n";
    _wputenv_s(L"PATH", (L".;" + appDir.wstring() + L";\"" + dir.wstring() + L"\"").c_str());
    const std::wstring found = L"\"" + (dir / "fixl-program.exe").wstring() + L"\"";
    TEST_ASSERT(withSystemProgram(L"fixl-program /x") == found + L" /x");
    TEST_ASSERT(withSystemProgram(L"  fixl-program.exe") == found);
    TEST_ASSERT(withSystemProgram(L"fixl-batch").empty());   // a .cmd is started only when typed with its ending, as before
    TEST_ASSERT(withSystemProgram(L"fixl-batch.cmd a") == L"\"" + (dir / "fixl-batch.cmd").wstring() + L"\" a");
    TEST_ASSERT(CommandPaletteManager::executeSync("fixl-program", code, out) && code == 0);

    _wputenv_s(L"PATH", path.c_str());
    TEST_ASSERT(fixHWait([&] { std::filesystem::remove(planted, ec); return !std::filesystem::exists(planted); }, 5000));
    TEST_ASSERT(fixHWait([&] { std::filesystem::remove_all(dir, ec); return !std::filesystem::exists(dir); }, 5000));
}

// A started program with no working folder gets the user's profile, not the app's: a console runs programs lying in its own
void fixL_LaunchFolder() {
    std::cout << "[FIX-L] the folder a started program gets...\n" << std::flush;
    const auto dir = std::filesystem::temp_directory_path() / ("cppdesk_fix_l_launch_" + std::to_string(GetCurrentProcessId()));
    const auto given = dir / "given";
    std::filesystem::create_directories(given);
    const auto was = std::filesystem::current_path();
    std::filesystem::current_path(dir);   // what the program would inherit
    auto utf8 = [](const std::filesystem::path& p) { const auto s = p.u8string(); return std::string(s.begin(), s.end()); };
    IdentityManager id;
    id.setConfigPathForTest(dir / "id.ini");
    NetworkEngine net(id);
    auto folderOf = [&](const std::string& workingDir) {
        const auto out = dir / "cwd.txt";
        std::error_code ec;
        std::filesystem::remove(out, ec);
        uint32_t pid = 0;
        std::string err;
        TEST_ASSERT(net.executeProcessLaunch("cmd.exe /u /c cd>\"" + utf8(out) + "\"", workingDir, PERM_INPUT, pid, err));
        if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid)) {   // null: it has already ended
            TEST_ASSERT(WaitForSingleObject(p, 30000) == WAIT_OBJECT_0);
            CloseHandle(p);
        }
        std::ifstream f(out, std::ios::binary);
        std::wstring text;
        for (wchar_t c; f.read(reinterpret_cast<char*>(&c), sizeof(c)) && c != L'\r';) text += c;
        std::cout << "  started in: " << utf8(text) << "\n";
        return std::filesystem::path(text);
    };
    std::error_code ec;
    TEST_ASSERT(std::filesystem::equivalent(folderOf(""), std::filesystem::path(_wgetenv(L"USERPROFILE")), ec));
    TEST_ASSERT(std::filesystem::equivalent(folderOf(utf8(given)), given, ec));
    std::filesystem::current_path(was);
    TEST_ASSERT(fixHWait([&] { std::filesystem::remove_all(dir, ec); return !std::filesystem::exists(dir); }, 5000));
}
#endif

// Files use the speed of the link (each turn of the session sent only 256 KB), and on a slow one the session goes on
void fixL_FileSpeed() {
    std::cout << "[FIX-L] file speed, both ways...\n" << std::flush;
    namespace fs = std::filesystem;
    FixHHost host(4986), viewer(4987);
    host.id.setUnattendedPassword("FixL#2026pass");
    host.id.setUnattendedEnabled(true);
    TEST_ASSERT(host.net->start() && viewer.net->start());
    TEST_ASSERT(viewer.net->connectToRemote("127.0.0.1:" + std::to_string(host.id.listenPort()), "FixL#2026pass"));
    TEST_ASSERT(fixHWait([&] { return viewer.net->viewerStats().state == ViewerConnectionState::Connected; }, 15000));
    const fs::path source = host.dir / "speed.bin";
    fixIMakeFile(source, 64u * 1024 * 1024);
    for (const bool up : { true, false }) {
        NetworkEngine& from = up ? *viewer.net : *host.net;
        NetworkEngine& to = up ? *host.net : *viewer.net;
        const fs::path in = host.dir / (up ? "up" : "down");
        fs::create_directories(in);
        to.fileTransferManager().setReceiveDirectory(in.string());
        const uint64_t start = GetTickCount64();
        TEST_ASSERT(from.sendFile(source.string(), FileOfferTarget::DefaultDownloads, 0.0f, 0.0f,
                                  up ? SessionTarget::Viewer : SessionTarget::Host) != 0);
        TEST_ASSERT(fixHWait([&] { return fs::exists(in / "speed.bin"); }, 60000));
        const uint64_t ms = GetTickCount64() - start;
        std::cout << "  64 MB " << (up ? "to the host" : "to the viewer") << " in " << ms << " ms\n";
        TEST_ASSERT(ms < 4000);
    }

    FixILink link(host.id.listenPort());
    viewer.net->disconnectViewer();
    TEST_ASSERT(fixHWait([&] { return !host.net->hostSessionStatus().active; }, 15000));
    TEST_ASSERT(viewer.net->connectToRemote(link.address(), "FixL#2026pass"));
    TEST_ASSERT(fixHWait([&] { return viewer.net->viewerStats().state == ViewerConnectionState::Connected; }, 15000));
    link.msPer64K = 15;
    TEST_ASSERT(viewer.net->sendFile(source.string()) != 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));   // the buffers on the way are full now
    const size_t before = viewer.net->chatMessages().size();
    const uint64_t start = GetTickCount64();
    for (int i = 0; i < 100; ++i) host.net->sendChatMessage("still here");
    TEST_ASSERT(fixHWait([&] { return viewer.net->chatMessages().size() >= before + 100; }, 20000));
    std::cout << "  100 messages next to a slow upload in " << GetTickCount64() - start << " ms\n";
    TEST_ASSERT(GetTickCount64() - start < 3000);
    link.msPer64K = 0;
}

// The round trip sets the pace: up fast at first, down at the first delay, then up slowly, and never below the start
void fixL_FilePace() {
    net_detail::FilePace pace;
    for (int i = 0; i < 10; ++i) pace.onRoundTrip(20);
    TEST_ASSERT(pace.pieces == net_detail::FilePace::kMax);
    pace.onRoundTrip(80);
    TEST_ASSERT(pace.pieces == net_detail::FilePace::kMax / 2);
    pace.onRoundTrip(20);
    TEST_ASSERT(pace.pieces == net_detail::FilePace::kMax / 2 + 1);
    for (int i = 0; i < 20; ++i) pace.onRoundTrip(5000);
    TEST_ASSERT(pace.pieces == net_detail::FilePace::kMin);
}

// The remote file browser needs mouse and keyboard as well as file transfer
void fixL_BrowserNeedsInput() {
    std::cout << "[FIX-L] remote file browser permissions...\n" << std::flush;
    FixHHost host(4993);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }, 20000));   // or the login could still set the permissions
    const auto dir = host.dir / "browse";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::ofstream(dir / "keep.txt") << "keep";
    auto utf8 = [](const std::filesystem::path& p) { const auto u = p.u8string(); return std::string(u.begin(), u.end()); };

    auto listed = [&] {
        FileBrowserListReqPayload req;
        req.requestId = 1;
        req.path = utf8(dir);
        std::vector<uint8_t> b;
        serializeFileBrowserListReq(req, b);
        v.send(PacketType::FILE_BROWSER_LIST_REQ, b);
        FileBrowserListRespPayload resp;
        TEST_ASSERT(v.waitFor(PacketType::FILE_BROWSER_LIST_RESP, 20000, [&](const std::vector<uint8_t>& p) {
            return deserializeFileBrowserListResp(p.data(), p.size(), resp);
        }));
        return resp.statusCode == 0 && !resp.entries.empty();
    };
    auto acted = [&](uint8_t type, const std::filesystem::path& target, const std::string& to = {}) {
        FileBrowserActionReqPayload req;
        req.actionId = 2;
        req.actionType = type;
        req.targetPath = utf8(target);
        req.newOrDestName = to;
        std::vector<uint8_t> b;
        serializeFileBrowserActionReq(req, b);
        v.send(PacketType::FILE_BROWSER_ACTION_REQ, b);
        FileBrowserActionRespPayload resp;
        TEST_ASSERT(v.waitFor(PacketType::FILE_BROWSER_ACTION_RESP, 20000, [&](const std::vector<uint8_t>& p) {
            return deserializeFileBrowserActionResp(p.data(), p.size(), resp);
        }));
        return resp.statusCode == 0;
    };
    auto download = [&](PacketType answer) {
        FileBrowserDownloadReqPayload req;
        req.requestId = 3;
        req.remoteFilePath = utf8(dir / "keep.txt");
        std::vector<uint8_t> b;
        serializeFileBrowserDownloadReq(req, b);
        v.send(PacketType::FILE_BROWSER_DOWNLOAD_REQ, b);
        return v.waitFor(answer, 20000);
    };

    for (const uint8_t granted : {static_cast<uint8_t>(PERM_ALL & ~PERM_INPUT), static_cast<uint8_t>(PERM_ALL & ~PERM_FILE_TRANSFER)}) {
        host.net->updateHostSessionPermissions(granted);
        TEST_ASSERT(!listed());
        TEST_ASSERT(!acted(1, dir / "made"));
        TEST_ASSERT(!acted(3, dir / "keep.txt", "renamed.txt"));
        TEST_ASSERT(!acted(2, dir / "keep.txt"));
        TEST_ASSERT(download(PacketType::FILE_BROWSER_ACTION_RESP));   // the refusal; a file that is sent has no answer
        TEST_ASSERT(std::filesystem::exists(dir / "keep.txt") && !std::filesystem::exists(dir / "made"));
    }
    host.net->updateHostSessionPermissions(PERM_ALL);
    TEST_ASSERT(listed());
    TEST_ASSERT(acted(1, dir / "made"));
    TEST_ASSERT(download(PacketType::FILE_OFFER));
}

#if !defined(_WIN32)   // Windows: never near the user's real clipboard
// peer plays the other desk of net's session: with "Share clipboard" off no files are taken over or served
void fixL_ClipboardFilesOff(NetworkEngine& net, FixHWire& peer) {
    ClipboardFileTransferManager& files = net.clipboardFileTransferManager();
    auto offer = [&](uint32_t tid) {
        std::vector<uint8_t> b;
        serializeClipboardFileList(tid, { { 0, L"peer.bin", 8, 0x80 } }, b);
        peer.send(PacketType::CLIPBOARD_FILE_LIST, b);
    };
    auto asked = [&] { return peer.waitFor(PacketType::CLIPBOARD_FILE_REQUEST, 3000); };
    std::vector<uint8_t> got;
    auto paste = [&] { return std::async(std::launch::async, [&] { return files.fetchChunk(0, 0, 8, got); }); };

    net.setClipboardSyncEnabled(false);
    offer(71);
    ClipboardFileRequestHeader req{};
    req.transferId = 5;
    req.length = 8;
    peer.send(PacketType::CLIPBOARD_FILE_REQUEST, &req, sizeof(req));
    // Refused at once, so the paste on the other desk ends instead of waiting for data
    TEST_ASSERT(peer.waitFor(PacketType::CLIPBOARD_FILE_CANCEL, 3000, [](const std::vector<uint8_t>& p) {
        ClipboardFileCancelHeader c{};
        if (p.size() >= sizeof(c)) std::memcpy(&c, p.data(), sizeof(c));
        return c.transferId == 5;
    }));
    TEST_ASSERT(files.activeTransferId() == 0);   // the list before that request was not taken over

    net.setClipboardSyncEnabled(true);
    offer(72);
    TEST_ASSERT(fixHWait([&] { return files.activeTransferId() == 72; }, 3000));
    auto running = paste();
    TEST_ASSERT(asked());
    net.setClipboardSyncEnabled(false);   // a paste already running on this side goes on
    const std::array<uint8_t, 8> data{ 'c', 'l', 'i', 'p', 'd', 'a', 't', 'a' };
    ClipboardFileChunkHeader chunk{};
    chunk.transferId = 72;
    chunk.dataLength = static_cast<uint32_t>(data.size());
    const auto digest = CryptoUtils::sha256(data.data(), data.size());
    std::memcpy(chunk.sha256, digest.data(), digest.size());
    std::vector<uint8_t> packet(sizeof(chunk) + data.size());
    std::memcpy(packet.data(), &chunk, sizeof(chunk));
    std::memcpy(packet.data() + sizeof(chunk), data.data(), data.size());
    peer.send(PacketType::CLIPBOARD_FILE_CHUNK, packet);
    TEST_ASSERT(running.get() && got.size() == data.size());

    // The other desk copies something else: the old files are gone there, so a paste of them ends at once
    auto stale = paste();
    TEST_ASSERT(asked());
    offer(73);
    TEST_ASSERT(stale.wait_for(std::chrono::seconds(3)) == std::future_status::ready);
    TEST_ASSERT(!stale.get());
    TEST_ASSERT(files.activeTransferId() != 73);
}

void fixL_ClipboardOffHost() {
    std::cout << "[FIX-L] clipboard sharing off, host...\n" << std::flush;
    FixHHost host(4994);
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
    fixL_ClipboardFilesOff(*host.net, v);
}

void fixL_ClipboardOffViewer() {
    std::cout << "[FIX-L] clipboard sharing off, viewer...\n" << std::flush;
    FixHHost me(4995);
    TEST_ASSERT(me.net->start());   // not viewer-only: such a desk takes no files by design
    FixHListener l;
    FixHWire host;
    TEST_ASSERT(fixL_ConnectToFake(*me.net, l, host));
    fixL_ClipboardFilesOff(*me.net, host);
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
    TEST_ASSERT(serve(200000) && mode == AUTH_MODE_CPACE);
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
        TEST_ASSERT(!host.net->sendScratchpadText(400000003ULL, "private"));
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
        shell.held = { VK_RETURN };
        app.onText("\r");
        TEST_ASSERT(drawK(app).find("|Not sent. Accept the connection first.") != std::string::npos);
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

// Each encrypted frame must carry a higher number than the one before: a gap is fine, going back ends the session
void fixL_FrameOrder() {
    std::cout << "[FIX-L] frames that go back...\n" << std::flush;
    int sent = 0;
    auto has = [](NetworkEngine& net, const std::string& text) {
        for (const auto& m : net.chatMessages()) if (m.text == text) return true;
        return false;
    };
    auto chat = [](FixHWire& w, uint64_t number, const std::string& text) {
        ByteWriter b;
        b.writeString("Peer");
        b.writeString(text);
        w.txSeq = number;
        return w.send(PacketType::CHAT_MESSAGE, b.buffer());
    };
    // first: the number on the peer's login frame; then these are taken, and the last one is not
    auto run = [&](NetworkEngine& net, FixHWire& peer, const std::vector<uint64_t>& taken, uint64_t back,
                   const std::function<bool()>& over) {
        for (const uint64_t n : taken) {
            const std::string text = "frame " + std::to_string(++sent);
            TEST_ASSERT(chat(peer, n, text) && fixHWait([&] { return has(net, text); }));
        }
        const std::string text = "frame " + std::to_string(++sent);
        TEST_ASSERT(chat(peer, back, text) && fixHWait(over));
        TEST_ASSERT(!has(net, text));
    };
    struct Case { uint64_t first; std::vector<uint64_t> taken; uint64_t back; };
    const Case cases[] = {
        {0, {1, 10, 100}, 50},   // skipped numbers are taken, an older one arriving late is not
        {0, {1, 2}, 2},          // a repeated frame
        {20, {}, 3},             // older than the login frame
    };
    FixHHost host(4998);
    TEST_ASSERT(host.net->start());
    for (const Case& c : cases) {   // the host reading
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 5000));
        FixHWire v;
        v.txSeq = c.first;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
        TEST_ASSERT(fixHWait([&] { return host.net->hostSessionStatus().active; }));
        run(*host.net, v, c.taken, c.back, [&] { return !host.net->hostSessionStatus().active; });
    }
    FixHHost me(4999);
    TEST_ASSERT(me.net->startViewerOnly());
    for (const Case& c : cases) {   // the viewer reading
        FixHListener l;
        FixHWire h;
        h.firstSeq = c.first;
        TEST_ASSERT(fixL_ConnectToFake(*me.net, l, h));
        std::vector<uint64_t> taken = c.taken;
        for (auto& n : taken) ++n;   // the host's proof of the password took a number too
        run(*me.net, h, taken, c.back + 1, [&] { return me.net->viewerStats().state == ViewerConnectionState::Reconnecting; });
        me.net->disconnectViewer();
    }
}

#if defined(_WIN32)
// Deleting a folder in the file browser removes the links in it, never what they lead to, and a dead link does not stop it
void fixL_DeleteFolderWithLinks() {
    std::cout << "[FIX-L] deleting a folder with links in it...\n" << std::flush;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path base = fs::temp_directory_path(ec) / "cppdesk_fix_l_links";
    const std::string b = base.string();
    fs::create_directories(base / "folder" / "deep", ec);
    fs::create_directories(base / "outside", ec);
    fs::create_directories(base / "folder" / "a_gone", ec);
    std::ofstream(base / "outside" / "keep.txt") << "keep";
    std::ofstream(base / "folder" / "deep" / "file.txt") << "x";
    // a_gone is deleted before the link to it is reached
    std::system(("cmd /c mklink /J \"" + b + "\\folder\\deep\\link\" \"" + b + "\\outside\" >nul & mklink /J \"" + b + "\\folder\\z_dead\" \"" + b + "\\folder\\a_gone\" >nul").c_str());
    TEST_ASSERT(fs::exists(base / "folder" / "deep" / "link" / "keep.txt") && fs::exists(base / "folder" / "z_dead"));
    std::atomic<int> done{-1};
    std::thread([&done, target = (base / "folder").string()] {
        RemoteFileBrowserManager files;
        std::string error;
        done = files.deleteLocalItem(target, error) ? 1 : 0;
    }).detach();
    TEST_ASSERT(fixHWait([&] { return done.load() >= 0; }, 10000));
    if (done.load() < 0) std::_Exit(1);   // it still runs, on this stack's flag
    TEST_ASSERT(done.load() == 1 && !fs::exists(base / "folder"));
    TEST_ASSERT(fs::exists(base / "outside" / "keep.txt"));
    fs::remove_all(base, ec);
}

// Stands in for the curtain window, so nothing ever covers this PC's screen: a message-only window cannot be shown
HWND fixL_hiddenWindow() { return CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr); }

// The privacy screen counts as up only when its window is
void fixL_PrivacyCurtainUp() {
    std::cout << "[FIX-L] a privacy screen that does not come up...\n" << std::flush;
    auto& sbm = ScreenBlankManager::instance();
    HWND made = nullptr;
    const auto engage = [&] { return sbm.engageBlanking(ScreenBlankMode::CurtainOnly, "Test", "Brand", false, 0); };
    const auto down = [&] { return !sbm.isBlankActive() && sbm.curtainHwnd() == nullptr && (!made || !IsWindow(made)); };

    sbm.setCurtainForTest([&] { return made = fixL_hiddenWindow(); });
    TEST_ASSERT(engage() && sbm.isBlankActive() && made && sbm.curtainHwnd() == made);
    sbm.disengageBlanking();
    TEST_ASSERT(down());
    made = nullptr;
    sbm.setCurtainForTest([]() -> HWND { return nullptr; });   // no window
    TEST_ASSERT(!engage() && down());
    sbm.setCurtainForTest([&] {   // slower than engaging waits
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        return made = fixL_hiddenWindow();
    });
    TEST_ASSERT(!engage() && down());
    sbm.setCurtainForTest([&] {   // the mouse moved while it came up
        sbm.requestAsyncEmergencyWake();
        return made = fixL_hiddenWindow();
    });
    TEST_ASSERT(!engage() && down());
    sbm.disengageBlanking();
    sbm.setCurtainForTest(nullptr);
}

// What the viewer is told: "on" only while the screen is up, and "off" when it ends, also when control is taken away
void fixL_PrivacyOverTheWire() {
    std::cout << "[FIX-L] what the viewer is told about the privacy screen...\n" << std::flush;
    auto& sbm = ScreenBlankManager::instance();
    FixHHost host(4986);
    host.net->setHostKeySinkForTest([](uint16_t, bool) {});   // taking control away releases keys: not on this PC
    TEST_ASSERT(host.net->start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
    auto ask = [&] {
        PrivacyModeConfigPayload p{};
        p.enable = 1;
        p.blankMode = static_cast<uint8_t>(ScreenBlankMode::CurtainOnly);
        TEST_ASSERT(v.send(PacketType::PRIVACY_MODE_TOGGLE, &p, sizeof(p)));
    };
    auto told = [&](int ms) {   // the next word about the privacy screen: 1 on, 0 off, -1 none
        int on = -1;
        v.waitFor(PacketType::PRIVACY_MODE_TOGGLE, ms, [&](const std::vector<uint8_t>& p) { on = p.empty() ? -1 : p[0]; return true; });
        return on;
    };
    auto off = [&] { return !sbm.isBlankActive() && !host.net->isHostPrivacyModeActive(); };
    const std::function<HWND()> works = [] { return fixL_hiddenWindow(); };
    const uint8_t noInput = PERM_ALL & ~PERM_INPUT;

    sbm.setCurtainForTest([]() -> HWND { return nullptr; });
    ask();
    TEST_ASSERT(told(5000) == 0 && off());

    sbm.setCurtainForTest(works);
    ask();
    TEST_ASSERT(told(5000) == 1 && sbm.isBlankActive());
    host.net->updateHostSessionPermissions(noInput);
    TEST_ASSERT(told(2000) == 0 && off());
    ask();
    TEST_ASSERT(told(500) == -1 && off());
    host.net->updateHostSessionPermissions(PERM_ALL);

    std::thread revoke;   // control is taken away while the screen comes up
    sbm.setCurtainForTest([&] {
        revoke = std::thread([&] { host.net->updateHostSessionPermissions(noInput); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return fixL_hiddenWindow();
    });
    ask();
    TEST_ASSERT(told(5000) == 1 && told(2000) == 0);
    if (revoke.joinable()) revoke.join();
    TEST_ASSERT(off());
    host.net->updateHostSessionPermissions(PERM_ALL);

    sbm.setCurtainForTest(works);
    ask();
    TEST_ASSERT(told(5000) == 1);
    sbm.requestAsyncEmergencyWake();   // the mouse moves
    TEST_ASSERT(told(2000) == 0 && off());

    sbm.setCurtainForTest([&] {   // and moves while it comes up
        sbm.requestAsyncEmergencyWake();
        return fixL_hiddenWindow();
    });
    ask();
    TEST_ASSERT(told(5000) == 0);
    int later;
    while ((later = told(500)) == 0) {}
    TEST_ASSERT(later == -1 && off());

    v.close();
    TEST_ASSERT(fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 5000));
    sbm.disengageBlanking();
    sbm.setCurtainForTest(nullptr);
}
#endif

} // namespace

#if defined(_WIN32)
static int s_fixLFocusRuns = 0;

// The rules of main.cpp's hook DLL block, on a counter: the block itself cannot be undone in the test process
void fixL_HookDllBlockTiming() {
    const auto opens = [](const std::vector<std::wstring>& args) { return ShortcutManager::parseStartupOptions(args).opensWindow(); };
    TEST_ASSERT(!opens({ L"--relay-server" }) && !opens({ L"--service-run" }) && !opens({ L"--service-stop" }));
    TEST_ASSERT(!opens({ L"--ui-snapshot", L"out" }) && !opens({ L"--update-target", L"x.exe" }));
    TEST_ASSERT(opens({}) && opens({ L"--connect", L"401115368" }));

    AfterFirstFocus later{ [] { ++s_fixLFocusRuns; } };
    TEST_ASSERT(s_fixLFocusRuns == 0);
    TEST_ASSERT(later.startsTimer());    // the first focus
    TEST_ASSERT(!later.startsTimer());   // another one does not start the 1.5 s again
    TEST_ASSERT(s_fixLFocusRuns == 0);
    later.timerFired();
    later.timerFired();
    TEST_ASSERT(s_fixLFocusRuns == 1 && !later.startsTimer());
    AfterFirstFocus none;                // tests and snapshots give the window nothing to run
    TEST_ASSERT(!none.startsTimer());
}
#endif

void testFixesL() {
    std::cout << "[TEST FIXES L] Security review...\n" << std::flush;
    fixL_ReconnectIdentity();
    fixL_ChallengeFloor();
    fixL_CallerNotLetIn();
    fixL_FrameOrder();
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
    fixL_BrowserNeedsInput();
#if !defined(_WIN32)
    fixL_ClipboardOffHost();
    fixL_ClipboardOffViewer();
#endif
    fixL_FilePace();
    fixL_FileSpeed();
    fixL_HostSaysWhatItCanDo();
#if defined(_WIN32)
    fixL_RelayPort();
    fixL_SystemPrograms();
    fixL_LaunchFolder();
    fixL_ProgramsOnPath();
    fixL_DeleteFolderWithLinks();
    fixL_PrivacyCurtainUp();
    fixL_PrivacyOverTheWire();
    fixL_HookDllBlockTiming();
#endif
}
