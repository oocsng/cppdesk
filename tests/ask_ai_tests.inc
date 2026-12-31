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
                                             { "caf\xC3\xA9", "\xE2\x80\xA6" }, { "?key=", "&x=1" },
                                             { "{\\\"env\\\":\\n", "\\n}" }, { "a\\r", "\\r" }, { "a\\t", "\\t" } }) {   // written-out line ends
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
                                      std::string("https://example.com/sk-news/2026"),
                                      std::string("sk-Meeting-Notes-From-December-2026"),
                                      std::string("https://example.com/sk-Nase-Nove-Produkty-Pre-Domacnost-2026"),
                                      std::string("sk-proj-Budget-2026-Final"), "sk-" + a40 + ".sqlite",
                                      std::string("C:\\notes\\new\\todo") }) {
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

// Runs body while another window has the clipboard open. Opened for a window: with none, Windows lets other threads
// of this process open it too.
void askAiWhileHeld(const std::function<void()>& body) {
    std::promise<bool> held;
    std::promise<void> release;
    std::thread holder([&] {
        HWND owner = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        const bool open = fixIWait([&] { return OpenClipboard(owner) != 0; }, 2000);
        held.set_value(open);
        release.get_future().wait();
        if (open) CloseClipboard();
        DestroyWindow(owner);
    });
    TEST_ASSERT(held.get_future().get());
    body();
    release.set_value();
    holder.join();
}

// An app that puts its text on the clipboard only when it is asked for, or when it closes, as Office does
class AskAiLateOwner {
public:
    // For CF_HDROP the content is the path of a file
    explicit AskAiLateOwner(std::wstring content, UINT format = CF_UNICODETEXT, const wchar_t* second = L"CppDesk test late format")
        : content_(std::move(content)), format_(format), second_(RegisterClipboardFormatW(second)) {
        std::promise<bool> copied;
        thread_ = std::thread([this, &copied] {
            HWND w = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
            SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            SetWindowLongPtrW(w, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&AskAiLateOwner::proc));
            const bool ok = fixIWait([w] { return OpenClipboard(w) != 0; }, 2000);
            if (ok) {
                EmptyClipboard();
                SetClipboardData(format_, nullptr);
                SetClipboardData(second_, nullptr);
                CloseClipboard();
            }
            id_ = GetCurrentThreadId();
            copied.set_value(ok);
            MSG m;
            while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
            DestroyWindow(w);
        });
        TEST_ASSERT(copied.get_future().get());
    }
    ~AskAiLateOwner() { close(); }
    void close() {
        if (!thread_.joinable()) return;
        PostThreadMessageW(id_, WM_QUIT, 0, 0);
        thread_.join();
    }
    std::atomic<UINT> refuses{0};   // the format it does not hand over when asked
    std::atomic<int> refused{0};    // how often it was asked for that one

private:
    static AskAiLateOwner& of(HWND w) { return *reinterpret_cast<AskAiLateOwner*>(GetWindowLongPtrW(w, GWLP_USERDATA)); }
    static void hand(HWND w, UINT format) {
        const std::wstring& content = of(w).content_;
        const size_t head = format == CF_HDROP ? sizeof(DROPFILES) : 0;
        HGLOBAL mem = GlobalAlloc(GHND, head + (content.size() + 2) * sizeof(wchar_t));
        auto* to = static_cast<char*>(GlobalLock(mem));
        if (head) {
            reinterpret_cast<DROPFILES*>(to)->pFiles = sizeof(DROPFILES);
            reinterpret_cast<DROPFILES*>(to)->fWide = TRUE;
        }
        std::memcpy(to + head, content.data(), content.size() * sizeof(wchar_t));
        GlobalUnlock(mem);
        SetClipboardData(format, mem);
    }
    static LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_RENDERFORMAT && wp == of(w).refuses) {
            ++of(w).refused;
            return 0;
        }
        if (msg == WM_RENDERFORMAT) {
            hand(w, static_cast<UINT>(wp));
            return 0;
        }
        if (msg == WM_RENDERALLFORMATS) {
            if (OpenClipboard(w)) {
                if (GetClipboardOwner() == w) {
                    hand(w, of(w).format_);
                    hand(w, of(w).second_);
                }
                CloseClipboard();
            }
            return 0;
        }
        return DefWindowProcW(w, msg, wp, lp);
    }
    const std::wstring content_;
    const UINT format_, second_;
    std::thread thread_;
    DWORD id_ = 0;
};
#endif

// Text a password manager has marked. X11's mark is in testX11Clipboard, where another app owns the clipboard.
void testAskAi_MarkedText() {
    [[maybe_unused]] auto neverByItself = [](const std::string& text) {
        ClipboardManager polled;
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == text);
        polled.noteSentByHand(text, ClipboardManager::holdsPassword());   // by hand it may go, and still is not kept
        TEST_ASSERT(polled.history().count() == 0 && polled.takeTextNotSent() == TextNotSent::No);
    };
#if defined(_WIN32)
    ClipboardManager clip;
    int n = 0;
    for (const wchar_t* format : { L"ExcludeClipboardContentFromMonitorProcessing", L"CanIncludeInClipboardHistory",
                                   L"CanUploadToCloudClipboard" }) {
        const std::string password = "correct horse " + std::to_string(++n);
        TEST_ASSERT(askAiCopyMarked(password, format, 0));
        TEST_ASSERT(askAiPolled(clip).empty());
        TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::Private);
        TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::No);   // said once
        TEST_ASSERT(clip.history().count() == 0);
        neverByItself(password);
    }
    TEST_ASSERT(askAiCopyMarked("may be kept", L"CanIncludeInClipboardHistory", 1));
    TEST_ASSERT(askAiPolled(clip) == "may be kept" && askAiKept(clip, "may be kept"));
#elif defined(__APPLE__)
    ClipboardManager clip;
    macCopyConcealed("correct horse");
    TEST_ASSERT(askAiPolled(clip).empty() && clip.history().count() == 0);
    TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::Private);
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
    }
