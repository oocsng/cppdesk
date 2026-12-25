// Regression tests for full-review fix worker C. Only worker C edits this file.

#if defined(__linux__)
#include "../src/net/linux_updater.hpp"
#endif

static void testFixesC_RelayAuthAndOwnership() {
    using namespace relayowner;

    // #15: computeAuthTag / stripAndVerifyAuthTag
    {
        std::vector<uint8_t> body = { 0x01, 0x02, 0x03, 0x04 };
        const std::string key = "relay-secret-42";
        Key tag = computeAuthTag(key, static_cast<uint8_t>(PacketType::RELAY_LOOKUP), body.data(), body.size());

        std::vector<uint8_t> tagged = body;
        tagged.insert(tagged.end(), tag.begin(), tag.end());
        TEST_ASSERT(stripAndVerifyAuthTag(key, static_cast<uint8_t>(PacketType::RELAY_LOOKUP), FLAG_RELAY_AUTH, tagged));
        TEST_ASSERT(tagged == body);

        // Missing auth flag rejected when relay key is configured.
        std::vector<uint8_t> untagged = body;
        TEST_ASSERT(!stripAndVerifyAuthTag(key, static_cast<uint8_t>(PacketType::RELAY_LOOKUP), 0, untagged));

        // Wrong key rejected.
        std::vector<uint8_t> wrongKey = body;
        Key badTag = computeAuthTag("wrong-key", static_cast<uint8_t>(PacketType::RELAY_LOOKUP), body.data(), body.size());
        wrongKey.insert(wrongKey.end(), badTag.begin(), badTag.end());
        TEST_ASSERT(!stripAndVerifyAuthTag(key, static_cast<uint8_t>(PacketType::RELAY_LOOKUP), FLAG_RELAY_AUTH, wrongKey));

        // Truncated tag rejected even when relay key is empty.
        std::vector<uint8_t> shortBuf = { 0xAA, 0xBB };
        TEST_ASSERT(!stripAndVerifyAuthTag("", static_cast<uint8_t>(PacketType::RELAY_LOOKUP), FLAG_RELAY_AUTH, shortBuf));

        // Empty relay key accepts untagged and cleanly strips tagged frames.
        std::vector<uint8_t> openTagged = body;
        openTagged.insert(openTagged.end(), tag.begin(), tag.end());
        TEST_ASSERT(stripAndVerifyAuthTag("", static_cast<uint8_t>(PacketType::RELAY_LOOKUP), FLAG_RELAY_AUTH, openTagged));
        TEST_ASSERT(openTagged == body);
    }

    // #66: OwnerRegistry full table fails closed after pruning expired entries.
    {
        OwnerRegistry reg(2);
        PairingKey key;
        TEST_ASSERT(key.generate());
        Nonce n{};
        n.fill(0x07);
        Proof p10{}, p20{}, p30{};
        TEST_ASSERT(makeProof(key, 10, n, p10) && makeProof(key, 20, n, p20) && makeProof(key, 30, n, p30));

        TEST_ASSERT(reg.enroll(10, n, p10, 0));
        TEST_ASSERT(reg.enroll(20, n, p20, 1000));
        TEST_ASSERT(!reg.enroll(30, n, p30, 2000));
        TEST_ASSERT(!reg.hasOwner(30, 2000));

        // Once ID 10 expires, pruning frees a slot while preserving live ID 20.
        const uint64_t afterExpiry = TTL_MS + 500;
        TEST_ASSERT(reg.enroll(30, n, p30, afterExpiry));
        TEST_ASSERT(reg.hasOwner(30, afterExpiry));
        TEST_ASSERT(reg.hasOwner(20, afterExpiry));
        TEST_ASSERT(!reg.hasOwner(10, afterExpiry));
    }

    // #15: Live TCP RelayServer enforces relayAuthKey on REGISTER, LOOKUP, and CONNECT_REQ.
    {
        socket_init_network();
        RelayServer relay;
        const std::string secret = "unit-test-relay-auth";
        relay.setAuthKey(secret);
        TEST_ASSERT(relay.start(0));
        const uint16_t port = relay.port();

        auto dial = [&]() -> uintptr_t {
            socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (s == INVALID_SOCKET_VAL) return ~uintptr_t(0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
            inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
#if defined(_WIN32)
            DWORD tv = 3000;
#else
            timeval tv{3, 0};
#endif
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
            if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
                socket_close(s);
                return ~uintptr_t(0);
            }
            return fromSocket(s);
        };

        std::mutex mu;
        auto sendTagged = [&](uintptr_t s, PacketType pt, const std::vector<uint8_t>& body, const std::string& authKey) {
            if (authKey.empty()) {
                return NetworkEngine::sendFrame(s, pt, 0, body.data(), body.size(), mu);
            }
            std::vector<uint8_t> tagged = body;
            Key tag = computeAuthTag(authKey, static_cast<uint8_t>(pt), body.data(), body.size());
            tagged.insert(tagged.end(), tag.begin(), tag.end());
            return NetworkEngine::sendFrame(s, pt, FLAG_RELAY_AUTH, tagged.data(), tagged.size(), mu);
        };

        const uint64_t deskId = 812345679ULL;
        ByteWriter regW;
        regW.writeU64(deskId);
        regW.writeString("AuthTestHost");
        regW.writeString("127.0.0.1");
        regW.writeU16(50995);

        // Untagged register rejected.
        {
            uintptr_t s = dial();
            TEST_ASSERT(s != ~uintptr_t(0));
            TEST_ASSERT(sendTagged(s, PacketType::RELAY_REGISTER, regW.buffer(), ""));
            FrameHeader h{};
            std::vector<uint8_t> p;
            TEST_ASSERT(NetworkEngine::recvFrame(s, h, p));
            TEST_ASSERT(h.type == static_cast<uint8_t>(PacketType::RELAY_REGISTER_ACK));
            TEST_ASSERT(p.size() >= 1 && p[0] == 0);
            closeSocketHandle(s);
        }

        // Wrong key register rejected.
        {
            uintptr_t s = dial();
            TEST_ASSERT(s != ~uintptr_t(0));
            TEST_ASSERT(sendTagged(s, PacketType::RELAY_REGISTER, regW.buffer(), "wrong-secret"));
            FrameHeader h{};
            std::vector<uint8_t> p;
            TEST_ASSERT(NetworkEngine::recvFrame(s, h, p));
            TEST_ASSERT(h.type == static_cast<uint8_t>(PacketType::RELAY_REGISTER_ACK));
            TEST_ASSERT(p.size() >= 1 && p[0] == 0);
            closeSocketHandle(s);
        }

        // Correct key register accepted.
        uintptr_t hostSock = dial();
        TEST_ASSERT(hostSock != ~uintptr_t(0));
        TEST_ASSERT(sendTagged(hostSock, PacketType::RELAY_REGISTER, regW.buffer(), secret));
        {
            FrameHeader h{};
            std::vector<uint8_t> p;
            TEST_ASSERT(NetworkEngine::recvFrame(hostSock, h, p));
            TEST_ASSERT(h.type == static_cast<uint8_t>(PacketType::RELAY_REGISTER_ACK));
            TEST_ASSERT(p.size() >= 1 && p[0] == 1);
        }

        ByteWriter lookW;
        lookW.writeU64(deskId);

        // Untagged lookup rejected (found == 0).
        {
            uintptr_t s = dial();
            TEST_ASSERT(s != ~uintptr_t(0));
            TEST_ASSERT(sendTagged(s, PacketType::RELAY_LOOKUP, lookW.buffer(), ""));
            FrameHeader h{};
            std::vector<uint8_t> p;
            TEST_ASSERT(NetworkEngine::recvFrame(s, h, p));
            TEST_ASSERT(h.type == static_cast<uint8_t>(PacketType::RELAY_LOOKUP_RESP));
            TEST_ASSERT(p.size() >= 1 && p[0] == 0);
            closeSocketHandle(s);
        }

        // Authenticated lookup succeeds.
        {
            uintptr_t s = dial();
            TEST_ASSERT(s != ~uintptr_t(0));
            TEST_ASSERT(sendTagged(s, PacketType::RELAY_LOOKUP, lookW.buffer(), secret));
            FrameHeader h{};
            std::vector<uint8_t> p;
            TEST_ASSERT(NetworkEngine::recvFrame(s, h, p));
            TEST_ASSERT(h.type == static_cast<uint8_t>(PacketType::RELAY_LOOKUP_RESP));
            ByteReader r(p);
            TEST_ASSERT(r.readU8() == 1);
            (void)r.readString();
            TEST_ASSERT(r.readU16() == 50995);
            TEST_ASSERT(r.readString() == "AuthTestHost");
            closeSocketHandle(s);
        }

        // Untagged connect request rejected (ready == 0).
        {
            uintptr_t s = dial();
            TEST_ASSERT(s != ~uintptr_t(0));
            TEST_ASSERT(sendTagged(s, PacketType::RELAY_CONNECT_REQ, lookW.buffer(), ""));
            FrameHeader h{};
            std::vector<uint8_t> p;
            TEST_ASSERT(NetworkEngine::recvFrame(s, h, p));
            TEST_ASSERT(h.type == static_cast<uint8_t>(PacketType::RELAY_BRIDGE_READY));
            TEST_ASSERT(p.size() >= 1 && p[0] == 0);
            closeSocketHandle(s);
        }

        closeSocketHandle(hostSock);
        relay.stop();
    }
}

