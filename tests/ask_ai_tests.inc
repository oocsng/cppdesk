// Ask AI: what must never leave this PC by way of the clipboard, a log or an error text. Every key here is made up.

namespace {

void testAskAi_KeyShapes() {
    const std::string claude = "sk-ant-api03-TEST_abcdef-0123456789", openAi = "sk-proj-TESTabcdef0123456789";
    const std::string a35(35, 'a'), a40(40, 'b');
    for (const std::string& key : { claude, openAi, std::string("sk-svcacct-TEST0123456789"), "sk-" + std::string(32, 'T'),
                                    "AIza" + a35, "xai-" + a40, "ghp_" + std::string(36, 'c'), "github_pat_" + a40 }) {
        TEST_ASSERT(looksLikeApiKey(key));
        TEST_ASSERT(withoutKeys(key) == "[key removed]");
        for (const auto& [before, after] : { std::pair<std::string, std::string>{ "  ", "\r\n" }, { "OPENAI_API_KEY=", "" },
                                             { "{\"key\": \"", "\"}" }, { "Bearer ", ", then" }, { "use ", ". Then go on" },
                                             { "caf\xC3\xA9", "\xE2\x80\xA6" }, { "?key=", "&x=1" } }) {
            TEST_ASSERT(looksLikeApiKey(before + key + after));
            TEST_ASSERT(withoutKeys(before + key + after) == before + "[key removed]" + after);
        }
    }
    TEST_ASSERT(withoutKeys(claude + " and " + openAi) == "[key removed] and [key removed]");

    for (const std::string& plain : { std::string(), std::string("sk-"), std::string("sk-ant-"), std::string("sk-proj-notes"),
                                      "task-" + a40, "disk-" + a40, "my_sk-" + a40,
                                      std::string("sk-550e8400-e29b-41d4-a716-446655440000"),
                                      std::string("sk-learn-tutorial-for-beginners-part-two-2026"),
                                      std::string("sk-ant-farm-holiday-photos-2026"), "sk-" + a40 + ".png",
                                      "C:\\pictures\\sk-" + a40 + ".jpeg", "sk-" + std::string(31, 'a'),
                                      "AIza" + a35.substr(1), "xai-" + a40.substr(1), std::string("ghp_short"),
                                      std::string("https://example.com/sk-news/2026") }) {
        TEST_ASSERT(!looksLikeApiKey(plain));
        TEST_ASSERT(withoutKeys(plain) == plain);
    }
}

const std::string kAskAiFakeKey = "sk-ant-api03-TEST_abcdef-0123456789";

bool askAiKept(ClipboardManager& clip, const std::string& text) {
    const auto items = clip.history().items();
    return std::any_of(items.begin(), items.end(), [&](const ClipboardHistoryItem& i) { return i.text == text; });
}

// What a session loop would send now; empty for nothing
std::string askAiPolled(ClipboardManager& clip) {
    std::string got;
    return clip.pollLocalChange(got) ? got : std::string();
}

#if defined(_WIN32)
// Copies text the way a password manager does: with a second format beside it that holds a number
bool askAiCopyMarked(const std::string& text, const wchar_t* format, DWORD value) {
    return fixIWait([&] {
        const OpenedClipboard clipboard;
        if (!clipboard || !EmptyClipboard()) return false;
        auto put = [](UINT id, const void* data, size_t bytes) {
            HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (!mem) return false;
            std::memcpy(GlobalLock(mem), data, bytes);
            GlobalUnlock(mem);
            if (SetClipboardData(id, mem)) return true;
            GlobalFree(mem);
            return false;
        };
        const std::wstring wide(text.begin(), text.end());
        return put(CF_UNICODETEXT, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t)) &&
               put(RegisterClipboardFormatW(format), &value, sizeof(value));
    }, 2000);
}
#endif

// Text a password manager has marked. X11's mark is in testX11Clipboard, where another app owns the clipboard.
void testAskAi_MarkedText() {
    [[maybe_unused]] auto neverByItself = [](const std::string& text) {
        ClipboardManager polled;
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == text);
        polled.noteSentByHand(text);   // by hand it may go, and still is not kept
        TEST_ASSERT(polled.history().count() == 0);
    };
#if defined(_WIN32)
    ClipboardManager clip;
    int n = 0;
    for (const wchar_t* format : { L"ExcludeClipboardContentFromMonitorProcessing", L"CanIncludeInClipboardHistory",
                                   L"CanUploadToCloudClipboard" }) {
        const std::string password = "correct horse " + std::to_string(++n);
        TEST_ASSERT(askAiCopyMarked(password, format, 0));
        TEST_ASSERT(askAiPolled(clip).empty());
        TEST_ASSERT(clip.history().count() == 0);
        neverByItself(password);
    }
    TEST_ASSERT(askAiCopyMarked("may be kept", L"CanIncludeInClipboardHistory", 1));
    TEST_ASSERT(askAiPolled(clip) == "may be kept" && askAiKept(clip, "may be kept"));
