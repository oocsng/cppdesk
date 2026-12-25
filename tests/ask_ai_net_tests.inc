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
    // An empty text stands for a file the release does not have.
    const auto accepts = [&](const std::string& sums, const std::string& sig, const std::string& hash, const U::ReleaseKeys& k,
                             const std::string& version = "9.9.9") {
        return U::releaseVerified(url, version, hash, k, [&](const std::string& from, std::string& body) {
            ++asked;
            body = from == base + "SHA256SUMS.txt" ? sums : from == base + "SHA256SUMS.txt.sig" ? sig : "";
            return !body.empty();
        });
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
    // The download itself asks: with a key it stops at the missing signature, without one it goes on to the file
    const auto downloadError = [&](const U::ReleaseKeys& k) {
        auto done = std::make_shared<std::promise<std::string>>();
        std::future<std::string> result = done->get_future();
        U::downloadUpdateAssetAsync("https://127.0.0.1:1/CppDesk.exe", U::createStagingExePath(), nullptr,
            [done](bool ok, const std::string& error) { done->set_value(ok ? "installed" : error); }, exe, "9.9.9", nullptr, k);
        return result.wait_for(std::chrono::seconds(30)) == std::future_status::ready ? result.get() : std::string("no answer");
    };
    TEST_ASSERT(downloadError(keys) == "This update could not be verified. Download it from the CppDesk page.");
    TEST_ASSERT(downloadError({ "", "" }) == "The download server didn't respond");
#endif
}
