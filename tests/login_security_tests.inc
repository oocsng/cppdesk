// The password login (CPace), secrets in the config file and the relay's default. FixHWire and friends are in fix_tests_h.inc.

#include "../src/core/cpace.hpp"

namespace {

std::string secHex(const auto& b) { return CryptoUtils::toHex(b.data(), b.size()); }
cpace::Bytes secBytes(const std::string& s) { return { s.begin(), s.end() }; }
cpace::Point secPoint(const std::string& hex) {
    cpace::Point p{};
    const auto b = CryptoUtils::fromHex(hex);
    if (b.size() == p.size()) std::copy(b.begin(), b.end(), p.begin());
    return p;
}
cpace::Key secKey(uint8_t fill) { cpace::Key k; k.fill(fill); return k; }

// RFC 9380 J.1.2: P256_XMD:SHA-256_SSWU_NU_
void sec_MapVectors() {
    std::cout << "[SEC] RFC 9380 vectors for the map to P-256...\n" << std::flush;
    const std::string dst = "QUUX-V01-CS02-with-P256_XMD:SHA-256_SSWU_NU_";
    const std::array<std::array<std::string, 2>, 5> vectors = {{
        { "", "f871caad25ea3b59c16cf87c1894902f7e7b2c822c3d3f73596c5ace8ddd14d1" "87b9ae23335bee057b99bac1e68588b18b5691af476234b8971bc4f011ddc99b" },
        { "abc", "fc3f5d734e8dce41ddac49f47dd2b8a57257522a865c124ed02b92b5237befa4" "fe4d197ecf5a62645b9690599e1d80e82c500b22ac705a0b421fac7b47157866" },
        { "abcdef0123456789", "f164c6674a02207e414c257ce759d35eddc7f55be6d7f415e2cc177e5d8faa84" "3aa274881d30db70485368c0467e97da0e73c18c1d00f34775d012b6fcee7f97" },
        { "q128_" + std::string(128, 'q'), "324532006312be4f162614076460315f7a54a6f85544da773dc659aca0311853" "8d8197374bcd52de2acfefc8a54fe2c8d8bebd2a39f16be9b710e4b1af6ef883" },
        { "a512_" + std::string(512, 'a'), "5c4bad52f81f39c8e8de1260e9a06d72b8b00a0829a8ea004a610b0691bea5d9" "c801e7c0782af1f74f24fc385a8555da0582032a3ce038de637ccdcb16f7ef7b" },
    }};
    for (const auto& [msg, xy] : vectors) {
        const auto p = cpace::encodeToCurve(secBytes(msg), dst);
        TEST_ASSERT(secHex(p) == "04" + xy);
        TEST_ASSERT(cpace::isValidPoint(p));
    }
}

// draft-irtf-cfrg-cpace-21 B.5: P-256 with SHA-256
void sec_CPaceVectors() {
    std::cout << "[SEC] CPace draft vectors for P-256...\n" << std::flush;
    const auto sid = CryptoUtils::fromHex("34b36454cab2e7842c389f7d88ecb7df");
    const auto ci = secBytes("\x0b" "A_initiator" "\x0b" "B_responder");
    const auto g = cpace::generator(secBytes("Password"), ci, sid);
    TEST_ASSERT(secHex(g) == "0439bff2b051701594d3e9c7e93be9213af15db42214dfc4f7ee929a6697f774d7ba5fb289b982399e4acd281a988bf058ea7ff6d7ff34fdb72157bb464ff4af87");

    // The scalars of the draft in the CNG layout every platform speaks: magic, 32, X, Y (scalar * base point), scalar
    auto scalar = [](EcdhKeyExchange& e, const std::string& pub, const std::string& d) {
        return e.initializeForTest(CryptoUtils::fromHex("45434b3220000000" + pub + d));
    };
    EcdhKeyExchange ya, yb, s;
    TEST_ASSERT(scalar(ya, "252edff892767ec1e6020468cf5e1e9bf5b4a5ab5a1f4f7df37743a9b43458003ac8138069bf62941e30da74aa8279db6b3d55441a1f22df660690dd2fe6e83d", "37574cfbf1b95ff6a8e2d7be462d4d01e6dde2618f34f4de9df869b24f532c5d"));
    TEST_ASSERT(scalar(yb, "25ff14069ae575d5a91860f01bf01e7b7985792339ab33f6903e401517c03e10e3956c70d5927b46df9f8469f4cc6b4f76ad1ddc13000519c5b8c13ad5195d1f", "e5672fc9eb4e721f41d80181ec4c9fd9886668acc48024d33c82bb102aecba52"));
    TEST_ASSERT(scalar(s, "1873d849b61f4115ffae5fc57c9202bf396723d821ab229de5310ca7cafff0302938b6c31fc050ec5b740505fdaafdf81635aa8ec8b86794cf8f7300ab331f07", "f012501c091ff9b99a123fffe571d8bc01e8077ee581362e1bd213990835643b"));

    // Only x comes out of the platform's ECDH, so the share may be either of the two the draft allows
    const std::string yaHex = "04cf55f0a53a1b4c43002e1be8171f42737cf20b7cd6177b901ef962c2e2d486b2f738263c6da5aa902fe185ae2cda587df8d27a16fc19c32a7b31aab097919736";
    const std::string ybHex = "046f538f9b8eb4e628bcace0fbba7d36fea44e98334d233c22101a2f28eb3afc1a61b2bd14c0f11b222b5ea34df7756d104e2b5da09c9e8ffa330c150f47e84cef";
    cpace::Point shareA{}, shareB{};
    TEST_ASSERT(cpace::publicShare(ya, g, shareA) && cpace::publicShare(yb, g, shareB));
    TEST_ASSERT(secHex(shareA) == yaHex || secHex(shareA) == "04cf55f0a53a1b4c43002e1be8171f42737cf20b7cd6177b901ef962c2e2d486b208c7d9c2925a5570d01e7a51d325a782072d85ea03e63cd584ce554f686e68c9");
    TEST_ASSERT(secHex(shareB) == ybHex || secHex(shareB) == "046f538f9b8eb4e628bcace0fbba7d36fea44e98334d233c22101a2f28eb3afc1a9e4d42ea3f0ee4ded4a15cb2088a92efb1d4a26063617005ccf3eaf0b817b310");

    cpace::Key ka{}, kb{};
    TEST_ASSERT(cpace::sharedPoint(ya, shareB, ka) && cpace::sharedPoint(yb, shareA, kb) && ka == kb);
    TEST_ASSERT(secHex(ka) == "9dd152b687ded1e071cc0625bd1ffff4c4ccd7d77cb4987c7d1e4ecb3a0db812");
    TEST_ASSERT(secHex(cpace::intermediateKey(sid, ka, secPoint(yaHex), secBytes("ADa"), secPoint(ybHex), secBytes("ADb"))) ==
                "d67704f1c69b85736f273e73198a79fe5e4f60cb405e32f708e0aff5fdb5f9db");

    // B.5.10 and B.5.11: a good point, one off the curve, and the identity, which has no 65-byte form
    cpace::Key x{};
    TEST_ASSERT(cpace::sharedPoint(s, secPoint("0424648eb986c2be0af636455cef0550671d6bcd8aa26e0d72ffa1b1fd12ba4e0f78da2b6d2184f31af39e566aef127014b6936c9a37346d10a4ab2514faef5831"), x));
    TEST_ASSERT(secHex(x) == "f5a191f078c87c36633b78c701751159d56c59f3fe9105b5720673470f303ab9");
    auto refused = [&](const cpace::Point& p) { x.fill(1); return !cpace::isValidPoint(p) && !cpace::sharedPoint(s, p, x) && x == cpace::Key{}; };
    TEST_ASSERT(refused(secPoint("0424648eb986c2be0af636455cef0550671d6bcd8aa26e0d72ffa1b1fd12ba4e0f78da2b6d2184f31af39e566aef127014b6936c9a37346d10a4ab2514faef5857")));
    TEST_ASSERT(refused(cpace::Point{}));
    cpace::Point zero{};
    zero[0] = 0x04;
    TEST_ASSERT(refused(zero));
    // Another encoding of a good point: a wrong first byte, and x + p (x = 5 is on the curve)
    cpace::Point hybrid = shareA;
    hybrid[0] = 0x06;
    TEST_ASSERT(refused(hybrid));
    const std::string y5 = "459243b9aa581806fe913bce99817ade11ca503c64d9a3c533415c083248fbcc";
    TEST_ASSERT(cpace::isValidPoint(secPoint("04" + std::string(63, '0') + "5" + y5)));
    TEST_ASSERT(refused(secPoint("04" "ffffffff00000001000000000000000000000001000000000000000000000004" + y5)));
}

// Both sides reach the same key only with the same password, in the same session, for the same two desks and slot
void sec_LoginSlots() {
    std::cout << "[SEC] a login slot...\n" << std::flush;
    const cpace::Bytes sid = cpace::loginSessionId({1, 2, 3}, reinterpret_cast<const uint8_t*>("abc"), 3);
    TEST_ASSERT(sid.size() == 32 && sid != cpace::loginSessionId({1, 2, 3, 'a'}, reinterpret_cast<const uint8_t*>("bc"), 2));
    struct Side { cpace::Key token; uint64_t host, viewer; uint8_t slot; cpace::Bytes sid; };
    const Side same{ secKey(7), 111222333, 444555666, 0, sid };
    auto agree = [&](const Side& v) {
        cpace::LoginSlot h, w;
        if (!h.start(true, same.token, same.host, same.viewer, same.slot, same.sid) ||
            !w.start(false, v.token, v.host, v.viewer, v.slot, v.sid) ||
            !h.finish(w.share()) || !w.finish(h.share())) return -1;
        const bool tags = h.verifyPeerTag(w.ownTag()) && w.verifyPeerTag(h.ownTag());
        TEST_ASSERT(tags == (h.isk() == w.isk()));
        TEST_ASSERT(!h.verifyPeerTag(h.ownTag()));   // a reflected tag proves nothing
        return tags ? 1 : 0;
    };
    TEST_ASSERT(agree(same) == 1);
    Side other = same; other.token[31] ^= 1; TEST_ASSERT(agree(other) == 0);
    other = same; other.host++; TEST_ASSERT(agree(other) == 0);
    other = same; other.viewer++; TEST_ASSERT(agree(other) == 0);
    other = same; std::swap(other.host, other.viewer); TEST_ASSERT(agree(other) == 0);
    other = same; other.slot = 1; TEST_ASSERT(agree(other) == 0);
    other = same; other.sid[0] ^= 1; TEST_ASSERT(agree(other) == 0);

    cpace::LoginSlot h, again;
    TEST_ASSERT(h.start(true, same.token, 1, 2, 0, sid) && again.start(true, same.token, 1, 2, 0, sid));
    TEST_ASSERT(h.share() != again.share());   // a fresh scalar every time, or an observer could compare logins
    TEST_ASSERT(!h.verifyPeerTag(h.ownTag()));
    TEST_ASSERT(!h.finish(cpace::Point{}) && !h.verifyPeerTag(cpace::Key{}));

    const auto k = cpace::loginSessionKey(secKey(1), secKey(2), sid);
    TEST_ASSERT(k != cpace::loginSessionKey(secKey(3), secKey(2), sid) && k != cpace::loginSessionKey(secKey(1), secKey(3), sid));
    TEST_ASSERT(CryptoUtils::isUsableKey(k));
}

std::unique_ptr<FixHHost> secHost(int inst) {   // asks for the password: a caller without one waits for a click
    auto host = std::make_unique<FixHHost>(inst);
    host->net->setAutoAcceptIncoming(false);
    host->id.setUnattendedPassword("Host#Pass1");
    TEST_ASSERT(host->net->start());
    return host;
}

bool secSlotFree(FixHHost& host) { return fixHWait([&] { return host.net->hostSessionSlotFreeForTest(); }, 8000); }

// One raw login; result and confirmed say how it went
void secTry(FixHHost& host, FixHWire& v, const std::string& password) {
    TEST_ASSERT(secSlotFree(host));
    v.close();
    v.txSeq = v.rxSeq = 0;
    v.result = -1;
    v.viewerPassword = password;
    v.loginAsViewer(host.net->hostListenPort());
}

// What a caller can do to a host: the right secrets get in and get the host's proof, everything else counts as a wrong password
void sec_HostSide() {
    std::cout << "[SEC] a host and callers with right and wrong passwords...\n" << std::flush;
    auto host = secHost(5301);
    const int accepted = static_cast<int>(AuthResultCode::Accepted), wrong = static_cast<int>(AuthResultCode::InvalidPassword),
              locked = static_cast<int>(AuthResultCode::RateLimited);
    for (const std::string& good : { std::string("Host#Pass1"), host->id.sessionCode() }) {
        FixHWire v;
        secTry(*host, v, good);
        TEST_ASSERT(v.result == accepted && v.confirmed);
        TEST_ASSERT(v.waitFor(PacketType::VIDEO_CONFIG, 5000));   // under the new keys
    }
    auto refused = [&](const char* what, const std::function<void(FixHWire&)>& setUp, const std::string& password = "Host#Pass1") {
        host->net->clearRateLimitRecords();
        for (int i = 0; i < 5; ++i) {
            FixHWire v;
            setUp(v);
            secTry(*host, v, password);
            const bool ok = !v.confirmed && v.result == (i < 4 ? wrong : locked);   // the fifth locks, whatever the trick
            if (!ok) std::cerr << what << " " << i << " result " << v.result << "\n";
            TEST_ASSERT(ok);
        }
        host->net->clearRateLimitRecords();
    };
    refused("wrong password", [](FixHWire&) {}, "Host#Pass2");
    refused("bent tag", [](FixHWire& v) { v.bend = [](cpace::Point&, cpace::Key& tag) { tag[0] ^= 1; }; });
    refused("point off the curve", [](FixHWire& v) { v.bend = [](cpace::Point& share, cpace::Key&) { share[64] ^= 1; }; });
    refused("no point", [](FixHWire& v) { v.bend = [](cpace::Point& share, cpace::Key&) { share.fill(0); }; });
    refused("changed HELLO", [](FixHWire& v) { v.helloSeen = "Another name"; });

    // The two old password modes are gone, right password or not
    for (const uint8_t mode : { uint8_t(1), uint8_t(3) }) {
        FixHWire v;
        v.viewerMode = mode;
        secTry(*host, v, "Host#Pass1");
        TEST_ASSERT(!v.confirmed && v.result == static_cast<int>(AuthResultCode::ProtocolError));
    }
}

// What a desk that does not know the password can do to a viewer: nothing, and it is not dialled again
void sec_FakeHost() {
    std::cout << "[SEC] a fake desk that does not know the password...\n" << std::flush;
    FixHHost me(5302);
    TEST_ASSERT(me.net->startViewerOnly());
    FixHListener l;
    uint8_t mode = 0;
    std::string digest;
    for (const AuthResultCode answer : { AuthResultCode::Accepted, AuthResultCode::TotpRequired, AuthResultCode::TotpInvalid }) {
        for (const bool confirms : { false, true }) {   // without a proof, and with one made from a wrong guess
            FixHWire fake;
            fake.hostPassword = "guess";
            fake.confirms = confirms;
            me.net->connectToRemote("127.0.0.1:" + std::to_string(l.port), "right");
            const uintptr_t s = l.accept(8000);
            TEST_ASSERT(s != ~uintptr_t(0));
            fake.loginAsHost(s, 500000031ULL, answer, mode, digest);
            TEST_ASSERT(mode == AUTH_MODE_CPACE);
            TEST_ASSERT(digest == std::string(64, '0'));
            TEST_ASSERT(fixHWait([&] { return !me.net->isViewerActive(); }, confirms ? 12000 : 3000));
            TEST_ASSERT(!me.net->isWaitingForTotp() && me.net->viewerStats().state == ViewerConnectionState::Error);
            if (!confirms) TEST_ASSERT(me.net->viewerStats().statusMessage.find("couldn't prove") != std::string::npos);
        }
    }
    TEST_ASSERT(l.accept(1500) == ~uintptr_t(0));

    // The same desk with the right password is let through
    FixHWire real;
    real.hostPassword = "right";
    me.net->connectToRemote("127.0.0.1:" + std::to_string(l.port), "right");
    TEST_ASSERT(real.loginAsHost(l.accept(8000), 500000031ULL, AuthResultCode::Accepted, mode, digest));
    TEST_ASSERT(fixHWait([&] { return me.net->viewerStats().state == ViewerConnectionState::Connected; }));
    me.net->disconnectViewer();
}

// Two real desks: the same key on both ends, and what a login costs
void sec_RealLogin() {
    std::cout << "[SEC] two real desks...\n" << std::flush;
    auto host = secHost(5303);
    FixHHost me(5304);
    TEST_ASSERT(me.net->startViewerOnly());
    const std::string target = "127.0.0.1:" + std::to_string(host->net->hostListenPort());
    for (int i = 0; i < 3; ++i) {
        TEST_ASSERT(secSlotFree(*host));
        const auto start = std::chrono::steady_clock::now();
        me.net->connectToRemote(target, i == 1 ? host->id.sessionCode() : "Host#Pass1");
        while (me.net->viewerStats().state != ViewerConnectionState::Connected && std::chrono::steady_clock::now() - start < std::chrono::seconds(8))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::cout << "  login took " << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count() << " ms\n";
        TEST_ASSERT(fixHWait([&] { return host->net->hostSessionStatus().active; }));
        TEST_ASSERT(me.net->viewerStats().securityFingerprint == host->net->hostSessionStatus().securityFingerprint);
        TEST_ASSERT(!me.net->viewerStats().securityFingerprint.empty());
        me.net->disconnectViewer();
    }
}

std::string secRead(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

void secWrite(const std::filesystem::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }

// The value of one line of a config file; "<none>" if the line is missing
std::string secLine(const std::string& ini, const std::string& key) {
    const size_t at = ini.find("\n" + key + "=");
    if (at == std::string::npos) return "<none>";
    const size_t from = at + key.size() + 2;
    return ini.substr(from, ini.find('\n', from) - from);
}

const char* const kSecretKeys[] = { "unattended_verifier", "relay_auth_key", "totp_secret", "pair_key", "wayland_restore_token" };

// Secrets in the config: sealed for this Windows account, an old plain file is taken over, and one that cannot be opened is not set
void sec_ConfigSecrets() {
    std::cout << "[SEC] secrets in the config file...\n" << std::flush;
    const auto path = std::filesystem::temp_directory_path() / "cppdesk_sec_config.ini";
    std::error_code ec;
    std::filesystem::remove(path, ec);
    const std::string totp = "JBSWY3DPEHPK3PXPJBSWY3DPEHPK3PXP";
    std::string plain;   // the file as an older version wrote it
    {
        PairingKey key;
        key.generate();
        const auto kp = key.exportKeyPair();
        plain = "# old\ndesk_id=123456789\nunattended_enabled=1\nunattended_verifier=" + CryptoUtils::hashPassword("Config#Pass1") +
                "\nrelay_auth_key=relay secret\ntotp_enabled=1\ntotp_secret=" + totp + "\nwayland_restore_token=portal-token\npair_key=" +
                CryptoUtils::toHex(kp.data(), kp.size()) + "\n";
    }
    auto holdsAll = [&](const IdentityManager& id) {
        const auto kp = id.pairingKey().exportKeyPair();
        return id.passwordVerifier() == secLine(plain, "unattended_verifier") && id.settings().relayAuthKey == "relay secret" &&
               id.settings().totpSecret == totp && id.totpManager().isConfigured() && id.settings().waylandRestoreToken == "portal-token" &&
               CryptoUtils::toHex(kp.data(), kp.size()) == secLine(plain, "pair_key");
    };
    secWrite(path, plain);
    std::string sealed;
    {
        IdentityManager id(5305);
        id.setConfigPathForTest(path);
        TEST_ASSERT(id.loadOrCreate() && holdsAll(id));
        TEST_ASSERT(id.save());
        sealed = secRead(path);
        IdentityManager again(5305);
        again.setConfigPathForTest(path);
        TEST_ASSERT(again.loadOrCreate() && holdsAll(again));
    }
#if defined(_WIN32)
    for (const char* key : kSecretKeys) {
        TEST_ASSERT(secLine(sealed, key).rfind("dpapi:", 0) == 0);
        TEST_ASSERT(sealed.find(secLine(plain, key)) == std::string::npos);
    }
#endif
    // The file from another account or PC, or a damaged one: every secret is gone, and nothing opens up because of it
    std::string foreign = plain;
    for (const char* key : kSecretKeys) {
        const std::string line = std::string("\n") + key + "=";
        const size_t from = foreign.find(line) + line.size();
        foreign.replace(from, foreign.find('\n', from) - from, "dpapi:0102030405");
    }
    for (const std::string& bad : { std::string("dpapi:0102030405"), std::string("dpapi:"), std::string("dpapi:xyz") }) {
        std::string text = foreign;
        for (size_t at; (at = text.find("dpapi:0102030405")) != std::string::npos && bad != "dpapi:0102030405";) text.replace(at, 16, bad);
        secWrite(path, text + "local_relay=1\n");
        IdentityManager id(5305);
        id.setConfigPathForTest(path);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(id.passwordVerifier().empty() && id.settings().waylandRestoreToken.empty() && id.settings().totpSecret.empty());
        TEST_ASSERT(id.settings().totpEnabled && !id.totpManager().isConfigured());   // still asked for, see sec_LostTotpKey
        TEST_ASSERT(id.settings().relayAuthKey.empty() && !id.settings().localRelay);   // not a relay open to everyone
        TEST_ASSERT(id.pairingKey().isValid());   // a new one: paired desks have to pair again
        TEST_ASSERT(id.save() && secLine(secRead(path), "totp_enabled") == "1");
    }
    std::filesystem::remove(path, ec);
}

// Two-factor on, its key unreadable: a right password is refused, not let in without a code
void sec_LostTotpKey() {
    std::cout << "[SEC] two-factor without its key...\n" << std::flush;
    auto host = secHost(5306);
    AppSettings s = host->id.settings();
    s.totpEnabled = true;
    host->id.updateSettings(s);
    TEST_ASSERT(!host->id.totpManager().isConfigured());
    FixHWire v;
    secTry(*host, v, "Host#Pass1");
    TEST_ASSERT(v.confirmed && v.result == static_cast<int>(AuthResultCode::RejectedByUser));
    TEST_ASSERT(!host->net->hostSessionStatus().active);
}

// The relay is off on a new install; a config from before the switch existed keeps it on
void sec_RelayDefault() {
    std::cout << "[SEC] the relay on new and old installs...\n" << std::flush;
    const auto path = std::filesystem::temp_directory_path() / "cppdesk_sec_relay.ini";
    std::error_code ec;
    struct { const char* file; bool on; } cases[] = {
        { nullptr, false }, { "desk_id=123456789\n", true }, { "desk_id=123456789\nlocal_relay=0\n", false }, { "desk_id=123456789\nlocal_relay=1\n", true } };
    for (const auto& c : cases) {
        std::filesystem::remove(path, ec);
        if (c.file) secWrite(path, c.file);
        for (int start = 0; start < 2; ++start) {   // and the same after a restart
            IdentityManager id(5307);
            id.setConfigPathForTest(path);
            TEST_ASSERT(id.loadOrCreate() && id.settings().localRelay == c.on);
            TEST_ASSERT(id.save());
        }
    }
    std::filesystem::remove(path, ec);
}

// A desk from before 1.1.2 cannot connect, in either direction, and the person is told to update
void sec_OldVersion() {
    std::cout << "[SEC] desks with an older version...\n" << std::flush;
    auto host = secHost(5308);
    for (const uint16_t protocol : { uint16_t(PROTOCOL_VERSION - 1), uint16_t(PROTOCOL_VERSION + 1) }) {
        TEST_ASSERT(secSlotFree(*host));
        FixHWire v;
        TEST_ASSERT(fixHDial(v, host->net->hostListenPort()));
        ByteWriter hello;
        hello.writeU16(protocol);
        hello.writeU64(400000001ULL);
        hello.writeString("Old");
        TEST_ASSERT(NetworkEngine::sendFrame(v.sock, PacketType::HELLO, 0, hello.buffer().data(), hello.buffer().size(), v.mu));
        FrameHeader h{};
        std::vector<uint8_t> p;
        const bool answered = v.readable(5000) && NetworkEngine::recvFrame(v.sock, h, p) && h.type == static_cast<uint8_t>(PacketType::AUTH_RESULT);
        TEST_ASSERT(answered);
        if (!answered) continue;
        ByteReader r(p);   // read the way 1.0.1 to 1.1.1 do: two bytes, then the text they show
        r.readU8(); r.readU8();
        const std::string text = r.readString();
        TEST_ASSERT(text.find(CPP_DESK_VERSION) != std::string::npos);
        TEST_ASSERT(text.find(protocol < PROTOCOL_VERSION ? "Update CppDesk on this PC" : "Update it") != std::string::npos);
    }
    TEST_ASSERT(secSlotFree(*host) && !host->net->hostSessionStatus().active);

    FixHHost me(5309);   // an old host just hangs up on a newer caller
    TEST_ASSERT(me.net->startViewerOnly());
    FixHListener l;
    me.net->connectToRemote("127.0.0.1:" + std::to_string(l.port), "any");
    {
        FixHWire old;
        old.sock = l.accept(8000);
        FrameHeader h{};
        std::vector<uint8_t> p;
        TEST_ASSERT(old.readable(5000) && NetworkEngine::recvFrame(old.sock, h, p));
    }
    TEST_ASSERT(fixHWait([&] { return me.net->viewerStats().state == ViewerConnectionState::Error; }, 8000));
    TEST_ASSERT(me.net->viewerStats().statusMessage.find("older version") != std::string::npos);
}

} // namespace

void testLoginSecurity() {
    std::cout << "[TEST LOGIN SECURITY] Password login, stored secrets, relay default...\n" << std::flush;
    sec_MapVectors();
    sec_CPaceVectors();
    sec_LoginSlots();
    sec_HostSide();
    sec_FakeHost();
    sec_RealLogin();
    sec_ConfigSecrets();
    sec_LostTotpKey();
    sec_RelayDefault();
    sec_OldVersion();
}