#if defined(_WIN32)
    // The same text again: Windows does not say whether that is a new copy, so it stays here and that is said once
    {
        ClipboardManager clip;
        TEST_ASSERT(fixICopyText("copied before"));
        for (int session = 0; session < 2; ++session) {
            clip.startOfSession();
            TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::No);
            TEST_ASSERT(fixICopyText("copied before"));
            TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::CopiedBefore);
            TEST_ASSERT(fixICopyText("copied before"));
            TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::No);
        }
        TEST_ASSERT(fixICopyText("something else"));
        TEST_ASSERT(askAiPolled(clip) == "something else");
        TEST_ASSERT(fixICopyText("copied before"));   // now it is a new copy
        TEST_ASSERT(askAiPolled(clip) == "copied before");
    }
    // The app that copied hands the text over later: the clipboard's number rises without a copy
    {
        ClipboardManager clip;
        AskAiLateOwner word(L"a late paragraph");
        clip.startOfSession();
        TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::No);
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "a late paragraph");   // a paste on this PC
        TEST_ASSERT(askAiPolled(clip).empty());
        const DWORD number = GetClipboardSequenceNumber();
        word.close();   // hands over every other format too
        TEST_ASSERT(GetClipboardSequenceNumber() != number);
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "a late paragraph");
        TEST_ASSERT(askAiPolled(clip).empty() && clip.history().count() == 0);
    }
    // Another program has the clipboard open at the start: what is read once it lets go was there before
    {
        ClipboardManager clip;
        TEST_ASSERT(fixICopyText("behind a closed door"));
        askAiWhileHeld([&] { clip.startOfSession(); });
        TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::No);
        TEST_ASSERT(fixICopyText("behind a closed door"));
        TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::CopiedBefore);
        TEST_ASSERT(fixICopyText("a new one"));
        TEST_ASSERT(askAiPolled(clip) == "a new one");
    }
    // Both at once: reading the late text does not raise the number, closing the app that copied it does
    for (const bool closes : { false, true }) {
        ClipboardManager clip;
        AskAiLateOwner word(L"late behind a closed door");
        askAiWhileHeld([&] { clip.startOfSession(); });
        const DWORD number = GetClipboardSequenceNumber();
        if (closes) word.close();
        TEST_ASSERT((GetClipboardSequenceNumber() != number) == closes);
        TEST_ASSERT(askAiPolled(clip).empty() && clip.history().count() == 0);
        TEST_ASSERT(clip.takeTextNotSent() == (closes ? TextNotSent::CopiedBefore : TextNotSent::No));   // it could be a copy: said
        TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::No);
        TEST_ASSERT(fixICopyText("a new one"));
        TEST_ASSERT(askAiPolled(clip) == "a new one");
    }
    // What another app copies before the first look after that is new
    {
        ClipboardManager clip;
        AskAiLateOwner word(L"behind a closed door");
        askAiWhileHeld([&] { clip.startOfSession(); });
        AskAiLateOwner editor(L"copied elsewhere");
        TEST_ASSERT(askAiPolled(clip) == "copied elsewhere" && clip.takeTextNotSent() == TextNotSent::No);
    }
    // Something else copied in between makes the same text a new copy
    {
        ClipboardManager clip;
        TEST_ASSERT(fixICopyText("copied before"));
        clip.startOfSession();
        TEST_ASSERT(fixICopyFile(L"C:\\no such file.txt"));
        TEST_ASSERT(askAiPolled(clip).empty());
        TEST_ASSERT(fixICopyText("copied before"));
        TEST_ASSERT(askAiPolled(clip) == "copied before" && clip.takeTextNotSent() == TextNotSent::No);
    }
    // Nothing of a text that could not be put on the clipboard counts: the old one still lies there
    {
        ClipboardManager clip;
        TEST_ASSERT(fixICopyText("still here"));
        clip.startOfSession();
        askAiWhileHeld([&] { clip.applyRemoteClipboard("from the other desk"); });
        TEST_ASSERT(fixICopyText("still here"));
        TEST_ASSERT(askAiPolled(clip).empty());
    }
#elif defined(__APPLE__)
    {   // the pasteboard counts its copies, so the same text copied again goes
        ClipboardManager clip;
        TEST_ASSERT(fixICopyText("copied before"));
        clip.startOfSession();
        TEST_ASSERT(askAiPolled(clip).empty());
        TEST_ASSERT(fixICopyText("copied before"));
        TEST_ASSERT(askAiPolled(clip) == "copied before");
        TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::No);
    }
#endif
#if defined(_WIN32)
    // Text that arrives while another program has the clipboard open is put there at a later look
    {
        ClipboardManager clip;
        const auto lies = [] { return ClipboardManager::getClipboardUtf8(); };
        const auto arrivesWhileHeld = [&clip](const std::string& text) {
            askAiWhileHeld([&] {
                clip.applyRemoteClipboard(text, SessionTarget::Viewer);
                TEST_ASSERT(askAiPolled(clip).empty());
            });
        };
        TEST_ASSERT(fixICopyText("mine"));
        TEST_ASSERT(askAiPolled(clip) == "mine");
        arrivesWhileHeld("theirs, first");
        arrivesWhileHeld("theirs, second");
        TEST_ASSERT(askAiPolled(clip).empty() && lies() == "theirs, second");
        TEST_ASSERT(askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::No);   // not sent back
        // unless something newer was copied here
        arrivesWhileHeld("overtaken");
        TEST_ASSERT(fixICopyText("mine, newer"));
        TEST_ASSERT(askAiPolled(clip) == "mine, newer");
        TEST_ASSERT(askAiPolled(clip).empty() && lies() == "mine, newer");
        // or arrived
        arrivesWhileHeld("overtaken");
        clip.applyRemoteClipboard("theirs, newer", SessionTarget::Viewer);
        TEST_ASSERT(askAiPolled(clip).empty() && lies() == "theirs, newer");
        // not in a pause, but after it
        arrivesWhileHeld("around a pause");
        {
            const ClipboardManager::Pause pause;
            TEST_ASSERT(askAiPolled(clip).empty() && lies() == "theirs, newer");
        }
        TEST_ASSERT(askAiPolled(clip).empty() && askAiPolled(clip).empty() && lies() == "around a pause");
        // and not once its session has ended or another one has started
        arrivesWhileHeld("other session");
        clip.endOfSession(SessionTarget::Host);
        TEST_ASSERT(askAiPolled(clip).empty() && lies() == "other session");
        arrivesWhileHeld("of an ended session");
        clip.endOfSession(SessionTarget::Viewer);
        TEST_ASSERT(askAiPolled(clip).empty() && lies() == "other session");
        arrivesWhileHeld("before a new session");
        clip.startOfSession();
        TEST_ASSERT(askAiPolled(clip).empty() && lies() == "other session");
    }
