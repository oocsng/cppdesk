// Updates that carry the owner's signature: SHA256SUMS.txt.sig, made with a key that is not on GitHub.
void testUpdateSignature() {
    std::cout << "[UPDATE SIGNATURE] Only what the owner signed is installed..." << std::endl;
    using U = AutoUpdater;
    PairingKey owner, stranger;
    TEST_ASSERT(owner.generate() && stranger.generate());
    const auto hexOf = [](const PairingKey& k) { return CryptoUtils::toHex(k.publicKey().data(), k.publicKey().size()); };
    const auto signedBy = [](const PairingKey& k, const std::string& text) {
        PairingKey::Signature sig{};
        TEST_ASSERT(k.sign(CryptoUtils::sha256(text), sig));
        return std::string(sig.begin(), sig.end());
    };
    const std::string exe = CryptoUtils::sha256Hex("exe"), image = CryptoUtils::sha256Hex("image"), evil = CryptoUtils::sha256Hex("evil");
    const auto listFor = [&](const std::string& version, const std::string& exeHash) {   // as sha256sum writes it in release.yml
        return exeHash + "  CppDesk.exe\n" + image + "  CppDesk-x86_64.AppImage\n" + image + "  cppdesk_" + version + "_amd64.deb\n";
    };
    const std::string base = "https://github.com/oocsng/cppdesk/releases/download/v9.9.9/", url = base + "CppDesk.exe";
    const std::string list = listFor("9.9.9", exe), good = signedBy(owner, list);
    const std::string ownerHex = hexOf(owner), strangerHex = hexOf(stranger);
    const U::ReleaseKeys keys = { ownerHex, "" };

    int asked = 0;
    using Fetched = U::Fetched;
    // An empty text stands for a file the release does not have.
    const auto accepts = [&](const std::string& sums, const std::string& sig, const std::string& hash, const U::ReleaseKeys& k,
                             const std::string& version = "9.9.9") {
        const std::string error = U::releaseError(url, version, hash, k, [&](const std::string& from, std::string& body) {
            ++asked;
            body = from == base + "SHA256SUMS.txt" ? sums : from == base + "SHA256SUMS.txt.sig" ? sig : "";
            return body.empty() ? Fetched::Missing : Fetched::Ok;
        });
        TEST_ASSERT(error.empty() || error == U::kNotVerified);
        return error.empty();
    };

    TEST_ASSERT(accepts(list, good, exe, keys));
    TEST_ASSERT(asked == 2);
    std::string upper = exe;
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    TEST_ASSERT(accepts(list, good, upper, keys));

    TEST_ASSERT(!accepts(list, signedBy(stranger, list), exe, keys));            // somebody else's signature
    TEST_ASSERT(!accepts(list, "", exe, keys));                                  // none
    TEST_ASSERT(!accepts("", good, exe, keys));                                  // no list
    TEST_ASSERT(!accepts(list, good.substr(1), exe, keys) && !accepts(list, good + "\n", exe, keys));
    TEST_ASSERT(!accepts(list, std::string(64, '\0'), exe, keys));
    TEST_ASSERT(!accepts(list, signedBy(owner, "another file"), exe, keys));     // the owner's, but for another file
    TEST_ASSERT(!accepts(list + "\n", good, exe, keys));                         // the exact bytes count
    TEST_ASSERT(!accepts(listFor("9.9.9", evil), good, evil, keys));             // the list was changed after signing
    TEST_ASSERT(!accepts(list, good, evil, keys) && !accepts(list, good, "", keys));   // GitHub names another hash
    TEST_ASSERT(!accepts(list, good, image, keys));                              // the hash of another file of the release

    // The whole signed list of an older release, offered as a new one
    const std::string old = listFor("9.9.8", exe);
    TEST_ASSERT(!accepts(old, signedBy(owner, old), exe, keys));
    TEST_ASSERT(accepts(old, signedBy(owner, old), exe, keys, "9.9.8"));
    TEST_ASSERT(!accepts(list, good, exe, keys, "") && !accepts(list, good, exe, keys, "9.9") && !accepts(list, good, exe, keys, "19.9.9"));

    // Signed by the owner, but not newer than the program that is running: refused before anything is read
    asked = 0;
    for (const std::string& version : { std::string(CPP_DESK_VERSION), std::string("1.0.0"), std::string("0.9.9") }) {
        const std::string signedList = listFor(version, exe);
        TEST_ASSERT(!accepts(signedList, signedBy(owner, signedList), exe, keys, version));
    }
    TEST_ASSERT(asked == 0);

    // While a key is being changed the file holds two signatures: a copy that knows only one of the keys finds its own
    const std::string other = signedBy(stranger, list);
    TEST_ASSERT(accepts(list, good + other, exe, keys) && accepts(list, other + good, exe, keys));
    TEST_ASSERT(accepts(list, good + other, exe, { strangerHex, "" }) && accepts(list, good + other, exe, { "", strangerHex }));
    TEST_ASSERT(!accepts(list, other + other, exe, keys) && !accepts(list, other + signedBy(owner, "another file"), exe, keys));
    TEST_ASSERT(!accepts(list, good + other + good, exe, keys) && !accepts(list, good + "x", exe, keys));
    TEST_ASSERT(!accepts(list, good + other.substr(1), exe, keys) && !accepts(list, "x" + good + other, exe, keys));

    // Trouble with the network is not called a failed check, whichever file it hits
    for (const std::string& broken : { base + "SHA256SUMS.txt", base + "SHA256SUMS.txt.sig" }) {
        TEST_ASSERT(U::releaseError(url, "9.9.9", exe, keys, [&](const std::string& from, std::string& body) {
            if (from == broken) return Fetched::Failed;
            body = from == base + "SHA256SUMS.txt" ? list : good;
            return Fetched::Ok;
        }) == "The download server didn't respond. Try again.");
    }
    TEST_ASSERT(U::canRetry(U::kNoAnswer) && U::canRetry(U::kNotVerified) && U::canRetry(U::kInterrupted));
    TEST_ASSERT(!U::canRetry("The update was not installed") && !U::canRetry("The update doesn't match its SHA-256 checksum") && !U::canRetry(""));

    // What curl printed reaches the check byte for byte: a list ends in a line break, a signature may end in one
    for (const char last : { '\n', '\r' }) {
        std::string sig = signedBy(owner, list);
        for (int i = 0; i < 20000 && sig.back() != last; ++i) sig = signedBy(owner, list);
        TEST_ASSERT(sig.back() == last && list.back() == '\n');
        TEST_ASSERT(U::releaseError(url, "9.9.9", exe, keys, [&](const std::string& from, std::string& body) {
            return U::curlAnswer((from == base + "SHA256SUMS.txt" ? list : sig) + "200", true, body);
        }).empty());
    }
    std::string text;
    TEST_ASSERT(U::curlAnswer("404", false, text) == Fetched::Missing);
    for (const char* answer : { "", "000", "403", "503", "half a list200", "half a list404x" }) TEST_ASSERT(U::curlAnswer(answer, false, text) == Fetched::Failed);
    TEST_ASSERT(U::curlAnswer("20", true, text) == Fetched::Failed);

    // The second slot holds a later key; either one counts, also when the first is retired
    TEST_ASSERT(accepts(list, good, exe, { strangerHex, ownerHex }) && accepts(list, good, exe, { "", ownerHex }));
    TEST_ASSERT(!accepts(list, signedBy(stranger, list), exe, { "", ownerHex }));

    // A key that is set but unusable refuses everything; it never counts as "no key"
    for (const std::string& bad : { std::string("x"), ownerHex.substr(2), ownerHex + "00", std::string(128, '0'), std::string(128, 'z') })
        TEST_ASSERT(!accepts(list, good, exe, { bad, "" }) && !accepts(list, good, exe, { "", bad }));

    // Before the owner has made a key: as before, and nothing more is asked for
    asked = 0;
    TEST_ASSERT(accepts("", "", exe, { "", "" }) && asked == 0);

    // Each slot this build carries is empty or has the shape of a key, so a cut-off paste cannot stop all updates
    for (const std::string_view k : U::kReleaseKeys) {
        TEST_ASSERT(k.empty() || (k.size() == 128 && k.find_first_not_of("0123456789abcdef") == std::string_view::npos));
    }

#if defined(_WIN32)
    // The download itself asks: with a key it stops at the list, without one it goes on to the file as before
    const auto downloadError = [&](const U::ReleaseKeys& k, const std::string& version = "9.9.9") {
        auto done = std::make_shared<std::promise<std::string>>();
        std::future<std::string> result = done->get_future();
        U::downloadUpdateAssetAsync("https://127.0.0.1:1/CppDesk.exe", U::createStagingExePath(), nullptr,
            [done](bool ok, const std::string& error) { done->set_value(ok ? "installed" : error); }, exe, version, nullptr, k);
        return result.wait_for(std::chrono::seconds(30)) == std::future_status::ready ? result.get() : std::string("no answer");
    };
    TEST_ASSERT(downloadError(keys) == "The download server didn't respond. Try again.");
    TEST_ASSERT(downloadError(keys, CPP_DESK_VERSION) == "This update could not be verified. Download it from the CppDesk page.");
    TEST_ASSERT(downloadError({ "", "" }) == "The download server didn't respond");
#endif
}

