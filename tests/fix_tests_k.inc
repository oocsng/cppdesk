// Regression tests for full-review fix worker K (recording, player, running-app links). Only worker K edits this file.

#if !defined(_WIN32)
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace {

std::vector<uint8_t> solidFrameK(int w, int h, uint8_t shade) {
    return std::vector<uint8_t>(static_cast<size_t>(w) * h * 4, shade);
}

uintmax_t fileSizeK(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::file_size(p, ec);   // the largest value when there is no file
}

// A detailed picture that differs for every number: text-like blocks on a gradient.
std::vector<uint8_t> busyFrameK(int w, int h, int number) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t* p = px.data() + (static_cast<size_t>(y) * w + x) * 4;
            const int sx = x + number * 7;
            const bool ink = ((sx / 3) * 2654435761u ^ (y / 3) * 40503u) >> 13 & 1u;
            p[0] = p[1] = p[2] = static_cast<uint8_t>(ink ? 30 : 160 + (sx + y) % 80);
            p[3] = 255;
        }
    }
    return px;
}

// Average difference per color byte, or 255 when the sizes differ.
double differenceK(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.empty() || a.size() != b.size()) return 255.0;
    uint64_t sum = 0;
    for (size_t i = 0; i < a.size(); ++i) sum += static_cast<uint64_t>(std::abs(int(a[i]) - int(b[i])));
    return static_cast<double>(sum) / static_cast<double>(a.size());
}

std::vector<uint8_t> pictureK(SessionRecordingPlayer& player, uint32_t frame) {
    std::vector<uint8_t> bgra;
    int w = 0, h = 0;
    if (player.seekToFrame(frame)) player.copyCurrentFrameBgra(bgra, w, h);
    return bgra;
}

std::string readFileK(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The shade (blue channel) of the picture shown at a time, or -1.
int shadeAtK(SessionRecordingPlayer& player, uint64_t timeUs) {
    std::vector<uint8_t> bgra;
    int w = 0, h = 0;
    if (!player.seekToTimestampUs(timeUs)) return -1;
    player.copyCurrentFrameBgra(bgra, w, h);
    return bgra.empty() ? -1 : bgra[0];
}

bool nearK(uint64_t valueUs, uint64_t wantUs, uint64_t slackUs) {
    return valueUs + slackUs >= wantUs && valueUs <= wantUs + slackUs;
}

// Makes every write past the first keepBytes of the file at path fail, like a disk that just filled up.
class FullDiskK {
public:
#if defined(_WIN32)
    FullDiskK(const std::filesystem::path& path, DWORD keepBytes) {
        h_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
        OVERLAPPED at{};
        at.Offset = keepBytes;
        ok = h_ != INVALID_HANDLE_VALUE &&
             LockFileEx(h_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 0x40000000, 0, &at);
    }
    ~FullDiskK() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }
private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    FullDiskK(const std::filesystem::path&, rlim_t keepBytes) {
        oldHandler_ = std::signal(SIGXFSZ, SIG_IGN);
        getrlimit(RLIMIT_FSIZE, &old_);
        rlimit small = old_;
        small.rlim_cur = keepBytes;
        ok = setrlimit(RLIMIT_FSIZE, &small) == 0;
    }
    ~FullDiskK() {
        setrlimit(RLIMIT_FSIZE, &old_);
        std::signal(SIGXFSZ, oldHandler_);
    }
private:
    rlimit old_{};
    void (*oldHandler_)(int) = SIG_DFL;
#endif
public:
    bool ok = false;
};

std::string drawK(AppUi& app) {
    ui::RecordingCanvas rc;
    for (int i = 0; i < 90; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
    return rc.serialize();
}

bool clickTextK(AppUi& app, const std::string& label) {
    std::istringstream in(drawK(app));
    std::string hit;
    for (std::string line; std::getline(in, line);) {   // the last match is the topmost
        if (line.rfind("drawText ", 0) == 0 && line.size() > label.size() &&
            line.compare(line.size() - label.size() - 1, std::string::npos, "|" + label) == 0) hit = line;
    }
    if (hit.empty()) return false;
    float l = 0, t = 0, r = 0, b = 0;
    std::istringstream(hit.substr(9)) >> l >> t >> r >> b;
    app.onMouseMove((l + r) * 0.5f, (t + b) * 0.5f);
    app.onMouseButton(MouseButtonId::Left, true, (l + r) * 0.5f, (t + b) * 0.5f);
    app.onMouseButton(MouseButtonId::Left, false, (l + r) * 0.5f, (t + b) * 0.5f);
    return true;
}

const char* const kAskK = "Connect to 401 115 368?";

} // namespace