#if defined(__linux__)
// In-app updates on Linux: how CppDesk was installed, the checked download, and putting the new file in place.
// `bin` is first on PATH and holds the stand-in curl; a stand-in pkexec joins it here.
static void testFixesC_LinuxUpdate(const std::filesystem::path& bin, const std::function<void(const std::string&)>& fakeCurl) {
    namespace lu = cppdesk::linux_update;
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "cppdesk_linux_update";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "apps");
    const auto put = [](const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary | std::ios::trunc) << s; };
    const auto get = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto filesIn = [](const fs::path& d) { return std::distance(fs::directory_iterator(d), fs::directory_iterator()); };
    const fs::path apps = root / "apps";
    const std::string image = (apps / "CppDesk-x86_64.AppImage").string();
    put(image, "old");
    chmod(image.c_str(), 0755);
    const std::string appDir = (root / "mount").string();
    const std::string inside = appDir + "/usr/bin/cppdesk";

    // How this copy was installed.
    const lu::Install appImage = lu::detect(inside, image, appDir, false, false);
    TEST_ASSERT(appImage.kind == lu::Kind::AppImage && appImage.path == image);
    // APPIMAGE inherited from another program (a terminal that is an AppImage): never overwrite that program.
    const lu::Install deb = lu::detect("/usr/bin/cppdesk", image, appDir, true, true);
    TEST_ASSERT(deb.kind == lu::Kind::Deb && deb.path == "/usr/bin/cppdesk");
    TEST_ASSERT(lu::detect("/usr/bin/cppdesk", image, appDir, true, false).kind == lu::Kind::NoUpdate);   // no pkexec
    TEST_ASSERT(lu::detect("/home/me/build/CppDesk", image, appDir, false, true).kind == lu::Kind::NoUpdate);
    TEST_ASSERT(lu::detect(appDir + "-other/usr/bin/cppdesk", image, appDir, false, true).kind == lu::Kind::NoUpdate);
    TEST_ASSERT(lu::detect(inside, image, "", false, true).kind == lu::Kind::NoUpdate);
    TEST_ASSERT(lu::detect(inside, "CppDesk-x86_64.AppImage", appDir, false, true).kind == lu::Kind::NoUpdate);
    TEST_ASSERT(lu::detect(inside, apps.string(), appDir, false, true).kind == lu::Kind::NoUpdate);
    if (geteuid() != 0) {   // root may write anywhere
        chmod(apps.c_str(), 0555);
        TEST_ASSERT(lu::detect(inside, image, appDir, false, true).kind == lu::Kind::NoUpdate);
        std::string error;
        TEST_ASSERT(!lu::install(appImage, "new", error) && !error.empty() && get(image) == "old");
        chmod(apps.c_str(), 0755);
    }

    TEST_ASSERT(lu::assetName(lu::Kind::AppImage, "1.0.5") == "CppDesk-x86_64.AppImage");
    TEST_ASSERT(lu::assetName(lu::Kind::Deb, "1.0.5") == "cppdesk_1.0.5_amd64.deb");
    TEST_ASSERT(lu::assetName(lu::Kind::NoUpdate, "1.0.5").empty());

    // Only this computer's own file is offered: a source build is none, so the button opens the release page.
    fakeCurl("echo '{\"tag_name\":\"v9.9.9\",\"assets\":[{\"name\":\"CppDesk.exe\",\"browser_download_url\":\"https://e.invalid/a\"},"
             "{\"name\":\"CppDesk-x86_64.AppImage\",\"browser_download_url\":\"https://e.invalid/b\"}]}'");
    const UpdateInfo info = AutoUpdater::queryLatestReleaseSync("oocsng", "cppdesk", "1.0.0");
    TEST_ASSERT(info.updateRequired && info.directDownloadUrl.empty());

    // The download is the server's bytes, and only when they match the release's SHA-256.
    const std::string release = "new release bytes";
    const std::string sha = CryptoUtils::sha256Hex(release);
    const std::string url = "https://example.invalid/CppDesk-x86_64.AppImage";
    fakeCurl("printf 'new release bytes'");
    for (const uint64_t size : { uint64_t(release.size()), uint64_t(0) }) {   // 0: the release gave no size
        std::string bytes, error;
        uint64_t seen = 0;
        TEST_ASSERT(lu::download(url, size, sha, "9.9.9", [&](uint64_t done, uint64_t, double) { seen = done; }, bytes, error, { "", "" }));
        TEST_ASSERT(bytes == release && error.empty() && seen == release.size());
    }
    const auto refused = [&](const std::string& from, uint64_t size, const std::string& digest) {
        std::string bytes, error;
        return !lu::download(from, size, digest, "9.9.9", nullptr, bytes, error, { "", "" }) && !error.empty();
    };
    TEST_ASSERT(refused(url, release.size(), std::string(64, 'a')));
    TEST_ASSERT(refused(url, release.size(), ""));
    TEST_ASSERT(refused(url, release.size() - 1, sha));   // longer than the release says
    TEST_ASSERT(refused(url, release.size() + 1, sha));   // cut short
    const fs::path ran = root / "curl-ran";
    fakeCurl("touch '" + ran.string() + "'; printf 'new release bytes'");
    TEST_ASSERT(refused("http://example.invalid/CppDesk-x86_64.AppImage", release.size(), sha) && !fs::exists(ran));
    fakeCurl("printf 'new release bytes'; exit 22");
    TEST_ASSERT(refused(url, release.size(), sha));
    fakeCurl("printf 'new release bytes'; exec sleep 30");   // a server that keeps sending must be cut off
    const auto before = std::chrono::steady_clock::now();
    TEST_ASSERT(refused(url, 3, sha));
    TEST_ASSERT(std::chrono::steady_clock::now() - before < std::chrono::seconds(10));

    // With a release key built in, the list beside the file must carry its signature, and nothing is fetched without it.
    {
        PairingKey owner;
        PairingKey::Signature sig{};
        const std::string list = sha + "  CppDesk-x86_64.AppImage\n" + sha + "  cppdesk_9.9.9_amd64.deb\n";
        TEST_ASSERT(owner.generate() && owner.sign(CryptoUtils::sha256(list), sig));
        for (int i = 0; i < 20000 && sig.back() != '\n'; ++i) owner.sign(CryptoUtils::sha256(list), sig);   // both files end in a line break
        const std::string hex = CryptoUtils::toHex(owner.publicKey().data(), owner.publicKey().size());
        put(root / "sums", list);
        put(root / "sig", std::string(sig.begin(), sig.end()));
        const fs::path asked = root / "asked";
        const auto serve = [&](const std::string& answerForSig) {   // the address is curl's last argument
            fs::remove(ran, ec);
            fs::remove(asked, ec);
            fakeCurl("for a; do :; done\necho \"$a\" >> '" + asked.string() + "'\ncase \"$a\" in\n*/SHA256SUMS.txt) cat '" + (root / "sums").string() +
                     "';;\n*/SHA256SUMS.txt.sig) " + answerForSig +
                     ";;\n*) touch '" + ran.string() + "'; printf 'new release bytes';;\nesac");
        };
        std::string bytes, error;
        serve("cat '" + (root / "sig").string() + "'");
        TEST_ASSERT(lu::download(url, release.size(), sha, "9.9.9", nullptr, bytes, error, { hex, "" }) && bytes == release);
        for (const auto& [answer, message] : { std::pair{ "printf 404; exit 22", AutoUpdater::kNotVerified },
                                               std::pair{ "printf 000; exit 7", AutoUpdater::kNoAnswer } }) {
            serve(answer);
            TEST_ASSERT(!lu::download(url, release.size(), sha, "9.9.9", nullptr, bytes, error, { hex, "" }));
            TEST_ASSERT(error == message && bytes.empty() && !fs::exists(ran));
        }
        TEST_ASSERT(!lu::download(url, release.size(), sha, CPP_DESK_VERSION, nullptr, bytes, error, { hex, "" }) && error == AutoUpdater::kNotVerified);
        // Without a key: only the update itself is asked for, as before there was a signature
        serve("printf 404; exit 22");
        TEST_ASSERT(lu::download(url, release.size(), sha, "9.9.9", nullptr, bytes, error, { "", "" }) && bytes == release);
        TEST_ASSERT(get(asked) == url + "\n");
    }

    // AppImage: replaced in place, still executable, nothing left beside it.
    std::string error;
    TEST_ASSERT(lu::install(appImage, "new bytes", error) && error.empty());
    struct stat st{};
    TEST_ASSERT(stat(image.c_str(), &st) == 0 && (st.st_mode & 07777) == 0755);
    TEST_ASSERT(get(image) == "new bytes" && filesIn(apps) == 1);
    TEST_ASSERT(!lu::install({ lu::Kind::AppImage, (root / "gone" / "x.AppImage").string() }, "new", error));
    TEST_ASSERT(!error.empty() && !fs::exists(root / "gone"));

    // .deb: apt-get installs the checked file under the system's admin prompt, and the file is removed after.
    const fs::path log = root / "pkexec.log", copy = root / "pkexec.copy";
    const auto fakePkexec = [&](const std::string& then) {
        put(bin / "pkexec", "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + log.string() + "'\ncp \"$5\" '" + copy.string() + "'\n" + then + "\n");
        fs::permissions(bin / "pkexec", fs::perms::owner_all);
    };
    const auto loggedArgs = [&] {
        std::istringstream in(get(log));
        std::vector<std::string> args;
        for (std::string line; std::getline(in, line);) args.push_back(line);
        return args;
    };
    fakePkexec("exit 0");
    error.clear();
    TEST_ASSERT(lu::install(deb, "package bytes", error) && error.empty());
    std::vector<std::string> args = loggedArgs();
    // With no graphical agent pkexec fails at once, rather than ask in a terminal nobody is looking at
    TEST_ASSERT(args.size() == 5 && args[0] == "--disable-internal-agent" && args[1] == "apt-get" && args[2] == "install" && args[3] == "-y");
    if (args.size() == 5) {
        TEST_ASSERT(args[4].front() == '/' && args[4].ends_with(".deb") && !fs::exists(args[4]));
        TEST_ASSERT(get(copy) == "package bytes");
    }
    fakePkexec("exit 126");   // the prompt was dismissed
    TEST_ASSERT(!lu::install(deb, "package bytes", error) && error == "The update was not installed");
    args = loggedArgs();
    TEST_ASSERT(args.size() == 5 && !fs::exists(args.back()));

    // The restart starts the file by path (/proc/self/exe still names the old program), with the same arguments.
    // A copy that was run unpacked (no FUSE) has to start the new file unpacked too.
    const fs::path script = root / "new.AppImage", restarted = root / "restarted";
    put(script, "#!/bin/sh\nprintf '%s|%s' \"$1\" \"$APPIMAGE_EXTRACT_AND_RUN\" > '" + restarted.string() + "'\n");
    chmod(script.c_str(), 0755);
    for (const auto& [mount, unpacked] : { std::pair{ "appimage_extracted_0123", "1" }, std::pair{ ".mount_CppDes", "" } }) {
        fs::remove(restarted, ec);
        const std::string dirs = (root / mount).string();
        std::string program = "cppdesk", argument = "--instance=2";
        char* argv[] = { program.data(), argument.data(), nullptr };
        const pid_t child = fork();   // restart() replaces the process that calls it
        if (child == 0) {
            setenv("APPDIR", dirs.c_str(), 1);
            unsetenv("APPIMAGE_EXTRACT_AND_RUN");
            lu::restart({ lu::Kind::AppImage, script.string() }, argv);
            _exit(1);
        }
        int status = 0;
        TEST_ASSERT(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        TEST_ASSERT(get(restarted) == std::string("--instance=2|") + unpacked);
    }

    fs::remove_all(root, ec);
}
#endif

static void testFixesC_UpdaterAndSimd() {
    // #133: extractJsonString must return "" for non-string values instead of returning the next key name.
    {
        TEST_ASSERT(AutoUpdater::extractJsonString("{\"body\": null, \"reactions\": \"oops\"}", "body").empty());
        TEST_ASSERT(AutoUpdater::extractJsonString("{\"count\": 42, \"next\": \"nope\"}", "count").empty());
        TEST_ASSERT(AutoUpdater::extractJsonString("{\"flag\": true, \"after\": \"nope\"}", "flag").empty());
        TEST_ASSERT(AutoUpdater::extractJsonString("{\"obj\": {\"inner\": \"val\"}, \"after\": \"nope\"}", "obj").empty());
        TEST_ASSERT(AutoUpdater::extractJsonString(
            "{\"note\": \"mentions \\\"tag_name\\\": \\\"fake\\\"\", \"tag_name\": \"v4.0.0\"}",
            "tag_name") == "v4.0.0");
    }

    // #81: extractAssetDownloadUrl ignores release body text and nested uploader objects.
    {
        const std::string goodHex = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        const std::string json =
            "{\"tag_name\":\"v4.1.0\","
            "\"body\":\"Download CppDesk.exe from https://evil.test/body\","
            "\"assets\":["
            "{\"name\":\"other.zip\",\"uploader\":{\"name\":\"CppDesk.exe\",\"browser_download_url\":\"https://evil.test/nested\"},"
            "\"size\":10,\"digest\":\"sha256:" + std::string(64, 'a') + "\",\"browser_download_url\":\"https://example.com/other.zip\"},"
            "{\"name\":\"CppDesk.exe\",\"browser_download_url\":\"https://example.com/real/CppDesk.exe\","
            "\"uploader\":{\"login\":\"bot\",\"nested\":{\"a\":1}},\"size\":12345,\"digest\":\"sha256:" + goodHex + "\"}"
            "]}";
        uint64_t sz = 0;
        std::string sha;
        std::string url = AutoUpdater::extractAssetDownloadUrl(json, "CppDesk.exe", &sz, &sha);
        TEST_ASSERT(url == "https://example.com/real/CppDesk.exe");
        TEST_ASSERT(sz == 12345);
        TEST_ASSERT(sha == goodHex);
    }

    // Malformed release JSON must end the parse. On a detached thread, so a hang fails here instead of stalling the suite.
    for (const std::string json : { "{\"assets\":[}", "{\"assets\":[{]", "{\"assets\":[{\"a\":]" }) {
        auto done = std::make_shared<std::promise<bool>>();
        std::future<bool> result = done->get_future();
        std::thread([done, json] {
            done->set_value(AutoUpdater::extractAssetDownloadUrl(json).empty() && AutoUpdater::extractJsonString(json, "tag_name").empty());
        }).detach();
        TEST_ASSERT(result.wait_for(std::chrono::seconds(5)) == std::future_status::ready && result.get());
    }

    // #132: CallbackGate blocks execution after invalidate().
    {
        auto gate = std::make_shared<AutoUpdater::CallbackGate>();
        int calls = 0;
        TEST_ASSERT(gate->runIfAlive([&]() { ++calls; }));
        TEST_ASSERT(calls == 1);
        gate->invalidate();
        TEST_ASSERT(!gate->runIfAlive([&]() { ++calls; }));
        TEST_ASSERT(calls == 1);
    }

#if defined(_WIN32)
    // #81: downloadUpdateAssetAsync refuses plaintext HTTP and missing/malformed SHA-256 digests.
    {
        const std::string validHex(64, 'a');
        auto runSyncFail = [](const std::string& url, const std::string& sha) -> std::pair<bool, std::string> {
            std::mutex m;
            std::condition_variable cv;
            bool finished = false;
            bool ok = true;
            std::string err;
            AutoUpdater::downloadUpdateAssetAsync(
                url, L"C:\\nonexistent_cppdesk_test.exe", nullptr,
                [&](bool s, const std::string& e) {
                    std::lock_guard<std::mutex> lk(m);
                    ok = s;
                    err = e;
                    finished = true;
                    cv.notify_one();
                },
                sha);
            std::unique_lock<std::mutex> lk(m);
            cv.wait_for(lk, std::chrono::seconds(3), [&]() { return finished; });
            return { ok, err };
        };

        auto rHttp = runSyncFail("http://example.com/CppDesk.exe", validHex);
        TEST_ASSERT(!rHttp.first);
        TEST_ASSERT(rHttp.second.find("HTTPS") != std::string::npos);

        auto rEmptySha = runSyncFail("https://example.com/CppDesk.exe", "");
        TEST_ASSERT(!rEmptySha.first);
        TEST_ASSERT(rEmptySha.second.find("SHA-256") != std::string::npos);

        auto rBadSha = runSyncFail("https://example.com/CppDesk.exe", "not-a-valid-sha256");
        TEST_ASSERT(!rBadSha.first);
        TEST_ASSERT(rBadSha.second.find("SHA-256") != std::string::npos);
    }

    // #81: createStagingExePath returns unique owner-directory paths, not predictable %TEMP%\CppDesk_update.exe.
    {
        std::wstring p1 = AutoUpdater::createStagingExePath();
        std::wstring p2 = AutoUpdater::createStagingExePath();
        TEST_ASSERT(!p1.empty() && !p2.empty());
        TEST_ASSERT(p1 != p2);
        TEST_ASSERT(p1.size() > 4 && p1.substr(p1.size() - 4) == L".exe");
        TEST_ASSERT(p1.find(L"\\CppDesk_update.exe") == std::wstring::npos);
    }

    // #205: applySelfUpdateAndRestart returns non-zero when launchAfter=true and target cannot be launched.
    {
        wchar_t tempPath[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tempPath);
        std::wstring src = std::wstring(tempPath) + L"cppdesk_fix205_src.bin";
        std::wstring dst = std::wstring(tempPath) + L"cppdesk_fix205_dst.bin";
        {
            std::ofstream out(src.c_str(), std::ios::binary | std::ios::trunc);
            out << "NOT_A_PE_BINARY";
        }
        int rc = AutoUpdater::applySelfUpdateAndRestart(src, dst, 0, true);
        TEST_ASSERT(rc != 0);
        DeleteFileW(src.c_str());
        DeleteFileW(dst.c_str());
    }

    // An installed update must be as accessible as any other file in its folder, not owner-only like the staging folder.
    {
        const auto daclOf = [](const std::wstring& path) {
            std::wstring out;
            PSECURITY_DESCRIPTOR sd = nullptr;
            if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr,
                                      nullptr, &sd) != ERROR_SUCCESS) return out;
            LPWSTR text = nullptr;
            if (ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr)) {
                out = text;
                LocalFree(text);
            }
            LocalFree(sd);
            // "AI" only records that Windows recalculated the inheritance; it grants nothing and new files lack it.
            if (out.rfind(L"D:AI", 0) == 0) out.erase(2, 2);
            return out;
        };
        const std::wstring staged = AutoUpdater::createStagingExePath();
        // Beside the staging folder's parent, so the install is a same-volume move, which keeps the staged file's permissions.
        const std::filesystem::path dir = std::filesystem::path(staged).parent_path().parent_path();
        const std::wstring target = (dir / L"cppdesk_acl_target.bin").wstring();
        const std::wstring sibling = (dir / L"cppdesk_acl_sibling.bin").wstring();
        std::ofstream(std::filesystem::path(staged), std::ios::binary) << "new";
        std::ofstream(std::filesystem::path(target), std::ios::binary) << "old";
        std::ofstream(std::filesystem::path(sibling), std::ios::binary) << "any";
        TEST_ASSERT(daclOf(staged) != daclOf(sibling));
        TEST_ASSERT(AutoUpdater::applySelfUpdateAndRestart(staged, target, 0, false) == 0);
        TEST_ASSERT(!daclOf(sibling).empty() && daclOf(target) == daclOf(sibling));
        DeleteFileW(staged.c_str());
        DeleteFileW(target.c_str());
        DeleteFileW(sibling.c_str());
    }