#endif
    // "Copy" in the history is a copy, also of the text that was there before
    {
        ClipboardManager clip;
        TEST_ASSERT(fixICopyText("from the history"));
        TEST_ASSERT(askAiPolled(clip) == "from the history" && clip.history().count() == 1);
        clip.startOfSession();
        TEST_ASSERT(askAiPolled(clip).empty());
        TEST_ASSERT(clip.copyFromHistory(clip.history().items().at(0).id));
        TEST_ASSERT(askAiPolled(clip) == "from the history" && clip.takeTextNotSent() == TextNotSent::No);
    }
    // A pause that ended while there was no session does not swallow the first copy of the next one
    {
        ClipboardManager clip;
        { const ClipboardManager::Pause pause; }
        TEST_ASSERT(fixICopyText("before the session"));
        clip.startOfSession();
        TEST_ASSERT(fixICopyText("the first copy"));
        TEST_ASSERT(askAiPolled(clip) == "the first copy");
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
        std::optional<ClipboardManager::Pause> first, second;
        first.emplace();
        second.emplace();
        TEST_ASSERT(fixICopyText("copied in the pause"));
        TEST_ASSERT(askAiPolled(clip).empty() && askAiPolled(other).empty());
        clip.applyRemoteClipboard("from the other desk");
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "copied in the pause");
        first.reset();
        TEST_ASSERT(ClipboardManager::syncPaused() && askAiPolled(clip).empty());
        second.reset();
        TEST_ASSERT(!ClipboardManager::syncPaused());
        TEST_ASSERT(askAiPolled(clip).empty() && askAiPolled(other).empty());
        TEST_ASSERT(clip.history().count() == 0 && other.history().count() == 0);
        TEST_ASSERT(fixICopyText("copied after the pause"));
        TEST_ASSERT(askAiPolled(clip) == "copied after the pause" && askAiPolled(other) == "copied after the pause");
    }
}