void testRecorderSizeChangeK(const std::filesystem::path& dir) {
    SessionRecorder rec;
    TEST_ASSERT(rec.startRecording((dir / "size.avi").string(), 16, 16));
    TEST_ASSERT(!rec.pushFrame(solidFrameK(16, 16, 10).data(), 16, 16));
    const auto big = solidFrameK(32, 24, 20);
    TEST_ASSERT(rec.pushFrame(big.data(), 32, 24));
    TEST_ASSERT(!rec.pushFrame(big.data(), 32, 24));
    TEST_ASSERT(rec.isRecording());
    const std::string second = rec.currentFilePath();
    TEST_ASSERT(second != (dir / "size.avi").string());
    rec.stopRecording();

    SessionRecordingPlayer player;
    TEST_ASSERT(player.open((dir / "size.avi").string()));
    TEST_ASSERT(player.totalFrames() == 1 && player.frameWidth() == 16);
    TEST_ASSERT(player.open(second));
    TEST_ASSERT(player.totalFrames() == 2 && player.frameWidth() == 32 && player.frameHeight() == 24);
}

void testRecorderWriteErrorK(const std::filesystem::path& dir) {
    const auto path = dir / "full.avi";
    SessionRecorder rec;
    TEST_ASSERT(rec.startRecording(path.string(), 64, 64));
    {
        FullDiskK full(path, 100000);   // room for the headers and at least six frames
        TEST_ASSERT(full.ok);
        for (int i = 0; i < 400 && rec.isRecording(); ++i) {
            rec.pushFrame(busyFrameK(64, 64, i).data(), 64, 64);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        TEST_ASSERT(!rec.isRecording());
        TEST_ASSERT(rec.writeFailed());
        rec.stopRecording();
    }
    const uint32_t stored = static_cast<uint32_t>(rec.recordedFrames());
    TEST_ASSERT(stored >= 6);

    SessionRecordingPlayer player;   // what fitted is still a playable file
    TEST_ASSERT(player.open(path.string()));
    TEST_ASSERT(player.totalFrames() == stored);
    TEST_ASSERT(player.seekToFrame(stored - 1));
    player.close();

    TEST_ASSERT(rec.startRecording(path.string(), 64, 64));   // the next recording starts clean
    TEST_ASSERT(!rec.writeFailed());
}

void testRecorderJpegK(const std::filesystem::path& dir) {
    constexpr int W = 641, H = 360, N = 12;
    const auto path = dir / "jpeg.avi";
    {
        SessionRecorder rec;
        TEST_ASSERT(rec.startRecording(path.string(), W, H, 30));
        for (int i = 0; i < N; ++i) rec.pushFrame(busyFrameK(W, H, i).data(), W, H);
        rec.stopRecording();
        TEST_ASSERT(rec.recordedFrames() == N && rec.droppedFrames() == 0);
    }
    const std::string data = readFileK(path);
    TEST_ASSERT(data.size() < static_cast<size_t>(W) * H * 4 * N / 4);
    TEST_ASSERT(data.compare(112, 4, "MJPG") == 0);   // stream header
    TEST_ASSERT(data.compare(188, 4, "MJPG") == 0);   // picture format

    // Every index entry must lead to its chunk, on an even offset as RIFF demands
    const size_t idx = data.rfind("idx1"), movi = data.find("movi");
    TEST_ASSERT(idx != std::string::npos && data.size() == idx + 8 + N * sizeof(AviIndexEntry));
    for (size_t at = idx + 8; idx != std::string::npos && at + sizeof(AviIndexEntry) <= data.size(); at += sizeof(AviIndexEntry)) {
        AviIndexEntry e{};
        std::memcpy(&e, &data[at], sizeof(e));
        TEST_ASSERT(e.offset % 2 == 0 && data.compare(movi + 4 + e.offset, 4, "00dc") == 0);
    }

    SessionRecordingPlayer player;
    TEST_ASSERT(player.open(path.string()));
    TEST_ASSERT(player.totalFrames() == N && player.frameWidth() == W && player.frameHeight() == H);
    TEST_ASSERT(differenceK(pictureK(player, 0), busyFrameK(W, H, 0)) < 5.0);
    TEST_ASSERT(differenceK(pictureK(player, N - 1), busyFrameK(W, H, N - 1)) < 5.0);

    const auto fifth = pictureK(player, 5);
    TEST_ASSERT(player.exportSnapshotBmp((dir / "jpeg.bmp").string()));
    const std::string bmp = readFileK(dir / "jpeg.bmp");
    TEST_ASSERT(bmp.size() == 54 + fifth.size() && std::memcmp(bmp.data() + 54, fifth.data(), fifth.size()) == 0);

    TEST_ASSERT(player.trimClip((dir / "jpeg_clip.avi").string(), 5, 8));
    SessionRecordingPlayer clip;
    TEST_ASSERT(clip.open((dir / "jpeg_clip.avi").string()));
    TEST_ASSERT(clip.totalFrames() == 4);
    TEST_ASSERT(pictureK(clip, 0) == fifth);
    TEST_ASSERT(pictureK(clip, 3) == pictureK(player, 8));

    // A crash in the middle of the last picture leaves the others
    std::string cut = data.substr(0, idx == std::string::npos ? 0 : idx - 100);
    if (cut.size() > 144) {
        std::memset(&cut[48], 0, 4);
        std::memset(&cut[140], 0, 4);
    }
    std::ofstream(dir / "jpeg_crash.avi", std::ios::binary) << cut;
    TEST_ASSERT(clip.open((dir / "jpeg_crash.avi").string()));
    TEST_ASSERT(clip.totalFrames() == N - 1);
    TEST_ASSERT(pictureK(clip, 5) == fifth);
}

// Close to the size limit the recording goes on in a new file, and no picture and no time is lost.
void testRecorderSizeLimitK(const std::filesystem::path& dir) {
    constexpr uint64_t kLimit = 200000;
    uint64_t now = 1000;
    SessionRecorder rec;
    rec.setMaxFileBytesForTest(kLimit);
    TEST_ASSERT(rec.startRecording((dir / "limit.avi").string(), 128, 96, 30, [&now] { return now; }));
    int newFiles = 0;
    for (int i = 0; i < 60; ++i) {
        newFiles += rec.pushFrame(busyFrameK(128, 96, i).data(), 128, 96);
        now += 100;                                                  // each picture stays for three frames
        std::this_thread::sleep_for(std::chrono::milliseconds(5));   // the file is written in the background
    }
    TEST_ASSERT(rec.isRecording());
    TEST_ASSERT(!rec.writeFailed());
    TEST_ASSERT(newFiles >= 1);
    rec.stopRecording();

    uint64_t totalUs = 0;
    int parts = 0;
    uint32_t atFrame = 0;
    bool same = true;
    for (int part = 1; part < 50; ++part) {
        const auto path = dir / (part == 1 ? std::string("limit.avi") : "limit_" + std::to_string(part) + ".avi");
        if (!std::filesystem::exists(path)) break;
        ++parts;
        TEST_ASSERT(fileSizeK(path) <= kLimit);
        SessionRecordingPlayer player;
        TEST_ASSERT(player.open(path.string()));
        totalUs += player.durationUs();
        for (uint32_t f = 0; f < player.totalFrames(); ++f, ++atFrame)
            same = same && differenceK(pictureK(player, f), busyFrameK(128, 96, static_cast<int>(atFrame / 3))) < 8.0;
    }
    TEST_ASSERT(parts >= 2);
    TEST_ASSERT(nearK(totalUs, 6000000, 100000));
    TEST_ASSERT(same);
}

// Pictures that take longer to decode than they last must be skipped, not played in slow motion.
void testPlayerSkipsWhenBehindK(const std::filesystem::path& dir) {
    const auto path = dir / "heavy.avi";
    {
        SessionRecorder rec;
        TEST_ASSERT(rec.startRecording(path.string(), 1920, 1080, 30));
        const auto a = busyFrameK(1920, 1080, 1), b = busyFrameK(1920, 1080, 2);
        for (int i = 0; i < 61; ++i) rec.pushFrame((i % 2 ? a : b).data(), 1920, 1080);
    }
    SessionRecordingPlayer player;
    TEST_ASSERT(player.open(path.string()));
    TEST_ASSERT(player.totalFrames() == 61);
    player.setSpeed(4.0f);
    const auto start = std::chrono::steady_clock::now();
    player.play();
    while (player.currentFrameIndex() < 60 && std::chrono::steady_clock::now() - start < std::chrono::seconds(20))
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    std::cout << "[FIX-K] 2000 ms of 1080p video at 4x played in " << ms << " ms\n";
    TEST_ASSERT(ms >= 450 && ms <= 800);
}

void testRecorderRealTimeK(const std::filesystem::path& dir) {
    constexpr size_t kFrameBytes = 64 * 64 * 4;
    uint64_t now = 5000;
    auto clock = [&now] { return now; };
    SessionRecordingPlayer player;

    // A still desktop: one change after 4 s, then nothing until the stop at 10 s
    const auto still = dir / "still.avi";
    {
        SessionRecorder rec;
        TEST_ASSERT(rec.startRecording(still.string(), 64, 64, 30, clock));
        rec.pushFrame(solidFrameK(64, 64, 40).data(), 64, 64);
        now += 4000;
        rec.pushFrame(solidFrameK(64, 64, 80).data(), 64, 64);
        now += 6000;
        rec.stopRecording();
    }
    TEST_ASSERT(fileSizeK(still) < 3 * kFrameBytes);
    TEST_ASSERT(player.open(still.string()));
    TEST_ASSERT(nearK(player.durationUs(), 10000000, 100000));
    TEST_ASSERT(shadeAtK(player, 3800000) == 40);
    TEST_ASSERT(shadeAtK(player, 4200000) == 80);
    TEST_ASSERT(shadeAtK(player, 9900000) == 80);

    // A clip cut from the still part keeps its length, its picture and its small size
    const auto clip = dir / "clip.avi";
    TEST_ASSERT(player.trimClip(clip.string(), 30, 89));
    TEST_ASSERT(fileSizeK(clip) < 2 * kFrameBytes);
    SessionRecordingPlayer clipPlayer;
    TEST_ASSERT(clipPlayer.open(clip.string()));
    TEST_ASSERT(nearK(clipPlayer.durationUs(), 2000000, 100000));
    TEST_ASSERT(shadeAtK(clipPlayer, 1900000) == 40);

    // Unfinished file (crash): the scan must keep the repeated pictures too
    {
        std::ifstream in(still, std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        data.resize(data.rfind("idx1"));
        std::memset(&data[48], 0, 4);
        std::memset(&data[140], 0, 4);
        std::ofstream(dir / "crash.avi", std::ios::binary) << data;
    }
    TEST_ASSERT(player.open((dir / "crash.avi").string()));
    TEST_ASSERT(nearK(player.durationUs(), 10000000, 100000));
    TEST_ASSERT(shadeAtK(player, 9900000) == 80);

    // 60 fps for 2 s, then still for 1 s: the last picture of the burst must be the one that stays
    const auto fast = dir / "fast.avi";
    {
        const uint64_t start = now;
        SessionRecorder rec;
        TEST_ASSERT(rec.startRecording(fast.string(), 64, 64, 30, clock));
        for (int i = 0; i < 120; ++i) {
            now = start + static_cast<uint64_t>(i) * 1000 / 60;
            rec.pushFrame(solidFrameK(64, 64, static_cast<uint8_t>(i + 1)).data(), 64, 64);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        now = start + 3000;
        rec.stopRecording();
    }
    TEST_ASSERT(fileSizeK(fast) < 63 * kFrameBytes);
    TEST_ASSERT(player.open(fast.string()));
    TEST_ASSERT(nearK(player.durationUs(), 3000000, 100000));
    const int mid = shadeAtK(player, 1000000);
    TEST_ASSERT(mid >= 57 && mid <= 65);
    TEST_ASSERT(shadeAtK(player, 2900000) == 120);
}

// A steady 30 fps session keeps every picture, although its millisecond times are not exact multiples of 1/30 s.
void testRecorderKeepsEveryPictureK(const std::filesystem::path& dir) {
    const auto path = dir / "steady.avi";
    uint64_t now = 0;
    {
        SessionRecorder rec;
        TEST_ASSERT(rec.startRecording(path.string(), 32, 32, 30, [&now] { return now; }));
        for (int i = 0; i < 60; ++i) {
            now = static_cast<uint64_t>(i) * 1000 / 30;
            rec.pushFrame(solidFrameK(32, 32, static_cast<uint8_t>(i * 4)).data(), 32, 32);
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        now = 2000;
        rec.stopRecording();
    }
    SessionRecordingPlayer player;
    TEST_ASSERT(player.open(path.string()));
    TEST_ASSERT(player.totalFrames() == 60);
    int kept = 0;
    for (uint32_t f = 0; f < player.totalFrames(); ++f) {
        const auto px = pictureK(player, f);
        kept += !px.empty() && std::abs(px[0] - static_cast<int>(f) * 4) <= 1;
    }
    TEST_ASSERT(kept == 60);
}

void testPlayerKeepsTimeK(const std::filesystem::path& dir) {
    const auto path = dir / "play.avi";
    {
        SessionRecorder rec;
        TEST_ASSERT(rec.startRecording(path.string(), 16, 16, 30));
        for (int i = 0; i < 61; ++i) rec.pushFrame(solidFrameK(16, 16, 50).data(), 16, 16);
    }
    SessionRecordingPlayer player;
    TEST_ASSERT(player.open(path.string()));
    TEST_ASSERT(player.totalFrames() == 61);
    const auto start = std::chrono::steady_clock::now();
    player.play();
    while (player.currentFrameIndex() < 60 && std::chrono::steady_clock::now() - start < std::chrono::seconds(10))
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    std::cout << "[FIX-K] 2000 ms of video played in " << ms << " ms\n";
    TEST_ASSERT(ms >= 1850 && ms <= 2250);
}

void testRecordingNonAsciiPathK(const std::filesystem::path& base) {
    // Fails without the fix only where the ANSI code page is not UTF-8 (65001)
#if defined(_WIN32)
    std::cout << "[FIX-K] ANSI code page " << GetACP() << "\n";
#endif
    const std::filesystem::path dir = base / std::filesystem::path(u8"J\u00f6rg \u65e5\u672c \u0416");
    std::filesystem::create_directories(dir);
    SessionRecorder rec;
    TEST_ASSERT(rec.startRecording((dir / "rec.avi").string(), 16, 16));
    rec.pushFrame(solidFrameK(16, 16, 60).data(), 16, 16);
    rec.stopRecording();
    TEST_ASSERT(std::filesystem::exists(dir / "rec.avi"));

    SessionRecordingPlayer player;
    TEST_ASSERT(player.open((dir / "rec.avi").string()));
    TEST_ASSERT(player.trimClip((dir / "clip.avi").string(), 0, 0));
    TEST_ASSERT(std::filesystem::exists(dir / "clip.avi"));
    TEST_ASSERT(player.exportSnapshotBmp((dir / "shot.bmp").string()));
    TEST_ASSERT(std::filesystem::exists(dir / "shot.bmp"));
}

void testDeskIdFromLinkK() {
    TEST_ASSERT(ShortcutManager::deskIdFromLink("cppdesk://401115368") == "401115368");
    TEST_ASSERT(ShortcutManager::deskIdFromLink("cppdesk://401-115-368/") == "401115368");
    for (const char* bad : { "cppdesk://", "cppdesk://401115368?password=1", "cppdesk://401115368 --password 1",
                             "cppdesk://4011153689", "cppdesk://1234/56789", "cppdesk://192.168.1.50:1234",
                             "cppdesk://001115368", "cppdesk://user:401115368@evil" }) {
        TEST_ASSERT(ShortcutManager::deskIdFromLink(bad).empty());
    }
    // Nothing but the ID may reach the digits: these used to be squeezed into some other desk's ID
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe \"cppdesk://1234?x=56789\"").empty());
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe cppdesk://40111536\u0138").empty());
}

// The URL handler runs "CppDesk.exe" "<link>", so a quote inside the link ends the argument early.
void testLinkCannotAddArgumentsK() {
    bool fromLink = false;
    auto parse = [&fromLink](const std::wstring& link) {
        fromLink = false;
        return ShortcutManager::parseStartupConnectTarget(L"\"C:\\Program Files\\CppDesk.exe\" \"" + link + L"\"", &fromLink);
    };
    TEST_ASSERT(parse(L"cppdesk://401115368") == "401115368" && fromLink);
    TEST_ASSERT(parse(L"cppdesk://401115368\" --connect \"999888777") == "401115368" && fromLink);
    for (const wchar_t* bad : { L"cppdesk://x\" --connect \"401115368", L"cppdesk://x\" -c 401115368 \"", L"cppdesk:\" \"--connect=401115368",
                                L"CPPDESK://x\" --connect \"401115368", L" cppdesk:x\" --connect \"401115368",
                                L"cppdesk://x\" \"cppdesk://401115368" }) {
        TEST_ASSERT(parse(bad).empty() && fromLink);
    }
    for (const wchar_t* link : { L"cppdesk://401115368", L"CppDesk:x", L" cppdesk:" }) TEST_ASSERT(ShortcutManager::isLinkArgument(link));
    for (const wchar_t* other : { L"--connect", L"--update-target", L"401115368", L"" }) TEST_ASSERT(!ShortcutManager::isLinkArgument(other));

    // The app's own shortcuts and a typed --connect name the desk themselves
    fromLink = true;
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe --connect 401115368", &fromLink) == "401115368");
    TEST_ASSERT(!fromLink);
}

void testAskToConnectK() {
    IdentityManager id(4971);
    id.loadOrCreate();
    AppSettings s = id.settings();
    s.relayServer = "127.0.0.1:9";
    id.updateSettings(s);
    NetworkEngine net(id);
    FakeShell shell;
    {
        AppUi app(id, net, shell, "");
        app.onText("\t");         // to the password field
        app.onText("hunter2");    // typed for some other desk

        for (const std::string& bad : { std::string(), std::string("40111536"), std::string("4011153680"), std::string("001115368"),
                                        std::string("401 11536"), std::string("401115368 --password=x"), std::string("127.0.0.1"),
                                        std::string("40111536\0", 9), std::string(100000, '1') }) {
            app.askToConnect(bad);
            TEST_ASSERT(drawK(app).find("A link or shortcut") == std::string::npos);
        }

        app.askToConnect("401115368");
        TEST_ASSERT(drawK(app).find(kAskK) != std::string::npos);
        TEST_ASSERT(app.sessionTabsForTest().tabCount() == 0);   // nothing happens before the user agrees

        app.askToConnect("999999999");                           // a second request cannot swap the ID under the button
        const std::string ops = drawK(app);
        TEST_ASSERT(ops.find(kAskK) != std::string::npos && ops.find("999 999 999") == std::string::npos);

        TEST_ASSERT(clickTextK(app, "Cancel"));
        TEST_ASSERT(drawK(app).find(kAskK) == std::string::npos);
        TEST_ASSERT(app.sessionTabsForTest().tabCount() == 0);

        app.askToConnect("401115368");
        drawK(app);
        app.onKey(KeyEvent{ VK_ESCAPE, 0, true, false });
        TEST_ASSERT(drawK(app).find(kAskK) == std::string::npos);
        TEST_ASSERT(app.sessionTabsForTest().tabCount() == 0);

        app.askToConnect("401115368");
        TEST_ASSERT(clickTextK(app, "Connect to desk"));
        TEST_ASSERT(app.sessionTabsForTest().tabCount() == 1);
        if (app.sessionTabsForTest().tabCount() == 1) {
            TEST_ASSERT(app.sessionTabsForTest().tabs().front().deskId == 401115368);
            TEST_ASSERT(app.sessionTabsForTest().tabs().front().password.empty());   // not the one typed for another desk
        }
    }
    net.disconnectViewer();
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

#if defined(_WIN32)
std::vector<std::string> g_requestsK;

// What a second copy of the app sends arrives in the running one's window procedure, and nothing else does.
void testConnectRequestTransportK(const std::filesystem::path&) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = [](HWND h, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        if (msg != WM_COPYDATA) return DefWindowProcW(h, msg, wp, lp);
        g_requestsK.push_back(ShortcutManager::readConnectRequest(reinterpret_cast<const COPYDATASTRUCT*>(lp)));
        return TRUE;
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"CppDeskFixKReceiver";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    TEST_ASSERT(hwnd != nullptr);

    auto sendRaw = [hwnd](ULONG_PTR kind, const std::string& data) {
        COPYDATASTRUCT cds{};
        cds.dwData = kind;
        cds.cbData = static_cast<DWORD>(data.size());
        cds.lpData = data.empty() ? nullptr : const_cast<char*>(data.data());
        SendMessageW(hwnd, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds));
    };
    sendRaw(ShortcutManager::kConnectRequest, "");
    sendRaw(ShortcutManager::kConnectRequest, "401115368 --password=x");
    sendRaw(ShortcutManager::kConnectRequest, std::string(1 << 20, '4'));
    sendRaw(1, "401115368");
    TEST_ASSERT(g_requestsK == std::vector<std::string>(4));

    g_requestsK.clear();
    TEST_ASSERT(ShortcutManager::sendConnectRequest(hwnd, "401115368"));
    TEST_ASSERT(g_requestsK == std::vector<std::string>{ "401115368" });
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}
#else
// What a second copy of the app sends reaches the running one's window as a question.
void testConnectRequestTransportK(const std::filesystem::path& dir) {
    IdentityManager id(4972);
    id.loadOrCreate();
    NetworkEngine net(id);
    const std::string path = (dir / "inbox.sock").string();
    TEST_ASSERT(!ShortcutManager::sendConnectRequest(path, "401115368"));   // nobody is running
    std::ofstream(path) << "left over";
    const int inbox = ShortcutManager::openConnectInbox(path);
    TEST_ASSERT(inbox >= 0);
    TEST_ASSERT(ShortcutManager::readConnectRequest(inbox).empty());        // does not wait
    TEST_ASSERT(ShortcutManager::sendConnectRequest(path, std::string(1000, '4')));   // macOS takes at most 2048 bytes
    TEST_ASSERT(ShortcutManager::readConnectRequest(inbox).size() < 64);
    TEST_ASSERT(ShortcutManager::sendConnectRequest(path, "401115368"));
    const std::string got = ShortcutManager::readConnectRequest(inbox);
    TEST_ASSERT(got == "401115368");
    if (inbox >= 0) close(inbox);
    TEST_ASSERT(ShortcutManager::openConnectInbox("/" + std::string(300, 'x')) == -1);

    CppDeskWindow w(id, net);
    TEST_ASSERT(w.create());
    w.requestConnect("401115368 --password=x");
    pump(w, 100);
    TEST_ASSERT(drawK(w.app()).find("A link or shortcut") == std::string::npos);
    w.requestConnect("401115368");
    pump(w, 100);
    TEST_ASSERT(drawK(w.app()).find(kAskK) != std::string::npos);
    TEST_ASSERT(w.app().sessionTabsForTest().tabCount() == 0);
    w.close();
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}
#endif

void testFixesK() {
    std::cout << "[FIX-K] Running recording, player and link regression tests..." << std::endl;
    const auto dir = std::filesystem::temp_directory_path() / "cppdesk_fix_k";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);

    testRecorderSizeChangeK(dir);
    testRecorderWriteErrorK(dir);
    testRecorderJpegK(dir);
    testRecorderSizeLimitK(dir);
    testRecorderRealTimeK(dir);
    testRecorderKeepsEveryPictureK(dir);
    testPlayerSkipsWhenBehindK(dir);
    testPlayerKeepsTimeK(dir);
    testRecordingNonAsciiPathK(dir);
    testDeskIdFromLinkK();
    testLinkCannotAddArgumentsK();
    testAskToConnectK();
    testConnectRequestTransportK(dir);

    std::filesystem::remove_all(dir, ec);
}