#elif defined(__APPLE__)
    ClipboardManager clip;
    macCopyConcealed("correct horse");
    TEST_ASSERT(askAiPolled(clip).empty() && clip.history().count() == 0);
    neverByItself("correct horse");
    TEST_ASSERT(fixICopyText("not a password"));
    TEST_ASSERT(askAiPolled(clip) == "not a password");
#endif
}

void testAskAi_ClipboardManager() {
    // Only what is copied after the start of a session is new
    {
        ClipboardManager clip;
        TEST_ASSERT(fixICopyText("copied before"));
        clip.startOfSession();
        TEST_ASSERT(askAiPolled(clip).empty() && clip.history().count() == 0);
        TEST_ASSERT(fixICopyText("copied after"));
        TEST_ASSERT(askAiPolled(clip) == "copied after" && askAiKept(clip, "copied after"));
#if defined(_WIN32)   // elsewhere a second copy of the same text cannot be told from the first
        clip.startOfSession();
        TEST_ASSERT(fixICopyText("copied after"));
        TEST_ASSERT(askAiPolled(clip) == "copied after");
#endif
    }
    // A key is not sent and not kept, whichever side it comes from
    {
        ClipboardManager clip;
        const std::string inText = "OPENAI_API_KEY=" + kAskAiFakeKey + "\n";
        TEST_ASSERT(fixICopyText(inText));
        TEST_ASSERT(askAiPolled(clip).empty());
        TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::Key);
        TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::No);   // said once
        clip.applyRemoteClipboard(kAskAiFakeKey);
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == kAskAiFakeKey);
        TEST_ASSERT(askAiPolled(clip).empty());
        TEST_ASSERT(clip.history().count() == 0);
        clip.history().addItem(kAskAiFakeKey, false);
        TEST_ASSERT(clip.history().count() == 0);
    }
    // One exact text, whatever its shape, in every engine
    {
        ClipboardManager clip, other;
        const std::string odd = "an odd key 4711";
        TEST_ASSERT(fixICopyText(odd));
        TEST_ASSERT(askAiPolled(clip) == odd && askAiKept(clip, odd));
        const uint32_t before = clip.copies();
        clip.blockText(CryptoUtils::sha256Hex(odd));
        TEST_ASSERT(clip.copies() != before);   // a session that still has it to send drops it
        TEST_ASSERT(clip.history().count() == 0);
        TEST_ASSERT(fixICopyText(odd + "."));
        TEST_ASSERT(askAiPolled(other) == odd + ".");
        TEST_ASSERT(fixICopyText(odd));
        TEST_ASSERT(askAiPolled(clip).empty() && askAiPolled(other).empty());
        TEST_ASSERT(!askAiKept(clip, odd) && !askAiKept(other, odd));
        TEST_ASSERT(ClipboardManager::isKey(odd) && !ClipboardManager::isKey(odd + "."));
    }
    // A pause holds for every engine until the last one ends, and what was copied meanwhile stays here
    {
        ClipboardManager clip, other;
        ClipboardManager::pauseSync(true);
        clip.pauseSync(true);
        TEST_ASSERT(fixICopyText("copied in the pause"));
        TEST_ASSERT(askAiPolled(clip).empty() && askAiPolled(other).empty());
        clip.applyRemoteClipboard("from the other desk");
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "copied in the pause");
        clip.pauseSync(false);
        TEST_ASSERT(ClipboardManager::syncPaused() && askAiPolled(clip).empty());
        clip.pauseSync(false);
        TEST_ASSERT(!ClipboardManager::syncPaused());
        TEST_ASSERT(askAiPolled(clip).empty() && askAiPolled(other).empty());
        TEST_ASSERT(clip.history().count() == 0 && other.history().count() == 0);
        TEST_ASSERT(fixICopyText("copied after the pause"));
        TEST_ASSERT(askAiPolled(clip) == "copied after the pause" && askAiPolled(other) == "copied after the pause");
    }
}