#if defined(_WIN32)
// The rule for text holds for copied files
void testAskAi_Files() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "cppdesk_ask_ai_files";
    fs::create_directories(dir);
    fixIMakeFile(dir / "old.txt", 5);
    fixIMakeFile(dir / "new.txt", 5);
    auto copy = [&dir](const char* name) { return fixICopyFile((dir / name).wstring()); };

    ClipboardFileTransferManager mgr;
    FixIWire wire;
    // The name in the offer a session loop would send now; empty for none
    auto offered = [&](bool byHand = false) {
        wire.packets.clear();
        const bool said = mgr.pollLocalClipboardFiles(wire.sender(), SessionTarget::Viewer, byHand);
        uint32_t tid = 0;
        std::vector<VirtualFileEntry> files;
        if (wire.packets.size() != 1 || !deserializeClipboardFileList(wire.packets[0].second.data(), wire.packets[0].second.size(), tid, files) ||
            files.size() != 1) {
            TEST_ASSERT(wire.packets.empty() && !said);
            return std::string();
        }
        TEST_ASSERT(said);
        return fs::path(files[0].fileName).string();
    };

    TEST_ASSERT(copy("old.txt"));
    mgr.startOfSession();
    TEST_ASSERT(offered().empty() && !mgr.takeCopiedBefore());
    mgr.reset(SessionTarget::Viewer);
    TEST_ASSERT(offered().empty());
    fixIMakeFile(dir / "old.txt", 50);   // it has grown since, and the clipboard's number rises
    TEST_ASSERT(copy("old.txt"));
    TEST_ASSERT(offered().empty() && mgr.takeCopiedBefore());
    TEST_ASSERT(copy("old.txt"));
    TEST_ASSERT(offered().empty() && !mgr.takeCopiedBefore());   // said once
    TEST_ASSERT(copy("new.txt"));
    TEST_ASSERT(offered() == "new.txt");
    TEST_ASSERT(copy("old.txt"));   // now it is a new copy
    TEST_ASSERT(offered() == "old.txt");

    // Another session starts: what this one has offered can still be pasted
    uint32_t tid = 0;
    std::vector<VirtualFileEntry> files;
    TEST_ASSERT(!wire.packets.empty() && deserializeClipboardFileList(wire.packets[0].second.data(), wire.packets[0].second.size(), tid, files));
    mgr.startOfSession();
    wire.packets.clear();
    mgr.handleFileRequest(tid, 0, 0, 5, wire.sender(), SessionTarget::Viewer);
    TEST_ASSERT(wire.packets.size() == 1 && wire.packets[0].first == PacketType::CLIPBOARD_FILE_CHUNK);

    // By hand the old ones go, once
    mgr.reset(SessionTarget::Viewer);
    mgr.startOfSession();
    TEST_ASSERT(offered().empty());
    TEST_ASSERT(offered(true) == "old.txt");
    TEST_ASSERT(offered().empty());

    // Text in between makes the same files a new copy
    mgr.startOfSession();
    TEST_ASSERT(fixICopyText("in between"));
    TEST_ASSERT(offered().empty());
    TEST_ASSERT(copy("old.txt"));
    TEST_ASSERT(offered() == "old.txt");

    // What is copied in a pause stays here
    {
        const ClipboardManager::Pause pause;
        TEST_ASSERT(copy("new.txt"));
        TEST_ASSERT(offered().empty());
    }
    TEST_ASSERT(offered().empty() && offered().empty());
    TEST_ASSERT(copy("old.txt"));
    TEST_ASSERT(offered() == "old.txt");

    { const ClipboardManager::Pause pause; }
    TEST_ASSERT(offered().empty());
    TEST_ASSERT(copy("old.txt"));
    TEST_ASSERT(offered().empty() && !mgr.takeCopiedBefore());   // the other side has them already

    // Another program has the clipboard open at the start
    TEST_ASSERT(copy("new.txt"));
    askAiWhileHeld([&] { mgr.startOfSession(); });
    TEST_ASSERT(offered().empty() && offered().empty());
    TEST_ASSERT(copy("old.txt"));
    askAiWhileHeld([&] { TEST_ASSERT(offered().empty()); });
    TEST_ASSERT(offered() == "old.txt");
    for (const bool closes : { false, true }) {   // and the app that copied hands the list over late
        AskAiLateOwner explorer((dir / "new.txt").wstring(), CF_HDROP);
        askAiWhileHeld([&] { mgr.startOfSession(); });
        if (closes) explorer.close();
        TEST_ASSERT(offered().empty() && mgr.takeCopiedBefore() == closes);
        TEST_ASSERT(offered().empty() && !mgr.takeCopiedBefore());
    }

    {   // An app that does not hand the list over when it is asked at the start, only when it closes
        AskAiLateOwner explorer((dir / "new.txt").wstring(), CF_HDROP);
        explorer.refuses = CF_HDROP;
        mgr.startOfSession();
        TEST_ASSERT(explorer.refused > 0);
        TEST_ASSERT(offered().empty());
        explorer.close();
        TEST_ASSERT(offered().empty() && mgr.takeCopiedBefore());
        TEST_ASSERT(copy("old.txt"));
        TEST_ASSERT(offered() == "old.txt");
    }

    // Some of the files that were there before are another selection, so a new copy
    const auto path = [&dir](const char* name) { return (dir / name).wstring(); };
    const std::wstring two = path("old.txt") + L'\0' + path("new.txt"), three = two + L'\0' + path("third.txt");
    fixIMakeFile(dir / "third.txt", 5);
    TEST_ASSERT(fixICopyFile(three));
    mgr.startOfSession();
    TEST_ASSERT(offered().empty());
    TEST_ASSERT(copy("new.txt"));
    TEST_ASSERT(offered() == "new.txt" && !mgr.takeCopiedBefore());
    // but not when the others are gone from the disk: that is what is left of the old copy. Each list is said once.
    TEST_ASSERT(fixICopyFile(three));
    mgr.startOfSession();
    TEST_ASSERT(fixICopyFile(three));
    TEST_ASSERT(offered().empty() && mgr.takeCopiedBefore());
    fs::remove(dir / "third.txt");
    TEST_ASSERT(fixICopyFile(three));
    TEST_ASSERT(offered().empty() && mgr.takeCopiedBefore());
    TEST_ASSERT(fixICopyFile(two));
    TEST_ASSERT(offered().empty() && !mgr.takeCopiedBefore());
    TEST_ASSERT(copy("old.txt"));
    TEST_ASSERT(offered() == "old.txt");
    fs::remove_all(dir);
}
#elif defined(__APPLE__)
// The pasteboard counts its copies, so the same file copied again is offered
void testAskAi_Files() {
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "cppdesk_ask_ai_file.txt";
    fixIMakeFile(file, 5);
    ClipboardFileTransferManager mgr;
    FixIWire wire;
    macCopyFile(file.c_str());
    mgr.startOfSession();
    TEST_ASSERT(!mgr.pollLocalClipboardFiles(wire.sender()));
    macCopyFile(file.c_str());
    TEST_ASSERT(mgr.pollLocalClipboardFiles(wire.sender()) && wire.packets.size() == 1);
    TEST_ASSERT(!mgr.pollLocalClipboardFiles(wire.sender()) && !mgr.takeCopiedBefore());
    std::filesystem::remove(file);
}
#endif