#else
    // Linux and macOS ask GitHub through curl. A stand-in curl on PATH plays the server.
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "cppdesk_fake_curl";
        std::filesystem::create_directories(dir);
        const auto fakeCurl = [&](const std::string& script) {
            const std::filesystem::path exe = dir / "curl";
            std::ofstream(exe, std::ios::trunc) << "#!/bin/sh\n" << script << "\n"
                                                  << "case \"$*\" in *http_code*) printf 200;; esac\n";   // curl -w
            std::filesystem::permissions(exe, std::filesystem::perms::owner_all);
        };
        const char* oldPath = std::getenv("PATH");
        const std::string savedPath = oldPath ? oldPath : "";
        setenv("PATH", (dir.string() + ":" + savedPath).c_str(), 1);

        fakeCurl("echo '{\"tag_name\":\"v1.2.3\",\"html_url\":\"https://github.com/oocsng/cppdesk/releases/tag/v1.2.3\",\"assets\":[]}'");
        const UpdateInfo older = AutoUpdater::queryLatestReleaseSync("oocsng", "cppdesk", "1.2.2");
        TEST_ASSERT(older.success && older.checkSucceeded && older.updateRequired);
        TEST_ASSERT(older.latestVersion == "1.2.3");
        TEST_ASSERT(older.releaseUrl == "https://github.com/oocsng/cppdesk/releases/tag/v1.2.3");
        const UpdateInfo same = AutoUpdater::queryLatestReleaseSync("oocsng", "cppdesk", "1.2.3");
        TEST_ASSERT(same.success && !same.updateRequired);
        fakeCurl("printf '%s' '{\"tag_name\":\"v1.2.3\",\"body\":\"Fixes\\r\\n<!-- cppdesk-required: 1.2.2 -->\\r\\n\",\"assets\":[]}'");
        TEST_ASSERT(AutoUpdater::queryLatestReleaseSync("oocsng", "cppdesk", "1.2.1").mandatory);
        TEST_ASSERT(!AutoUpdater::queryLatestReleaseSync("oocsng", "cppdesk", "1.2.2").mandatory);

        fakeCurl("exit 22");   // what curl -f does on an HTTP error
        const UpdateInfo failed = AutoUpdater::queryLatestReleaseSync("oocsng", "cppdesk", "1.2.2");
        TEST_ASSERT(!failed.success && !failed.updateRequired && !failed.errorMessage.empty());

#if defined(__linux__)
        testFixesC_LinuxUpdate(dir, fakeCurl);
#endif

        setenv("PATH", savedPath.c_str(), 1);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
#endif

    // #167: blitRowBgraOpaque produces identical output to scalarBlitRowBgraOpaque across widths without global -mavx2.
    {
        for (int width : { 1, 7, 8, 9, 16, 23, 32 }) {
            std::vector<uint8_t> src(static_cast<size_t>(width) * 4);
            for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<uint8_t>((i * 37) & 0xFF);
            std::vector<uint8_t> dstSimd(src.size(), 0);
            std::vector<uint8_t> dstScalar(src.size(), 0);
            SimdKernels::blitRowBgraOpaque(dstSimd.data(), src.data(), width);
            SimdKernels::scalarBlitRowBgraOpaque(dstScalar.data(), src.data(), width);
            TEST_ASSERT(dstSimd == dstScalar);
        }
    }
}

void testFixesC() {
    std::cout << "[FIX C] Testing relay auth/ownership, updater hardening, and SIMD runtime dispatch...\n";
    testFixesC_RelayAuthAndOwnership();
    testFixesC_UpdaterAndSimd();
}