// The same rules in a running session. wire is the other side, played by hand.
void askAiSessionRules(NetworkEngine& net, FixHWire& wire, const std::string& before) {
    auto arrives = [&wire](const std::string& text) {
        return wire.waitFor(PacketType::CLIPBOARD_TEXT, 4000, [&](const std::vector<uint8_t>& p) { return ByteReader(p).readString() == text; });
    };
    auto quiet = [&wire] { return !wire.waitFor(PacketType::CLIPBOARD_TEXT, 1800); };   // the loops look every 400 and 1000 ms
    ClipboardManager& clip = net.clipboardManager();

    TEST_ASSERT(quiet());
    TEST_ASSERT(net.pushLocalClipboardNow());   // by hand it goes
    TEST_ASSERT(arrives(before));
    TEST_ASSERT(fixICopyText(before + ", then in the session"));
    TEST_ASSERT(arrives(before + ", then in the session"));

    net.setClipboardSyncEnabled(false);
    TEST_ASSERT(fixICopyText("while sharing was off"));
    net.setClipboardSyncEnabled(true);
    TEST_ASSERT(quiet());
    TEST_ASSERT(fixICopyText("after sharing went on"));
    TEST_ASSERT(arrives("after sharing went on"));

    clip.takeTextNotSent();
    TEST_ASSERT(fixICopyText(kAskAiFakeKey));
    TEST_ASSERT(!net.pushLocalClipboardNow());
    TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::Key);
    TEST_ASSERT(quiet());
#if defined(_WIN32)
    TEST_ASSERT(askAiCopyMarked("correct horse", L"ExcludeClipboardContentFromMonitorProcessing", 0));
    TEST_ASSERT(quiet());
    TEST_ASSERT(net.pushLocalClipboardNow());
    TEST_ASSERT(arrives("correct horse"));
    TEST_ASSERT(!askAiKept(clip, "correct horse"));
#endif
    ByteWriter theirs;
    theirs.writeString(kAskAiFakeKey + "-theirs");
    TEST_ASSERT(wire.send(PacketType::CLIPBOARD_TEXT, theirs.buffer()));
    TEST_ASSERT(fixIWait([] { return ClipboardManager::getClipboardUtf8() == kAskAiFakeKey + "-theirs"; }, 4000));
    for (const auto& item : clip.history().items()) TEST_ASSERT(!looksLikeApiKey(item.text));
    TEST_ASSERT(clip.history().count() > 0);
}

void testAskAi_Sessions() {
    FixHHost me(4981);
    NetworkEngine& net = *me.net;
    net.setHostIdleTimeoutForTest(120000);
    net.setClipboardSyncEnabled(true);
    TEST_ASSERT(net.start());
    auto history = [&net] { return net.clipboardHistory().count(); };

    FixHWire viewer;
    TEST_ASSERT(fixICopyText("before being viewed"));
    TEST_ASSERT(viewer.loginAsViewer(net.hostListenPort()));
    askAiSessionRules(net, viewer, "before being viewed");
    net.updateHostSessionPermissions(PERM_ALL & ~PERM_CLIPBOARD);
    TEST_ASSERT(fixICopyText("while it was not allowed"));
    net.updateHostSessionPermissions(PERM_ALL);
    TEST_ASSERT(!viewer.waitFor(PacketType::CLIPBOARD_TEXT, 1800));
    viewer.close();
    TEST_ASSERT(fixIWait([&] { return net.hostSessionSlotFreeForTest() && history() == 0; }, 5000));

    FixHListener listener;
    FixHWire host;
    uint8_t mode = 0;
    std::string digest;
    TEST_ASSERT(fixICopyText("before viewing"));
    TEST_ASSERT(net.connectToRemote("127.0.0.1:" + std::to_string(listener.port), "pw"));
    const uintptr_t s = listener.accept(8000);
    TEST_ASSERT(s != ~uintptr_t(0) && host.loginAsHost(s, 500000026ULL, AuthResultCode::Accepted, mode, digest));
    TEST_ASSERT(fixIWait([&] { return net.viewerStats().state == ViewerConnectionState::Connected; }, 8000));
    askAiSessionRules(net, host, "before viewing");

    // The history goes with the last session, not with the first one to end
    FixHWire second;
    TEST_ASSERT(second.loginAsViewer(net.hostListenPort()));
    TEST_ASSERT(fixIWait([&] { return net.hostSessionStatus().active; }, 4000));
    net.disconnectViewer();
    TEST_ASSERT(history() > 0);
    second.close();
    TEST_ASSERT(fixIWait([&] { return history() == 0; }, 5000));
}

void testAskAi_KeyToast() {
    UiSession s(4982);
    TEST_ASSERT(!s.b.net->pushLocalClipboardNow(kAskAiFakeKey));
    TEST_ASSERT(s.shows("Looks like a key, so CppDesk did not send it"));
}

} // namespace

void testAskAi() {
    std::cout << "[TEST ASK AI] Keys and the clipboard..." << std::endl;
    testAskAi_KeyShapes();
    const PrivateClipboard clipboard;
    testAskAi_MarkedText();
    testAskAi_ClipboardManager();
    testAskAi_Sessions();
    testAskAi_KeyToast();
    ClipboardManager::setClipboardUtf8("");
}