// Copy here and paste there, copy there and paste here, ten times, with the same things each time
void askAiBackAndForth(NetworkEngine& net, FixHWire& wire) {
#if defined(_WIN32)
    const std::filesystem::path mine = std::filesystem::temp_directory_path() / "cppdesk_ask_ai_mine.txt";
    std::ofstream(mine, std::ios::binary) << "mine!";
#endif
    for (uint32_t i = 0; i < 10; ++i) {
        TEST_ASSERT(fixICopyText("ping"));
        TEST_ASSERT(wire.waitFor(PacketType::CLIPBOARD_TEXT, 4000, [](const std::vector<uint8_t>& p) { return ByteReader(p).readString() == "ping"; }));
        ByteWriter pong;
        pong.writeString("pong");
        TEST_ASSERT(wire.send(PacketType::CLIPBOARD_TEXT, pong.buffer()));
        TEST_ASSERT(fixIWait([] { return ClipboardManager::getClipboardUtf8() == "pong"; }, 4000));
#if defined(_WIN32)
        TEST_ASSERT(fixICopyFile(mine.wstring()));
        ClipboardFileRequestHeader ask{ 0, 0, 0, 5 };
        TEST_ASSERT(wire.waitFor(PacketType::CLIPBOARD_FILE_LIST, 4000, [&](const std::vector<uint8_t>& p) {
            std::vector<VirtualFileEntry> files;
            return deserializeClipboardFileList(p.data(), p.size(), ask.transferId, files) && files.size() == 1 && files[0].fileSize == 5;
        }));
        TEST_ASSERT(wire.send(PacketType::CLIPBOARD_FILE_REQUEST, &ask, sizeof(ask)));
        TEST_ASSERT(wire.waitFor(PacketType::CLIPBOARD_FILE_CHUNK, 4000, [](const std::vector<uint8_t>& p) {
            return p.size() == sizeof(ClipboardFileChunkHeader) + 5 && std::memcmp(p.data() + sizeof(ClipboardFileChunkHeader), "mine!", 5) == 0;
        }));
        const uint32_t tid = 700 + i;
        std::vector<uint8_t> list;
        serializeClipboardFileList(tid, { { 0, L"theirs.txt", 7, 0x80 } }, list);
        TEST_ASSERT(wire.send(PacketType::CLIPBOARD_FILE_LIST, list));
        auto& files = net.clipboardFileTransferManager();
        TEST_ASSERT(fixIWait([&] { return files.activeTransferId() == tid && !IsClipboardFormatAvailable(CF_HDROP); }, 4000));
        std::vector<uint8_t> got;
        auto paste = std::async(std::launch::async, [&] { return files.fetchChunk(0, 0, 7, got); });
        TEST_ASSERT(wire.waitFor(PacketType::CLIPBOARD_FILE_REQUEST, 4000));
        std::vector<uint8_t> chunk(sizeof(ClipboardFileChunkHeader) + 7);
        ClipboardFileChunkHeader head{ tid, 0, 0, 7, {} };
        const auto sha = CryptoUtils::sha256("theirs!", 7);
        std::memcpy(head.sha256, sha.data(), sizeof(head.sha256));
        std::memcpy(chunk.data(), &head, sizeof(head));
        std::memcpy(chunk.data() + sizeof(head), "theirs!", 7);
        TEST_ASSERT(wire.send(PacketType::CLIPBOARD_FILE_CHUNK, chunk));
        TEST_ASSERT(paste.get() && std::string(got.begin(), got.end()) == "theirs!");
#else
        (void)net;
#endif
    }
#if defined(_WIN32)
    std::error_code ec;
    std::filesystem::remove(mine, ec);
#endif
}

// Text from the other side, until clip has it and has tried to put it on the clipboard
void askAiSend(ClipboardManager& clip, FixHWire& wire, const std::string& text) {
    ByteWriter w;
    w.writeString(text);
    const uint32_t had = clip.copies();
    TEST_ASSERT(wire.send(PacketType::CLIPBOARD_TEXT, w.buffer()));
    TEST_ASSERT(fixIWait([&] { return clip.copies() != had; }, 4000));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
}

// The same rules in a running session. wire is the other side, played by hand.
void askAiSessionRules(NetworkEngine& net, FixHWire& wire, const std::string& before) {
    auto arrives = [&wire](const std::string& text) {
        return wire.waitFor(PacketType::CLIPBOARD_TEXT, 4000, [&](const std::vector<uint8_t>& p) { return ByteReader(p).readString() == text; });
    };
    auto quiet = [&wire] { return !wire.waitFor(PacketType::CLIPBOARD_TEXT, 500); };   // the loops look every 100 ms here
    ClipboardManager& clip = net.clipboardManager();

    TEST_ASSERT(quiet());
    TEST_ASSERT(net.pushLocalClipboardNow());   // by hand it goes
    TEST_ASSERT(arrives(before));
    TEST_ASSERT(fixICopyText(before + ", then in the session"));
    TEST_ASSERT(arrives(before + ", then in the session"));
    TEST_ASSERT(net.pushLocalClipboardNow("marked when the group read it", true));   // the mark goes with the text, whatever is copied since
    TEST_ASSERT(arrives("marked when the group read it") && !askAiKept(clip, "marked when the group read it"));

    net.setClipboardSyncEnabled(false);
    TEST_ASSERT(fixICopyText("while sharing was off"));
    net.setClipboardSyncEnabled(true);
    TEST_ASSERT(quiet());
    TEST_ASSERT(fixICopyText("after sharing went on"));
    TEST_ASSERT(arrives("after sharing went on"));

    ByteWriter inThePause;
    inThePause.writeString("from there in the pause");
    std::vector<uint8_t> theirFiles;
    serializeClipboardFileList(690, { { 0, L"theirs.txt", 7, 0x80 } }, theirFiles);
    {
        const ClipboardManager::Pause pause;
        TEST_ASSERT(fixICopyText("from here in the pause"));
        TEST_ASSERT(wire.send(PacketType::CLIPBOARD_TEXT, inThePause.buffer()) && wire.send(PacketType::CLIPBOARD_FILE_LIST, theirFiles));
        TEST_ASSERT(quiet());
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "from here in the pause");
        TEST_ASSERT(net.clipboardFileTransferManager().activeTransferId() == 0);
    }
    TEST_ASSERT(quiet());
    TEST_ASSERT(fixICopyText("after the pause"));
    TEST_ASSERT(arrives("after the pause"));

#if defined(_WIN32)
    askAiWhileHeld([&] { askAiSend(clip, wire, "arrived while the clipboard was busy"); });
    TEST_ASSERT(fixIWait([] { return ClipboardManager::getClipboardUtf8() == "arrived while the clipboard was busy"; }, 4000));
    TEST_ASSERT(quiet());
    askAiWhileHeld([&] {
        askAiSend(clip, wire, "arrived, then sharing went off");
        net.setClipboardSyncEnabled(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));   // a look that began before gives up
    });
    TEST_ASSERT(quiet() && ClipboardManager::getClipboardUtf8() == "arrived while the clipboard was busy");
    net.setClipboardSyncEnabled(true);
    TEST_ASSERT(quiet() && ClipboardManager::getClipboardUtf8() == "arrived while the clipboard was busy");

    const std::filesystem::path file = std::filesystem::temp_directory_path() / "cppdesk_ask_ai_session.txt";
    fixIMakeFile(file, 5);
    auto noFiles = [&wire] { return !wire.waitFor(PacketType::CLIPBOARD_FILE_LIST, 500); };
    net.setClipboardSyncEnabled(false);
    TEST_ASSERT(fixICopyFile(file.wstring()));
    TEST_ASSERT(!net.offerClipboardFilesNow());   // sharing is off: the other side could not fetch them
    net.setClipboardSyncEnabled(true);
    TEST_ASSERT(noFiles());
    TEST_ASSERT(net.offerClipboardFilesNow());
    TEST_ASSERT(wire.waitFor(PacketType::CLIPBOARD_FILE_LIST, 2000));
    TEST_ASSERT(noFiles());
    std::filesystem::remove(file);
    TEST_ASSERT(fixICopyText("no files now"));
    TEST_ASSERT(!net.offerClipboardFilesNow());
    TEST_ASSERT(arrives("no files now"));