// A required release that cannot be verified must not lock people out, and the "newer version" window offers what GitHub has
void testUnverifiedUpdateUi() {
    std::cout << "[UPDATE SIGNATURE] The lock and the other desk's version..." << std::endl;
    const std::string page = "https://github.com/oocsng/cppdesk/releases/latest";
    const auto release = [](const std::string& version) {
        UpdateInfo info;
        info.success = info.checkSucceeded = true;
        info.updateRequired = AutoUpdater::isNewerVersion(version, CPP_DESK_VERSION);
        info.latestVersion = version;
        info.directDownloadUrl = "https://github.com/oocsng/cppdesk/releases/download/v" + version + "/CppDesk.exe";
        return info;
    };
    {
        UiBench b(5091, "home_desks");
        UpdateInfo info = release("9.9.9");
        info.mandatory = true;
        b.app->onUpdateCheckDone(info, false);
        b.app->onTick();
        TEST_ASSERT(drawsText(b.settle(), "Update required"));
        TEST_ASSERT(b.click("update_modal_download") && b.shell.updateVersions == std::vector<std::string>{ "9.9.9" });

        // The network failed: still required, and the person can try again
        b.shell.updateDone(false, std::string("Download failed: ") + AutoUpdater::kNoAnswer);
        b.app->onTick();
        TEST_ASSERT(drawsText(b.settle(), "Update required"));
        TEST_ASSERT(b.click("update_modal_download") && b.shell.updateDownloads.size() == 2);

        // Not verified: the app is usable again and says why, with a way to the page
        b.shell.updateDone(false, AutoUpdater::kNotVerified);
        b.app->onTick();
        const std::string ops = b.settle();
        TEST_ASSERT(!drawsText(ops, "Update required") && !b.has("update_modal_exit") && drawsText(ops, AutoUpdater::kNotVerified));
        b.shell.clock += 10000;   // longer than other errors: it is a sentence with something to do
        TEST_ASSERT(drawsText(b.settle(), AutoUpdater::kNotVerified));
        TEST_ASSERT(b.click("toast_action") && b.shell.openedUrls == std::vector<std::string>{ page });

        // The next check says "required" again; this run stays open
        b.app->onUpdateCheckDone(info, false);
        b.app->onTick();
        TEST_ASSERT(!drawsText(b.settle(), "Update required"));
    }
    {
        UiBench b(5092, "home_desks");
        b.app->onUpdateCheckDone(release(CPP_DESK_VERSION), false);
        b.app->onPeerVersionMismatch("9.9.9", CPP_DESK_VERSION);
        b.app->onTick();
        TEST_ASSERT(drawsText(b.settle(), std::string("It runs v9.9.9. You have v") + CPP_DESK_VERSION + "."));
        // The new check has not answered and nothing newer is known: nothing to download yet
        TEST_ASSERT(b.click("update_modal_download") && b.shell.updateDownloads.empty() && b.shell.openedUrls.empty());
        b.app->onUpdateCheckDone(release("9.9.9"), false);
        b.settle();
        TEST_ASSERT(b.click("update_modal_download") && b.shell.updateVersions == std::vector<std::string>{ "9.9.9" });
        b.shell.updateDone(false, AutoUpdater::kNotVerified);
        b.app->onTick();
        const std::string ops = b.settle();
        TEST_ASSERT(!b.has("update_modal_download") && drawsText(ops, AutoUpdater::kNotVerified));
    }
    {   // The version always belongs to the address it is sent with, also when the other desk is newer than the last check
        UiBench b(5093, "home_desks");
        b.app->onUpdateCheckDone(release("9.9.8"), false);
        b.app->onPeerVersionMismatch("9.9.9", CPP_DESK_VERSION);
        b.app->onTick();
        b.settle();
        TEST_ASSERT(b.click("update_modal_download") && b.shell.updateVersions == std::vector<std::string>{ "9.9.8" });
        TEST_ASSERT(b.shell.updateDownloads.size() == 1 && b.shell.updateDownloads[0].find("/v9.9.8/") != std::string::npos);
    }
}