#endif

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
    askAiBackAndForth(net, wire);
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
    net.setClipboardLookForTest(100);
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
    TEST_ASSERT(!viewer.waitFor(PacketType::CLIPBOARD_TEXT, 500));
    viewer.close();
    TEST_ASSERT(fixIWait([&] { return net.hostSessionSlotFreeForTest() && history() == 0; }, 5000));

#if defined(_WIN32)
    // Files copied before stay here, for a viewer that is let in and for one that gets the permission later
    const std::filesystem::path old = std::filesystem::temp_directory_path() / "cppdesk_ask_ai_old.txt";
    fixIMakeFile(old, 5);
    TEST_ASSERT(fixICopyFile(old.wstring()));
    FixHWire next;
    TEST_ASSERT(next.loginAsViewer(net.hostListenPort()));
    TEST_ASSERT(!next.waitFor(PacketType::CLIPBOARD_FILE_LIST, 500));
    net.updateHostSessionPermissions(PERM_ALL & ~PERM_CLIPBOARD);
    TEST_ASSERT(!net.offerClipboardFilesNow());
    net.updateHostSessionPermissions(PERM_ALL);
    TEST_ASSERT(!next.waitFor(PacketType::CLIPBOARD_FILE_LIST, 500));
    next.close();
    TEST_ASSERT(fixIWait([&] { return net.hostSessionSlotFreeForTest(); }, 5000));
    std::filesystem::remove(old);
#endif

    uint8_t mode = 0;
    std::string digest;
#if defined(_WIN32)
    {   // and for the start of viewing. Another file: the sessions before have seen that one
        const std::filesystem::path other = std::filesystem::temp_directory_path() / "cppdesk_ask_ai_other.txt";
        fixIMakeFile(other, 5);
        TEST_ASSERT(fixICopyFile(other.wstring()));
        FixHListener there;
        FixHWire viewed;
        TEST_ASSERT(net.connectToRemote("127.0.0.1:" + std::to_string(there.port), "pw"));
        const uintptr_t s = there.accept(8000);
        TEST_ASSERT(s != ~uintptr_t(0) && viewed.loginAsHost(s, 500000025ULL, AuthResultCode::Accepted, mode, digest));
        TEST_ASSERT(!viewed.waitFor(PacketType::CLIPBOARD_FILE_LIST, 500));
        TEST_ASSERT(net.viewerStats().state == ViewerConnectionState::Connected);
        net.disconnectViewer();
        std::filesystem::remove(other);
    }
#endif
    FixHListener listener;
    FixHWire host;
    TEST_ASSERT(fixICopyText("before viewing"));
    TEST_ASSERT(net.connectToRemote("127.0.0.1:" + std::to_string(listener.port), "pw"));
    const uintptr_t s = listener.accept(8000);
    TEST_ASSERT(s != ~uintptr_t(0) && host.loginAsHost(s, 500000026ULL, AuthResultCode::Accepted, mode, digest));
    TEST_ASSERT(fixIWait([&] { return net.viewerStats().state == ViewerConnectionState::Connected; }, 8000));

    // The link drops and comes back by itself: still the same session
    auto drop = [&](const std::string& copied) {
        host.close();
        TEST_ASSERT(fixIWait([&] { return net.viewerStats().state == ViewerConnectionState::Reconnecting; }, 8000));
        if (!copied.empty()) TEST_ASSERT(fixICopyText(copied));
        const uintptr_t again = listener.accept(15000);
        TEST_ASSERT(again != ~uintptr_t(0) && host.loginAsHost(again, 500000026ULL, AuthResultCode::Accepted, mode, digest));
        TEST_ASSERT(fixIWait([&] { return net.viewerStats().state == ViewerConnectionState::Connected; }, 8000));
    };
    drop("");
    TEST_ASSERT(!host.waitFor(PacketType::CLIPBOARD_TEXT, 500));   // what was old stays old
    drop("copied while the link was down");
    TEST_ASSERT(host.waitFor(PacketType::CLIPBOARD_TEXT, 4000, [](const std::vector<uint8_t>& p) {
        return ByteReader(p).readString() == "copied while the link was down";
    }));
    TEST_ASSERT(fixICopyText("before viewing"));
    TEST_ASSERT(host.waitFor(PacketType::CLIPBOARD_TEXT, 4000));
    askAiSessionRules(net, host, "before viewing");

    // The other side ending its session, or a change of tab, keeps the history; the end of being viewed does not
    FixHWire second;
    TEST_ASSERT(second.loginAsViewer(net.hostListenPort()));
    TEST_ASSERT(fixIWait([&] { return net.hostSessionStatus().active; }, 4000));
#if defined(_WIN32)
    // Text that could not be put on the clipboard goes with its session, also while the other one still looks
    ClipboardManager& clip = net.clipboardManager();
    TEST_ASSERT(fixICopyText("nothing arrived"));
    askAiWhileHeld([&] {
        askAiSend(clip, host, "from the desk just left");
        net.disconnectViewer();
    });
    TEST_ASSERT(net.hostSessionStatus().active);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "nothing arrived");
#endif
    net.disconnectViewer();
    TEST_ASSERT(history() > 0);
    second.close();
    TEST_ASSERT(fixIWait([&] { return history() == 0; }, 5000));
}

// A pause that begins while a long text is on its way stops the rest of it
void testAskAi_PauseStopsLongText() {
    FixHHost me(4983);
    NetworkEngine& net = *me.net;
    net.setClipboardSyncEnabled(true);
    std::optional<ClipboardManager::Pause> pause;
    const uint32_t before = net.clipboardManager().copies();
    net.setHostLoopHookForTest([&] {   // the round after the one that took the text and sent its first piece
        if (!pause && net.clipboardManager().copies() != before) pause.emplace();
    });
    TEST_ASSERT(net.start());
    FixHWire viewer;
    TEST_ASSERT(viewer.loginAsViewer(net.hostListenPort()));
    TEST_ASSERT(fixICopyText(std::string(MAX_CLIPBOARD_TEXT, 'x')));
    TEST_ASSERT(viewer.waitFor(PacketType::CLIPBOARD_TEXT, 4000));
    TEST_ASSERT(!viewer.waitFor(PacketType::CLIPBOARD_TEXT, 1500));
    viewer.close();
    net.stop();
}

void testAskAi_Toasts() {
    UiSession s(4982);
    TEST_ASSERT(!s.b.net->pushLocalClipboardNow(kAskAiFakeKey));
    TEST_ASSERT(s.shows("Looks like a key, so CppDesk did not send it"));
    s.b.net->clipboardManager().noteTextNotSent(TextNotSent::CopiedBefore);
    TEST_ASSERT(s.shows("Copied before the session. Use Send clipboard to send it."));
    s.b.net->clipboardManager().noteTextNotSent(TextNotSent::Private);
    TEST_ASSERT(s.shows("Marked as private, so CppDesk did not send it. Use Send clipboard to send it."));

    // "Send clipboard" says what it did
    s.b.settle();
    TEST_ASSERT(s.b.click("sess_sidebar"));
    s.b.settle();
    TEST_ASSERT(s.b.click("side_files"));
    s.b.settle();
    TEST_ASSERT(fixICopyText("by hand"));
    TEST_ASSERT(s.b.click("drawer_sync_clip"));
    TEST_ASSERT(s.shows("Clipboard sent"));
#if defined(_WIN32)
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "cppdesk_ask_ai_hand.txt";
    fixIMakeFile(file, 5);
    TEST_ASSERT(fixICopyFile(file.wstring()));
    TEST_ASSERT(s.b.click("drawer_sync_clip"));   // clipboard sharing is off in this session
    TEST_ASSERT(s.shows("Nothing was sent. Copied files need clipboard sharing on, and at most 2 GB."));
    s.b.net->setClipboardSyncEnabled(true);
    TEST_ASSERT(s.b.click("drawer_sync_clip"));
    TEST_ASSERT(s.shows("Files are ready to paste on the other desk"));
    TEST_ASSERT(s.host.waitFor(PacketType::CLIPBOARD_FILE_LIST, 2000));
    TEST_ASSERT(fixICopyText("something else"));
    TEST_ASSERT(s.host.waitFor(PacketType::CLIPBOARD_TEXT, 4000));
    s.b.net->clipboardFileTransferManager().startOfSession();
    TEST_ASSERT(fixICopyFile(file.wstring()));
    TEST_ASSERT(s.host.waitFor(PacketType::CLIPBOARD_FILE_LIST, 4000));
    s.b.net->clipboardFileTransferManager().reset();
    s.b.net->clipboardFileTransferManager().startOfSession();
    TEST_ASSERT(fixICopyFile(file.wstring()));
    TEST_ASSERT(s.shows("Copied before the session. Use Send clipboard to send it."));
    std::filesystem::remove(file);
#endif
}

// The history lives as long as a session tab does
void testAskAi_HistoryAndTabs() {
    UiBench b(4984);
    b.net->setClipboardSyncEnabled(false);
    TEST_ASSERT(b.net->startViewerOnly());
    FixHListener la, lb;
    FixHWire ha, hb;
    uint8_t mode = 0;
    std::string digest;
    auto serve = [&](const FixHListener& l, FixHWire& host, uint64_t id) {
        const uintptr_t s = l.accept(15000);
        const bool ok = s != ~uintptr_t(0) && host.loginAsHost(s, id, AuthResultCode::Accepted, mode, digest) &&
                        fixHWait([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected; }, 5000);
        b.app->onTick();
        b.settle();
        return ok;
    };
    auto kept = [&b] { return b.net->clipboardHistory().count(); };
    auto open = [&](const FixHListener& l) { b.app->connectTo("127.0.0.1:" + std::to_string(l.port)); };
    open(la);
    TEST_ASSERT(serve(la, ha, 500000031ULL));
    b.net->clipboardHistory().addItem("copied for both", false);
    open(lb);
    TEST_ASSERT(serve(lb, hb, 500000032ULL) && kept() == 1);
    TEST_ASSERT(b.click("tab_chip_1"));
    TEST_ASSERT(serve(la, ha, 500000031ULL) && kept() == 1);
    const auto chip = b.app->regionRect("tab_chip_1");
    TEST_ASSERT(chip.has_value());
    if (!chip) return;
    b.moveTo(chip->centerX(), chip->centerY());
    b.settle();
    TEST_ASSERT(b.click("tab_close_1"));   // one of two
    TEST_ASSERT(serve(lb, hb, 500000032ULL) && kept() == 1);
    const auto last = b.app->regionRect("tab_chip_2");
    TEST_ASSERT(last.has_value());
    if (!last) return;
    b.moveTo(last->centerX(), last->centerY());
    b.settle();
    TEST_ASSERT(b.click("tab_close_2"));   // the last one
    TEST_ASSERT(kept() == 0);

    open(la);
    TEST_ASSERT(serve(la, ha, 500000031ULL));
    open(lb);
    TEST_ASSERT(serve(lb, hb, 500000032ULL));
    b.net->clipboardHistory().addItem("until End", false);
    TEST_ASSERT(b.click("sess_disconnect"));   // ended by the person, with another tab open
    TEST_ASSERT(kept() == 0);
    b.net->disconnectViewer();
}

// Ctrl+V in the grid: no V when the text did not go, or every PC would paste what it copied last
void testAskAi_GridPaste() {
    struct CtrlShell : FakeShell {
        bool isKeyDown(uint16_t vk) const override { return vk == VK_CONTROL; }
    } shell;
    std::error_code ec;
    std::vector<std::string> cfgs;
    for (int inst : { 4985, 4986, 4987 }) {
        IdentityManager probe(inst);
        cfgs.push_back(probe.configFilePath());
        std::filesystem::remove(cfgs.back(), ec);
    }
    {
        IdentityManager hostId(4985), viewerId(4986), otherId(4987);
        TEST_ASSERT(hostId.loadOrCreate() && viewerId.loadOrCreate() && otherId.loadOrCreate());
        for (IdentityManager* h : { &hostId, &otherId }) {
            h->addPairedViewer({ viewerId.deskId(), "V", viewerId.pairingKey().publicKey(), 1 });
            viewerId.addPairedHost({ h->deskId(), "H", h->pairingKey().publicKey(), 1 });
        }
        std::mutex m;
        std::vector<uint16_t> down;
        auto count = [&](uint16_t vk) {
            std::lock_guard<std::mutex> lk(m);
            return std::count(down.begin(), down.end(), vk);
        };
        NetworkEngine host(hostId), own(viewerId), other(otherId);
        host.setClipboardSyncEnabled(false);
        other.setClipboardSyncEnabled(false);
        own.setClipboardSyncEnabled(false);
        host.setHostKeySinkForTest([&](uint16_t vk, bool isDown) {
            std::lock_guard<std::mutex> lk(m);
            if (isDown) down.push_back(vk);
        });
        TEST_ASSERT(host.start() && other.start());
        {
            AppUi app(viewerId, own, shell, "");
            ui::RecordingCanvas rc;
            auto frame = [&] { app.render(rc, 1280, 800, 1.0 / 60.0); return rc.serialize(); };
            app.openFleetGrid({ { hostId.deskId(), "H", "127.0.0.1:" + std::to_string(host.hostListenPort()) },
                                { otherId.deskId(), "O", "127.0.0.1:" + std::to_string(other.hostListenPort()) } });
            TEST_ASSERT(fixIWait([&] {
                const std::string shown = frame();
                const size_t first = shown.find("|Live");
                return first != std::string::npos && shown.find("|Live", first + 1) != std::string::npos;
            }, 8000));
            const auto all = app.regionRect("fleet_type_all");
            TEST_ASSERT(all.has_value());
            if (all) {
                app.onMouseMove(all->centerX(), all->centerY());
                app.onMouseButton(MouseButtonId::Left, true, all->centerX(), all->centerY());
                app.onMouseButton(MouseButtonId::Left, false, all->centerX(), all->centerY());
            }
            uint16_t after = 'B';
            auto ctrlV = [&] {
                app.onKey({ 'V', 0x2F, true, false });
                app.onKey({ 'V', 0x2F, false, false });
            };
            // Ctrl+V, then another key: once that one has arrived, so would the V have
            auto pressesV = [&](const std::function<void()>& press) {
                const auto had = count('V');
                press();
                app.onKey({ after, 0x30, true, false });
                app.onKey({ after, 0x30, false, false });
                TEST_ASSERT(fixIWait([&] { return count(after) > 0; }, 4000));
                ++after;
                return count('V') > had;
            };
            auto pastes = [&](const std::string& text) {
                TEST_ASSERT(fixICopyText(text));
                return pressesV(ctrlV);
            };
            TEST_ASSERT(pastes("plain text"));
            TEST_ASSERT(!pastes(kAskAiFakeKey));
            app.onTick();
            for (int i = 0; i < 30; ++i) frame();
            TEST_ASSERT(drawsText(frame(), "Looks like a key, so CppDesk did not send it"));
            TEST_ASSERT(!pastes(std::string(MAX_CLIPBOARD_TEXT + 1, 'x')));
#if defined(_WIN32)
            TEST_ASSERT(askAiCopyMarked("correct horse", L"ExcludeClipboardContentFromMonitorProcessing", 0));
            TEST_ASSERT(pressesV(ctrlV));   // private text may go by hand
            {   // the mark is read once for all of them: an app that never hands it over is asked each time
                AskAiLateOwner manager(L"asked once", CF_UNICODETEXT, L"CanIncludeInClipboardHistory");
                manager.refuses = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
                TEST_ASSERT(pressesV(ctrlV));
                TEST_ASSERT(manager.refused == 1);
            }
            TEST_ASSERT(fixICopyFile(L"C:\\no such file.txt"));
            TEST_ASSERT(pressesV(ctrlV));   // no text to send: each PC pastes what it has
            TEST_ASSERT(fixICopyText("behind a closed door"));
            app.onTick();   // shows what was said before
            TEST_ASSERT(!pressesV([&] { askAiWhileHeld(ctrlV); }));
            for (int i = 0; i < 30; ++i) frame();
            TEST_ASSERT(drawsText(frame(), "Couldn't paste. Another app is using the clipboard. Try again."));
#endif
        }
        host.setHostKeySinkForTest(nullptr);
    }
    for (const auto& c : cfgs) std::filesystem::remove(c, ec);
}

} // namespace

void testAskAi() {
    std::cout << "[TEST ASK AI] Keys and the clipboard..." << std::endl;
    testAskAi_KeyShapes();
    const PrivateClipboard clipboard;
    testAskAi_MarkedText();
    testAskAi_ClipboardManager();
#if defined(_WIN32) || defined(__APPLE__)
    testAskAi_Files();
#endif
    testAskAi_Sessions();
    testAskAi_PauseStopsLongText();
    testAskAi_Toasts();
    testAskAi_HistoryAndTabs();
    testAskAi_GridPaste();
    ClipboardManager::setClipboardUtf8("");
}
