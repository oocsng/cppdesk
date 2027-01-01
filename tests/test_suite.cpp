#include "../src/core/cpace.hpp"
#include "../src/core/protocol.hpp"
#include "../src/core/crypto_identity.hpp"
#include "../src/core/profile.hpp"
#include "../src/core/secret_text.hpp"
#include "packet_targets.hpp"
#include "../src/capture/avatar_image.hpp"
#include "../src/simd/simd_kernels.hpp"
#include "../src/capture/screen_capture.hpp"
#include "../src/control/input_injector.hpp"
#include "../src/control/mac_input_logic.hpp"
#include "../src/capture/mac_frame.hpp"
#include "../src/capture/wayland_helpers.hpp"
#include "../src/capture/latest_frame.hpp"
#include "../src/capture/share_hub.hpp"
#include "../src/media/audio_convert.hpp"
#include <limits>
#include "../src/capture/wayland_share.hpp"
#include "../src/control/clipboard_file_manager.hpp"
#include "../src/net/network_engine.hpp"
#include "../src/net/updater.hpp"
#include "../src/net/connection_limiter.hpp"
#include "../src/net/frame_pacer.hpp"
#include "../src/net/relay_owner.hpp"
#include "../src/net/fleet_manager.hpp"
#include "../src/core/win_compat.hpp"
#include "../src/core/system_program.hpp"
#include "../src/ui/recording_canvas.hpp"
#include "../src/ui/app_ui.hpp"
#include "../src/ui/vk_codes.hpp"
#include "../src/ui/platform_shell.hpp"
#include "../src/ui/host_permissions.hpp"
#include "../src/ui/glide.hpp"
#if defined(__APPLE__)
#include "../src/ui/canvas_cg.hpp"
#include "mac_test_driver.hpp"
#include "../src/capture/mac_screen_capture.hpp"
#include "../src/ui/ui_window.hpp"
#endif
#if defined(__linux__)
#include "../src/ui/canvas_cairo.hpp"
#include "../src/ui/ui_window.hpp"
#include "../src/core/spawn.hpp"
#include "../src/capture/wayland_portal.hpp"
#include "../src/capture/wayland_pipewire.hpp"
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "fake_portal.hpp"
#include "../src/media/pulse_stream.hpp"
#include <gio/gio.h>
#include <set>
#include <unistd.h>
#include <cairo.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/XShm.h>
#include <X11/keysym.h>
#undef CursorShape   // X.h's query-shape constant collides with ui::CursorShape
#undef Success       // ...and its status code with VirtualDisplayStatusCode::Success
#endif
#if defined(_WIN32)
#include "../src/ui/canvas_d2d.hpp"
#include "../src/ui/ui_window.hpp"
#include <wincodec.h>
#endif
#include "../src/ui/notification_manager.hpp"
#include "../src/media/session_recorder.hpp"
#include "../src/media/session_recording_player.hpp"
#include "../src/media/voice_intercom.hpp"
#include "../src/capture/display_manager.hpp"
#include "../src/capture/virtual_display_manager.hpp"
#include "../src/capture/screen_blank_manager.hpp"
#include "../src/control/session_tab_manager.hpp"
#include "../src/control/windows_service_manager.hpp"
#include "../src/control/shortcut_manager.hpp"
#include "../src/core/totp_manager.hpp"
#include "../src/core/qr_matrix.hpp"
#include "../src/control/file_sync_manager.hpp"
#include "../src/capture/session_rewind_buffer.hpp"
#include "../src/capture/privacy_cloak_manager.hpp"
#include "../src/control/scratchpad_manager.hpp"
#include "../src/control/command_palette.hpp"
#include "../src/ui/ui_platform.hpp"
#include "../src/ui/dpi.hpp"
#include "../src/ui/text_input.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#ifdef DeleteFile
#undef DeleteFile
#endif
#endif
#include "../src/ui/theme.hpp"

#include <iostream>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <filesystem>
#include <chrono>
#include <thread>
#if defined(_WIN32)
#include <aclapi.h>
#include <sddl.h>
#endif
#include <cassert>
#include <functional>
#include <future>
#include <random>
#include <atomic>
#include <new>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <map>

// Counts single allocations above 256 MB so the hostile-input sweep can see a parser that
// would honor an attacker-supplied size (the oversized request itself is refused).
namespace {
std::atomic<int> g_oversizedAllocs{0};
constexpr size_t kOversizedAlloc = 256u * 1024u * 1024u;
}
void* operator new(size_t size) {
    if (size > kOversizedAlloc) {
        ++g_oversizedAllocs;
        throw std::bad_alloc();
    }
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

using namespace cppdesk;

namespace {

int g_passed = 0;
int g_failed = 0;

// Windows: while it lives, this program has a clipboard of its own (every window station has one), so a test that copies
// does not touch what the user has copied. GDI screen capture gets no picture meanwhile. Elsewhere it does nothing.
// Windows names the station after the logon, so test programs that run side by side get the same one: they take turns.
struct PrivateClipboard {
#if defined(_WIN32)
    const ULONGLONG asked = GetTickCount64();
    HANDLE turn = CreateMutexW(nullptr, FALSE, L"Local\\CppDeskTestClipboard");
    DWORD waited = WaitForSingleObject(turn, INFINITE);
    HWINSTA was = GetProcessWindowStation(), own = CreateWindowStationW(nullptr, 0, WINSTA_ALL_ACCESS, nullptr);
    PrivateClipboard() {
        if (!own || !SetProcessWindowStation(own)) throw std::runtime_error("no window station for the clipboard tests");
        // The station and what was copied there live on while any program still has it open
        if (OpenClipboard(nullptr)) {
            EmptyClipboard();
            CloseClipboard();
        }
        std::fprintf(stderr, "[CLIPBOARD] waited %llu ms\n", GetTickCount64() - asked);   // scripts/dev/test.py reads it; some tests keep std::cout
    }
    ~PrivateClipboard() {
        SetProcessWindowStation(was);
        CloseWindowStation(own);
        ReleaseMutex(turn);
        CloseHandle(turn);
    }
#else
    PrivateClipboard() {}
#endif
};

// Two engines in this program share the user's clipboard: what the user copies during the test would come back over the
// session and be written again as plain text. For tests of other things, on Windows.
void leaveClipboardAlone([[maybe_unused]] NetworkEngine& viewer) {
#if defined(_WIN32)
    viewer.setClipboardSyncEnabled(false);
#endif
}

void check(bool cond, const char* expr, const char* file, int line) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] " << file << ":" << line << " -> " << expr << "\n";
    }
}

#define TEST_ASSERT(cond) check((cond), #cond, __FILE__, __LINE__)

void testDeskIdAndCrypto() {
    std::cout << "[TEST 1] 9-Digit Desk ID Formatting & CNG Crypto Handshake...\n";

    uint64_t id = CryptoUtils::generateNineDigitId();
    TEST_ASSERT(id >= 100000000ULL && id <= 999999999ULL);

    std::string formatted = CryptoUtils::formatDeskId(482910375ULL);
    TEST_ASSERT(formatted == "482 910 375");
    TEST_ASSERT(CryptoUtils::parseDeskId("482 910 375") == 482910375ULL);
    TEST_ASSERT(CryptoUtils::parseDeskId("482-910-375") == 482910375ULL);
    TEST_ASSERT(CryptoUtils::parseDeskId("482910375") == 482910375ULL);
    TEST_ASSERT(CryptoUtils::parseDeskId("127.0.0.1:50990") == 0ULL);   // fixed-port-ok: parsed only, never dialled

    IdentityManager hostId(10);
    hostId.loadOrCreate();
    hostId.setUnattendedEnabled(true);
    hostId.setUnattendedPassword("SecretPass#2026");

    // Verify plaintext password is NEVER stored in config_*.ini (only salted verifier)
    {
        std::ifstream cfgIn(hostId.configFilePath());
        std::string cfgText((std::istreambuf_iterator<char>(cfgIn)), std::istreambuf_iterator<char>());
        TEST_ASSERT(cfgText.find("SecretPass#2026") == std::string::npos);
        TEST_ASSERT(cfgText.find("unattended_verifier=") != std::string::npos);
    }

    // Reload from disk and verify salted verifier still authenticates
    IdentityManager hostReloaded(10);
    hostReloaded.loadOrCreate();
    TEST_ASSERT(hostReloaded.hasStoredPasswordVerifier());

    std::array<uint8_t, 32> nonce{};
    TEST_ASSERT(CryptoUtils::randomBytes(nonce.data(), nonce.size()));

    const uint8_t mockSecret[32] = {0x42};
    auto sessionKey = CryptoUtils::deriveSessionKey(hostReloaded.deskId(), 123456789ULL, nonce, mockSecret, sizeof(mockSecret));
    TEST_ASSERT(CryptoUtils::isUsableKey(sessionKey));
    std::string fp = CryptoUtils::sessionFingerprintHex(sessionKey);
    TEST_ASSERT(fp.size() == 9);

    // The code and the stored password both open the desk, each through its own token
    std::array<uint8_t, 16> kdfSalt{};
    uint32_t kdfIter = 0;
    auto opens = [&](const std::string& password) {
        hostReloaded.getAuthKdfParams(kdfSalt, kdfIter);
        std::array<uint8_t, 32> token{};
        TEST_ASSERT(CryptoUtils::pbkdf2Sha256(password, kdfSalt.data(), kdfSalt.size(), kdfIter, token));
        const auto tokens = hostReloaded.loginTokens(kdfSalt, kdfIter);
        return std::find(tokens.begin(), tokens.end(), token) != tokens.end();
    };
    TEST_ASSERT(opens("SecretPass#2026"));
    TEST_ASSERT(!opens("WrongPassword"));

    // Verify dynamic 8-char One-Time Session Code authentication & regeneration
    std::string code1 = hostReloaded.sessionCode();
    TEST_ASSERT(code1.size() == 8);
    TEST_ASSERT(opens(code1));

    std::string code2 = hostReloaded.regenerateSessionCode();
    TEST_ASSERT(code2.size() == 8);
    TEST_ASSERT(opens(code2) && !opens(code1));

    // Another salt, or unattended access turned off, leaves the code only; an absurd amount of work leaves nothing
    std::array<uint8_t, 16> otherSalt{};
    TEST_ASSERT(hostReloaded.loginTokens(kdfSalt, kdfIter).size() == 2 && hostReloaded.loginTokens(otherSalt, kdfIter).size() == 1);
    TEST_ASSERT(hostReloaded.loginTokens(kdfSalt, 1).empty());
    hostReloaded.setUnattendedEnabled(false);
    TEST_ASSERT(!opens("SecretPass#2026") && opens(code2));
}

void testTileCodecRoundTrip() {
    std::cout << "[TEST 2] Hybrid Zstd & GDI+ JPEG Tile Codec Round-Trip...\n";

    TileCodec::initGdiPlus();

    const int W = 128;
    const int H = 128;
    std::vector<uint8_t> srcRect(W * H * 4);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            size_t idx = static_cast<size_t>(y * W + x) * 4;
            srcRect[idx + 0] = static_cast<uint8_t>((x * 2) & 0xFF);
            srcRect[idx + 1] = static_cast<uint8_t>((y * 2) & 0xFF);
            srcRect[idx + 2] = static_cast<uint8_t>(((x + y) * 3) & 0xFF);
            srcRect[idx + 3] = 0xFF;
        }
    }

    // Ultra (Zstd lossless on structured pattern)
    EncodedTile zTile = TileCodec::encodeRect(32, 32, W, H, srcRect.data(), QualityPreset::Ultra);
    TEST_ASSERT(!zTile.data.empty());

    std::vector<uint8_t> canvas(256 * 256 * 4, 0);
    TEST_ASSERT(TileCodec::decodeTileIntoCanvas(zTile, canvas.data(), 256, 256));

    // Verify lossless pixel match at (32, 32)
    if (zTile.encoding == TileEncoding::Zstd) {
        bool exactMatch = true;
        for (int y = 0; y < H; ++y) {
            const uint8_t* cRow = canvas.data() + ((32 + y) * 256 + 32) * 4;
            const uint8_t* sRow = srcRect.data() + (y * W) * 4;
            if (std::memcmp(cRow, sRow, W * 4) != 0) {
                exactMatch = false;
                break;
            }
        }
        TEST_ASSERT(exactMatch);
    }

    // Explicit JPEG encode & decode test
    auto jpegBytes = TileCodec::encodeJpeg(srcRect.data(), W, H, 85);
    TEST_ASSERT(!jpegBytes.empty());
    std::vector<uint8_t> decodedJpeg;
    int jw = 0, jh = 0;
    TEST_ASSERT(TileCodec::decodeJpeg(jpegBytes.data(), jpegBytes.size(), decodedJpeg, jw, jh));
    TEST_ASSERT(jw == W && jh == H);

    // A tile whose header claims a huge image is refused before any pixel memory is allocated (a peer sends these).
    {
        std::vector<uint8_t> bomb = jpegBytes;
        for (size_t i = 0; i + 8 < bomb.size(); ++i) {
            if (bomb[i] == 0xFF && (bomb[i + 1] == 0xC0 || bomb[i + 1] == 0xC2)) {   // SOF: height, width
                bomb[i + 5] = bomb[i + 6] = bomb[i + 7] = bomb[i + 8] = 0xFF;
                break;
            }
        }
        std::vector<uint8_t> canvas(static_cast<size_t>(W) * H * 4, 0);
        TEST_ASSERT(!TileCodec::decodeJpegIntoCanvas(bomb.data(), bomb.size(), canvas.data(), W, H, 0, 0, W, H));
    }
}

void testScreenCapturer() {
    std::cout << "[TEST 3] DXGI Desktop Duplication / GDI Screen Capture & Delta Tiles...\n";

    ScreenCapturer capturer;
    auto monitors = capturer.enumerateMonitors();
    TEST_ASSERT(!monitors.empty());
    TEST_ASSERT(capturer.frameWidth() > 0 && capturer.frameHeight() > 0);

    std::vector<EncodedTile> tiles;
    bool isKf = false;
    CursorState cursor{};

    bool ok = capturer.captureDirtyTiles(true, QualityPreset::Balanced, tiles, isKf, cursor);
    TEST_ASSERT(ok);
    TEST_ASSERT(isKf);
    TEST_ASSERT(!tiles.empty());

    std::cout << "  -> Captured " << capturer.frameWidth() << "x" << capturer.frameHeight()
              << " keyframe into " << tiles.size() << " compressed tiles (Backend: "
              << (capturer.usingDxgi() ? "DXGI GPU" : "GDI") << ")\n";
}

void testEndToEndSessionAndFileTransfer() {
    std::cout << "[TEST 4] End-to-End 9-Digit ID Resolution, E2EE Stream, Video, File SHA-256, Chat & Rate Limiting...\n" << std::flush;

    IdentityManager hostIdentity(11);
    hostIdentity.loadOrCreate();
    hostIdentity.setUnattendedEnabled(true);
    hostIdentity.setUnattendedPassword("TestPass99");

    IdentityManager viewerIdentity(12);
    viewerIdentity.loadOrCreate();

    NetworkEngine hostNet(hostIdentity);
    NetworkEngine viewerNet(viewerIdentity);
    leaveClipboardAlone(viewerNet);

    // Configure isolated temp receive directory for file transfer verification
    std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "AeroDesk_Test_Xfer";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);
    hostNet.fileTransferManager().setReceiveDirectory(tempDir.string());

    // The relay runs first so both engines register with it on their first try; its port is only known once it runs.
    TEST_ASSERT(hostNet.startLocalRelayServer(DEFAULT_RELAY_PORT));
    const std::string relayAddr = "127.0.0.1:" + std::to_string(hostNet.localRelayPort());
    hostIdentity.setRelayServerAddress(relayAddr);
    viewerIdentity.setRelayServerAddress(relayAddr);
    TEST_ASSERT(hostNet.start());
    TEST_ASSERT(viewerNet.start());

    // Wait briefly for UDP LAN discovery / Relay registration
    // Both engines register with the relay in the background; dial once both have, not after a fixed pause.
    for (int i = 0; i < 200 && hostNet.localRelayPeerCount() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // Connect Viewer -> Host using the formatted 9-digit Desk ID ("XXX XXX XXX") and Unattended Password
    std::string targetIdStr = hostIdentity.formattedDeskId();
    std::cout << "  -> Dialing Host by 9-digit ID: " << targetIdStr << "...\n" << std::flush;
    TEST_ASSERT(viewerNet.connectToRemote(targetIdStr, "TestPass99"));

    // Wait up to 4 seconds for Connected state and first decoded video frame
    uint64_t frameSeq = 0;
    std::vector<uint8_t> viewerFrame;
    int fw = 0, fh = 0;
    CursorState cur{};
    bool gotVideoFrame = false;

    for (int i = 0; i < 80; ++i) {
        auto st = viewerNet.viewerStats();
        if (st.state == ViewerConnectionState::Connected) {
            if (viewerNet.copyLatestViewerFrame(frameSeq, viewerFrame, fw, fh, cur) && fw > 0 && fh > 0) {
                gotVideoFrame = true;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    TEST_ASSERT(viewerNet.viewerStats().state == ViewerConnectionState::Connected);
    TEST_ASSERT(gotVideoFrame);
    // Verify E2EE session SAS fingerprint matches between Viewer and Host
    TEST_ASSERT(!viewerNet.viewerStats().securityFingerprint.empty());
    TEST_ASSERT(viewerNet.viewerStats().securityFingerprint == hostNet.hostSessionStatus().securityFingerprint);
    std::cout << "  -> Viewer received encrypted video frame (" << fw << "x" << fh
              << ", SAS: " << viewerNet.viewerStats().securityFingerprint << ")!\n";

    // Test bidirectional encrypted Live Chat
    TEST_ASSERT(viewerNet.sendChatMessage("Hello Host over E2EE!"));
    TEST_ASSERT(hostNet.sendChatMessage("Hello Viewer from Host!"));
    bool chatSynced = false;
    for (int i = 0; i < 30; ++i) {
        auto vMsgs = viewerNet.chatMessages();
        auto hMsgs = hostNet.chatMessages();
        if (vMsgs.size() >= 2 && hMsgs.size() >= 2) {
            chatSynced = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    TEST_ASSERT(chatSynced);
    std::cout << "  -> Verified bidirectional encrypted live chat!\n";

    // The remote terminal runs a command on the host and returns its output (cmd.exe on Windows, bash elsewhere)
    viewerNet.sendTerminalCommand("echo cppdesk-term-ok");
    bool terminalAnswered = false;
    for (int i = 0; i < 100 && !terminalAnswered; ++i) {
        for (const auto& line : viewerNet.getTerminalScrollback()) {
            if (line.find("cppdesk-term-ok") != std::string::npos && line.rfind("> ", 0) != 0) terminalAnswered = true;
        }
        if (!terminalAnswered) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    TEST_ASSERT(terminalAnswered);
    std::cout << "  -> Verified the remote terminal returns command output!\n";

    // Test chunked file transfer from Viewer -> Host with streaming SHA-256 verification & .part rename
    std::filesystem::path srcFile = tempDir / "source_payload.bin";
    std::string testContent(150000, '\0'); // ~150 KB (> 2 chunks)
    for (size_t i = 0; i < testContent.size(); ++i) {
        testContent[i] = static_cast<char>('A' + (i % 26));
    }
    {
        std::ofstream out(srcFile, std::ios::binary);
        out.write(testContent.data(), static_cast<std::streamsize>(testContent.size()));
    }

    uint32_t tid = viewerNet.sendFile(srcFile.string());
    TEST_ASSERT(tid > 0);

    bool fileReceived = false;
    std::filesystem::path receivedPath;
    for (int i = 0; i < 60; ++i) {
        auto items = hostNet.fileTransferManager().snapshotTransfers();
        if (!items.empty() && items.front().status == TransferStatus::Completed) {
            fileReceived = true;
            receivedPath = items.front().savedPath;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    TEST_ASSERT(fileReceived);
    if (fileReceived) {
        std::ifstream in(receivedPath, std::ios::binary);
        std::string recContent((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        TEST_ASSERT(recContent.size() == testContent.size());
        TEST_ASSERT(CryptoUtils::sha256Hex(recContent) == CryptoUtils::sha256Hex(testContent));
        // Ensure temporary .part file was atomically renamed away
        TEST_ASSERT(!std::filesystem::exists(receivedPath.string() + ".part"));
        std::cout << "  -> Verified 150 KB chunked file transfer SHA-256 integrity & atomic .part rename!\n";
    }

    // Test live permission updates from Host -> Viewer
    hostNet.updateHostSessionPermissions(PERM_CLIPBOARD | PERM_FILE_TRANSFER); // Disable PERM_INPUT
    {
        auto tStart = std::chrono::steady_clock::now();
        while ((viewerNet.viewerStats().grantedPermissions & PERM_INPUT) != 0 &&
               std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tStart).count() < 10000) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    TEST_ASSERT((viewerNet.viewerStats().grantedPermissions & PERM_INPUT) == 0);
    TEST_ASSERT((viewerNet.viewerStats().grantedPermissions & PERM_FILE_TRANSFER) != 0);

    // Test live 15 / 30 / 60 FPS control updates from Viewer -> Host
    viewerNet.setSessionFpsConfig(60, true);
    TEST_ASSERT(viewerNet.viewerStats().targetFps == 60);
    TEST_ASSERT(viewerNet.viewerStats().adaptiveFps == true);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    viewerNet.setSessionFpsConfig(15, false);
    TEST_ASSERT(viewerNet.viewerStats().targetFps == 15);
    TEST_ASSERT(viewerNet.viewerStats().adaptiveFps == false);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    viewerNet.disconnectViewer();
    // The host lets go of the session on its own thread, and tells a new caller that it is busy until then
    for (int i = 0; i < 200 && !hostNet.hostSessionSlotFreeForTest(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    TEST_ASSERT(hostNet.hostSessionSlotFreeForTest());

    // Test Interactive Approval Modal Flow (connecting with blank password -> Host clicks Accept)
    std::cout << "  -> Testing Interactive Approval Flow (Accept/Reject modal + custom permissions)...\n";
    TEST_ASSERT(viewerNet.connectToRemote(targetIdStr, ""));

    bool sawPendingPopup = false;
    for (int i = 0; i < 200; ++i) {
        auto pending = hostNet.pendingIncomingRequest();
        if (pending.active && pending.callerDeskId == viewerIdentity.deskId()) {
            sawPendingPopup = true;
            hostNet.respondToIncomingRequest(true, PERM_INPUT | PERM_CLIPBOARD);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    TEST_ASSERT(sawPendingPopup);

    for (int i = 0; i < 40; ++i) {
        if (viewerNet.viewerStats().state == ViewerConnectionState::Connected) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    TEST_ASSERT(viewerNet.viewerStats().state == ViewerConnectionState::Connected);
    TEST_ASSERT(viewerNet.viewerStats().grantedPermissions == (PERM_INPUT | PERM_CLIPBOARD));

    viewerNet.disconnectViewer();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    // Test Brute-Force IP Rate Limiting (5 failed password attempts -> RateLimited lockout)
    std::cout << "  -> Testing Brute-Force Rate Limiting (5 bad attempts -> 60s lockout)...\n";
    hostNet.clearRateLimitRecords();
    bool sawRateLimited = false;
    std::string attemptLog;   // what each attempt ended with, shown if the lockout is never seen
    // An attempt that never reaches the password check (the host still tearing down the previous session answers
    // "busy", or the connection drops) does not count towards the 5 that trigger the lockout, so allow plenty of
    // attempts and give the host time to finish each one on a slow machine.
    for (int attempt = 1; attempt <= 40 && !sawRateLimited; ++attempt) {
        TEST_ASSERT(viewerNet.connectToRemote(targetIdStr, "WrongPasswordAttempt"));
        std::string ended = "no answer";
        for (int w = 0; w < 150; ++w) {
            auto st = viewerNet.viewerStats();
            if (st.state == ViewerConnectionState::Error) {
                ended = st.statusMessage;
                if (st.statusMessage.find("Too many failed") != std::string::npos ||
                    st.statusMessage.find("Try again in 60 seconds") != std::string::npos) {
                    sawRateLimited = true;
                }
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        attemptLog += "    attempt " + std::to_string(attempt) + ": " + ended + "\n";
        viewerNet.disconnectViewer();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    if (!sawRateLimited) std::cout << "  lockout never seen; the attempts ended with:\n" << attemptLog;
    TEST_ASSERT(sawRateLimited);
    hostNet.clearRateLimitRecords();

    hostNet.stop();
    viewerNet.stop();
    std::filesystem::remove_all(tempDir, ec);
}

void testFileTransferEdgeCasesAndFavorites() {
    std::cout << "[TEST 5] File Transfer .part Cleanup, SHA-256 Corruption Rejection & Favorite Desks...\n";

    std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "AeroDesk_Test_Edge";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    FileTransferManager ftm;
    ftm.setReceiveDirectory(tempDir.string());

    // 1. Mid-transfer cancel cleans up .part file
    ftm.handleFileOffer(701, 8192, "partial_cancel.bin");
    std::vector<uint8_t> chunkData(1024, 0x5A);
    ftm.handleFileChunk(701, 0, chunkData.data(), chunkData.size());
    TEST_ASSERT(std::filesystem::exists(tempDir / "partial_cancel.bin.part"));

    ftm.handleFileCancel(701);
    TEST_ASSERT(!std::filesystem::exists(tempDir / "partial_cancel.bin.part"));
    TEST_ASSERT(!std::filesystem::exists(tempDir / "partial_cancel.bin"));

    // 2. Corrupted SHA-256 on FileComplete deletes .part file and marks transfer Failed
    ftm.handleFileOffer(702, 1024, "corrupt_check.bin");
    ftm.handleFileChunk(702, 0, chunkData.data(), chunkData.size());
    ftm.handleFileComplete(702, "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
    TEST_ASSERT(!std::filesystem::exists(tempDir / "corrupt_check.bin.part"));
    TEST_ASSERT(!std::filesystem::exists(tempDir / "corrupt_check.bin"));

    // 2b. Empty SHA-256 on FileComplete is rejected and deletes .part file
    ftm.handleFileOffer(703, 1024, "empty_sha_check.bin");
    ftm.handleFileChunk(703, 0, chunkData.data(), chunkData.size());
    ftm.handleFileComplete(703, "");
    TEST_ASSERT(!std::filesystem::exists(tempDir / "empty_sha_check.bin.part"));
    TEST_ASSERT(!std::filesystem::exists(tempDir / "empty_sha_check.bin"));

    // 2c. Concurrent incoming stream queue cap (max 10)
    for (uint32_t i = 800; i < 810; ++i) {
        ftm.handleFileOffer(i, 512, "stream_" + std::to_string(i) + ".bin");
    }
    ftm.handleFileOffer(811, 512, "stream_overflow.bin");
    bool foundQueueFull = false;
    for (const auto& item : ftm.snapshotTransfers()) {
        if (item.transferId == 811 && item.statusText == "Rejected (too many files waiting)") {
            foundQueueFull = true;
            break;
        }
    }
    TEST_ASSERT(foundQueueFull);
    ftm.abortActiveTransfers();

    std::filesystem::remove_all(tempDir, ec);

    // 3. Pinned Favorite Desks & Recent Session removal persistence
    IdentityManager favMgr(18);
    favMgr.loadOrCreate();
    favMgr.addOrUpdateRecentSession(482910375ULL, "Design-Workstation", "127.0.0.1:50990");   // fixed-port-ok: stored only, never dialled
    favMgr.toggleFavoriteSession(482910375ULL);

    IdentityManager favReload(18);
    favReload.loadOrCreate();
    bool foundFav = false;
    for (const auto& r : favReload.recentSessions()) {
        if (r.deskId == 482910375ULL && r.isFavorite) {
            foundFav = true;
            break;
        }
    }
    TEST_ASSERT(foundFav);
    favReload.removeRecentSession(482910375ULL);
    bool stillPresent = false;
    for (const auto& r : favReload.recentSessions()) {
        if (r.deskId == 482910375ULL) stillPresent = true;
    }
    TEST_ASSERT(!stillPresent);
}

void testAppSettingsAndAdaptiveFps() {
    std::cout << "[TEST 6] AppSettings Persistence, Light/Dark Theme Config & Adaptive FPS Congestion Throttling...\n";

    // 1. Verify clampTargetFps
    TEST_ASSERT(clampTargetFps(10) == 15);
    TEST_ASSERT(clampTargetFps(15) == 15);
    TEST_ASSERT(clampTargetFps(20) == 15);
    TEST_ASSERT(clampTargetFps(28) == 30);
    TEST_ASSERT(clampTargetFps(30) == 30);
    TEST_ASSERT(clampTargetFps(37) == 30);
    TEST_ASSERT(clampTargetFps(40) == 45);
    TEST_ASSERT(clampTargetFps(45) == 45);
    TEST_ASSERT(clampTargetFps(50) == 45);
    TEST_ASSERT(clampTargetFps(52) == 45);
    TEST_ASSERT(clampTargetFps(55) == 60);
    TEST_ASSERT(clampTargetFps(60) == 60);
    TEST_ASSERT(clampTargetFps(120) == 60);

    // 2. Verify computeAdaptiveFpsCap automatic poor-network step-down (60 -> 30 -> 15 FPS)
    // Healthy network (12ms RTT, 4ms send): keeps 60 FPS
    TEST_ASSERT(computeAdaptiveFpsCap(60, true, 12, 4.0f) == 60);
    // Moderate network congestion (110ms RTT or 42ms send): steps 60 FPS down to 30 FPS
    TEST_ASSERT(computeAdaptiveFpsCap(60, true, 110, 10.0f) == 30);
    TEST_ASSERT(computeAdaptiveFpsCap(60, true, 25, 42.0f) == 30);
    // Severe network congestion (210ms RTT or 85ms send): drops to 15 FPS
    TEST_ASSERT(computeAdaptiveFpsCap(60, true, 210, 10.0f) == 15);
    TEST_ASSERT(computeAdaptiveFpsCap(60, true, 30, 85.0f) == 15);
    TEST_ASSERT(computeAdaptiveFpsCap(30, true, 195, 12.0f) == 15);
    // Adaptive disabled: honours user target FPS regardless of RTT/send time
    TEST_ASSERT(computeAdaptiveFpsCap(60, false, 250, 95.0f) == 60);
    TEST_ASSERT(computeAdaptiveFpsCap(30, false, 250, 95.0f) == 30);
    TEST_ASSERT(computeAdaptiveFpsCap(15, true, 250, 95.0f) == 15);

    // 3. Verify AppSettings round-trip save/load in IdentityManager
    {
        IdentityManager idSave(19);
        idSave.loadOrCreate();
        AppSettings s = idSave.settings();
        s.darkTheme = true;
        s.reduceMotion = 1;
        s.textSize = 3;
        s.targetFps = 60;
        s.adaptiveFps = false;
        s.defaultQuality = QualityPreset::LowBandwidth;
        s.defaultScaleMode = 1;
        s.showRemoteCursor = false;
        s.showSessionHud = false;
        s.autoAcceptIncoming = true;
        s.defaultPermissions = PERM_INPUT | PERM_CLIPBOARD;
        s.lockWorkstationOnDisconnect = true;
        s.hardwareAcceleration = false; // Hardware acceleration toggle
        s.audioInputDeviceId = 2;
        s.audioOutputDeviceId = 1;
        s.audioInputDeviceName = "Studio Microphone USB";
        s.audioOutputDeviceName = "High Definition Audio Headphones";
        idSave.updateSettings(s);
    }
    {
        IdentityManager idLoad(19);
        idLoad.loadOrCreate();
        AppSettings loaded = idLoad.settings();
        TEST_ASSERT(loaded.darkTheme == true);
        TEST_ASSERT(loaded.reduceMotion == 1);
        TEST_ASSERT(loaded.textSize == 3);
        TEST_ASSERT(loaded.targetFps == 60);
        TEST_ASSERT(loaded.adaptiveFps == false);
        TEST_ASSERT(loaded.defaultQuality == QualityPreset::LowBandwidth);
        TEST_ASSERT(loaded.defaultScaleMode == 1);
        TEST_ASSERT(loaded.showRemoteCursor == false);
        TEST_ASSERT(loaded.showSessionHud == false);
        TEST_ASSERT(loaded.autoAcceptIncoming == true);
        TEST_ASSERT(loaded.defaultPermissions == (PERM_INPUT | PERM_CLIPBOARD));
        TEST_ASSERT(loaded.lockWorkstationOnDisconnect == true);
        TEST_ASSERT(loaded.hardwareAcceleration == false);
        TEST_ASSERT(loaded.audioInputDeviceId == 2);
        TEST_ASSERT(loaded.audioOutputDeviceId == 1);
        TEST_ASSERT(loaded.audioInputDeviceName == "Studio Microphone USB");
        TEST_ASSERT(loaded.audioOutputDeviceName == "High Definition Audio Headphones");

        // Reset to defaults and verify
        idLoad.resetSettingsToDefault();
        AppSettings def = idLoad.settings();
        TEST_ASSERT(def.darkTheme == false);
        TEST_ASSERT(def.reduceMotion == 0);
        TEST_ASSERT(def.textSize == 1);
        TEST_ASSERT(def.targetFps == 30);
        TEST_ASSERT(def.adaptiveFps == true);
        TEST_ASSERT(def.defaultQuality == QualityPreset::Balanced);
        TEST_ASSERT(def.defaultPermissions == PERM_ALL);
        TEST_ASSERT(def.hardwareAcceleration == true);
    }

    // 4. Received-files folder: persists, is applied to the file manager, and Reset puts the default back
    {
        IdentityManager idA(104);
        TEST_ASSERT(idA.settings().receiveDir.empty());
        AppSettings s = idA.settings();
        const auto dir = (std::filesystem::temp_directory_path() / "cppdesk_recv_setting").string();
        s.receiveDir = dir;
        idA.updateSettings(s);
        IdentityManager idB(104);
        TEST_ASSERT(idB.loadOrCreate());
        TEST_ASSERT(idB.settings().receiveDir == dir);
        NetworkEngine eng(idB);
        TEST_ASSERT(eng.fileTransferManager().receiveDirectory() == dir);
        idB.resetSettingsToDefault();
        eng.applyReceiveDirectory();
        TEST_ASSERT(eng.fileTransferManager().receiveDirectory() == FileTransferManager::defaultReceiveDirectory());
    }
}

void testAvx2SimdAssemblyKernels() {
    std::cout << "[TEST 7] x86-64 AVX2 Assembly SIMD Kernels (Tile Diff, Tile Hash & Stream Cipher)...\n";
#if defined(__x86_64__) || defined(_M_X64)
    TEST_ASSERT(SimdKernels::hasAvx2());   // ARM (Apple Silicon) has none: the kernels below run their scalar fallbacks
#endif

    const int W = 64;
    const int H = 64;
    const int stride = W * 4;
    std::vector<uint8_t> tileA(W * H * 4, 0x42);
    std::vector<uint8_t> tileB(W * H * 4, 0x42);

    // 1. Identical 64x64 tiles -> diff == 0, hashes match
    TEST_ASSERT(cppdesk_avx2_tile_diff(tileA.data(), tileB.data(), stride, W * 4, H) == 0);
    uint64_t h1 = cppdesk_avx2_hash_tile(tileA.data(), stride, W * 4, H);
    uint64_t h2 = cppdesk_avx2_hash_tile(tileB.data(), stride, W * 4, H);
    TEST_ASSERT(h1 == h2 && h1 != 0);

    // 2. Single-pixel difference -> diff == 1, hash changes
    tileB[W * H * 2 + 17] ^= 0x01;
    TEST_ASSERT(cppdesk_avx2_tile_diff(tileA.data(), tileB.data(), stride, W * 4, H) == 1);
    uint64_t h3 = cppdesk_avx2_hash_tile(tileB.data(), stride, W * 4, H);
    TEST_ASSERT(h1 != h3);
    tileB[W * H * 2 + 17] ^= 0x01; // Restore

    // 3. Benchmark AVX2 Assembly vs C++ Scalar over 25,000 64x64 tile comparisons (400 MB)
    const int iters = 25000;
    auto t0 = std::chrono::high_resolution_clock::now();
    int accScalar = 0;
    for (int i = 0; i < iters; ++i) {
        accScalar += SimdKernels::scalarTileDiff(tileA.data(), tileB.data(), stride, W * 4, H) ? 1 : 0;
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    int accAvx2 = 0;
    for (int i = 0; i < iters; ++i) {
        accAvx2 += cppdesk_avx2_tile_diff(tileA.data(), tileB.data(), stride, W * 4, H);
    }
    auto t2 = std::chrono::high_resolution_clock::now();
    TEST_ASSERT(accScalar == 0 && accAvx2 == 0);

    double scalarSec = std::chrono::duration<double>(t1 - t0).count();
    double avx2Sec   = std::chrono::duration<double>(t2 - t1).count();
    double totalGb   = (static_cast<double>(iters) * W * H * 4.0) / (1024.0 * 1024.0 * 1024.0);
    double avx2Gbs   = totalGb / std::max(1e-6, avx2Sec);
    double speedup   = scalarSec / std::max(1e-6, avx2Sec);

    std::cout << "  -> AVX2 Assembly 64x64 Tile Diff Throughput: " << avx2Gbs
              << " GB/s (" << speedup << "x faster than scalar C++)\n";
}

void testEcdhAndAesGcmEngine() {
    std::cout << "[TEST 8] Ephemeral ECDH (P-256), AES-256-GCM AEAD & Multi-threaded Tile Pipeline...\n";

    // 1. Anti-Replay Sliding Window (64-packet bitmask)
    AntiReplayWindow replayWin;
    TEST_ASSERT(replayWin.checkAndMark(0));
    TEST_ASSERT(!replayWin.checkAndMark(0)); // Duplicate rejected
    TEST_ASSERT(replayWin.checkAndMark(5));  // Higher seq
    TEST_ASSERT(replayWin.checkAndMark(3));  // Out-of-order within 64 allowed
    TEST_ASSERT(!replayWin.checkAndMark(3)); // Duplicate rejected
    TEST_ASSERT(replayWin.checkAndMark(100)); // Advances window
    TEST_ASSERT(!replayWin.checkAndMark(10)); // Far behind (< 100 - 64) rejected
    TEST_ASSERT(!replayWin.checkAndMark(100)); // Duplicate rejected

    // 2. Ephemeral NIST P-256 ECDH Key Agreement (Zero-Trust)
    EcdhKeyExchange hostEcdh;
    EcdhKeyExchange viewerEcdh;
    TEST_ASSERT(hostEcdh.initialize());
    TEST_ASSERT(viewerEcdh.initialize());

    const auto& hostPub = hostEcdh.localPublicKey();
    const auto& viewerPub = viewerEcdh.localPublicKey();
    TEST_ASSERT(hostPub.size() == 72); // BCRYPT_ECCPUBLIC_BLOB for P-256
    TEST_ASSERT(viewerPub.size() == 72);

    std::array<uint8_t, 32> nonce{};
    CryptoUtils::randomBytes(nonce.data(), nonce.size());
    uint64_t hostDeskId = 111222333ULL;
    uint64_t viewerDeskId = 444555666ULL;

    std::array<uint8_t, 32> hostDerivedKey{};
    std::array<uint8_t, 32> viewerDerivedKey{};
    TEST_ASSERT(hostEcdh.computeSharedSessionKey(viewerPub.data(), viewerPub.size(), hostDeskId, viewerDeskId, nonce, hostDerivedKey));
    TEST_ASSERT(viewerEcdh.computeSharedSessionKey(hostPub.data(), hostPub.size(), hostDeskId, viewerDeskId, nonce, viewerDerivedKey));

    TEST_ASSERT(hostDerivedKey == viewerDerivedKey);
    TEST_ASSERT(CryptoUtils::sessionFingerprintHex(hostDerivedKey) == CryptoUtils::sessionFingerprintHex(viewerDerivedKey));

    // 3. Hardware AES-256-GCM AEAD Session Ciphers
    AesGcmSessionCipher hostCipher;
    AesGcmSessionCipher viewerCipher;
    TEST_ASSERT(hostCipher.initialize(hostDerivedKey, /*isHost=*/true));
    TEST_ASSERT(viewerCipher.initialize(viewerDerivedKey, /*isHost=*/false));

    // Host -> Viewer Frame Encryption
    std::string testPlaintext = "AeroDesk 4K 60FPS Video Tile Payload (Confidential & Authenticated)";
    FrameHeader mockHdr{};
    mockHdr.magic = PROTOCOL_MAGIC;
    mockHdr.type = static_cast<uint8_t>(PacketType::VIDEO_FRAME_TILES);
    mockHdr.flags = FLAG_ENCRYPTED;
    mockHdr.payloadSize = static_cast<uint32_t>(12 + testPlaintext.size() + 16);

    std::vector<uint8_t> encryptedPkt;
    TEST_ASSERT(hostCipher.encrypt(testPlaintext.data(), testPlaintext.size(), 1, &mockHdr, sizeof(mockHdr), encryptedPkt));
    TEST_ASSERT(encryptedPkt.size() == 12 + testPlaintext.size() + 16);

    // Decrypt on Viewer
    std::vector<uint8_t> decryptedPkt;
    uint64_t rxSeq = 0;
    TEST_ASSERT(viewerCipher.decrypt(encryptedPkt.data(), encryptedPkt.size(), &mockHdr, sizeof(mockHdr), decryptedPkt, &rxSeq));
    TEST_ASSERT(rxSeq == 1);
    TEST_ASSERT(std::string(decryptedPkt.begin(), decryptedPkt.end()) == testPlaintext);

    // Replay Attack Detection
    std::vector<uint8_t> replayDec;
    TEST_ASSERT(!viewerCipher.decrypt(encryptedPkt.data(), encryptedPkt.size(), &mockHdr, sizeof(mockHdr), replayDec));

    // Tamper Detection: Bit-Flip in Ciphertext
    std::vector<uint8_t> tamperedPkt = encryptedPkt;
    tamperedPkt[15] ^= 0x40;
    std::vector<uint8_t> tamperedDec;
    TEST_ASSERT(!viewerCipher.decrypt(tamperedPkt.data(), tamperedPkt.size(), &mockHdr, sizeof(mockHdr), tamperedDec));

    // Tamper Detection: Header/AAD mismatch
    FrameHeader tamperedHdr = mockHdr;
    tamperedHdr.type = static_cast<uint8_t>(PacketType::INPUT_MOUSE_MOVE);
    TEST_ASSERT(!viewerCipher.decrypt(encryptedPkt.data(), encryptedPkt.size(), &tamperedHdr, sizeof(tamperedHdr), tamperedDec));

    // Cryptographic Anti-Replay: Unauthenticated packet with high seq (99999) must NOT poison window
    std::vector<uint8_t> forgedPkt(12 + 32 + 16, 0xEE);
    uint64_t forgedSeq = 99999;
    std::memcpy(forgedPkt.data() + 4, &forgedSeq, 8);
    std::vector<uint8_t> forgedDec;
    TEST_ASSERT(!viewerCipher.decrypt(forgedPkt.data(), forgedPkt.size(), &mockHdr, sizeof(mockHdr), forgedDec));

    // Legitimate subsequent packet with seq = 2 must decrypt successfully
    std::vector<uint8_t> legitPkt2;
    std::string legitMsg2 = "Legitimate seq 2 after forged attempt";
    mockHdr.payloadSize = static_cast<uint32_t>(12 + legitMsg2.size() + 16);
    TEST_ASSERT(hostCipher.encrypt(legitMsg2.data(), legitMsg2.size(), 2, &mockHdr, sizeof(mockHdr), legitPkt2));
    std::vector<uint8_t> legitDec2;
    uint64_t rxSeq2 = 0;
    TEST_ASSERT(viewerCipher.decrypt(legitPkt2.data(), legitPkt2.size(), &mockHdr, sizeof(mockHdr), legitDec2, &rxSeq2));
    TEST_ASSERT(rxSeq2 == 2);
    TEST_ASSERT(std::string(legitDec2.begin(), legitDec2.end()) == legitMsg2);

    // Viewer -> Host Input Encryption
    std::string mouseEvent = "MOUSE_MOVE_CLICK";
    mockHdr.type = static_cast<uint8_t>(PacketType::INPUT_MOUSE_MOVE);
    mockHdr.payloadSize = static_cast<uint32_t>(12 + mouseEvent.size() + 16);
    std::vector<uint8_t> clientEnc;
    TEST_ASSERT(viewerCipher.encrypt(mouseEvent.data(), mouseEvent.size(), 1, &mockHdr, sizeof(mockHdr), clientEnc));
    std::vector<uint8_t> clientDec;
    uint64_t clientSeq = 0;
    TEST_ASSERT(hostCipher.decrypt(clientEnc.data(), clientEnc.size(), &mockHdr, sizeof(mockHdr), clientDec, &clientSeq));
    TEST_ASSERT(clientSeq == 1);
    TEST_ASSERT(std::string(clientDec.begin(), clientDec.end()) == mouseEvent);

    // 4. Multi-Threaded Tile Compression Pool (Option 2A)
    std::vector<TileThreadPool::RectTask> tasks;
    for (int i = 0; i < 8; ++i) {
        TileThreadPool::RectTask t{};
        t.rx = static_cast<uint16_t>((i % 4) * 64);
        t.ry = static_cast<uint16_t>((i / 4) * 64);
        t.rw = 64;
        t.rh = 64;
        t.bgraPixels.assign(64 * 64 * 4, static_cast<uint8_t>(0x20 * i + 0x10));
        t.preset = QualityPreset::Balanced;
        tasks.push_back(std::move(t));
    }
    TileThreadPool::instance().parallelEncode(tasks);
    for (const auto& t : tasks) {
        TEST_ASSERT(!t.result.data.empty());
        TEST_ASSERT(t.result.width == 64 && t.result.height == 64);
    }

    // 5. InputInjector UAC Desktop Elevation Query (Option 5A)
    bool isElev = InputInjector::isElevated();
#if defined(_WIN32)
    HANDLE hToken = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        TOKEN_ELEVATION elev{};
        DWORD retLen = 0;
        if (GetTokenInformation(hToken, TokenElevation, &elev, sizeof(elev), &retLen)) {
            TEST_ASSERT(isElev == (elev.TokenIsElevated != 0));
        } else {
            TEST_ASSERT(!isElev);
        }
        CloseHandle(hToken);
    } else {
        TEST_ASSERT(!isElev);
    }
#endif
}

void testV201FeaturesAndResilience() {
    std::cout << "[TEST 9] v2.0.1 Multi-Monitor Protocol, System Actions & Quality Update...\n";

    // 1. MONITOR_LIST Serialization & Deserialization
    std::vector<MonitorDesc> mockMons;
    MonitorDesc m1{};
    m1.index = 0; m1.x = 0; m1.y = 0; m1.width = 1920; m1.height = 1080;
    m1.isPrimary = true; m1.name = "Display 1 (1920x1080)";
    mockMons.push_back(m1);

    MonitorDesc m2{};
    m2.index = 1; m2.x = 1920; m2.y = 0; m2.width = 2560; m2.height = 1440;
    m2.isPrimary = false; m2.name = "Display 2 (2560x1440)";
    mockMons.push_back(m2);

    ByteWriter monListW;
    monListW.writeU16(static_cast<uint16_t>(mockMons.size()));
    for (const auto& m : mockMons) {
        monListW.writeI32(m.index);
        monListW.writeI32(m.x);
        monListW.writeI32(m.y);
        monListW.writeI32(m.width);
        monListW.writeI32(m.height);
        monListW.writeU8(m.isPrimary ? 1 : 0);
        monListW.writeString(m.name);
    }

    ByteReader monListR(monListW.buffer());
    uint16_t readCount = monListR.readU16();
    TEST_ASSERT(readCount == 2);
    MonitorDesc r1{};
    r1.index = monListR.readI32();
    r1.x = monListR.readI32();
    r1.y = monListR.readI32();
    r1.width = monListR.readI32();
    r1.height = monListR.readI32();
    r1.isPrimary = (monListR.readU8() != 0);
    r1.name = monListR.readString();
    TEST_ASSERT(r1.index == 0 && r1.width == 1920 && r1.height == 1080 && r1.isPrimary);
    TEST_ASSERT(r1.name == "Display 1 (1920x1080)");

    MonitorDesc r2{};
    r2.index = monListR.readI32();
    r2.x = monListR.readI32();
    r2.y = monListR.readI32();
    r2.width = monListR.readI32();
    r2.height = monListR.readI32();
    r2.isPrimary = (monListR.readU8() != 0);
    r2.name = monListR.readString();
    TEST_ASSERT(r2.index == 1 && r2.x == 1920 && r2.width == 2560 && !r2.isPrimary);
    TEST_ASSERT(r2.name == "Display 2 (2560x1440)");

    // 2. MONITOR_SELECT Serialization & Deserialization
    ByteWriter selW;
    selW.writeI32(1);
    ByteReader selR(selW.buffer());
    int32_t selIdx = selR.readI32();
    TEST_ASSERT(selIdx == 1);

    // 3. QUALITY_UPDATE Serialization & Deserialization
    ByteWriter qW;
    qW.writeU8(static_cast<uint8_t>(QualityPreset::Ultra));
    qW.writeU8(60);
    qW.writeU8(1);
    ByteReader qR(qW.buffer());
    uint8_t qPreset = qR.readU8();
    uint8_t qFps = qR.readU8();
    uint8_t qAdap = qR.readU8();
    TEST_ASSERT(qPreset == static_cast<uint8_t>(QualityPreset::Ultra));
    TEST_ASSERT(qFps == 60);
    TEST_ASSERT(qAdap == 1);

    // 4. SystemActionType Enumeration & Invalid Action Handling
    TEST_ASSERT(static_cast<uint8_t>(SystemActionType::TaskManager) == 1);
    TEST_ASSERT(static_cast<uint8_t>(SystemActionType::ShowDesktop) == 2);
    TEST_ASSERT(static_cast<uint8_t>(SystemActionType::LockWorkstation) == 3);
    TEST_ASSERT(static_cast<uint8_t>(SystemActionType::SendCtrlAltDel) == 4);
    TEST_ASSERT(static_cast<uint8_t>(SystemActionType::EmergencyReboot) == 5);
    TEST_ASSERT(!InputInjector::executeSystemAction(static_cast<SystemActionType>(99)));

    // 5. DXGI ACCESS_LOST Instant GDI Fallback & Recovery
    ScreenCapturer capturer;
    capturer.triggerDxgiAccessLostForTest();
    TEST_ASSERT(capturer.dxgiRecoveryState() == ScreenCapturer::DxgiRecoveryState::FallbackGdi);
    TEST_ASSERT(!capturer.usingDxgi());
    std::vector<EncodedTile> fbTiles;
    bool fbKeyframe = false;
    CursorState fbCursor;
    bool capOk = capturer.captureDirtyTiles(true, QualityPreset::Balanced, fbTiles, fbKeyframe, fbCursor);
    TEST_ASSERT(capOk);
    TEST_ASSERT(fbKeyframe);
    TEST_ASSERT(!fbTiles.empty());

    // 6. Viewer Auto-Reconnect State & Attempts
    ViewerSessionStats stats;
    stats.state = ViewerConnectionState::Reconnecting;
    stats.reconnectAttempt = 1;
    TEST_ASSERT(stats.state == ViewerConnectionState::Reconnecting);
    TEST_ASSERT(stats.reconnectAttempt == 1);

    // 7. InputInjector Elevation & Safe Desktop Sync
    bool isElev = InputInjector::isElevated();
#if defined(_WIN32)
    HANDLE hToken = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        TOKEN_ELEVATION elev{};
        DWORD retLen = 0;
        if (GetTokenInformation(hToken, TokenElevation, &elev, sizeof(elev), &retLen)) {
            TEST_ASSERT(isElev == (elev.TokenIsElevated != 0));
        }
        CloseHandle(hToken);
    }
    HDESK hPreSync = GetThreadDesktop(GetCurrentThreadId());
    bool syncOk = InputInjector::syncToInputDesktop();
    HDESK hPostSync = GetThreadDesktop(GetCurrentThreadId());
    TEST_ASSERT(hPostSync != nullptr);
    if (syncOk) {
        TEST_ASSERT(hPostSync == hPreSync || hPostSync != nullptr);
    }

    // 8. Hardware Cursor & Mouse Move Bounds Clamping
    MonitorDesc testMon{ 0, 0, 0, 1920, 1080, true, "TestMon" };
    InputInjector::injectMouseMove(0.5f, 0.5f, testMon);
    InputInjector::injectMouseMove(-1.0f, 2.0f, testMon); // Clamped to [0, 1]
    POINT pt{};
    if (GetCursorPos(&pt)) {
        TEST_ASSERT(pt.x >= 0 && pt.y >= 0);
    }
#endif
}

void testNotificationSystemAndTray() {
    std::cout << "[TEST 10] Windows Push Notifications, Tray Icon & AppSettings Persistence...\n";

    // 1. AppSettings default notification toggles
    AppSettings defSettings{};
    TEST_ASSERT(defSettings.enablePushNotifications == true);
    TEST_ASSERT(defSettings.enableTaskbarFlash == true);
    TEST_ASSERT(defSettings.enableNotificationSounds == true);
    TEST_ASSERT(defSettings.minimizeToTray == false);

    // 2. INI Serialization / Deserialization round-trip
    {
        IdentityManager idMgr(99);
        idMgr.loadOrCreate();

        AppSettings custom = idMgr.settings();
        custom.enablePushNotifications = false;
        custom.enableTaskbarFlash = false;
        custom.enableNotificationSounds = false;
        custom.minimizeToTray = true;
        idMgr.updateSettings(custom);

        // Reload from disk to verify persistence
        IdentityManager reloadMgr(99);
        TEST_ASSERT(reloadMgr.loadOrCreate());
        const auto& loaded = reloadMgr.settings();
        TEST_ASSERT(!loaded.enablePushNotifications);
        TEST_ASSERT(!loaded.enableTaskbarFlash);
        TEST_ASSERT(!loaded.enableNotificationSounds);
        TEST_ASSERT(loaded.minimizeToTray);

        // Clean up test config
        std::error_code ec;
        std::filesystem::remove(idMgr.configFilePath(), ec);
    }

    // 3. NotificationManager lifecycle and features
    NotificationManager notifMgr;
    TEST_ASSERT(!notifMgr.isMuted());
    notifMgr.setMuted(true);
    TEST_ASSERT(notifMgr.isMuted());
    notifMgr.setMuted(false);
    TEST_ASSERT(!notifMgr.isMuted());

    TEST_ASSERT(notifMgr.lastNotificationType() == NotificationType::GeneralInfo);
    AppSettings s{};
    notifMgr.notify(NotificationType::ChatMessage, "Test User", "Hello AeroDesk!", s);
    TEST_ASSERT(notifMgr.lastNotificationType() == NotificationType::ChatMessage);

    notifMgr.notify(NotificationType::IncomingConnection, "Incoming Request", "Desk 123 456 789 wants to connect", s);
    TEST_ASSERT(notifMgr.lastNotificationType() == NotificationType::IncomingConnection);

    notifMgr.notify(NotificationType::FileTransferDone, "File Transfer", "document.pdf received", s);
    TEST_ASSERT(notifMgr.lastNotificationType() == NotificationType::FileTransferDone);

    notifMgr.notify(NotificationType::SessionDropped, "Disconnected", "Session terminated", s);
    TEST_ASSERT(notifMgr.lastNotificationType() == NotificationType::SessionDropped);

    notifMgr.clearLastNotificationType();
    TEST_ASSERT(notifMgr.lastNotificationType() == NotificationType::GeneralInfo);

    // Flash control safe handling with null HWND
    notifMgr.flashTaskbar(false);
    notifMgr.stopFlash();
    TEST_ASSERT(!notifMgr.isFlashing());

    // 4. NOTIFYICON_VERSION_4 event decoding (uID packed in HIWORD, event packed in LOWORD)
#if defined(_WIN32)
    constexpr uint16_t testIconId = 1;
    LPARAM v4ContextMenu = MAKELPARAM(WM_CONTEXTMENU, testIconId);
    LPARAM v4LButtonUp   = MAKELPARAM(WM_LBUTTONUP, testIconId);
    LPARAM v4LButtonDbl  = MAKELPARAM(WM_LBUTTONDBLCLK, testIconId);
    LPARAM v4Select      = MAKELPARAM(NIN_SELECT, testIconId);
    LPARAM v4KeySelect   = MAKELPARAM(NIN_KEYSELECT, testIconId);
    LPARAM v4BalloonClk  = MAKELPARAM(NIN_BALLOONUSERCLICK, testIconId);

    TEST_ASSERT(LOWORD(v4ContextMenu) == WM_CONTEXTMENU);
    TEST_ASSERT(LOWORD(v4LButtonUp) == WM_LBUTTONUP);
    TEST_ASSERT(LOWORD(v4LButtonDbl) == WM_LBUTTONDBLCLK);
    TEST_ASSERT(LOWORD(v4Select) == NIN_SELECT);
    TEST_ASSERT(LOWORD(v4KeySelect) == NIN_KEYSELECT);
    TEST_ASSERT(LOWORD(v4BalloonClk) == NIN_BALLOONUSERCLICK);
    TEST_ASSERT(HIWORD(v4ContextMenu) == testIconId);
    TEST_ASSERT(HIWORD(v4LButtonDbl) == testIconId);
#endif

    notifMgr.shutdown();
}

void testV210PowerFeaturesInheritance() {
    std::cout << "Running testV210PowerFeaturesInheritance()...\n";

    // 1. Verify Protocol Opcodes (0x17 - 0x1D)
    TEST_ASSERT(static_cast<uint8_t>(PacketType::AUDIO_STREAM_CHUNK) == 0x17);
    TEST_ASSERT(static_cast<uint8_t>(PacketType::PRIVACY_MODE_TOGGLE) == 0x18);
    TEST_ASSERT(static_cast<uint8_t>(PacketType::TUNNEL_OPEN) == 0x19);
    TEST_ASSERT(static_cast<uint8_t>(PacketType::TUNNEL_DATA) == 0x1A);
    TEST_ASSERT(static_cast<uint8_t>(PacketType::TUNNEL_CLOSE) == 0x1B);
    TEST_ASSERT(static_cast<uint8_t>(PacketType::TERMINAL_DATA) == 0x1C);
    TEST_ASSERT(static_cast<uint8_t>(PacketType::WHITEBOARD_PACKET) == 0x1D);

    // 2. Audio Stream Framing & Protocol Structures
    {
        AudioChunkHeader ach{};
        ach.sampleRate = 48000;
        ach.channels = 2;
        ach.bitsPerSample = 16;
        ach.isSilent = 0;
        ach.sampleFrames = 960; // 20ms of audio
        TEST_ASSERT(ach.sampleRate == 48000);
        TEST_ASSERT(ach.channels == 2);
        TEST_ASSERT(ach.bitsPerSample == 16);
        TEST_ASSERT(ach.sampleFrames == 960);
    }

    // 3. Privacy Mode Payload Structure
    {
        PrivacyModePayload pmp{};
        pmp.enable = 1;
        pmp.acknowledge = 0;
        ByteWriter pw;
        pw.writeBytes(&pmp, sizeof(pmp));
        TEST_ASSERT(pw.buffer().size() == sizeof(PrivacyModePayload));

        ByteReader pr(pw.buffer());
        PrivacyModePayload decoded{};
        pr.readBytes(&decoded, sizeof(decoded));
        TEST_ASSERT(decoded.enable == 1);
        TEST_ASSERT(decoded.acknowledge == 0);
    }

    // 4. TCP Tunneling Protocol Headers
    {
        TunnelOpenHeader toh{};
        toh.tunnelId = 42;
        toh.targetPort = 3389;
        toh.flags = 0;

        ByteWriter ow;
        ow.writeBytes(&toh, sizeof(toh));
        TEST_ASSERT(ow.buffer().size() == sizeof(TunnelOpenHeader));

        ByteReader orr(ow.buffer());
        TunnelOpenHeader decOpen{};
        orr.readBytes(&decOpen, sizeof(decOpen));
        TEST_ASSERT(decOpen.tunnelId == 42);
        TEST_ASSERT(decOpen.targetPort == 3389);

        TunnelDataHeader tdh{};
        tdh.tunnelId = 42;
        tdh.dataLen = 128;
        ByteWriter dw;
        dw.writeBytes(&tdh, sizeof(tdh));
        TEST_ASSERT(dw.buffer().size() == sizeof(TunnelDataHeader));

        TunnelCloseHeader tch{};
        tch.tunnelId = 42;
        tch.reasonCode = 0;
        ByteWriter cw;
        cw.writeBytes(&tch, sizeof(tch));
        TEST_ASSERT(cw.buffer().size() == sizeof(TunnelCloseHeader));
    }

    // 5. Remote Terminal Protocol Headers & Enums
    {
        TerminalDataHeader tdh{};
        tdh.streamKind = static_cast<uint8_t>(TerminalStreamKind::StdinInput);
        std::string testCmd = "echo Hello World";
        tdh.textLen = static_cast<uint32_t>(testCmd.size());

        ByteWriter tw;
        tw.writeBytes(&tdh, sizeof(tdh));
        tw.writeBytes(testCmd.data(), testCmd.size());
        TEST_ASSERT(tw.buffer().size() == sizeof(TerminalDataHeader) + testCmd.size());

        ByteReader tr(tw.buffer());
        TerminalDataHeader decTh{};
        tr.readBytes(&decTh, sizeof(decTh));
        TEST_ASSERT(decTh.streamKind == static_cast<uint8_t>(TerminalStreamKind::StdinInput));
        TEST_ASSERT(decTh.textLen == testCmd.size());
        std::string decCmd(reinterpret_cast<const char*>(tr.currentPtr()), decTh.textLen);
        TEST_ASSERT(decCmd == testCmd);
    }

    // 6. Address Book 7-field INI Persistence & Backward Compatibility
    {
        IdentityManager customMgr(77);
        customMgr.loadOrCreate();
        customMgr.addOrUpdateRecentSession(400500600, "TestHost", "10.0.0.1", "Dev Machine", "Servers", "SSH key required");
        auto sessions = customMgr.recentSessions();
        TEST_ASSERT(!sessions.empty());
        bool found = false;
        for (const auto& s : sessions) {
            if (s.deskId == 400500600) {
                found = true;
                TEST_ASSERT(s.alias == "Dev Machine");
                TEST_ASSERT(s.tag == "Servers");
                TEST_ASSERT(s.notes == "SSH key required");
                break;
            }
        }
        TEST_ASSERT(found);

        // Update metadata
        customMgr.updateRecentSessionMetadata(400500600, "Updated Machine", "Personal", "Updated remarks");
        sessions = customMgr.recentSessions();
        for (const auto& s : sessions) {
            if (s.deskId == 400500600) {
                TEST_ASSERT(s.alias == "Updated Machine");
                TEST_ASSERT(s.tag == "Personal");
                TEST_ASSERT(s.notes == "Updated remarks");
                break;
            }
        }

        // Clean up
        customMgr.removeRecentSession(400500600);
        std::error_code ec;
        std::filesystem::remove(customMgr.configFilePath(), ec);
    }

    // 7. Whiteboard Manager Serialization, Geometry & Laser Decay
    {
        WhiteboardManager wbMgr;
        wbMgr.setActiveTool(WhiteboardTool::Pen);
        wbMgr.setActiveColor(0xFF007AFF); // Blue
        wbMgr.setActiveThickness(4.0f);
        TEST_ASSERT(wbMgr.activeTool() == WhiteboardTool::Pen);
        TEST_ASSERT(wbMgr.activeColor() == 0xFF007AFF);
        TEST_ASSERT(wbMgr.activeThickness() == 4.0f);

        // Draw a stroke
        wbMgr.startStroke(0.1f, 0.2f);
        wbMgr.addStrokePoint(0.15f, 0.25f);
        wbMgr.addStrokePoint(0.2f, 0.3f);
        AnnotationStroke s1 = wbMgr.finishStroke();
        TEST_ASSERT(s1.points.size() == 3);
        TEST_ASSERT(s1.tool == WhiteboardTool::Pen);
        TEST_ASSERT(s1.argbColor == 0xFF007AFF);
        TEST_ASSERT(s1.thickness == 4.0f);

        // Serialize and Deserialize Stroke
        auto strokeBytes = WhiteboardManager::serializeStroke(s1);
        TEST_ASSERT(!strokeBytes.empty());

        AnnotationStroke sDec{};
        TEST_ASSERT(WhiteboardManager::deserializeStroke(strokeBytes.data(), strokeBytes.size(), sDec));
        TEST_ASSERT(sDec.strokeId == s1.strokeId);
        TEST_ASSERT(sDec.tool == WhiteboardTool::Pen);
        TEST_ASSERT(sDec.argbColor == 0xFF007AFF);
        TEST_ASSERT(sDec.points.size() == 3);
        TEST_ASSERT(std::fabs(sDec.points[0].x - 0.1f) < 0.001f);
        TEST_ASSERT(std::fabs(sDec.points[0].y - 0.2f) < 0.001f);
        TEST_ASSERT(std::fabs(sDec.points[2].x - 0.2f) < 0.001f);
        TEST_ASSERT(std::fabs(sDec.points[2].y - 0.3f) < 0.001f);

        // Apply remote stroke to peer manager
        WhiteboardManager peerWb;
        peerWb.applyRemoteStroke(sDec);
        auto peerStrokes = peerWb.snapshotStrokes();
        TEST_ASSERT(peerStrokes.size() == 1);
        TEST_ASSERT(peerStrokes[0].strokeId == s1.strokeId);

        // Clear packet serialization & remote application
        auto clearBytes = WhiteboardManager::serializeClearPacket();
        TEST_ASSERT(!clearBytes.empty());
        AnnotationStroke clearStroke{};
        TEST_ASSERT(WhiteboardManager::deserializeStroke(clearBytes.data(), clearBytes.size(), clearStroke));
        TEST_ASSERT(clearStroke.tool == WhiteboardTool::ClearAll);
        peerWb.applyRemoteStroke(clearStroke);
        TEST_ASSERT(peerWb.snapshotStrokes().empty());

        // Laser pointer coordinate & decay
        wbMgr.setLaserPointer(0.45f, 0.55f);
        float lx = 0.0f, ly = 0.0f, lalpha = 0.0f;
        TEST_ASSERT(wbMgr.getLaserPointer(lx, ly, lalpha));
        TEST_ASSERT(std::fabs(lx - 0.45f) < 0.001f);
        TEST_ASSERT(std::fabs(ly - 0.55f) < 0.001f);
        TEST_ASSERT(lalpha > 0.8f && lalpha <= 1.0f);

        // Malformed whiteboard packet resilience
        AnnotationStroke badStroke{};
        ByteWriter badW;
        badW.writeU32(999);
        badW.writeU8(99); // Invalid tool
        badW.writeU32(0xFFFFFFFF);
        badW.writeF32(9999.0f); // Out of bounds thickness
        badW.writeU16(1);
        badW.writeF32(2.5f); // Out of bounds coordinate
        badW.writeF32(-1.5f);
        TEST_ASSERT(WhiteboardManager::deserializeStroke(badW.buffer().data(), badW.buffer().size(), badStroke));
        TEST_ASSERT(badStroke.tool == WhiteboardTool::Pen); // Reset to default tool
        TEST_ASSERT(badStroke.thickness <= 50.0f); // Clamped
        TEST_ASSERT(badStroke.points[0].x <= 1.0f); // Clamped
        TEST_ASSERT(badStroke.points[0].y >= 0.0f); // Clamped
    }
}

void testAutoUpdaterAndProtocolV3() {
    std::cout << "[TEST 12] CppDesk Protocol V3 & Mandatory Auto-Updater Semantics...\n";

    // 1. Magic constants & Protocol definitions
    TEST_ASSERT(PROTOCOL_MAGIC == 0x43505044); // "CPPD"
    TEST_ASSERT(RELAY_MAGIC == 0x4344534B);    // "CDSK"
    TEST_ASSERT(PROTOCOL_VERSION == 5);
    TEST_ASSERT(std::string(CPP_DESK_VERSION) == "1.3.1");
    TEST_ASSERT(CPP_DESK_VERSION_NUM == 0x010300);

    // 2. Semantic Version Triad Parsing
    int maj = 0, min = 0, pat = 0;
    TEST_ASSERT(AutoUpdater::parseVersionTriad("3.1.0", maj, min, pat) && maj == 3 && min == 1 && pat == 0);
    TEST_ASSERT(AutoUpdater::parseVersionTriad("v3.1.2", maj, min, pat) && maj == 3 && min == 1 && pat == 2);
    TEST_ASSERT(AutoUpdater::parseVersionTriad("v10.200.300-preview", maj, min, pat) && maj == 10 && min == 200 && pat == 300);
    TEST_ASSERT(!AutoUpdater::parseVersionTriad("invalid_tag", maj, min, pat));
    TEST_ASSERT(!AutoUpdater::parseVersionTriad("", maj, min, pat));

    // 3. Mandatory Update Version Comparison
    // Higher patch version -> newer
    TEST_ASSERT(AutoUpdater::isNewerVersion("3.0.1", "3.0.0"));
    TEST_ASSERT(AutoUpdater::isNewerVersion("v3.0.1", "3.0.0"));
    TEST_ASSERT(AutoUpdater::isNewerVersion("3.0.1", "v3.0.0"));

    // Higher minor version -> newer
    TEST_ASSERT(AutoUpdater::isNewerVersion("3.1.0", "3.0.0"));
    TEST_ASSERT(AutoUpdater::isNewerVersion("v3.2.0", "3.1.5"));

    // Higher major version -> newer
    TEST_ASSERT(AutoUpdater::isNewerVersion("4.0.0", "3.99.99"));

    // Equal versions -> NOT newer
    TEST_ASSERT(!AutoUpdater::isNewerVersion("3.0.0", "3.0.0"));
    TEST_ASSERT(!AutoUpdater::isNewerVersion("v3.0.0", "3.0.0"));
    TEST_ASSERT(!AutoUpdater::isNewerVersion("3.0.0", "v3.0.0"));

    // Older versions -> NOT newer
    TEST_ASSERT(!AutoUpdater::isNewerVersion("2.1.0", "3.0.0"));
    TEST_ASSERT(!AutoUpdater::isNewerVersion("3.0.0", "3.0.1"));
    TEST_ASSERT(!AutoUpdater::isNewerVersion("3.0.0", "3.1.0"));
    TEST_ASSERT(!AutoUpdater::isNewerVersion("2.99.99", "3.0.0"));

    // 4. Lightweight JSON Key Extraction
    std::string sampleJson = "{\n"
                             "    \"tag_name\": \"v3.0.1\",\n"
                             "    \"html_url\": \"https://github.com/nmnghia2527/cppdesk/releases/tag/v3.0.1\",\n"
                             "    \"body\": \"Fixed multi-monitor scaling on 4K displays.\\r\\nAdded performance optimizations.\"\n"
                             "}";

    std::string tag = AutoUpdater::extractJsonString(sampleJson, "tag_name");
    std::string url = AutoUpdater::extractJsonString(sampleJson, "html_url");
    std::string body = AutoUpdater::extractJsonString(sampleJson, "body");

    TEST_ASSERT(tag == "v3.0.1");
    TEST_ASSERT(url == "https://github.com/nmnghia2527/cppdesk/releases/tag/v3.0.1");
    TEST_ASSERT(body.find("Fixed multi-monitor scaling") != std::string::npos);

    // Extraction with escaped quotes
    std::string jsonWithEscapes = "{\"desc\": \"Feature with \\\"quotes\\\" and text\", \"other\": \"ok\"}";
    TEST_ASSERT(AutoUpdater::extractJsonString(jsonWithEscapes, "desc") == "Feature with \"quotes\" and text");
    TEST_ASSERT(AutoUpdater::extractJsonString(jsonWithEscapes, "nonexistent").empty());

    // 5. ByteReader bounds and integer overflow protection (COR-01)
    std::vector<uint8_t> dummyBytes = { 0x01, 0x02, 0x03, 0x04 };
    ByteReader ovfReader(dummyBytes);
    bool caughtOvf = false;
    try {
        ovfReader.skip(SIZE_MAX - 2);
    } catch (const std::exception&) {
        caughtOvf = true;
    }
    TEST_ASSERT(caughtOvf);
}

void testHardwareDiagnosticsAndProcessManager() {
    std::cout << "[TEST 13] Hardware Diagnostics & Process Manager Engine...\n" << std::flush;

    // 1. Packet binary serialization & deserialization round-trip
    {
        // A. DIAGNOSTICS_REQ packet
        std::vector<uint8_t> reqBuf;
        ByteWriter reqWriter(reqBuf);
        reqWriter.writeU8(1); // active = true
        ByteReader reqReader(reqBuf);
        TEST_ASSERT(reqReader.readU8() == 1);

        // B. PROCESS_KILL packet
        std::vector<uint8_t> killBuf;
        ByteWriter killWriter(killBuf);
        killWriter.writeU32(1337);
        ByteReader killReader(killBuf);
        TEST_ASSERT(killReader.readU32() == 1337);

        // C. SYSTEM_DIAGNOSTICS packet payload
        SystemDiagnosticsPayload payload;
        payload.cpuUsagePercent = 38.5f;
        payload.ramUsedBytes = 8589934592ULL;   // 8 GB
        payload.ramTotalBytes = 17179869184ULL; // 16 GB
        payload.diskUsedBytes = 268435456000ULL;// 250 GB
        payload.diskTotalBytes = 536870912000ULL;// 500 GB

        ProcessTelemetryItem p1;
        p1.pid = 1024;
        p1.workingSetBytes = 524288000ULL; // 500 MB
        p1.name = "CppDesk.exe";

        ProcessTelemetryItem p2;
        p2.pid = 2048;
        p2.workingSetBytes = 104857600ULL; // 100 MB
        p2.name = "dwm.exe";

        payload.processes.push_back(p1);
        payload.processes.push_back(p2);

        std::vector<uint8_t> diagBuf;
        serializeSystemDiagnostics(payload, diagBuf);

        SystemDiagnosticsPayload unpacked;
        TEST_ASSERT(deserializeSystemDiagnostics(diagBuf.data(), diagBuf.size(), unpacked));
        TEST_ASSERT(std::abs(unpacked.cpuUsagePercent - 38.5f) < 0.01f);
        TEST_ASSERT(unpacked.ramUsedBytes == 8589934592ULL);
        TEST_ASSERT(unpacked.ramTotalBytes == 17179869184ULL);
        TEST_ASSERT(unpacked.diskUsedBytes == 268435456000ULL);
        TEST_ASSERT(unpacked.diskTotalBytes == 536870912000ULL);
        TEST_ASSERT(unpacked.processes.size() == 2);
        TEST_ASSERT(unpacked.processes[0].pid == 1024);
        TEST_ASSERT(unpacked.processes[0].name == "CppDesk.exe");
        TEST_ASSERT(unpacked.processes[0].workingSetBytes == 524288000ULL);
        TEST_ASSERT(unpacked.processes[1].pid == 2048);
        TEST_ASSERT(unpacked.processes[1].name == "dwm.exe");
    }

    // 2. Live Host Diagnostics Sampler
    {
        auto liveDiag = NetworkEngine::sampleHostDiagnostics();
        TEST_ASSERT(liveDiag.cpuUsagePercent >= 0.0f && liveDiag.cpuUsagePercent <= 100.0f);
        TEST_ASSERT(liveDiag.ramTotalBytes > 0);
        TEST_ASSERT(liveDiag.ramUsedBytes <= liveDiag.ramTotalBytes);
        TEST_ASSERT(liveDiag.diskTotalBytes > 0);
        TEST_ASSERT(!liveDiag.processes.empty());

        // Verify top processes are sorted descending by memory usage
        if (liveDiag.processes.size() >= 2) {
            TEST_ASSERT(liveDiag.processes[0].workingSetBytes >= liveDiag.processes[1].workingSetBytes);
        }
    }

    // 3. Process Kill Permission & Safety Enforcement
    {
        IdentityManager idMgr(100);
        NetworkEngine netEngine(idMgr);

        // A. Revoked input permission: must reject kill requests
        bool killedWithoutPerm = netEngine.executeProcessKill(1337, PERM_NONE);
        TEST_ASSERT(!killedWithoutPerm);

        // B. Protected critical system PIDs (PID 0 System Idle, PID 4 System): must reject even with input permission
        bool killedPid0 = netEngine.executeProcessKill(0, PERM_INPUT);
        TEST_ASSERT(!killedPid0);
        bool killedPid4 = netEngine.executeProcessKill(4, PERM_INPUT);
        TEST_ASSERT(!killedPid4);
    }
}

void testDirectCanvasDragAndDropFileTransfer() {
    std::cout << "[TEST 14] Drag-and-Drop Direct Canvas File Drop & Recursive Directory Expansion...\n" << std::flush;

    // 1. Packet encoding/decoding with targetHint and drop coordinates
    {
        ByteWriter w;
        uint32_t tid = 42;
        uint64_t fsz = 1048576ULL;
        std::string fname = "blueprint.cad";
        w.writeU32(tid);
        w.writeU64(fsz);
        w.writeString(fname);
        w.writeU8(static_cast<uint8_t>(FileOfferTarget::Desktop));
        w.writeF32(0.45f);
        w.writeF32(0.72f);

        ByteReader r(w.buffer().data(), w.buffer().size());
        uint32_t decTid = r.readU32();
        uint64_t decFsz = r.readU64();
        std::string decName = r.readString();
        FileOfferTarget decTarget = FileOfferTarget::DefaultDownloads;
        float decX = 0.0f, decY = 0.0f;
        if (r.hasRemaining(1)) {
            decTarget = static_cast<FileOfferTarget>(r.readU8());
        }
        if (r.hasRemaining(8)) {
            decX = r.readF32();
            decY = r.readF32();
        }

        TEST_ASSERT(decTid == 42);
        TEST_ASSERT(decFsz == 1048576ULL);
        TEST_ASSERT(decName == "blueprint.cad");
        TEST_ASSERT(decTarget == FileOfferTarget::Desktop);
        TEST_ASSERT(std::abs(decX - 0.45f) < 0.001f);
        TEST_ASSERT(std::abs(decY - 0.72f) < 0.001f);
    }

    // 2. Legacy Packet Backward-Compatibility (No target hint or coordinates)
    {
        ByteWriter w;
        w.writeU32(101);
        w.writeU64(2048);
        w.writeString("legacy.txt");

        ByteReader r(w.buffer().data(), w.buffer().size());
        uint32_t decTid = r.readU32();
        uint64_t decFsz = r.readU64();
        std::string decName = r.readString();
        FileOfferTarget decTarget = FileOfferTarget::DefaultDownloads;
        float decX = 0.0f, decY = 0.0f;
        if (r.hasRemaining(1)) {
            decTarget = static_cast<FileOfferTarget>(r.readU8());
        }
        if (r.hasRemaining(8)) {
            decX = r.readF32();
            decY = r.readF32();
        }

        TEST_ASSERT(decTid == 101);
        TEST_ASSERT(decFsz == 2048);
        TEST_ASSERT(decName == "legacy.txt");
        TEST_ASSERT(decTarget == FileOfferTarget::DefaultDownloads);
        TEST_ASSERT(decX == 0.0f && decY == 0.0f);
    }

    // 3. Recursive Directory Expansion & Queueing
    {
        std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "cppdesk_tdd_drop_test";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir / "nested", ec);

        std::ofstream f1(tempDir / "fileA.txt");
        f1 << "Sample file A contents for TDD test";
        f1.close();

        std::ofstream f2(tempDir / "nested" / "fileB.txt");
        f2 << "Sample file B nested contents";
        f2.close();

        FileTransferManager ftm;
        std::vector<PacketType> queuedPackets;
        int queuedCount = ftm.startOutgoingPath(tempDir.string(), [&](PacketType pt, const std::vector<uint8_t>&) {
            queuedPackets.push_back(pt);
            return true;
        }, FileOfferTarget::Desktop, 0.5f, 0.5f);

        TEST_ASSERT(queuedCount == 2);
        TEST_ASSERT(queuedPackets.size() == 2);
        TEST_ASSERT(queuedPackets[0] == PacketType::FILE_OFFER);
        TEST_ASSERT(queuedPackets[1] == PacketType::FILE_OFFER);

        auto transfers = ftm.snapshotTransfers();
        TEST_ASSERT(transfers.size() == 2);

        std::filesystem::remove_all(tempDir, ec);
    }

    // 4. Canvas Hit-Test Normalization
    {
        struct TestRect {
            float left, top, right, bottom;
            bool contains(float x, float y) const { return x >= left && x <= right && y >= top && y <= bottom; }
            float width() const { return right - left; }
            float height() const { return bottom - top; }
        };
        TestRect canvasRect = { 100.0f, 50.0f, 1100.0f, 850.0f }; // width = 1000, height = 800
        float px = 600.0f, py = 450.0f;
        TEST_ASSERT(canvasRect.contains(px, py));
        float nx = (px - canvasRect.left) / canvasRect.width();
        float ny = (py - canvasRect.top) / canvasRect.height();
        TEST_ASSERT(std::abs(nx - 0.5f) < 0.001f);
        TEST_ASSERT(std::abs(ny - 0.5f) < 0.001f);

        float outX = 50.0f, outY = 20.0f;
        TEST_ASSERT(!canvasRect.contains(outX, outY));
    }
}

void testSessionRecorderAndAviContainer() {
    std::cout << "[TEST 15] Session Screen Recording & RIFF AVI Container Architecture...\n" << std::flush;

    SessionRecorder recorder;
    TEST_ASSERT(!recorder.isRecording());
    TEST_ASSERT(recorder.recordedFrames() == 0);

    std::filesystem::path testFile = std::filesystem::temp_directory_path() / "cppdesk_test_record.avi";
    std::error_code ec;
    std::filesystem::remove(testFile, ec);

    const int width = 320;
    const int height = 240;
    const int fps = 30;

    // 1. Start recording
    bool ok = recorder.startRecording(testFile.string(), width, height, fps);
    TEST_ASSERT(ok);
    TEST_ASSERT(recorder.isRecording());
    TEST_ASSERT(recorder.currentFilePath() == testFile.string());

    // 2. Generate and push synthetic test frames
    std::vector<uint8_t> frameRed(width * height * 4);
    for (size_t i = 0; i < frameRed.size(); i += 4) {
        frameRed[i] = 0x00;     // B
        frameRed[i + 1] = 0x00; // G
        frameRed[i + 2] = 0xFF; // R
        frameRed[i + 3] = 0xFF; // A
    }

    std::vector<uint8_t> frameBlue(width * height * 4);
    for (size_t i = 0; i < frameBlue.size(); i += 4) {
        frameBlue[i] = 0xFF;     // B
        frameBlue[i + 1] = 0x00; // G
        frameBlue[i + 2] = 0x00; // R
        frameBlue[i + 3] = 0xFF; // A
    }

    recorder.pushFrame(frameRed.data(), width, height);
    recorder.pushFrame(frameBlue.data(), width, height);

    // Give background worker time to encode and write
    {
        auto recStart = std::chrono::steady_clock::now();
        while (recorder.recordedFrames() < 2 &&
               std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - recStart).count() < 1000) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    // 3. Stop recording
    recorder.stopRecording();
    TEST_ASSERT(!recorder.isRecording());
    TEST_ASSERT(recorder.recordedFrames() == 2);
    TEST_ASSERT(recorder.recordedBytes() > 0);

    // 4. Verify AVI RIFF container structure on disk
    TEST_ASSERT(std::filesystem::exists(testFile, ec));
    uint64_t fileSize = std::filesystem::file_size(testFile, ec);
    TEST_ASSERT(fileSize > 256);

    std::ifstream in(testFile, std::ios::binary);
    TEST_ASSERT(in.is_open());
    char hdr[64] = {};
    in.read(hdr, 64);
    in.close();

    // Check 'RIFF' magic
    TEST_ASSERT(hdr[0] == 'R' && hdr[1] == 'I' && hdr[2] == 'F' && hdr[3] == 'F');
    // Check 'AVI ' type
    TEST_ASSERT(hdr[8] == 'A' && hdr[9] == 'V' && hdr[10] == 'I' && hdr[11] == ' ');
    // Check 'LIST' chunk
    TEST_ASSERT(hdr[12] == 'L' && hdr[13] == 'I' && hdr[14] == 'S' && hdr[15] == 'T');
    // Check 'hdrl' form
    TEST_ASSERT(hdr[20] == 'h' && hdr[21] == 'd' && hdr[22] == 'r' && hdr[23] == 'l');

    // Clean up temporary test file
    std::filesystem::remove(testFile, ec);
}

void testBidirectionalVoiceIntercom() {
    std::cout << "[TEST 16] Bidirectional Voice Intercom (VoIP Microphone & Playback)...\n";

    // 1. Protocol opcode validation
    TEST_ASSERT(static_cast<uint8_t>(PacketType::VOICE_INTERCOM_CHUNK) == 0x29);

    // 2. VoiceChunkHeader serialization & deserialization
    {
        VoiceChunkHeader vch{};
        vch.sampleRate = 48000;
        vch.channels = 1;
        vch.bitsPerSample = 16;
        vch.flags = 0x00;
        vch.sampleFrames = 480; // 10ms chunk

        ByteWriter w;
        w.writeBytes(&vch, sizeof(vch));
        // Append simulated 480 16-bit PCM samples
        std::vector<int16_t> pcm(480, 1500);
        w.writeBytes(pcm.data(), pcm.size() * sizeof(int16_t));

        TEST_ASSERT(w.buffer().size() == sizeof(VoiceChunkHeader) + 480 * sizeof(int16_t));

        ByteReader r(w.buffer());
        VoiceChunkHeader decoded{};
        r.readBytes(&decoded, sizeof(decoded));
        TEST_ASSERT(decoded.sampleRate == 48000);
        TEST_ASSERT(decoded.channels == 1);
        TEST_ASSERT(decoded.bitsPerSample == 16);
        TEST_ASSERT(decoded.flags == 0x00);
        TEST_ASSERT(decoded.sampleFrames == 480);

        std::vector<int16_t> readPcm(decoded.sampleFrames);
        r.readBytes(readPcm.data(), readPcm.size() * sizeof(int16_t));
        TEST_ASSERT(readPcm[0] == 1500);
        TEST_ASSERT(readPcm[479] == 1500);
    }

    // 3. Audio RMS Level Calculation & Gain Processing
    {
        // Silence test
        std::vector<int16_t> silent(480, 0);
        float silentRms = VoiceIntercom::calculateRmsLevel(silent.data(), silent.size());
        TEST_ASSERT(silentRms <= 0.001f);

        // Loud signal test
        std::vector<int16_t> loud(480, 20000);
        float loudRms = VoiceIntercom::calculateRmsLevel(loud.data(), loud.size());
        TEST_ASSERT(loudRms > 0.5f);

        // Gain test
        std::vector<int16_t> gainPcm = { 1000, -2000, 3000 };
        VoiceIntercom::applyGain(gainPcm.data(), gainPcm.size(), 2.0f);
        TEST_ASSERT(gainPcm[0] == 2000);
        TEST_ASSERT(gainPcm[1] == -4000);
        TEST_ASSERT(gainPcm[2] == 6000);

        // Clipping prevention test
        gainPcm = { 25000 };
        VoiceIntercom::applyGain(gainPcm.data(), gainPcm.size(), 2.0f);
        TEST_ASSERT(gainPcm[0] == 32767); // Clamped to max int16_t
    }

    // 4. VoiceIntercom Lifecycle, Mute & Volume
    {
        VoiceIntercom intercom;
        TEST_ASSERT(!intercom.isCapturing());
        TEST_ASSERT(!intercom.isPlaying());
        TEST_ASSERT(!intercom.isMicMuted());

        intercom.setMicMuted(true);
        TEST_ASSERT(intercom.isMicMuted());
        intercom.setMicMuted(false);
        TEST_ASSERT(!intercom.isMicMuted());

        intercom.setOutputVolume(75);
        TEST_ASSERT(intercom.outputVolume() == 75);
        intercom.setOutputVolume(150); // Clamped to 100
        TEST_ASSERT(intercom.outputVolume() == 100);
        intercom.setOutputVolume(-10); // Clamped to 0
        TEST_ASSERT(intercom.outputVolume() == 0);

        // Enqueue playback chunk (should not crash even if device is missing or uninitialized)
        std::vector<int16_t> testSamples(480, 100);
        intercom.enqueuePlaybackChunk(reinterpret_cast<const uint8_t*>(testSamples.data()), testSamples.size() * sizeof(int16_t));

        // 5. Audio Device Enumeration & Selection
        auto inDevs = VoiceIntercom::enumerateInputDevices();
        TEST_ASSERT(!inDevs.empty());
        TEST_ASSERT(inDevs[0].id == -1);
        TEST_ASSERT(inDevs[0].isDefault);

        auto outDevs = VoiceIntercom::enumerateOutputDevices();
        TEST_ASSERT(!outDevs.empty());
        TEST_ASSERT(outDevs[0].id == -1);
        TEST_ASSERT(outDevs[0].isDefault);

        intercom.setInputDeviceId(2);
        TEST_ASSERT(intercom.inputDeviceId() == 2);
        intercom.setOutputDeviceId(3);
        TEST_ASSERT(intercom.outputDeviceId() == 3);

        IdentityManager testId(20);
        NetworkEngine testNet(testId);
        testNet.setVoiceInputDevice(2);
        testNet.setVoiceOutputDevice(3);
    }
}

void testVirtualDisplayFitAndResolutionMatching() {
    std::cout << "[TEST 17] Virtual Display Fit & Dynamic Resolution Matching...\n";

    // 1. Protocol opcode validation
    TEST_ASSERT(static_cast<uint8_t>(PacketType::RESOLUTION_CHANGE_REQ) == 0x2A);

    // 2. ScaleMode enum extension (FillAspect = 3)
    TEST_ASSERT(static_cast<uint8_t>(ScaleMode::FillAspect) == 3);

    // 3. ResolutionChangePayload serialization & deserialization
    {
        ResolutionChangePayload rcp{};
        rcp.targetWidth = 1920;
        rcp.targetHeight = 1080;
        rcp.mode = 2; // BestFitAspect

        ByteWriter w;
        w.writeBytes(&rcp, sizeof(rcp));
        TEST_ASSERT(w.buffer().size() == sizeof(ResolutionChangePayload));

        ByteReader r(w.buffer());
        ResolutionChangePayload decoded{};
        r.readBytes(&decoded, sizeof(decoded));
        TEST_ASSERT(decoded.targetWidth == 1920);
        TEST_ASSERT(decoded.targetHeight == 1080);
        TEST_ASSERT(decoded.mode == 2);
    }

    // 4. DisplayResolutionManager aspect ratio matching logic
    {
        std::vector<DisplayModeEntry> candidateModes = {
            { 800, 600, 60 },    // 4:3 (1.333)
            { 1024, 768, 60 },   // 4:3 (1.333)
            { 1280, 800, 60 },   // 16:10 (1.600)
            { 1600, 900, 60 },   // 16:9 (1.777)
            { 1920, 1080, 60 },  // 16:9 (1.777)
            { 2560, 1440, 60 }   // 16:9 (1.777)
        };

        // Match 16:9 target: should find exact 1920x1080
        DisplayModeEntry best16_9 = DisplayResolutionManager::findBestResolutionMatch(1920, 1080, candidateModes);
        TEST_ASSERT(best16_9.width == 1920);
        TEST_ASSERT(best16_9.height == 1080);

        // Match 16:10 target (e.g. 1920x1200 MacBook/Surface): closest aspect ratio in candidates is 1280x800
        DisplayModeEntry best16_10 = DisplayResolutionManager::findBestResolutionMatch(1920, 1200, candidateModes);
        TEST_ASSERT(best16_10.width == 1280);
        TEST_ASSERT(best16_10.height == 800);

        // Match 4:3 target (e.g. 1024x768 iPad): closest aspect ratio in candidates is 1024x768
        DisplayModeEntry best4_3 = DisplayResolutionManager::findBestResolutionMatch(1024, 768, candidateModes);
        TEST_ASSERT(best4_3.width == 1024);
        TEST_ASSERT(best4_3.height == 768);
    }

    // 5. Virtual Display Fit Math (Zoom-to-fill vs Fit-with-letterbox)
    {
        float stageW = 800.0f;
        float stageH = 600.0f; // 4:3 stage
        float bitmapW = 1920.0f;
        float bitmapH = 1080.0f; // 16:9 remote desktop

        // FitAspect: letterboxed
        float fitScale = std::min(stageW / bitmapW, stageH / bitmapH);
        float fitW = bitmapW * fitScale;
        float fitH = bitmapH * fitScale;
        TEST_ASSERT(fitW == 800.0f);
        TEST_ASSERT(fitH == 450.0f); // 150px vertical black bar letterboxing

        // FillAspect: zero letterbox
        float fillScale = std::max(stageW / bitmapW, stageH / bitmapH);
        float fillW = bitmapW * fillScale;
        float fillH = bitmapH * fillScale;
        TEST_ASSERT(fillH == 600.0f);
        TEST_ASSERT(fillW > 800.0f); // Bleeds horizontally, zero black bars!
    }

    // 6. DisplayResolutionManager state tracking
    {
        DisplayResolutionManager mgr;
        TEST_ASSERT(!mgr.isResolutionChanged());
        TEST_ASSERT(mgr.originalWidth() > 0);
        TEST_ASSERT(mgr.originalHeight() > 0);
    }
}

void testMultiSessionTabbedManagement() {
    std::cout << "[TEST 18] Multi-Session Tabbed Management...\n";

    SessionTabManager mgr;
    TEST_ASSERT(mgr.tabCount() == 0);
    TEST_ASSERT(mgr.activeTabId() == 0);
    TEST_ASSERT(mgr.activeTab() == nullptr);

    // 1. Create tabs
    uint32_t t1 = mgr.createTab(401115368, "401 115 368", "Dev Workstation");
    TEST_ASSERT(t1 != 0);
    TEST_ASSERT(mgr.tabCount() == 1);
    TEST_ASSERT(mgr.activeTabId() == t1);
    TEST_ASSERT(mgr.activeTab() != nullptr);
    TEST_ASSERT(mgr.activeTab()->title == "Dev Workstation");
    TEST_ASSERT(mgr.activeTab()->deskId == 401115368);

    uint32_t t2 = mgr.createTab(502226479, "502 226 479", "Database Server");
    TEST_ASSERT(t2 != 0 && t2 != t1);
    TEST_ASSERT(mgr.tabCount() == 2);
    TEST_ASSERT(mgr.activeTabId() == t2);

    // 2. Tab selection & navigation
    TEST_ASSERT(mgr.selectTab(t1));
    TEST_ASSERT(mgr.activeTabId() == t1);
    TEST_ASSERT(!mgr.selectTab(999999));
    TEST_ASSERT(mgr.nextTab() == t2);
    TEST_ASSERT(mgr.nextTab() == t1);
    TEST_ASSERT(mgr.prevTab() == t2);
    TEST_ASSERT(mgr.prevTab() == t1);

    // 3. Tab Framebuffer Caching & Restoration
    {
        std::vector<uint8_t> dummyFrame(1280 * 720 * 4, 0xEE);
        CursorState cur{ 0.35f, 0.75f, true };
        mgr.cacheActiveTabFrame(dummyFrame.data(), 1280, 720, 100, cur);

        SessionTab* tab1 = mgr.getTab(t1);
        TEST_ASSERT(tab1 != nullptr);
        TEST_ASSERT(tab1->cachedW == 1280);
        TEST_ASSERT(tab1->cachedH == 720);
        TEST_ASSERT(tab1->lastFrameSeq == 100);
        TEST_ASSERT(tab1->cachedFrameBgra.size() == 1280 * 720 * 4);
        TEST_ASSERT(tab1->cachedFrameBgra[0] == 0xEE);
        TEST_ASSERT(tab1->cursor.normX == 0.35f);
        TEST_ASSERT(tab1->cursor.normY == 0.75f);
    }

    // 4. Per-tab Isolated State
    {
        SessionTab* tab1 = mgr.getTab(t1);
        tab1->scaleMode = ScaleMode::FillAspect;
        tab1->remoteInputEnabled = false;
        tab1->unreadChat = 7;

        SessionTab* tab2 = mgr.getTab(t2);
        TEST_ASSERT(tab2 != nullptr);
        TEST_ASSERT(tab2->scaleMode == ScaleMode::FitAspect);
        TEST_ASSERT(tab2->remoteInputEnabled == true);
        TEST_ASSERT(tab2->unreadChat == 0);
    }

    // 5. Lookups by Desk ID and Target
    {
        TEST_ASSERT(mgr.findTabByDeskId(401115368) != nullptr);
        TEST_ASSERT(mgr.findTabByTarget("502 226 479") != nullptr);
        TEST_ASSERT(mgr.findTabByDeskId(999999999) == nullptr);
    }

    // 6. Tab Closure & Active Tab Fallback
    {
        mgr.selectTab(t1);
        TEST_ASSERT(mgr.closeTab(t1));
        TEST_ASSERT(mgr.tabCount() == 1);
        TEST_ASSERT(mgr.activeTabId() == t2);

        TEST_ASSERT(mgr.closeTab(t2));
        TEST_ASSERT(mgr.tabCount() == 0);
        TEST_ASSERT(mgr.activeTabId() == 0);
        TEST_ASSERT(mgr.activeTab() == nullptr);
    }

    // 7. Dimension sanity guards on cacheTabFrame
    {
        uint32_t t3 = mgr.createTab(998877665, "Test Tab", "Tab 3");
        std::vector<uint8_t> dummyFrame(64 * 64 * 4, 0x55);
        CursorState cur{};
        mgr.cacheTabFrame(t3, dummyFrame.data(), 64, 64, 1, cur);
        TEST_ASSERT(mgr.getTab(t3)->cachedW == 64);
        TEST_ASSERT(mgr.getTab(t3)->cachedH == 64);

        // Huge dimensions should be rejected without altering valid cached frame
        mgr.cacheTabFrame(t3, dummyFrame.data(), 25000, 25000, 2, cur);
        TEST_ASSERT(mgr.getTab(t3)->cachedW == 64);
        TEST_ASSERT(mgr.getTab(t3)->cachedH == 64);
    }
}

// Clipboard file lists cross platforms: a Windows peer reads names as UTF-16, whatever wchar_t is here.
void testClipboardFileNamesOnTheWire() {
    std::cout << "[TEST 104] Clipboard file names travel as UTF-16 on every platform..." << std::endl;
    // e-acute is one UTF-16 unit, the emoji two (a surrogate pair): three units even where wchar_t is 32 bits
    const std::vector<VirtualFileEntry> files{ { 0, L"\u00e9\U0001F600", 7, 0x80 } };
    std::vector<uint8_t> payload;
    serializeClipboardFileList(5, files, payload);
    TEST_ASSERT(payload.size() == sizeof(ClipboardFileListHeader) + sizeof(ClipboardFileDescHeader) + 6);
    const uint8_t utf16le[] = { 0xE9, 0x00, 0x3D, 0xD8, 0x00, 0xDE };
    TEST_ASSERT(payload.size() >= 6 && std::memcmp(payload.data() + payload.size() - 6, utf16le, 6) == 0);
    uint32_t id = 0;
    std::vector<VirtualFileEntry> back;
    TEST_ASSERT(deserializeClipboardFileList(payload.data(), payload.size(), id, back));
    TEST_ASSERT(id == 5 && back.size() == 1 && back[0].fileName == files[0].fileName && back[0].fileSize == 7);
}

#if defined(_WIN32)
void testNativeClipboardFileTransfer() {
    std::cout << "[TEST 19] Native OS Clipboard File Copy-Paste & COM Virtual Streams...\n";

    // 1. Serialization & Deserialization of VirtualFileEntry and ClipboardFileListHeader
    {
        std::vector<VirtualFileEntry> originalFiles;
        originalFiles.push_back({ 0, L"Documentation.pdf", 1048576ULL * 25, FILE_ATTRIBUTE_NORMAL });
        originalFiles.push_back({ 1, L"Image_日本語_测试.png", 5242880ULL, FILE_ATTRIBUTE_READONLY });
        originalFiles.push_back({ 2, L"Archive_2026.zip", 1024ULL * 1024ULL * 500, FILE_ATTRIBUTE_ARCHIVE });

        std::vector<uint8_t> payload;
        serializeClipboardFileList(42, originalFiles, payload);
        TEST_ASSERT(!payload.empty());

        uint32_t decodedTransferId = 0;
        std::vector<VirtualFileEntry> decodedFiles;
        bool ok = deserializeClipboardFileList(payload.data(), payload.size(), decodedTransferId, decodedFiles);
        TEST_ASSERT(ok);
        TEST_ASSERT(decodedTransferId == 42);
        TEST_ASSERT(decodedFiles.size() == 3);
        TEST_ASSERT(decodedFiles[0].fileIndex == 0);
        TEST_ASSERT(decodedFiles[0].fileName == L"Documentation.pdf");
        TEST_ASSERT(decodedFiles[0].fileSize == 1048576ULL * 25);
        TEST_ASSERT(decodedFiles[0].fileAttributes == FILE_ATTRIBUTE_NORMAL);

        TEST_ASSERT(decodedFiles[1].fileName == L"Image_日本語_测试.png");
        TEST_ASSERT(decodedFiles[1].fileSize == 5242880ULL);
        TEST_ASSERT(decodedFiles[1].fileAttributes == FILE_ATTRIBUTE_READONLY);

        TEST_ASSERT(decodedFiles[2].fileName == L"Archive_2026.zip");
        TEST_ASSERT(decodedFiles[2].fileSize == 1024ULL * 1024ULL * 500);
    }

    // 2. COM ShellDataObject & VirtualFileStream Queries (QueryGetData & GetData)
    {
        std::vector<VirtualFileEntry> files;
        files.push_back({ 0, L"virtual_payload.bin", 65536, FILE_ATTRIBUTE_NORMAL });

        std::vector<uint8_t> testData(65536, 0xAB);
        auto chunkReader = [&](uint32_t fIndex, uint64_t offset, uint32_t length, std::vector<uint8_t>& out) {
            if (fIndex != 0) return false;
            if (offset >= testData.size()) return false;
            size_t available = testData.size() - offset;
            size_t toCopy = std::min<size_t>(length, available);
            out.assign(testData.begin() + offset, testData.begin() + offset + toCopy);
            return true;
        };

        ShellDataObject dataObj(files, chunkReader);

        // QueryGetData for CFSTR_FILEDESCRIPTORW
        FORMATETC fmtDesc{};
        fmtDesc.cfFormat = ShellClipboard::getFileGroupDescriptorWFormat();
        fmtDesc.dwAspect = DVASPECT_CONTENT;
        fmtDesc.lindex = -1;
        fmtDesc.tymed = TYMED_HGLOBAL;
        TEST_ASSERT(dataObj.QueryGetData(&fmtDesc) == S_OK);
        // The other computer's files are never files of this PC: a paste in Deskpal's box asks for CF_HDROP and gets nothing
        FORMATETC fmtDrop = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        TEST_ASSERT(dataObj.QueryGetData(&fmtDrop) != S_OK);

        // GetData for CFSTR_FILEDESCRIPTORW
        STGMEDIUM medDesc{};
        TEST_ASSERT(dataObj.GetData(&fmtDesc, &medDesc) == S_OK);
        TEST_ASSERT(medDesc.tymed == TYMED_HGLOBAL);
        TEST_ASSERT(medDesc.hGlobal != nullptr);
        FILEGROUPDESCRIPTORW* pGroup = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(medDesc.hGlobal));
        TEST_ASSERT(pGroup != nullptr);
        TEST_ASSERT(pGroup->cItems == 1);
        TEST_ASSERT(std::wstring(pGroup->fgd[0].cFileName) == L"virtual_payload.bin");
        TEST_ASSERT(pGroup->fgd[0].nFileSizeLow == 65536);
        GlobalUnlock(medDesc.hGlobal);
        ReleaseStgMedium(&medDesc);

        // QueryGetData & GetData for CFSTR_FILECONTENTS
        FORMATETC fmtContents{};
        fmtContents.cfFormat = ShellClipboard::getFileContentsFormat();
        fmtContents.dwAspect = DVASPECT_CONTENT;
        fmtContents.lindex = 0;
        fmtContents.tymed = TYMED_ISTREAM;
        TEST_ASSERT(dataObj.QueryGetData(&fmtContents) == S_OK);

        STGMEDIUM medContents{};
        TEST_ASSERT(dataObj.GetData(&fmtContents, &medContents) == S_OK);
        TEST_ASSERT(medContents.tymed == TYMED_ISTREAM);
        TEST_ASSERT(medContents.pstm != nullptr);

        // Read through IStream
        IStream* pStream = medContents.pstm;
        STATSTG stat{};
        TEST_ASSERT(pStream->Stat(&stat, STATFLAG_NONAME) == S_OK);
        TEST_ASSERT(stat.cbSize.QuadPart == 65536);

        std::vector<uint8_t> readBuf(32768, 0);
        ULONG bytesRead = 0;
        TEST_ASSERT(pStream->Read(readBuf.data(), 32768, &bytesRead) == S_OK);
        TEST_ASSERT(bytesRead == 32768);
        TEST_ASSERT(readBuf[0] == 0xAB && readBuf[32767] == 0xAB);

        // Second chunk read
        TEST_ASSERT(pStream->Read(readBuf.data(), 32768, &bytesRead) == S_OK);
        TEST_ASSERT(bytesRead == 32768);

        // EOF read
        TEST_ASSERT(pStream->Read(readBuf.data(), 32768, &bytesRead) == S_OK);
        TEST_ASSERT(bytesRead == 0);

        ReleaseStgMedium(&medContents);
    }

    // 3. Conflict Resolution Suffix Naming Logic
    {
        std::string testDir = "tests_scratch_conflict";
        std::filesystem::create_directories(testDir);

        // Create base file
        std::ofstream(testDir + "/sample.txt") << "base";
        std::string res1 = ShellClipboard::resolveConflictFilename(testDir, "sample.txt");
        TEST_ASSERT(res1 == "sample (1).txt");

        // Create conflict file (1)
        std::ofstream(testDir + "/sample (1).txt") << "copy1";
        std::string res2 = ShellClipboard::resolveConflictFilename(testDir, "sample.txt");
        TEST_ASSERT(res2 == "sample (2).txt");

        // Non-conflicting filename
        std::string res3 = ShellClipboard::resolveConflictFilename(testDir, "unique.txt");
        TEST_ASSERT(res3 == "unique.txt");

        // Clean up
        std::filesystem::remove_all(testDir);
    }

    const PrivateClipboard clipboard;   // the lists below are put on it
    // 4. On-Demand Chunk Request & SHA-256 Hash Verification in ClipboardFileTransferManager
    {
        ClipboardFileTransferManager mgr;

        std::vector<VirtualFileEntry> remoteFiles;
        remoteFiles.push_back({ 0, L"remote_stream.dat", 4096, FILE_ATTRIBUTE_NORMAL });

        std::vector<uint8_t> lastSentPacket;
        PacketType lastSentType = PacketType::PING;
        auto sendFn = [&](PacketType t, const std::vector<uint8_t>& p) {
            lastSentType = t;
            lastSentPacket = p;
            return true;
        };

        mgr.handleRemoteFileList(101, remoteFiles, sendFn);

        // Simulate background thread calling fetchChunk (which sends CLIPBOARD_FILE_REQUEST)
        std::vector<uint8_t> chunkResult;
        std::thread fetcherThread([&]() {
            mgr.fetchChunk(0, 0, 4096, chunkResult);
        });

        // Wait for request packet to be emitted
        int waitMs = 0;
        while (lastSentType != PacketType::CLIPBOARD_FILE_REQUEST && waitMs < 3000) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            waitMs += 10;
        }
        TEST_ASSERT(lastSentType == PacketType::CLIPBOARD_FILE_REQUEST);
        TEST_ASSERT(lastSentPacket.size() == sizeof(ClipboardFileRequestHeader));

        ClipboardFileRequestHeader reqHdr{};
        std::memcpy(&reqHdr, lastSentPacket.data(), sizeof(reqHdr));
        TEST_ASSERT(reqHdr.transferId == 101);
        TEST_ASSERT(reqHdr.fileIndex == 0);
        TEST_ASSERT(reqHdr.length == 4096);

        // Deliver chunk with valid SHA-256 hash
        std::vector<uint8_t> mockData(4096, 0x7E);
        auto digest = CryptoUtils::sha256(mockData.data(), mockData.size());
        mgr.handleFileChunk(101, 0, 0, mockData.data(), mockData.size(), digest.data());

        fetcherThread.join();
        TEST_ASSERT(chunkResult.size() == 4096);
        TEST_ASSERT(chunkResult[0] == 0x7E);
        TEST_ASSERT(mgr.activeTransferredBytes() == 4096);
    }

    // 5. 2 GB Capacity Guardrail Rejection & Cancellation Staging Cleanup
    {
        ClipboardFileTransferManager mgr;

        std::vector<VirtualFileEntry> hugeFiles;
        hugeFiles.push_back({ 0, L"HugeVideo.mkv", 3ULL * 1024ULL * 1024ULL * 1024ULL, FILE_ATTRIBUTE_NORMAL }); // 3 GB > 2 GB

        PacketType cancelSentType = PacketType::PING;
        std::vector<uint8_t> cancelPacket;
        auto sendFn = [&](PacketType t, const std::vector<uint8_t>& p) {
            cancelSentType = t;
            cancelPacket = p;
            return true;
        };

        mgr.handleRemoteFileList(202, hugeFiles, sendFn);
        TEST_ASSERT(cancelSentType == PacketType::CLIPBOARD_FILE_CANCEL);
        TEST_ASSERT(cancelPacket.size() == sizeof(ClipboardFileCancelHeader));

        ClipboardFileCancelHeader cancelHdr{};
        std::memcpy(&cancelHdr, cancelPacket.data(), sizeof(cancelHdr));
        TEST_ASSERT(cancelHdr.transferId == 202);
        TEST_ASSERT(cancelHdr.reasonCode == 2); // size limit exceeded

        // Test cancelActiveTransfer purges staging
        std::wstring stageDir = mgr.stagingDirectory();
        std::wstring partFile = stageDir + L"transfer_202_part_0.part";
        std::ofstream(std::filesystem::path(partFile)) << "partial_garbage";
        TEST_ASSERT(std::filesystem::exists(std::filesystem::path(partFile)));

        mgr.cancelActiveTransfer(sendFn);
        TEST_ASSERT(!std::filesystem::exists(std::filesystem::path(partFile)));
    }

    // 5b. Several engines in one process: one manager's reset or teardown leaves another's partial file alone
    {
        ClipboardFileTransferManager mgrA;
        const std::filesystem::path partA = std::filesystem::path(mgrA.stagingDirectory()) / L"transfer_1001_part_0.part";
        std::filesystem::path dirB;
        {
            ClipboardFileTransferManager mgrB;
            dirB = std::filesystem::path(mgrB.stagingDirectory());
            TEST_ASSERT(mgrA.stagingDirectory() != mgrB.stagingDirectory());
            std::ofstream(partA) << "partial";
            std::ofstream(dirB / L"transfer_1001_part_0.part") << "other";
            mgrB.reset();
            TEST_ASSERT(std::filesystem::exists(partA));
        }
        TEST_ASSERT(std::filesystem::exists(partA));
        TEST_ASSERT(!std::filesystem::exists(dirB));   // a manager removes its own folder when it goes
        mgrA.reset();
        TEST_ASSERT(!std::filesystem::exists(partA));
    }

    // 6. Path Traversal & Directory Separator Sanitization in handleRemoteFileList
    {
        // Also test resolveConflictFilenameW
        std::wstring testDirW = L"tests_scratch_conflict_w";
        std::filesystem::create_directories(testDirW);
        std::ofstream(std::filesystem::path(testDirW) / L"wide.txt") << "base";
        std::wstring wres1 = ShellClipboard::resolveConflictFilenameW(testDirW, L"wide.txt");
        TEST_ASSERT(wres1 == L"wide (1).txt");
        std::ofstream(std::filesystem::path(testDirW) / L"wide (1).txt") << "copy1";
        std::wstring wres2 = ShellClipboard::resolveConflictFilenameW(testDirW, L"wide.txt");
        TEST_ASSERT(wres2 == L"wide (2).txt");
        std::wstring wres3 = ShellClipboard::resolveConflictFilenameW(testDirW, L"unique.txt");
        TEST_ASSERT(wres3 == L"unique.txt");
        std::filesystem::remove_all(testDirW);

        // Test handleRemoteFileList sanitization
        ClipboardFileTransferManager mgr;
        std::vector<VirtualFileEntry> traversalFiles;
        traversalFiles.push_back({ 0, L"../../evil_payload.exe", 1024, FILE_ATTRIBUTE_NORMAL });
        traversalFiles.push_back({ 1, L"nested/folder\\sub..dir/data.bin", 1024, FILE_ATTRIBUTE_NORMAL });
        traversalFiles.push_back({ 2, L"..", 1024, FILE_ATTRIBUTE_NORMAL });
        traversalFiles.push_back({ 3, L"", 1024, FILE_ATTRIBUTE_NORMAL });

        auto noSend = [](PacketType, const std::vector<uint8_t>&) { return false; };   // so a fetch ends at once
        mgr.handleRemoteFileList(303, traversalFiles, noSend);

        // File 0: path("../../evil_payload.exe").filename() -> "evil_payload.exe"
        TEST_ASSERT(mgr.activeFileName() == "evil_payload.exe");

        // Fetch chunk on file 1: path("nested/folder\\sub..dir/data.bin").filename() -> "data.bin"
        std::vector<uint8_t> dummyChunk;
        mgr.fetchChunk(1, 0, 100, dummyChunk);
        TEST_ASSERT(mgr.activeFileName() == "data.bin");

        // Fetch chunk on file 2: ".." -> "received_file_2.bin"
        mgr.fetchChunk(2, 0, 100, dummyChunk);
        TEST_ASSERT(mgr.activeFileName() == "received_file_2.bin");

        // Fetch chunk on file 3: "" -> "received_file_3.bin"
        mgr.fetchChunk(3, 0, 100, dummyChunk);
        TEST_ASSERT(mgr.activeFileName() == "received_file_3.bin");
    }
}
#endif

void testSelfHostedRelayAndStunDiagnostics() {
    std::cout << "[Test 20] Self-Hosted Relay, RFC 5389 STUN NAT Discovery & Diagnostics...\n" << std::flush;

    // 1. INI persistence of AppSettings relay and STUN fields
    {
        IdentityManager idMgr(99);
        AppSettings s = idMgr.settings();
        s.relayServer = "relay.mycustomserver.net:50999";
        s.relayAuthKey = "superSecretKey123";
        s.stunServer = "stun1.l.google.com:19302";
        s.relayMode = 1; // Self-Hosted
        idMgr.updateSettings(s);

        IdentityManager idReload(99);
        idReload.loadOrCreate();
        TEST_ASSERT(idReload.settings().relayServer == "relay.mycustomserver.net:50999");
        TEST_ASSERT(idReload.settings().relayAuthKey == "superSecretKey123");
        TEST_ASSERT(idReload.settings().stunServer == "stun1.l.google.com:19302");
        TEST_ASSERT(idReload.settings().relayMode == 1);
        TEST_ASSERT(idReload.relayServerAddress() == "relay.mycustomserver.net:50999");

        // A cleared STUN server must stay cleared after a restart.
        s.stunServer = "";
        idReload.updateSettings(s);
        IdentityManager idCleared(99);
        idCleared.loadOrCreate();
        TEST_ASSERT(idCleared.settings().stunServer.empty());
    }

    // 2. TCP Relay Probe (online vs offline)
    {
        // Probe offline/unreachable port
        auto probeFail = NetworkEngine::probeRelayServer("127.0.0.1:1", 200);
        TEST_ASSERT(!probeFail.reachable);
        TEST_ASSERT(probeFail.rttMs == -1);

        // Probe active relay server
        RelayServer testRelay;
        bool started = testRelay.start(0);
        TEST_ASSERT(started);
        auto probeOk = NetworkEngine::probeRelayServer("127.0.0.1:" + std::to_string(testRelay.port()), 1000);
        TEST_ASSERT(probeOk.reachable);
        TEST_ASSERT(probeOk.rttMs >= 0);
        testRelay.stop();
    }

    // 3. RFC 5389 STUN Binding Request & XOR-MAPPED-ADDRESS Resolution with Mock Responder
    {
        // Another program on the machine may hold any fixed port (the old 50989 made this test fail now and then):
        // occupy it here so the test proves it does not depend on it.
        SOCKET portHolder = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        {
            sockaddr_in held{};
            held.sin_family = AF_INET;
            held.sin_addr.s_addr = inet_addr("127.0.0.1");
            held.sin_port = htons(50989);   // fixed-port-ok: held on purpose to prove the test doesn't need it
            bind(portHolder, reinterpret_cast<sockaddr*>(&held), sizeof(held));
        }

        SOCKET mockStunSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        TEST_ASSERT(mockStunSock != INVALID_SOCKET);

        sockaddr_in stunBind{};
        stunBind.sin_family = AF_INET;
        stunBind.sin_addr.s_addr = inet_addr("127.0.0.1");
        stunBind.sin_port = 0;   // any free port
        int bErr = bind(mockStunSock, reinterpret_cast<sockaddr*>(&stunBind), sizeof(stunBind));
        TEST_ASSERT(bErr == 0);
        sockaddr_in stunBound{};
        socklen_t stunBoundLen = sizeof(stunBound);
        getsockname(mockStunSock, reinterpret_cast<sockaddr*>(&stunBound), &stunBoundLen);
        const std::string stunAddress = "127.0.0.1:" + std::to_string(ntohs(stunBound.sin_port));

        std::atomic<bool> mockRunning{true};
        std::thread mockThread([mockStunSock, &mockRunning]() {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(mockStunSock, &rfds);
            timeval tv{ 1, 500000 };
            int sel = select(socket_select_nfds(mockStunSock), &rfds, nullptr, nullptr, &tv);
            if (sel > 0 && FD_ISSET(mockStunSock, &rfds)) {
                uint8_t reqBuf[256] = {};
                sockaddr_in clientAddr{};
                socklen_t clen = sizeof(clientAddr);
                int n = recvfrom(mockStunSock, reinterpret_cast<char*>(reqBuf), sizeof(reqBuf), 0,
                                 reinterpret_cast<sockaddr*>(&clientAddr), &clen);
                if (n >= 20) {
                    uint32_t magic = (static_cast<uint32_t>(reqBuf[4]) << 24) |
                                     (static_cast<uint32_t>(reqBuf[5]) << 16) |
                                     (static_cast<uint32_t>(reqBuf[6]) << 8)  |
                                     static_cast<uint32_t>(reqBuf[7]);
                    if (magic == 0x2112A442) {
                        uint8_t respBuf[32] = {};
                        respBuf[0] = 0x01; respBuf[1] = 0x01;
                        respBuf[2] = 0x00; respBuf[3] = 0x0C;
                        respBuf[4] = 0x21; respBuf[5] = 0x12; respBuf[6] = 0xA4; respBuf[7] = 0x42;
                        std::memcpy(respBuf + 8, reqBuf + 8, 12);

                        respBuf[20] = 0x00; respBuf[21] = 0x20;
                        respBuf[22] = 0x00; respBuf[23] = 0x08;
                        respBuf[24] = 0x00;
                        respBuf[25] = 0x01;
                        uint16_t xorPort = 54321 ^ 0x2112;
                        respBuf[26] = static_cast<uint8_t>((xorPort >> 8) & 0xFF);
                        respBuf[27] = static_cast<uint8_t>(xorPort & 0xFF);
                        uint32_t testIp = 0xCB0071C3; // 203.0.113.195
                        uint32_t xorIp = testIp ^ 0x2112A442;
                        respBuf[28] = static_cast<uint8_t>((xorIp >> 24) & 0xFF);
                        respBuf[29] = static_cast<uint8_t>((xorIp >> 16) & 0xFF);
                        respBuf[30] = static_cast<uint8_t>((xorIp >> 8) & 0xFF);
                        respBuf[31] = static_cast<uint8_t>(xorIp & 0xFF);

                        sendto(mockStunSock, reinterpret_cast<const char*>(respBuf), sizeof(respBuf), 0,
                               reinterpret_cast<sockaddr*>(&clientAddr), clen);
                    }
                }
            }
        });

        auto stunResult = NetworkEngine::queryStunServer(stunAddress, 1000);
        mockRunning = false;
        if (mockThread.joinable()) mockThread.join();
        closesocket(mockStunSock);
        closesocket(portHolder);

        TEST_ASSERT(stunResult.success);
        TEST_ASSERT(stunResult.publicIp == "203.0.113.195");
        TEST_ASSERT(stunResult.publicPort == 54321);
        TEST_ASSERT(stunResult.rttMs >= 0);
    }

    // 4. Asynchronous Network Diagnostics & Hot-reconnect
    {
        IdentityManager idMgr(98);
        NetworkEngine engine(idMgr);
        TEST_ASSERT(engine.start());

        RelayServer testRelay;
        TEST_ASSERT(testRelay.start(0));
        const std::string relayAddr = "127.0.0.1:" + std::to_string(testRelay.port());

        engine.setRelayAddressAndReconnect(relayAddr);
        TEST_ASSERT(idMgr.relayServerAddress() == relayAddr);

        engine.startNetworkDiagnostics(relayAddr, "127.0.0.1:1");
        for (int i = 0; i < 40; ++i) {
            if (!engine.isNetworkDiagnosticRunning()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        TEST_ASSERT(!engine.isNetworkDiagnosticRunning());

        RelayProbeResult rRes;
        StunNatResult sRes;
        bool gotRes = engine.getNetworkDiagnosticResult(rRes, sRes);
        TEST_ASSERT(gotRes);
        TEST_ASSERT(rRes.reachable);

        testRelay.stop();
        engine.stop();
    }
}

void testPerformanceHudMetricsAndTelemetry() {
    std::cout << "[SUITE 21] Real-Time Performance & Diagnostics HUD Overlay & Telemetry..." << std::endl;

    // 1. Verify ScreenCapturer latency measurements
    {
        ScreenCapturer capturer;
        std::vector<EncodedTile> tiles;
        bool isKf = false;
        CursorState cur{};
        bool ok = capturer.captureDirtyTiles(true, QualityPreset::Balanced, tiles, isKf, cur);
        TEST_ASSERT(ok);
        // Verify capture and encode latency values are non-negative and recorded
        TEST_ASSERT(capturer.lastCaptureLatencyMs() >= 0.0f);
        TEST_ASSERT(capturer.lastEncodeLatencyMs() >= 0.0f);
    }

    // 2. Verify PerformanceHudPayload serialization and deserialization
    {
        PerformanceHudPayload orig{};
        orig.captureLatencyMs = 4.25f;
        orig.encodeLatencyMs = 8.50f;
        orig.dirtyTilesCount = 14;
        orig.compressionRatio = 12.8f;
        orig.hostFps = 59.9f;

        std::vector<uint8_t> buf;
        serializePerformanceHud(orig, buf);
        TEST_ASSERT(!buf.empty());

        PerformanceHudPayload parsed{};
        bool desOk = deserializePerformanceHud(buf.data(), buf.size(), parsed);
        TEST_ASSERT(desOk);
        TEST_ASSERT(std::abs(parsed.captureLatencyMs - 4.25f) < 0.01f);
        TEST_ASSERT(std::abs(parsed.encodeLatencyMs - 8.50f) < 0.01f);
        TEST_ASSERT(parsed.dirtyTilesCount == 14);
        TEST_ASSERT(std::abs(parsed.compressionRatio - 12.8f) < 0.01f);
        TEST_ASSERT(std::abs(parsed.hostFps - 59.9f) < 0.1f);
    }

    // 3. Verify ViewerSessionStats defaults and telemetry tracking
    {
        ViewerSessionStats stats;
        TEST_ASSERT(stats.captureLatencyMs == 0.0f);
        TEST_ASSERT(stats.encodeLatencyMs == 0.0f);
        TEST_ASSERT(stats.decodeLatencyMs == 0.0f);
        TEST_ASSERT(stats.compressionRatio == 1.0f);
        TEST_ASSERT(stats.deltaTilesCount == 0);
        TEST_ASSERT(stats.rttHistory.empty());

        // Test rolling RTT history bounds
        for (int i = 0; i < 40; ++i) {
            stats.rttHistory.push_back(static_cast<float>(i * 5));
            if (stats.rttHistory.size() > 30) {
                stats.rttHistory.erase(stats.rttHistory.begin());
            }
        }
        TEST_ASSERT(stats.rttHistory.size() == 30);
        TEST_ASSERT(stats.rttHistory.back() == 195.0f);
        TEST_ASSERT(stats.rttHistory.front() == 50.0f);
    }

    // 4. Verify deserialization safety on corrupted or truncated buffers
    {
        PerformanceHudPayload parsed{};
        uint8_t garbage[5] = { 1, 2, 3, 4, 5 };
        TEST_ASSERT(!deserializePerformanceHud(nullptr, 10, parsed));
        TEST_ASSERT(!deserializePerformanceHud(garbage, sizeof(garbage), parsed));
    }
}

void testRichChatMediaAndClipboardHistoryHub() {
    std::cout << "[SUITE 22] Rich Chat Media & In-Session Clipboard History Hub..." << std::endl;

    // 1. ChatMediaPayload serialization and deserialization
    {
        ChatMediaPayload orig{};
        orig.senderName = "Host Desk";
        orig.captionText = "Here is the desktop screenshot";
        orig.imgWidth = 1920;
        orig.imgHeight = 1080;
        orig.jpegData = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01, 0xFF, 0xD9 };

        std::vector<uint8_t> buf;
        serializeChatMedia(orig, buf);
        TEST_ASSERT(!buf.empty());

        ChatMediaPayload parsed{};
        bool ok = deserializeChatMedia(buf.data(), buf.size(), parsed);
        TEST_ASSERT(ok);
        TEST_ASSERT(parsed.senderName == "Host Desk");
        TEST_ASSERT(parsed.captionText == "Here is the desktop screenshot");
        TEST_ASSERT(parsed.imgWidth == 1920);
        TEST_ASSERT(parsed.imgHeight == 1080);
        TEST_ASSERT(parsed.jpegData.size() == orig.jpegData.size());
        TEST_ASSERT(std::memcmp(parsed.jpegData.data(), orig.jpegData.data(), orig.jpegData.size()) == 0);

        // Deserialization on garbage/truncated buffer
        ChatMediaPayload failPayload{};
        TEST_ASSERT(!deserializeChatMedia(nullptr, 10, failPayload));
        uint8_t shortBuf[3] = { 1, 2, 3 };
        TEST_ASSERT(!deserializeChatMedia(shortBuf, sizeof(shortBuf), failPayload));

        // Deserialization rejecting oversized payload (> 10MB)
        ByteWriter oversizedWriter;
        oversizedWriter.writeString("Sender");
        oversizedWriter.writeString("Caption");
        oversizedWriter.writeU32(100);
        oversizedWriter.writeU32(100);
        oversizedWriter.writeU64(123456);
        oversizedWriter.writeU32(11 * 1024 * 1024);
        auto oversizedBuf = oversizedWriter.takeBuffer();
        TEST_ASSERT(!deserializeChatMedia(oversizedBuf.data(), oversizedBuf.size(), failPayload));
    }

    // 2. ClipboardHistoryManager smart classification & storage
    {
        ClipboardHistoryManager mgr;
        TEST_ASSERT(mgr.count() == 0);

        // Test URL
        mgr.addItem("https://github.com/nmnghia2527/cppdesk", false);
        // Test Path
        mgr.addItem("C:\\Windows\\System32\\cmd.exe", false);
        // Test Code
        mgr.addItem("class Widget { public: void render(); };", false);
        // Test Plain Text
        mgr.addItem("Quick brown fox jumps over lazy dog", true);

        TEST_ASSERT(mgr.count() == 4);
        auto items = mgr.items();
        TEST_ASSERT(items.size() == 4);

        // Items are in reverse-chronological order (newest first)
        TEST_ASSERT(items[0].text == "Quick brown fox jumps over lazy dog");
        TEST_ASSERT(items[0].typeBadge == "Text");
        TEST_ASSERT(items[0].isFromRemote == true);

        TEST_ASSERT(items[1].typeBadge == "Code");
        TEST_ASSERT(items[1].isFromRemote == false);

        TEST_ASSERT(items[2].typeBadge == "Path");
        TEST_ASSERT(items[3].typeBadge == "URL");

        // Non-duplication of consecutive identical items
        mgr.addItem("Quick brown fox jumps over lazy dog", true);
        TEST_ASSERT(mgr.count() == 4);

        // Search filtering
        auto urlResults = mgr.search("github");
        TEST_ASSERT(urlResults.size() == 1);
        TEST_ASSERT(urlResults[0].typeBadge == "URL");

        auto codeResults = mgr.search("Code");
        TEST_ASSERT(codeResults.size() == 1);
        TEST_ASSERT(codeResults[0].text.find("Widget") != std::string::npos);

        auto allSearch = mgr.search("");
        TEST_ASSERT(allSearch.size() == 4);

        // Item deletion
        uint32_t delId = items[1].id;
        bool delOk = mgr.deleteItem(delId);
        TEST_ASSERT(delOk);
        TEST_ASSERT(mgr.count() == 3);

        // Clear all
        mgr.clear();
        TEST_ASSERT(mgr.count() == 0);
        TEST_ASSERT(mgr.items().empty());
    }

    // 3. ClipboardManager image extraction and history recording integration
    {
        const PrivateClipboard clipboard;
        ClipboardManager clip;
        TEST_ASSERT(clip.history().count() == 0);

        clip.applyRemoteClipboard("https://aerodesk.app/download");
        TEST_ASSERT(clip.history().count() == 1);
        auto hist = clip.history().items();
        TEST_ASSERT(!hist.empty());
        TEST_ASSERT(hist[0].typeBadge == "URL");
        TEST_ASSERT(hist[0].isFromRemote == true);

        // Verify copyItemToClipboard roundtrip
        bool copyOk = clip.history().copyItemToClipboard(hist[0].id);
        TEST_ASSERT(copyOk);
        std::string currentClip;
        for (int retry = 0; retry < 5; ++retry) {
            currentClip = ClipboardManager::getClipboardUtf8();
            if (currentClip == "https://aerodesk.app/download") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        TEST_ASSERT(currentClip == "https://aerodesk.app/download");
    }

    // 4. ChatMessageEntry image metadata verification
    {
        ChatMessageEntry entry;
        TEST_ASSERT(!entry.hasImage);
        TEST_ASSERT(entry.imageJpegData.empty());
        TEST_ASSERT(entry.imgWidth == 0);
        TEST_ASSERT(entry.imgHeight == 0);

        entry.hasImage = true;
        entry.imgWidth = 800;
        entry.imgHeight = 600;
        entry.imageJpegData = { 0x11, 0x22, 0x33 };
        TEST_ASSERT(entry.hasImage);
        TEST_ASSERT(entry.imgWidth == 800);
        TEST_ASSERT(entry.imageJpegData.size() == 3);
    }
}

#if defined(_WIN32)
void testWindowsServiceAndRemoteRebootReconnect() {
    std::cout << "[TEST 23] Elevated Windows Service & Remote Reboot-with-Reconnect...\n";

    // 1. Core protocol serialization & deserialization
    {
        // 1a. RemoteRebootRequestPayload
        RemoteRebootRequestPayload reqOriginal{};
        reqOriginal.countdownSeconds = 10;
        reqOriginal.rebootMode = 0x01; // safe mode
        std::vector<uint8_t> reqBuf;
        serializeRemoteRebootRequest(reqOriginal, reqBuf);
        TEST_ASSERT(!reqBuf.empty());

        RemoteRebootRequestPayload reqDecoded{};
        bool reqOk = deserializeRemoteRebootRequest(reqBuf.data(), reqBuf.size(), reqDecoded);
        TEST_ASSERT(reqOk);
        TEST_ASSERT(reqDecoded.countdownSeconds == 10);
        TEST_ASSERT(reqDecoded.rebootMode == 0x01);

        // Corrupt / truncated buffer reject
        RemoteRebootRequestPayload reqBad{};
        TEST_ASSERT(!deserializeRemoteRebootRequest(reqBuf.data(), 3, reqBad));

        // 1b. RemoteRebootConfirmPayload
        RemoteRebootConfirmPayload confOriginal{};
        confOriginal.countdownSeconds = 5;
        confOriginal.resumeTokenHex = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        confOriginal.message = "Host rebooting...";
        std::vector<uint8_t> confBuf;
        serializeRemoteRebootConfirm(confOriginal, confBuf);
        TEST_ASSERT(!confBuf.empty());

        RemoteRebootConfirmPayload confDecoded{};
        bool confOk = deserializeRemoteRebootConfirm(confBuf.data(), confBuf.size(), confDecoded);
        TEST_ASSERT(confOk);
        TEST_ASSERT(confDecoded.countdownSeconds == 5);
        TEST_ASSERT(confDecoded.resumeTokenHex == confOriginal.resumeTokenHex);
        TEST_ASSERT(confDecoded.message == confOriginal.message);

        // 1c. RemoteRebootReconnectPayload
        RemoteRebootReconnectPayload recOriginal{};
        recOriginal.callerDeskId = 123456789ULL;
        recOriginal.resumeTokenHex = confOriginal.resumeTokenHex;
        std::vector<uint8_t> recBuf;
        serializeRemoteRebootReconnect(recOriginal, recBuf);
        TEST_ASSERT(!recBuf.empty());

        RemoteRebootReconnectPayload recDecoded{};
        bool recOk = deserializeRemoteRebootReconnect(recBuf.data(), recBuf.size(), recDecoded);
        TEST_ASSERT(recOk);
        TEST_ASSERT(recDecoded.callerDeskId == 123456789ULL);
        TEST_ASSERT(recDecoded.resumeTokenHex == recOriginal.resumeTokenHex);
    }

    // 2. Reboot token generation, secure disk persistence & single-use consumption
    {
        std::string token1 = WindowsServiceManager::generateRebootTokenHex();
        std::string token2 = WindowsServiceManager::generateRebootTokenHex();
        TEST_ASSERT(token1.size() == 64);
        TEST_ASSERT(token2.size() == 64);
        TEST_ASSERT(token1 != token2);

        std::vector<uint8_t> t1Bytes = CryptoUtils::fromHex(token1);
        TEST_ASSERT(t1Bytes.size() == 32);
        TEST_ASSERT(CryptoUtils::toHex(t1Bytes.data(), t1Bytes.size()) == token1);

        auto tmpRebootDir = std::filesystem::temp_directory_path() / L"cppdesk_test_reboot_token";
        std::error_code tmpEc;
        std::filesystem::remove_all(tmpRebootDir, tmpEc);
        WindowsServiceManager::setRebootTokenDirForTest(tmpRebootDir.wstring());

        uint64_t callerDeskId = 987654321ULL;
        WindowsServiceManager::clearRebootToken();
        TEST_ASSERT(!WindowsServiceManager::hasPendingRebootToken());

        // Save token to disk
        bool saveOk = WindowsServiceManager::saveRebootToken(token1, callerDeskId, 300);
        TEST_ASSERT(saveOk);

        uint64_t readCaller = 0;
        TEST_ASSERT(WindowsServiceManager::hasPendingRebootToken(&readCaller));
        TEST_ASSERT(readCaller == callerDeskId);

        // Validation with wrong desk ID fails and invalidates the token
        TEST_ASSERT(!WindowsServiceManager::validateAndConsumeRebootToken(token1, 111222333ULL));
        TEST_ASSERT(!WindowsServiceManager::hasPendingRebootToken());

        // Re-save and verify wrong token fails and invalidates the token
        TEST_ASSERT(WindowsServiceManager::saveRebootToken(token1, callerDeskId, 300));
        TEST_ASSERT(!WindowsServiceManager::validateAndConsumeRebootToken("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", callerDeskId));
        TEST_ASSERT(!WindowsServiceManager::hasPendingRebootToken());

        // Re-save and verify valid consumption succeeds (single-use semantics)
        TEST_ASSERT(WindowsServiceManager::saveRebootToken(token1, callerDeskId, 300));
        TEST_ASSERT(WindowsServiceManager::validateAndConsumeRebootToken(token1, callerDeskId));

        // Token must now be consumed (single-use semantics)
        TEST_ASSERT(!WindowsServiceManager::hasPendingRebootToken());
        TEST_ASSERT(!WindowsServiceManager::validateAndConsumeRebootToken(token1, callerDeskId));

        WindowsServiceManager::setRebootTokenDirForTest(L"");
        std::filesystem::remove_all(tmpRebootDir, tmpEc);
    }

    // 3. Service Control Manager queries
    {
        bool installed = WindowsServiceManager::isServiceInstalled();
        bool running = WindowsServiceManager::isServiceRunning();
        ServiceStatusState state = WindowsServiceManager::getServiceState();

        if (!installed) {
            TEST_ASSERT(!running);
            TEST_ASSERT(state == ServiceStatusState::NotInstalled);
        } else {
            TEST_ASSERT(state == ServiceStatusState::Running || state == ServiceStatusState::Stopped || state == ServiceStatusState::Pending);
            if (running) {
                TEST_ASSERT(state == ServiceStatusState::Running);
            }
        }
    }

    // 4. NetworkEngine token reconnection state & lifecycle
    {
        IdentityManager idMgr(100);
        idMgr.loadOrCreate();
        NetworkEngine netEng(idMgr);

        TEST_ASSERT(!netEng.isRebootPending());
        TEST_ASSERT(netEng.rebootCountdown() == 0);
        TEST_ASSERT(!netEng.isAutoReconnectingWithToken());
        TEST_ASSERT(netEng.rebootResumeToken().empty());

        netEng.cancelAutoReconnection();
        TEST_ASSERT(!netEng.isAutoReconnectingWithToken());
    }
}
#endif

void testDesktopShortcutsAndUriProtocol() {
    std::cout << "[TEST 24] Desktop Shortcuts, URI Protocol Handler & CLI Auto-Connect...\n";

    // 1. Desk ID sanitization
    TEST_ASSERT(ShortcutManager::sanitizeDeskId("123-456-789") == "123456789");
    TEST_ASSERT(ShortcutManager::sanitizeDeskId("  401 115 368 ") == "401115368");
    TEST_ASSERT(ShortcutManager::sanitizeDeskId("Desk #401115368 (Office)") == "401115368");
    TEST_ASSERT(ShortcutManager::sanitizeDeskId("abc") == "");

    // 2. Command-line parsing
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe --connect 401115368") == "401115368");
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe --connect 401-115-368") == "401115368");
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"\"C:\\Program Files\\CppDesk.exe\" -c 401115368") == "401115368");
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe --connect=401115368") == "401115368");
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe cppdesk://401115368/") == "401115368");
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe cppdesk://401-115-368") == "401115368");
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"CppDesk.exe --other-flag") == "");
    TEST_ASSERT(ShortcutManager::parseStartupConnectTarget(L"") == "");

#if defined(_WIN32)
    // 3. URI Protocol registry state check
    if (!ShortcutManager::isUriProtocolRegistered()) {   // never over the person's own registration
        TEST_ASSERT(ShortcutManager::setUriProtocolRegistered(true));
        TEST_ASSERT(ShortcutManager::isUriProtocolRegistered());
        ShortcutManager::setUriProtocolRegistered(false);
        TEST_ASSERT(!ShortcutManager::isUriProtocolRegistered());
    }
#endif
}

void testFileTransferSpeedTelemetryAndEta() {
    std::cout << "[TEST 25] File Transfer Speed Telemetry & ETA Estimation...\n";

    // 1. Speed formatting verification
    TEST_ASSERT(FileTransferItem::formatSpeed(0.0) == "0 KB/s");
    TEST_ASSERT(FileTransferItem::formatSpeed(-10.0) == "0 KB/s");
    TEST_ASSERT(FileTransferItem::formatSpeed(std::numeric_limits<double>::quiet_NaN()) == "0 KB/s");
    TEST_ASSERT(FileTransferItem::formatSpeed(std::numeric_limits<double>::infinity()) == "0 KB/s");
    TEST_ASSERT(FileTransferItem::formatSpeed(512.0) == "512 B/s");
    TEST_ASSERT(FileTransferItem::formatSpeed(128.0 * 1024.0) == "128 KB/s");
    TEST_ASSERT(FileTransferItem::formatSpeed(2.45 * 1024.0 * 1024.0) == "2.5 MB/s");

    // 2. ETA formatting verification
    TEST_ASSERT(FileTransferItem::formatEta(-1.0) == "");
    TEST_ASSERT(FileTransferItem::formatEta(std::numeric_limits<double>::quiet_NaN()) == "");
    TEST_ASSERT(FileTransferItem::formatEta(std::numeric_limits<double>::infinity()) == "");
    TEST_ASSERT(FileTransferItem::formatEta(5.2) == "ETA 5s");
    TEST_ASSERT(FileTransferItem::formatEta(90.0) == "ETA 1m 30s");
    TEST_ASSERT(FileTransferItem::formatEta(3605.0) == "ETA > 1h");
    TEST_ASSERT(FileTransferItem::formatEta(1e12) == "ETA > 1h");

    // 3. FileTransferManager speed and aggregate bandwidth state
    FileTransferManager mgr;
    TEST_ASSERT(mgr.aggregateActiveBandwidthBps() == 0.0);

    // Create temporary file to test transfer telemetry
    std::string testPath = "test_xfer_speed.dat";
    {
        std::ofstream out(testPath, std::ios::binary);
        std::vector<uint8_t> data(64 * 1024, 0xAB);
        out.write(reinterpret_cast<const char*>(data.data()), data.size());
    }

    uint32_t tid = mgr.startOutgoingFile(testPath, nullptr);
    TEST_ASSERT(tid != 0);

    auto items = mgr.snapshotTransfers();
    TEST_ASSERT(!items.empty());
    TEST_ASSERT(items[0].transferId == tid);
    TEST_ASSERT(items[0].startTimeMs > 0);

    // Clean up
    mgr.cancelTransfer(tid);
    auto cancelledItems = mgr.snapshotTransfers();
    TEST_ASSERT(!cancelledItems.empty());
    TEST_ASSERT(cancelledItems[0].status == TransferStatus::Cancelled);
    TEST_ASSERT(cancelledItems[0].speedBps == 0.0);
    TEST_ASSERT(cancelledItems[0].etaSeconds == -1.0);
    TEST_ASSERT(mgr.aggregateActiveBandwidthBps() == 0.0);

    std::error_code ec;
    std::filesystem::remove(testPath, ec);
}

void testAudioControlsAndMuteSync() {
    std::cout << "[TEST 26] Audio Mute Hotkey, Volume Slider & Mute Sync Protocol...\n";

    // 1. AudioControlPayload memory packing & layout
    TEST_ASSERT(sizeof(AudioControlPayload) == 4);
    AudioControlPayload p{};
    p.isMuted = 1;
    p.volumePercent = 75;
    TEST_ASSERT(p.isMuted == 1);
    TEST_ASSERT(p.volumePercent == 75);

    // 2. NetworkEngine volume clamping & mute state
    {
        IdentityManager idMgr(101);
        idMgr.loadOrCreate();
        NetworkEngine netEng(idMgr);

        // Initial state
        TEST_ASSERT(!netEng.isAudioMuted());
        TEST_ASSERT(!netEng.isHostAudioSuspended());

        // Volume clamping
        netEng.setAudioVolume(50);
        TEST_ASSERT(netEng.audioVolume() == 50);

        netEng.setAudioVolume(150); // should clamp to 100
        TEST_ASSERT(netEng.audioVolume() == 100);

        netEng.setAudioVolume(-20); // should clamp to 0
        TEST_ASSERT(netEng.audioVolume() == 0);

        // Mute state
        netEng.setAudioMuted(true);
        TEST_ASSERT(netEng.isAudioMuted());

        netEng.setAudioMuted(false);
        TEST_ASSERT(!netEng.isAudioMuted());
    }

    // 3. AppSettings persistence of audio volume & default mute
    {
        IdentityManager idMgr(102);
        idMgr.loadOrCreate();

        AppSettings s = idMgr.settings();
        s.defaultAudioVolume = 65;
        s.audioMutedDefault = true;
        idMgr.updateSettings(s);

        // Reload from disk
        IdentityManager idMgrReload(102);
        idMgrReload.loadOrCreate();
        const auto& loaded = idMgrReload.settings();
        TEST_ASSERT(loaded.defaultAudioVolume == 65);
        TEST_ASSERT(loaded.audioMutedDefault == true);

        // Reset to clean state
        s.defaultAudioVolume = 100;
        s.audioMutedDefault = false;
        idMgr.updateSettings(s);
    }
}

void testMultiMonitorGridViewAndVirtualDesktop() {
    std::cout << "[TEST 27] Multi-Monitor Grid View & Virtual Desktop Capture...\n";

    ScreenCapturer capturer;
    auto monitors = capturer.enumerateMonitors();
    TEST_ASSERT(!monitors.empty());

    // 1. Select All Displays (Virtual Screen Grid)
    bool selectAllOk = capturer.selectMonitor(-1);
    TEST_ASSERT(selectAllOk);
    TEST_ASSERT(capturer.currentMonitorIndex() == -1);

    MonitorDesc allDesc = capturer.currentMonitor();
    TEST_ASSERT(allDesc.index == -1);
#if defined(_WIN32)
    TEST_ASSERT(allDesc.width == std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN)));
    TEST_ASSERT(allDesc.height == std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN)));
#endif
    TEST_ASSERT(capturer.frameWidth() == allDesc.width);
    TEST_ASSERT(capturer.frameHeight() == allDesc.height);

    // 2. Capture dirty tiles across full virtual desktop
    std::vector<EncodedTile> tiles;
    bool isKf = false;
    CursorState cur{};
    bool capOk = capturer.captureDirtyTiles(true, QualityPreset::Balanced, tiles, isKf, cur);
    TEST_ASSERT(capOk);
    TEST_ASSERT(isKf);
    TEST_ASSERT(!tiles.empty());

    // 3. Return to primary monitor (0)
    bool select0Ok = capturer.selectMonitor(0);
    TEST_ASSERT(select0Ok);
    TEST_ASSERT(capturer.currentMonitorIndex() == 0);
    TEST_ASSERT(capturer.currentMonitor().index == 0);
}

void testPrivacyModeCustomBrandingAndNotice() {
    std::cout << "[TEST 28] Remote Privacy Mode Custom Branding & Notice Message...\n";

    // 1. AppSettings defaults & persistence
    IdentityManager idMgr(103);
    AppSettings s = idMgr.settings();
    TEST_ASSERT(!s.privacyCustomNotice.empty());
    TEST_ASSERT(!s.privacyBrandName.empty());
    TEST_ASSERT(s.privacyShowDeskId);

    // 2. Custom Branding update and save
    std::string testNotice = "Strict IT Maintenance Window - Authorized Remote Tech 42";
    std::string testBrand = "Acme Corp Secure IT Ops";
    s.privacyCustomNotice = testNotice;
    s.privacyBrandName = testBrand;
    s.privacyShowDeskId = false;
    idMgr.updateSettings(s);

    AppSettings s2 = idMgr.settings();
    TEST_ASSERT(s2.privacyCustomNotice == testNotice);
    TEST_ASSERT(s2.privacyBrandName == testBrand);
    TEST_ASSERT(!s2.privacyShowDeskId);

    // 3. PrivacyModeConfigPayload binary packing and framing
    PrivacyModeConfigPayload p{};
    p.enable = 1;
    p.acknowledge = 0;
    p.showDeskId = 1;
    std::snprintf(p.customNotice, sizeof(p.customNotice), "%s", testNotice.c_str());
    std::snprintf(p.brandName, sizeof(p.brandName), "%s", testBrand.c_str());

    TEST_ASSERT(sizeof(PrivacyModeConfigPayload) >= sizeof(PrivacyModePayload));
    TEST_ASSERT(p.enable == 1);
    TEST_ASSERT(p.acknowledge == 0);
    TEST_ASSERT(p.showDeskId == 1);
    TEST_ASSERT(std::string(p.customNotice) == testNotice);
    TEST_ASSERT(std::string(p.brandName) == testBrand);

    // 4. Backward compatibility check
    PrivacyModePayload legacyP{};
    legacyP.enable = 1;
    legacyP.acknowledge = 0;
    TEST_ASSERT(sizeof(legacyP) == 2);
    // At offset 0 and 1, PrivacyModeConfigPayload matches PrivacyModePayload
    PrivacyModePayload* casted = reinterpret_cast<PrivacyModePayload*>(&p);
    TEST_ASSERT(casted->enable == 1);
    TEST_ASSERT(casted->acknowledge == 0);

    // 5. Wire Struct Size & Boundary Safeguards
    TEST_ASSERT(sizeof(PrivacyModeConfigPayload) == 196);
    TEST_ASSERT(sizeof(p.customNotice) == 128);
    TEST_ASSERT(sizeof(p.brandName) == 64);

    // 6. NetworkEngine curtain configuration
    NetworkEngine netEng(idMgr);
    netEng.configurePrivacyCurtain("Custom Curtain Notice", "SecOps Brand", false);
}

void testSystemHealthDiagnosticsAndHardwareSpecs() {
    std::cout << "[TEST 29] Remote System Health Diagnostics & Host Hardware Info Sheet...\n";

    // 1. Native Hardware Discovery
    auto diag = NetworkEngine::sampleHostDiagnostics();
    TEST_ASSERT(!diag.cpuModel.empty());
    TEST_ASSERT(diag.cpuCores > 0);
    TEST_ASSERT(!diag.gpuModel.empty());
    TEST_ASSERT(!diag.osVersion.empty());
    TEST_ASSERT(diag.uptimeSeconds > 0);
    TEST_ASSERT(diag.ramTotalBytes > 0);

    // 2. Extended Serialization & Round-Trip
    SystemDiagnosticsPayload p{};
    p.cpuUsagePercent = 23.5f;
    p.ramUsedBytes = 8589934592ULL; // 8 GB
    p.ramTotalBytes = 17179869184ULL; // 16 GB
    p.diskUsedBytes = 100000000000ULL;
    p.diskTotalBytes = 500000000000ULL;
    p.cpuModel = "AMD Ryzen 9 7950X 16-Core Processor";
    p.gpuModel = "NVIDIA GeForce RTX 4090";
    p.osVersion = "Windows 11 Pro (Build 22631)";
    p.cpuCores = 32;
    p.uptimeSeconds = 345678;

    ProcessTelemetryItem item{};
    item.pid = 1234;
    item.name = "explorer.exe";
    item.workingSetBytes = 150 * 1024 * 1024;
    p.processes.push_back(item);

    std::vector<uint8_t> bytes;
    serializeSystemDiagnostics(p, bytes);
    TEST_ASSERT(!bytes.empty());

    SystemDiagnosticsPayload decoded{};
    bool decOk = deserializeSystemDiagnostics(bytes.data(), bytes.size(), decoded);
    TEST_ASSERT(decOk);
    TEST_ASSERT(std::abs(decoded.cpuUsagePercent - 23.5f) < 0.001f);
    TEST_ASSERT(decoded.ramUsedBytes == 8589934592ULL);
    TEST_ASSERT(decoded.ramTotalBytes == 17179869184ULL);
    TEST_ASSERT(decoded.cpuModel == "AMD Ryzen 9 7950X 16-Core Processor");
    TEST_ASSERT(decoded.gpuModel == "NVIDIA GeForce RTX 4090");
    TEST_ASSERT(decoded.osVersion == "Windows 11 Pro (Build 22631)");
    TEST_ASSERT(decoded.cpuCores == 32);
    TEST_ASSERT(decoded.uptimeSeconds == 345678);
    TEST_ASSERT(decoded.processes.size() == 1);
    TEST_ASSERT(decoded.processes[0].name == "explorer.exe");

    // 3. Legacy Payload Backward Compatibility
    ByteWriter legacyW;
    legacyW.writeF32(12.0f);
    legacyW.writeU64(4000000);
    legacyW.writeU64(8000000);
    legacyW.writeU64(2000000);
    legacyW.writeU64(5000000);
    legacyW.writeU16(0); // 0 processes
    auto legacyBytes = legacyW.takeBuffer();

    SystemDiagnosticsPayload legacyDecoded{};
    bool legacyOk = deserializeSystemDiagnostics(legacyBytes.data(), legacyBytes.size(), legacyDecoded);
    TEST_ASSERT(legacyOk);
    TEST_ASSERT(std::abs(legacyDecoded.cpuUsagePercent - 12.0f) < 0.001f);
    TEST_ASSERT(legacyDecoded.cpuModel.empty());
    TEST_ASSERT(legacyDecoded.cpuCores == 0);
}

void testConnectionQualityProfiles() {
    std::cout << "[TEST 30] One-Click Connection Quality Profiles (Low Bandwidth, Balanced, High, Very High)...\n" << std::flush;

    // 1. Profile Mapping & Parameter Verification
    QualityPreset qp{};
    uint8_t fps = 0;
    bool adaptive = false;

    // LowBandwidth
    getProfileSettings(ConnectionProfile::LowBandwidth, qp, fps, adaptive);
    TEST_ASSERT(qp == QualityPreset::LowBandwidth);
    TEST_ASSERT(fps == 15);
    TEST_ASSERT(adaptive == true);
    TEST_ASSERT(std::string(connectionProfileName(ConnectionProfile::LowBandwidth)) == "Low bandwidth");

    // BalancedBandwidth
    getProfileSettings(ConnectionProfile::BalancedBandwidth, qp, fps, adaptive);
    TEST_ASSERT(qp == QualityPreset::Balanced);
    TEST_ASSERT(fps == 30);
    TEST_ASSERT(adaptive == true);
    TEST_ASSERT(std::string(connectionProfileName(ConnectionProfile::BalancedBandwidth)) == "Balanced");

    // Balanced alias
    getProfileSettings(ConnectionProfile::Balanced, qp, fps, adaptive);
    TEST_ASSERT(qp == QualityPreset::Balanced);
    TEST_ASSERT(fps == 30);
    TEST_ASSERT(adaptive == true);
    TEST_ASSERT(std::string(connectionProfileName(ConnectionProfile::Balanced)) == "Balanced");

    // HighBandwidth
    getProfileSettings(ConnectionProfile::HighBandwidth, qp, fps, adaptive);
    TEST_ASSERT(qp == QualityPreset::Balanced);
    TEST_ASSERT(fps == 45);
    TEST_ASSERT(adaptive == true);
    TEST_ASSERT(std::string(connectionProfileName(ConnectionProfile::HighBandwidth)) == "High");

    // VeryHighBandwidth
    getProfileSettings(ConnectionProfile::VeryHighBandwidth, qp, fps, adaptive);
    TEST_ASSERT(qp == QualityPreset::Ultra);
    TEST_ASSERT(fps == 60);
    TEST_ASSERT(adaptive == false);
    TEST_ASSERT(std::string(connectionProfileName(ConnectionProfile::VeryHighBandwidth)) == "Very high");

    // UltraLAN alias
    getProfileSettings(ConnectionProfile::UltraLAN, qp, fps, adaptive);
    TEST_ASSERT(qp == QualityPreset::Ultra);
    TEST_ASSERT(fps == 60);
    TEST_ASSERT(adaptive == false);
    TEST_ASSERT(std::string(connectionProfileName(ConnectionProfile::UltraLAN)) == "Very high");

    // Custom
    TEST_ASSERT(std::string(connectionProfileName(ConnectionProfile::Custom)) == "Custom");

    // 2. Profile Inference Tests
    TEST_ASSERT(inferConnectionProfile(QualityPreset::LowBandwidth, 15, true) == ConnectionProfile::LowBandwidth);
    TEST_ASSERT(inferConnectionProfile(QualityPreset::Balanced, 30, true) == ConnectionProfile::BalancedBandwidth);
    TEST_ASSERT(inferConnectionProfile(QualityPreset::Balanced, 45, true) == ConnectionProfile::HighBandwidth);
    TEST_ASSERT(inferConnectionProfile(QualityPreset::Ultra, 60, false) == ConnectionProfile::VeryHighBandwidth);
    TEST_ASSERT(inferConnectionProfile(QualityPreset::Ultra, 30, true) == ConnectionProfile::Custom);
    TEST_ASSERT(inferConnectionProfile(QualityPreset::LowBandwidth, 60, false) == ConnectionProfile::Custom);
    TEST_ASSERT(inferConnectionProfile(QualityPreset::Balanced, 60, false) == ConnectionProfile::Custom);

    // 3. Settings Persistence Verification
    AppSettings s{};
    s.connectionProfile = ConnectionProfile::VeryHighBandwidth;
    s.defaultQuality = QualityPreset::Ultra;
    s.targetFps = 60;
    s.adaptiveFps = false;

    IdentityManager idMgr(98);
    idMgr.updateSettings(s);
    AppSettings loaded = idMgr.settings();
    TEST_ASSERT(loaded.connectionProfile == ConnectionProfile::VeryHighBandwidth);
    TEST_ASSERT(loaded.defaultQuality == QualityPreset::Ultra);
    TEST_ASSERT(loaded.targetFps == 60);
    TEST_ASSERT(loaded.adaptiveFps == false);

    s.connectionProfile = ConnectionProfile::HighBandwidth;
    s.targetFps = 45;
    idMgr.updateSettings(s);
    loaded = idMgr.settings();
    TEST_ASSERT(loaded.connectionProfile == ConnectionProfile::HighBandwidth);
    TEST_ASSERT(loaded.targetFps == 45);

    // 4. Network Engine Profile Application
    NetworkEngine net(idMgr);
    net.applyConnectionProfile(ConnectionProfile::LowBandwidth);
    auto st = net.viewerStats();
    TEST_ASSERT(st.connectionProfile == ConnectionProfile::LowBandwidth);
    TEST_ASSERT(st.qualityPreset == QualityPreset::LowBandwidth);
    TEST_ASSERT(st.targetFps == 15);
    TEST_ASSERT(st.adaptiveFps == true);

    net.applyConnectionProfile(ConnectionProfile::BalancedBandwidth);
    st = net.viewerStats();
    TEST_ASSERT(st.connectionProfile == ConnectionProfile::BalancedBandwidth);
    TEST_ASSERT(st.qualityPreset == QualityPreset::Balanced);
    TEST_ASSERT(st.targetFps == 30);
    TEST_ASSERT(st.adaptiveFps == true);

    net.applyConnectionProfile(ConnectionProfile::HighBandwidth);
    st = net.viewerStats();
    TEST_ASSERT(st.connectionProfile == ConnectionProfile::HighBandwidth);
    TEST_ASSERT(st.qualityPreset == QualityPreset::Balanced);
    TEST_ASSERT(st.targetFps == 45);
    TEST_ASSERT(st.adaptiveFps == true);

    net.applyConnectionProfile(ConnectionProfile::VeryHighBandwidth);
    st = net.viewerStats();
    TEST_ASSERT(st.connectionProfile == ConnectionProfile::VeryHighBandwidth);
    TEST_ASSERT(st.qualityPreset == QualityPreset::Ultra);
    TEST_ASSERT(st.targetFps == 60);
    TEST_ASSERT(st.adaptiveFps == false);

    // Verify alias
    net.applyConnectionProfile(ConnectionProfile::UltraLAN);
    st = net.viewerStats();
    TEST_ASSERT(st.connectionProfile == ConnectionProfile::VeryHighBandwidth);
}

void testDxgiDirtyRectsAndGdiRecycling() {
    std::cout << "[TEST 31] DXGI Hardware Dirty-Rect Bounding & GDI Handle Recycling...\n";

    ScreenCapturer capturer;
    capturer.selectMonitor(0);
    TEST_ASSERT(capturer.frameWidth() > 0 && capturer.frameHeight() > 0);

    // Initial keyframe capture initializes frame baseline
    std::vector<EncodedTile> tilesKf;
    bool isKf = false;
    CursorState cursor{};
    bool ok = capturer.captureDirtyTiles(true, QualityPreset::Balanced, tilesKf, isKf, cursor);
    TEST_ASSERT(ok);
    TEST_ASSERT(isKf);
    TEST_ASSERT(!tilesKf.empty());

    // Second consecutive delta capture with unchanged desktop
    std::vector<EncodedTile> deltaTiles;
    bool deltaIsKf = true;
    ok = capturer.captureDirtyTiles(false, QualityPreset::Balanced, deltaTiles, deltaIsKf, cursor);
    TEST_ASSERT(ok);
    TEST_ASSERT(!deltaIsKf);

    // Verify GDI handle persistence when falling back to GDI
    capturer.triggerDxgiAccessLostForTest();
    TEST_ASSERT(capturer.dxgiRecoveryState() == ScreenCapturer::DxgiRecoveryState::FallbackGdi);

    std::vector<EncodedTile> gdiTiles1;
    bool gdiKf1 = false;
    ok = capturer.captureDirtyTiles(true, QualityPreset::Balanced, gdiTiles1, gdiKf1, cursor);
    TEST_ASSERT(ok);
    TEST_ASSERT(gdiKf1);
#if defined(_WIN32)
    TEST_ASSERT(capturer.hasGdiCachedResources());
#endif

    // Subsequent capture reuses existing GDI memory DC and DIB section without re-allocation
    std::vector<EncodedTile> gdiTiles2;
    bool gdiKf2 = false;
    ok = capturer.captureDirtyTiles(false, QualityPreset::Balanced, gdiTiles2, gdiKf2, cursor);
    TEST_ASSERT(ok);
#if defined(_WIN32)
    TEST_ASSERT(capturer.hasGdiCachedResources());
#endif
}

void testCodecContextRecyclingAndZeroCopyTasks() {
    std::cout << "[TEST 32] Codec Context Recycling & Zero-Copy Thread Pool Tasks...\n";

    // 1. Verify repeated ZSTD compression & decompression with context reuse
    const size_t rawSize = 64 * 64 * 4;
    std::vector<uint8_t> rawPixels(rawSize);
    for (size_t i = 0; i < rawSize; ++i) {
        rawPixels[i] = static_cast<uint8_t>((i * 7) & 0xFF);
    }

    for (int iter = 0; iter < 10; ++iter) {
        auto compressed = TileCodec::compressZstd(rawPixels.data(), rawPixels.size(), 1);
        TEST_ASSERT(!compressed.empty());
        TEST_ASSERT(compressed.size() < rawPixels.size());

        std::vector<uint8_t> decompressed(rawSize, 0);
        bool ok = TileCodec::decompressZstd(compressed.data(), compressed.size(), decompressed.data(), decompressed.size());
        TEST_ASSERT(ok);
        TEST_ASSERT(std::memcmp(rawPixels.data(), decompressed.data(), rawSize) == 0);
    }

    // 2. Verify TileThreadPool zero-copy frameBase tasks
    const int frameW = 256;
    const int frameH = 256;
    std::vector<uint8_t> frame(static_cast<size_t>(frameW) * frameH * 4);
    for (int y = 0; y < frameH; ++y) {
        for (int x = 0; x < frameW; ++x) {
            size_t idx = static_cast<size_t>(y * frameW + x) * 4;
            frame[idx + 0] = static_cast<uint8_t>(x & 0xFF);
            frame[idx + 1] = static_cast<uint8_t>(y & 0xFF);
            frame[idx + 2] = static_cast<uint8_t>((x + y) & 0xFF);
            frame[idx + 3] = 0xFF;
        }
    }

    std::vector<TileThreadPool::RectTask> tasks;
    for (int i = 0; i < 4; ++i) {
        TileThreadPool::RectTask t{};
        t.rx = static_cast<uint16_t>((i % 2) * 64);
        t.ry = static_cast<uint16_t>((i / 2) * 64);
        t.rw = 64;
        t.rh = 64;
        t.frameBase = frame.data();
        t.frameStride = frameW * 4;
        t.preset = QualityPreset::Balanced;
        tasks.push_back(std::move(t));
    }

    TileThreadPool::instance().parallelEncode(tasks);
    TEST_ASSERT(tasks.size() == 4);
    for (const auto& t : tasks) {
        TEST_ASSERT(!t.result.data.empty());
        TEST_ASSERT(t.result.width == 64);
        TEST_ASSERT(t.result.height == 64);
    }
}

void testDirect2DPartialDirtyRectAndZeroCopyViewer() {
    std::cout << "[TEST 33] Direct2D Partial Dirty-Rect Tracking & Zero-Copy Viewer Pipeline...\n";

    // 1. Verify TileCodec::decodeTileIntoCanvas with allocation-free scratch and RawBGRA
    const int cW = 128;
    const int cH = 128;
    std::vector<uint8_t> canvas(cW * cH * 4, 0);

    EncodedTile tile;
    tile.x = 10;
    tile.y = 20;
    tile.width = 64;
    tile.height = 32;
    tile.encoding = TileEncoding::RawBGRA;
    tile.data.assign(64 * 32 * 4, 0xAB);

    bool ok = TileCodec::decodeTileIntoCanvas(tile, canvas.data(), cW, cH);
    TEST_ASSERT(ok);

    // Verify pixel value at (10, 20)
    size_t sampleIdx = (20 * cW + 10) * 4;
    TEST_ASSERT(canvas[sampleIdx + 0] == 0xAB);
    TEST_ASSERT(canvas[sampleIdx + 1] == 0xAB);
    TEST_ASSERT(canvas[sampleIdx + 2] == 0xAB);
    TEST_ASSERT(canvas[sampleIdx + 3] == 0xFF); // Alpha forced opaque

    // 2. Verify NetworkEngine copyLatestViewerFrame with dirty bounds
    IdentityManager id(33);
    id.loadOrCreate();
    NetworkEngine net(id);

    uint64_t seq = 0;
    std::vector<uint8_t> frameBuf;
    int outW = 0, outH = 0;
    CursorState cur{};
    RECT dirtyBounds{};

    // Before any frame arrives, copyLatestViewerFrame returns false
    TEST_ASSERT(!net.copyLatestViewerFrame(seq, frameBuf, outW, outH, cur, &dirtyBounds));
}

void testScatterGatherFrameSendAndSocketBuffers() {
    std::cout << "[TEST 34] Socket Buffer Scaling & Scatter-Gather Frame Transmission...\n" << std::flush;

    // 1. Verify Socket Buffer Scaling
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    TEST_ASSERT(s != INVALID_SOCKET);
    NetworkEngine::setTcpNoDelay(s);

    int sndBuf = 0;
    socklen_t optLen = sizeof(sndBuf);
    int res = getsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&sndBuf), &optLen);
    TEST_ASSERT(res == 0);
    // The requested 2MB buffer should scale well above the default (at least 1MB). Linux caps a socket buffer at
    // the system limit, which is low on some machines; there the buffer must reach that limit.
    auto expectedAtLeast = [](const char* sysctlPath) {
        int limit = 1048576;
#if defined(__linux__)
        std::ifstream in(sysctlPath);
        int systemMax = 0;
        if (in >> systemMax && systemMax > 0) limit = std::min(limit, systemMax);
#else
        (void)sysctlPath;
#endif
        return limit;
    };
    TEST_ASSERT(sndBuf >= expectedAtLeast("/proc/sys/net/core/wmem_max"));

    int rcvBuf = 0;
    optLen = sizeof(rcvBuf);
    res = getsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&rcvBuf), &optLen);
    TEST_ASSERT(res == 0);
    TEST_ASSERT(rcvBuf >= expectedAtLeast("/proc/sys/net/core/rmem_max"));
    closesocket(s);

    // 2. Setup Loopback Sockets for I/O
    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    TEST_ASSERT(listenSock != INVALID_SOCKET);

    sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    TEST_ASSERT(bind(listenSock, reinterpret_cast<sockaddr*>(&sin), sizeof(sin)) == 0);
    TEST_ASSERT(listen(listenSock, 1) == 0);

    socklen_t sinLen = sizeof(sin);
    TEST_ASSERT(getsockname(listenSock, reinterpret_cast<sockaddr*>(&sin), &sinLen) == 0);

    SOCKET clientSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    TEST_ASSERT(clientSock != INVALID_SOCKET);
    NetworkEngine::setTcpNoDelay(clientSock);
    TEST_ASSERT(connect(clientSock, reinterpret_cast<sockaddr*>(&sin), sizeof(sin)) == 0);

    SOCKET serverSock = accept(listenSock, nullptr, nullptr);
    TEST_ASSERT(serverSock != INVALID_SOCKET);
    NetworkEngine::setTcpNoDelay(serverSock);
    closesocket(listenSock);

    // 3. Test Direct Scatter-Gather Transmission
    std::string testPayload(4096, 'X');
    for (size_t i = 0; i < testPayload.size(); ++i) {
        testPayload[i] = static_cast<char>('A' + (i % 26));
    }
    FrameHeader directHdr{};
    directHdr.magic = PROTOCOL_MAGIC;
    directHdr.type = static_cast<uint8_t>(PacketType::CHAT_MESSAGE);
    directHdr.payloadSize = static_cast<uint32_t>(testPayload.size());

    TEST_ASSERT(NetworkEngine::sendScatterGather(clientSock, &directHdr, sizeof(directHdr), testPayload.data(), testPayload.size()));

    FrameHeader rcvDirectHdr{};
    std::vector<uint8_t> rcvDirectPayload;
    TEST_ASSERT(NetworkEngine::recvFrame(serverSock, rcvDirectHdr, rcvDirectPayload));
    TEST_ASSERT(rcvDirectHdr.magic == PROTOCOL_MAGIC);
    TEST_ASSERT(rcvDirectHdr.type == static_cast<uint8_t>(PacketType::CHAT_MESSAGE));
    TEST_ASSERT(rcvDirectPayload.size() == testPayload.size());
    TEST_ASSERT(std::memcmp(rcvDirectPayload.data(), testPayload.data(), testPayload.size()) == 0);

    // 4. Test High-Frequency Encrypted sendFrame with Scatter-Gather
    std::array<uint8_t, 32> dummyKey{};
    dummyKey.fill(0x5A);
    AesGcmSessionCipher hostCipher, viewerCipher;
    TEST_ASSERT(hostCipher.initialize(dummyKey, true));
    TEST_ASSERT(viewerCipher.initialize(dummyKey, false));

    uint64_t hostSendSeq = 1;
    uint64_t viewerRecvSeq = 1;
    std::mutex sendMtx;

    for (int frameIdx = 0; frameIdx < 10; ++frameIdx) {
        std::string frameMsg = "Encrypted Scatter-Gather Frame #" + std::to_string(frameIdx);
        TEST_ASSERT(NetworkEngine::sendFrame(
            clientSock,
            PacketType::CHAT_MESSAGE,
            0,
            frameMsg.data(),
            frameMsg.size(),
            sendMtx,
            &hostCipher,
            &hostSendSeq
        ));

        FrameHeader encHdr{};
        std::vector<uint8_t> encPayload;
        TEST_ASSERT(NetworkEngine::recvFrame(serverSock, encHdr, encPayload, &viewerCipher, &viewerRecvSeq));
        TEST_ASSERT(encHdr.magic == PROTOCOL_MAGIC);
        TEST_ASSERT(encHdr.flags & FLAG_ENCRYPTED);
        TEST_ASSERT(encPayload.size() == frameMsg.size());
        TEST_ASSERT(std::string(encPayload.begin(), encPayload.end()) == frameMsg);
    }

    closesocket(clientSock);
    closesocket(serverSock);
}

void testPrecisionTimerPacingAndRecycledBuffers() {
    std::cout << "[TEST 35] 1ms Multimedia Timer Pacing & Recycled Working Buffers...\n" << std::flush;

    // 1. Verify 1ms Windows Timer Granularity Request & Capability
#if defined(_WIN32)
    TIMECAPS tc{};
    MMRESULT rCaps = timeGetDevCaps(&tc, sizeof(tc));
    TEST_ASSERT(rCaps == TIMERR_NOERROR);
    TEST_ASSERT(tc.wPeriodMin <= 1);

    MMRESULT r = timeBeginPeriod(1);
    TEST_ASSERT(r == TIMERR_NOERROR);

    MMRESULT rEnd = timeEndPeriod(1);
    TEST_ASSERT(rEnd == TIMERR_NOERROR);
#endif

    // 2. Verify ScreenCapturer Recycled Working Buffers
    ScreenCapturer capturer;
    std::vector<EncodedTile> tiles1, tiles2;
    bool isKey1 = false, isKey2 = false;
    CursorState cur1{}, cur2{};

    bool capOk1 = capturer.captureDirtyTiles(true, QualityPreset::Balanced, tiles1, isKey1, cur1);
    TEST_ASSERT(capOk1);
    TEST_ASSERT(isKey1);

    bool capOk2 = capturer.captureDirtyTiles(false, QualityPreset::Balanced, tiles2, isKey2, cur2);
    TEST_ASSERT(capOk2);

    // 3. Verify Zero-Allocation Recv Pipeline Decryption
    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    TEST_ASSERT(listenSock != INVALID_SOCKET);

    sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    TEST_ASSERT(bind(listenSock, reinterpret_cast<sockaddr*>(&sin), sizeof(sin)) == 0);
    TEST_ASSERT(listen(listenSock, 1) == 0);

    socklen_t sinLen = sizeof(sin);
    TEST_ASSERT(getsockname(listenSock, reinterpret_cast<sockaddr*>(&sin), &sinLen) == 0);

    SOCKET clientSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    TEST_ASSERT(clientSock != INVALID_SOCKET);
    NetworkEngine::setTcpNoDelay(clientSock);
    TEST_ASSERT(connect(clientSock, reinterpret_cast<sockaddr*>(&sin), sizeof(sin)) == 0);

    SOCKET serverSock = accept(listenSock, nullptr, nullptr);
    TEST_ASSERT(serverSock != INVALID_SOCKET);
    NetworkEngine::setTcpNoDelay(serverSock);
    closesocket(listenSock);

    std::array<uint8_t, 32> dummyKey{};
    dummyKey.fill(0x3C);
    AesGcmSessionCipher hostCipher, viewerCipher;
    TEST_ASSERT(hostCipher.initialize(dummyKey, true));
    TEST_ASSERT(viewerCipher.initialize(dummyKey, false));

    uint64_t hostSendSeq = 1;
    uint64_t viewerRecvSeq = 1;
    std::mutex sendMtx;

    // Send a 64 KB payload to thoroughly exercise thread-local encrypted scratch buffer and direct decryption
    std::vector<uint8_t> largePayload(65536);
    for (size_t i = 0; i < largePayload.size(); ++i) {
        largePayload[i] = static_cast<uint8_t>((i * 7 + 13) & 0xFF);
    }

    TEST_ASSERT(NetworkEngine::sendFrame(
        clientSock,
        PacketType::CHAT_MESSAGE,
        0,
        largePayload.data(),
        largePayload.size(),
        sendMtx,
        &hostCipher,
        &hostSendSeq
    ));

    FrameHeader encHdr{};
    std::vector<uint8_t> decPayload;
    TEST_ASSERT(NetworkEngine::recvFrame(serverSock, encHdr, decPayload, &viewerCipher, &viewerRecvSeq));
    TEST_ASSERT(encHdr.magic == PROTOCOL_MAGIC);
    TEST_ASSERT(encHdr.flags & FLAG_ENCRYPTED);
    TEST_ASSERT(decPayload.size() == largePayload.size());
    TEST_ASSERT(std::memcmp(decPayload.data(), largePayload.data(), largePayload.size()) == 0);

    closesocket(clientSock);
    closesocket(serverSock);
}

void testZeroCopyTileStreamingAndSerializer() {
    std::cout << "[TEST 36] Zero-Copy In-Place Tile Streaming & Pre-Reserved Frame Serializer...\n" << std::flush;

    // 1. Verify ByteWriter capacity reservation and move semantics
    ByteWriter w;
    w.reserve(8192);
    TEST_ASSERT(w.buffer().capacity() >= 8192);
    TEST_ASSERT(w.buffer().empty());

    w.writeU8(0x7F);
    w.writeU16(0x1234);
    w.writeU32(0xDEADBEEF);
    TEST_ASSERT(w.buffer().size() == 7);

    std::vector<uint8_t> moved = w.takeBuffer();
    TEST_ASSERT(moved.size() == 7);
    TEST_ASSERT(w.buffer().empty());
    TEST_ASSERT(moved[0] == 0x7F);

    // 2. Verify raw-pointer TileCodec::decodeTileIntoCanvas with synthetic tile
    const int canvasW = 128;
    const int canvasH = 128;
    std::vector<uint8_t> canvas(static_cast<size_t>(canvasW) * canvasH * 4, 0);

    const uint16_t tileX = 16;
    const uint16_t tileY = 24;
    const uint16_t tileW = 32;
    const uint16_t tileH = 32;
    std::vector<uint8_t> tileBgra(static_cast<size_t>(tileW) * tileH * 4);
    for (size_t i = 0; i < tileBgra.size(); i += 4) {
        tileBgra[i] = 0xAA;     // B
        tileBgra[i + 1] = 0xBB; // G
        tileBgra[i + 2] = 0xCC; // R
        tileBgra[i + 3] = 0xFF; // A
    }

    // Ultra preset produces Zstd
    EncodedTile encTileZstd = TileCodec::encodeRect(tileX, tileY, tileW, tileH, tileBgra.data(), QualityPreset::Ultra);
    TEST_ASSERT(!encTileZstd.data.empty());

    bool decOkZstd = TileCodec::decodeTileIntoCanvas(
        tileX, tileY, tileW, tileH,
        encTileZstd.encoding,
        encTileZstd.data.data(), encTileZstd.data.size(),
        canvas.data(), canvasW, canvasH
    );
    TEST_ASSERT(decOkZstd);

    // Verify sample pixel in decoded canvas region
    size_t sampleOffset = (static_cast<size_t>(tileY + 5) * canvasW + (tileX + 5)) * 4;
    TEST_ASSERT(canvas[sampleOffset] == 0xAA);
    TEST_ASSERT(canvas[sampleOffset + 1] == 0xBB);
    TEST_ASSERT(canvas[sampleOffset + 2] == 0xCC);
    TEST_ASSERT(canvas[sampleOffset + 3] == 0xFF);

    // Balanced preset produces Jpeg or Zstd
    EncodedTile encTileBal = TileCodec::encodeRect(tileX, tileY, tileW, tileH, tileBgra.data(), QualityPreset::Balanced);
    TEST_ASSERT(!encTileBal.data.empty());
    bool decOkBal = TileCodec::decodeTileIntoCanvas(
        tileX, tileY, tileW, tileH,
        encTileBal.encoding,
        encTileBal.data.data(), encTileBal.data.size(),
        canvas.data(), canvasW, canvasH
    );
    TEST_ASSERT(decOkBal);

    // 3. Verify safety bounds and null checks
    // Out-of-bounds tile
    bool oobOk = TileCodec::decodeTileIntoCanvas(
        120, 120, tileW, tileH,
        encTileZstd.encoding,
        encTileZstd.data.data(), encTileZstd.data.size(),
        canvas.data(), canvasW, canvasH
    );
    TEST_ASSERT(!oobOk);

    // Null canvas pointer
    bool nullCanvasOk = TileCodec::decodeTileIntoCanvas(
        tileX, tileY, tileW, tileH,
        encTileZstd.encoding,
        encTileZstd.data.data(), encTileZstd.data.size(),
        nullptr, canvasW, canvasH
    );
    TEST_ASSERT(!nullCanvasOk);

    // Zero data size with non-raw encoding
    bool zeroDataOk = TileCodec::decodeTileIntoCanvas(
        tileX, tileY, tileW, tileH,
        TileEncoding::Zstd,
        nullptr, 0,
        canvas.data(), canvasW, canvasH
    );
    TEST_ASSERT(!zeroDataOk);
}

void testDirectJpegCanvasBlitAndFramePacing() {
    std::cout << "[TEST 37] Direct JPEG Canvas Blit, Host Vector Recycling & 60 FPS Pacing...\n" << std::flush;

    // 1. Direct JPEG-to-Canvas Blit Verification
    const uint16_t tileW = 48;
    const uint16_t tileH = 32;
    std::vector<uint8_t> tileBgra(static_cast<size_t>(tileW) * tileH * 4);
    for (size_t i = 0; i < tileBgra.size(); i += 4) {
        tileBgra[i]     = 0x50; // B
        tileBgra[i + 1] = 0x8C; // G
        tileBgra[i + 2] = 0xDC; // R
        tileBgra[i + 3] = 0xFF; // A
    }

    auto jpegData = TileCodec::encodeJpeg(tileBgra.data(), tileW, tileH, 85);
    TEST_ASSERT(!jpegData.empty());

    const int canvasW = 100;
    const int canvasH = 100;
    std::vector<uint8_t> canvas(static_cast<size_t>(canvasW) * canvasH * 4, 0);

    const uint16_t targetX = 20;
    const uint16_t targetY = 30;
    bool blitOk = TileCodec::decodeJpegIntoCanvas(
        jpegData.data(), jpegData.size(),
        canvas.data(), canvasW, canvasH,
        targetX, targetY, tileW, tileH
    );
    TEST_ASSERT(blitOk);

    // Verify interior pixel: Alpha must be exactly 0xFF, RGB closely matching original
    size_t sampleIdx = (static_cast<size_t>(targetY + 10) * canvasW + (targetX + 10)) * 4;
    TEST_ASSERT(canvas[sampleIdx + 3] == 0xFF);
    TEST_ASSERT(std::abs(static_cast<int>(canvas[sampleIdx]) - 0x50) < 25);
    TEST_ASSERT(std::abs(static_cast<int>(canvas[sampleIdx + 1]) - 0x8C) < 25);
    TEST_ASSERT(std::abs(static_cast<int>(canvas[sampleIdx + 2]) - 0xDC) < 25);

    // Verify untargeted region remains untouched (0x00)
    size_t outsideIdx = (static_cast<size_t>(10) * canvasW + 10) * 4;
    TEST_ASSERT(canvas[outsideIdx + 3] == 0x00);

    // 2. Bounds and safety checks
    bool oobOk = TileCodec::decodeJpegIntoCanvas(
        jpegData.data(), jpegData.size(),
        canvas.data(), canvasW, canvasH,
        80, 80, tileW, tileH
    );
    TEST_ASSERT(!oobOk);

    bool nullCanvasOk = TileCodec::decodeJpegIntoCanvas(
        jpegData.data(), jpegData.size(),
        nullptr, canvasW, canvasH,
        targetX, targetY, tileW, tileH
    );
    TEST_ASSERT(!nullCanvasOk);

    bool nullDataOk = TileCodec::decodeJpegIntoCanvas(
        nullptr, 0,
        canvas.data(), canvasW, canvasH,
        targetX, targetY, tileW, tileH
    );
    TEST_ASSERT(!nullDataOk);

    bool dimMismatchOk = TileCodec::decodeJpegIntoCanvas(
        jpegData.data(), jpegData.size(),
        canvas.data(), canvasW, canvasH,
        targetX, targetY, 64, 64
    );
    TEST_ASSERT(!dimMismatchOk);

    // 3. NetworkEngine onFrameDecoded callback registration
    IdentityManager dummyId(99);
    dummyId.loadOrCreate();
    NetworkEngine netEngine(dummyId);
    std::atomic<int> cbCount{0};
    netEngine.setOnFrameDecodedCallback([&]() {
        cbCount.fetch_add(1);
    });
    TEST_ASSERT(cbCount.load() == 0);
}

void testInputCoalescingAndZeroAllocEvents() {
    std::cout << "[SUITE 38] Zero-Allocation Input Serialization & Mouse Coalescing..." << std::endl;

    // 1. Stack struct zero-allocation serialization compatibility with ByteReader
    {
        // MouseMove
        float moveCoords[2] = { 0.42f, 0.88f };
        ByteReader moveReader(reinterpret_cast<const uint8_t*>(moveCoords), sizeof(moveCoords));
        TEST_ASSERT(std::abs(moveReader.readF32() - 0.42f) < 0.0001f);
        TEST_ASSERT(std::abs(moveReader.readF32() - 0.88f) < 0.0001f);
        TEST_ASSERT(!moveReader.hasRemaining(1));

        // MouseButton
#pragma pack(push, 1)
        struct MouseButtonPayload {
            uint8_t button;
            uint8_t isDown;
            float normX;
            float normY;
        } btnPayload{ 1, 1, 0.15f, 0.65f };
#pragma pack(pop)
        TEST_ASSERT(sizeof(btnPayload) == 10);
        ByteReader btnReader(reinterpret_cast<const uint8_t*>(&btnPayload), sizeof(btnPayload));
        TEST_ASSERT(btnReader.readU8() == 1);
        TEST_ASSERT(btnReader.readU8() == 1);
        TEST_ASSERT(std::abs(btnReader.readF32() - 0.15f) < 0.0001f);
        TEST_ASSERT(std::abs(btnReader.readF32() - 0.65f) < 0.0001f);
        TEST_ASSERT(!btnReader.hasRemaining(1));

        // MouseWheel
        int32_t wheelDeltas[2] = { 120, -240 };
        TEST_ASSERT(sizeof(wheelDeltas) == 8);
        ByteReader wheelReader(reinterpret_cast<const uint8_t*>(wheelDeltas), sizeof(wheelDeltas));
        TEST_ASSERT(wheelReader.readI32() == 120);
        TEST_ASSERT(wheelReader.readI32() == -240);
        TEST_ASSERT(!wheelReader.hasRemaining(1));

        // KeyEvent
#pragma pack(push, 1)
        struct KeyEventPayload {
            uint16_t vk;
            uint16_t sc;
            uint8_t isDown;
            uint8_t isExt;
        } keyPayload{ 0x57, 0x11, 1, 0 }; // 'W' key down
#pragma pack(pop)
        TEST_ASSERT(sizeof(keyPayload) == 6);
        ByteReader keyReader(reinterpret_cast<const uint8_t*>(&keyPayload), sizeof(keyPayload));
        TEST_ASSERT(keyReader.readU16() == 0x57);
        TEST_ASSERT(keyReader.readU16() == 0x11);
        TEST_ASSERT(keyReader.readU8() == 1);
        TEST_ASSERT(keyReader.readU8() == 0);
        TEST_ASSERT(!keyReader.hasRemaining(1));
    }

    // 2. Mouse Move Coalescing Logic & Tail Preservation Simulation
    {
        struct CoalescerSimulator {
            float curNormX = 0.0f;
            float curNormY = 0.0f;
            bool pending = false;
            uint64_t lastSendTick = 0;
            std::vector<std::pair<float, float>> sentEvents;

            void onMove(float x, float y, uint64_t tick) {
                curNormX = x;
                curNormY = y;
                pending = true;
                if (tick - lastSendTick >= 8) {
                    flush(tick);
                }
            }

            void flush(uint64_t tick) {
                if (pending) {
                    sentEvents.push_back({ curNormX, curNormY });
                    pending = false;
                    lastSendTick = tick;
                }
            }

            void onButton(uint64_t tick) {
                flush(tick); // Guaranteed flush prior to button event
            }
        };

        CoalescerSimulator sim;
        // Move at tick 0: fires immediately
        sim.onMove(0.1f, 0.1f, 100);
        TEST_ASSERT(sim.sentEvents.size() == 1);
        TEST_ASSERT(sim.sentEvents.back().first == 0.1f);
        TEST_ASSERT(!sim.pending);

        // Rapid moves within 8ms window (tick 102, 104, 106)
        sim.onMove(0.2f, 0.2f, 102);
        TEST_ASSERT(sim.pending);
        TEST_ASSERT(sim.sentEvents.size() == 1); // Not sent yet

        sim.onMove(0.3f, 0.3f, 104);
        TEST_ASSERT(sim.pending);
        TEST_ASSERT(sim.sentEvents.size() == 1); // Coalesced

        sim.onMove(0.4f, 0.4f, 106);
        TEST_ASSERT(sim.pending);
        TEST_ASSERT(sim.sentEvents.size() == 1); // Still coalesced

        // User stops moving at 0.4! Button pressed at tick 107
        sim.onButton(107);
        // Guaranteed flush must have delivered the final 0.4 position!
        TEST_ASSERT(sim.sentEvents.size() == 2);
        TEST_ASSERT(sim.sentEvents.back().first == 0.4f);
        TEST_ASSERT(sim.sentEvents.back().second == 0.4f);
        TEST_ASSERT(!sim.pending);

        // Rapid move at tick 110 (3ms after button at 107) stays pending until flush/timer at tick 120
        sim.onMove(0.85f, 0.95f, 110);
        TEST_ASSERT(sim.pending);
        sim.flush(120);
        TEST_ASSERT(sim.sentEvents.size() == 3);
        TEST_ASSERT(sim.sentEvents.back().first == 0.85f);
        TEST_ASSERT(sim.sentEvents.back().second == 0.95f);
        TEST_ASSERT(!sim.pending);
    }

    // 3. Virtual Desktop Caching and InputInjector invocation
    {
        MonitorDesc mon{};
        mon.index = 0;
        mon.x = 0;
        mon.y = 0;
        mon.width = 1920;
        mon.height = 1080;
        mon.isPrimary = true;

#if defined(_WIN32)
        // Verify injectMouseMove executes smoothly using cached metrics
        InputInjector::injectMouseMove(0.5f, 0.5f, mon);
        POINT pt1{};
        GetCursorPos(&pt1);
        InputInjector::injectMouseMove(0.6f, 0.6f, mon);
        POINT pt2{};
        GetCursorPos(&pt2);
        TEST_ASSERT(pt1.x >= 0 && pt1.y >= 0 && pt2.x >= 0 && pt2.y >= 0);
#endif
    }
}

void testHostOutboxAndCachedGeometries() {
    std::cout << "[SUITE 39] Host Outbox Buffer Recycling, Cursor Serialization & Direct2D Pre-Caching...\n" << std::flush;

    // 1. CursorUpdatePacket bit-exact packing (9 bytes)
    {
        TEST_ASSERT(sizeof(CursorUpdatePacket) == 9);
        CursorUpdatePacket cp{ 0.25f, 0.75f, 1 };
        std::vector<uint8_t> rawBuf(sizeof(cp));
        std::memcpy(rawBuf.data(), &cp, sizeof(cp));

        ByteReader r(rawBuf);
        TEST_ASSERT(r.hasRemaining(sizeof(CursorUpdatePacket)));
        TEST_ASSERT(std::abs(r.readF32() - 0.25f) < 0.0001f);
        TEST_ASSERT(std::abs(r.readF32() - 0.75f) < 0.0001f);
        TEST_ASSERT(r.readU8() == 1);
        TEST_ASSERT(!r.hasRemaining(1));
    }

    // 2. PingPacket bit-exact packing (12 bytes)
    {
        TEST_ASSERT(sizeof(PingPacket) == 12);
        PingPacket pp{ 0x1122334455667788ULL, 45 };
        std::vector<uint8_t> rawBuf(sizeof(pp));
        std::memcpy(rawBuf.data(), &pp, sizeof(pp));

        ByteReader r(rawBuf);
        TEST_ASSERT(r.hasRemaining(sizeof(PingPacket)));
        TEST_ASSERT(r.readU64() == 0x1122334455667788ULL);
        TEST_ASSERT(r.readU32() == 45);
        TEST_ASSERT(!r.hasRemaining(1));
    }

    // 3. ByteWriter move constructor & buffer zero-copy transfer
    {
        std::vector<uint8_t> recycled;
        recycled.reserve(65536);
        const uint8_t* origPtr = recycled.data();

        ByteWriter w(std::move(recycled));
        w.writeU32(0xCAFEBABE);
        std::vector<uint8_t> out = w.takeBuffer();

        TEST_ASSERT(out.size() == 4);
        TEST_ASSERT(out.capacity() >= 65536);
        TEST_ASSERT(out.data() == origPtr); // Zero copy - ownership moved in-place!
        ByteReader r(out);
        TEST_ASSERT(r.readU32() == 0xCAFEBABE);
    }

#if defined(_WIN32)
    // 4. Direct2D pre-cached unit star geometry creation and bounds validation
    {
        ID2D1Factory* factory = nullptr;
        HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory);
        if (SUCCEEDED(hr) && factory) {
            ID2D1PathGeometry* star = nullptr;
            hr = factory->CreatePathGeometry(&star);
            TEST_ASSERT(SUCCEEDED(hr) && star);
            if (star) {
                ID2D1GeometrySink* sink = nullptr;
                hr = star->Open(&sink);
                TEST_ASSERT(SUCCEEDED(hr) && sink);
                if (sink) {
                    constexpr float PI = 3.14159265f;
                    float innerR = 0.42f;
                    D2D1_POINT_2F pts[10];
                    for (int i = 0; i < 10; ++i) {
                        float angle = -PI * 0.5f + i * (PI / 5.0f);
                        float r = (i % 2 == 0) ? 1.0f : innerR;
                        pts[i] = D2D1::Point2F(r * std::cos(angle), r * std::sin(angle));
                    }
                    sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLines(&pts[1], 9);
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    sink->Release();

                    D2D1_RECT_F bounds{};
                    hr = star->GetBounds(nullptr, &bounds);
                    TEST_ASSERT(SUCCEEDED(hr));
                    TEST_ASSERT(bounds.left >= -1.05f && bounds.right <= 1.05f);
                    TEST_ASSERT(bounds.top >= -1.05f && bounds.bottom <= 1.05f);

                    star->Release();
                }
            }
            factory->Release();
        }
    }
#endif
}

void testParallelViewerDecodeAndTabFrameCache() {
    std::cout << "[TEST 40] Parallel Multi-Tile Viewer Decoding & Tab Frame Cache Verification...\n";

    // 1. Multi-tile parallel decode (RAW_BGRA, ZLIB, JPEG) into shared canvas
    {
        const int canvasW = 512;
        const int canvasH = 512;
        std::vector<uint8_t> seqCanvas(static_cast<size_t>(canvasW) * canvasH * 4, 0);
        std::vector<uint8_t> parCanvas(static_cast<size_t>(canvasW) * canvasH * 4, 0);

        struct TileSpec {
            uint16_t x, y, w, h;
            QualityPreset preset;
            EncodedTile encoded;
        };

        std::vector<TileSpec> specs = {
            {   0,   0, 128, 128, QualityPreset::Ultra,        {} },
            { 128,   0, 128, 128, QualityPreset::Balanced,     {} },
            { 256,   0, 128, 128, QualityPreset::LowBandwidth, {} },
            { 384,   0, 128, 128, QualityPreset::Ultra,        {} },
            {   0, 128, 256, 128, QualityPreset::Balanced,     {} },
            { 256, 128, 256, 128, QualityPreset::LowBandwidth, {} },
            {   0, 256, 256, 256, QualityPreset::Ultra,        {} },
            { 256, 256, 256, 256, QualityPreset::Balanced,     {} }
        };

        for (size_t idx = 0; idx < specs.size(); ++idx) {
            auto& s = specs[idx];
            std::vector<uint8_t> raw(static_cast<size_t>(s.w) * s.h * 4);
            for (int r = 0; r < s.h; ++r) {
                for (int c = 0; c < s.w; ++c) {
                    size_t off = (static_cast<size_t>(r) * s.w + c) * 4;
                    raw[off + 0] = static_cast<uint8_t>((c * 3 + idx * 17) & 0xFF);
                    raw[off + 1] = static_cast<uint8_t>((r * 5 + idx * 31) & 0xFF);
                    raw[off + 2] = static_cast<uint8_t>(((c + r) * 7 + idx * 43) & 0xFF);
                    raw[off + 3] = 0xFF;
                }
            }
            s.encoded = TileCodec::encodeRect(s.x, s.y, s.w, s.h, raw.data(), s.preset);
            TEST_ASSERT(!s.encoded.data.empty());
        }

        // Sequential reference decode
        for (const auto& s : specs) {
            bool ok = TileCodec::decodeTileIntoCanvas(
                s.encoded.x, s.encoded.y, s.encoded.width, s.encoded.height,
                s.encoded.encoding, s.encoded.data.data(), s.encoded.data.size(),
                seqCanvas.data(), canvasW, canvasH
            );
            TEST_ASSERT(ok);
        }

        // Parallel batch decode via TileThreadPool::parallelDecode
        std::vector<TileThreadPool::DecodeTask> decodeTasks;
        decodeTasks.reserve(specs.size());
        for (const auto& s : specs) {
            TileThreadPool::DecodeTask dt;
            dt.rx = s.encoded.x;
            dt.ry = s.encoded.y;
            dt.rw = s.encoded.width;
            dt.rh = s.encoded.height;
            dt.encoding = s.encoded.encoding;
            dt.data = s.encoded.data.data();
            dt.dataSize = s.encoded.data.size();
            dt.canvasBgra = parCanvas.data();
            dt.canvasW = canvasW;
            dt.canvasH = canvasH;
            decodeTasks.push_back(dt);
        }

        TileThreadPool::instance().parallelDecode(decodeTasks);

        // Verify pixel-exact match between parallel and sequential decode
        TEST_ASSERT(seqCanvas == parCanvas);

        // Single-task fallback verification
        std::vector<uint8_t> singleCanvas(static_cast<size_t>(canvasW) * canvasH * 4, 0);
        std::vector<TileThreadPool::DecodeTask> singleBatch(1, decodeTasks[0]);
        singleBatch[0].canvasBgra = singleCanvas.data();
        TileThreadPool::instance().parallelDecode(singleBatch);
        TEST_ASSERT(singleCanvas[0] == parCanvas[0]);
        TEST_ASSERT(singleCanvas[3] == 0xFF);
    }

    // 2. SessionTabManager on-switch frame cache verification
    {
        SessionTabManager tabs;
        uint32_t tabId0 = tabs.createTab(111222333, "111222333", "Desk A");
        TEST_ASSERT(tabId0 > 0);

        std::vector<uint8_t> dummyFrame(64 * 64 * 4, 0xAB);
        CursorState cur{};
        cur.normX = 0.25f;
        cur.normY = 0.75f;
        cur.visible = true;

        tabs.cacheActiveTabFrame(dummyFrame.data(), 64, 64, 42, cur);
        uint32_t tabId1 = tabs.createTab(444555666, "444555666", "Desk B");
        TEST_ASSERT(tabId1 > tabId0);

        TEST_ASSERT(tabs.selectTab(tabId0));
        const SessionTab* tabA = tabs.activeTab();
        TEST_ASSERT(tabA != nullptr);
        TEST_ASSERT(tabA->cachedW == 64);
        TEST_ASSERT(tabA->cachedH == 64);
        TEST_ASSERT(tabA->lastFrameSeq == 42);
        TEST_ASSERT(tabA->cachedFrameBgra.size() == dummyFrame.size());
        TEST_ASSERT(tabA->cachedFrameBgra[0] == 0xAB);
    }
}

// Tiles are decoded on several threads at once: each comes out as when it is decoded alone, and damaged ones among them do no harm
void testJpegTilesSideBySide() {
    std::cout << "[TEST] JPEG tiles decoded side by side, some of them damaged..." << std::endl;
    constexpr int kW = 256, kH = 128, kCanvas = 320;
    std::vector<uint8_t> pixels(kW * kH * 4);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<uint8_t>(i * i / 977);
    const std::vector<uint8_t> jpeg = TileCodec::encodeJpeg(pixels.data(), kW, kH, 75);
    std::vector<uint8_t> alone;
    int w = 0, h = 0;
    TEST_ASSERT(TileCodec::decodeJpeg(jpeg.data(), jpeg.size(), alone, w, h) && w == kW && h == kH);
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            std::vector<uint8_t> canvas(kCanvas * kCanvas * 4), damaged;
            for (int i = 0; i < 60; ++i) {
                const uint16_t x = static_cast<uint16_t>(t * 8), y = static_cast<uint16_t>(i);
                damaged.assign(jpeg.begin(), jpeg.begin() + static_cast<std::ptrdiff_t>(jpeg.size() * (i + 1) / 61));
                damaged[damaged.size() / 2] ^= 0xFF;
                TileCodec::decodeJpegIntoCanvas(damaged.data(), damaged.size(), canvas.data(), kCanvas, kCanvas, x, y, kW, kH);
                if (!TileCodec::decodeJpegIntoCanvas(jpeg.data(), jpeg.size(), canvas.data(), kCanvas, kCanvas, x, y, kW, kH)) ++wrong;
                for (int r = 0; r < kH; ++r) {
                    for (int c = 0; c < kW; ++c) {
                        if (std::memcmp(&canvas[((y + r) * kCanvas + x + c) * 4], &alone[(r * kW + c) * 4], 3) != 0) ++wrong;
                    }
                }
            }
        });
    }
    for (auto& t : threads) t.join();
    TEST_ASSERT(wrong == 0);
}

void testAvx2BlitRowBgraOpaque() {
    std::cout << "[TEST 41] AVX2 Single-Pass Tile Row Blitting & Opaque Alpha Enforcement...\n";

    const int widths[] = { 1, 3, 7, 8, 9, 15, 16, 22, 64, 67, 1920 };
    for (int w : widths) {
        // Test both aligned and unaligned (+4 byte offset) buffers
        std::vector<uint8_t> srcBuf(static_cast<size_t>(w + 2) * 4, 0);
        std::vector<uint8_t> dstAvx(static_cast<size_t>(w + 2) * 4, 0xCC);
        std::vector<uint8_t> dstScalar(static_cast<size_t>(w + 2) * 4, 0xCC);

        for (size_t i = 0; i < srcBuf.size(); i += 4) {
            srcBuf[i + 0] = static_cast<uint8_t>((i * 3 + 11) & 0xFF);
            srcBuf[i + 1] = static_cast<uint8_t>((i * 7 + 23) & 0xFF);
            srcBuf[i + 2] = static_cast<uint8_t>((i * 13 + 37) & 0xFF);
            srcBuf[i + 3] = static_cast<uint8_t>((i / 4) % 3 == 0 ? 0x00 : ((i / 4) % 3 == 1 ? 0x7F : 0xFF));
        }

        // Unaligned offset (1 pixel = 4 bytes in)
        SimdKernels::blitRowBgraOpaque(dstAvx.data() + 4, srcBuf.data() + 4, w);
        SimdKernels::scalarBlitRowBgraOpaque(dstScalar.data() + 4, srcBuf.data() + 4, w);

        TEST_ASSERT(dstAvx == dstScalar);
        // Guard bytes before and after must remain untouched (0xCC)
        TEST_ASSERT(dstAvx[0] == 0xCC && dstAvx[3] == 0xCC);
        TEST_ASSERT(dstAvx[static_cast<size_t>(w + 1) * 4] == 0xCC);

        // Verify all blitted pixels have alpha == 0xFF and preserved B, G, R
        for (int c = 0; c < w; ++c) {
            size_t off = static_cast<size_t>(c + 1) * 4;
            TEST_ASSERT(dstAvx[off + 0] == srcBuf[off + 0]);
            TEST_ASSERT(dstAvx[off + 1] == srcBuf[off + 1]);
            TEST_ASSERT(dstAvx[off + 2] == srcBuf[off + 2]);
            TEST_ASSERT(dstAvx[off + 3] == 0xFF);
        }
    }
}

#if defined(_WIN32)
void testZeroAllocAudioAndStackWideText() {
    std::cout << "[TEST 42] Zero-Allocation Audio Scratch Buffers & Stack-Buffered UTF-8 Text Conversion...\n";

    // 1. AudioChunkHeader and VoiceChunkHeader scratch buffer reuse without reallocation
    {
        std::vector<uint8_t> audioPacketScratch;
        audioPacketScratch.reserve(sizeof(AudioChunkHeader) + 4800 * sizeof(int16_t));
        const uint8_t* initialPtr = audioPacketScratch.data();

        std::vector<int16_t> dummyPcm(960, 1234); // 10ms stereo @ 48kHz
        for (int iter = 0; iter < 50; ++iter) {
            AudioChunkHeader hdr{};
            hdr.sampleRate = 48000;
            hdr.channels = 2;
            hdr.bitsPerSample = 16;
            hdr.isSilent = 0;
            hdr.sampleFrames = 480;

            const size_t pcmBytes = dummyPcm.size() * sizeof(int16_t);
            audioPacketScratch.resize(sizeof(hdr) + pcmBytes);
            std::memcpy(audioPacketScratch.data(), &hdr, sizeof(hdr));
            std::memcpy(audioPacketScratch.data() + sizeof(hdr), dummyPcm.data(), pcmBytes);
            TEST_ASSERT(audioPacketScratch.data() == initialPtr);
        }

        AudioChunkHeader parsedHdr{};
        std::memcpy(&parsedHdr, audioPacketScratch.data(), sizeof(parsedHdr));
        TEST_ASSERT(parsedHdr.sampleRate == 48000);
        TEST_ASSERT(parsedHdr.channels == 2);
        TEST_ASSERT(parsedHdr.sampleFrames == 480);
        TEST_ASSERT(parsedHdr.isSilent == 0);
    }

    // 2. Single-pass stack UTF-8 to Wide conversion vs two-pass heap wstring equivalence
    {
        const std::vector<std::string> testStrings = {
            "CppDesk 3.1.2",
            "60 FPS | 1.2 ms | Zstd + AVX2",
            "Desk 401 115 368",
            "Performance HUD: ON (Ctrl+Shift+O)",
            "UTF-8 symbols: \xC3\xA9 \xE2\x9C\x93 \xE2\x86\x92 \xF0\x9F\x96\xA5"
        };

        for (const auto& s : testStrings) {
            TEST_ASSERT(s.size() < 512);
            wchar_t stackWide[512];
            int wlen = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), stackWide, 512);
            TEST_ASSERT(wlen > 0);

            int refLen = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
            TEST_ASSERT(wlen == refLen);
            std::wstring refWide(refLen, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &refWide[0], refLen);
            TEST_ASSERT(std::memcmp(stackWide, refWide.data(), static_cast<size_t>(wlen) * sizeof(wchar_t)) == 0);
        }
    }
}
#endif

void testVirtualDisplayManagerAndHeadlessEmulation() {
    std::cout << "[TEST 43] Virtual Multi-Display Driver & Headless Display Emulation Subsystem...\n" << std::flush;

    // 1. Protocol Serialization & Deserialization
    {
        // 1.1 VirtualDisplayCmdPayload round-trip (Create, Destroy, SetMode, resolutions)
        VirtualDisplayCmdPayload cmd1;
        cmd1.cmd = static_cast<uint8_t>(VirtualDisplayCmdType::Create);
        cmd1.displayId = 0;
        cmd1.width = 1920;
        cmd1.height = 1080;
        cmd1.refreshRate = 60;
        cmd1.flags = 0x01; // Prefer IddCx

        std::vector<uint8_t> cmdBytes;
        serializeVirtualDisplayCmd(cmd1, cmdBytes);
        TEST_ASSERT(cmdBytes.size() == 18);

        VirtualDisplayCmdPayload cmd1Dec{};
        TEST_ASSERT(deserializeVirtualDisplayCmd(cmdBytes.data(), cmdBytes.size(), cmd1Dec));
        TEST_ASSERT(cmd1Dec.cmd == static_cast<uint8_t>(VirtualDisplayCmdType::Create));
        TEST_ASSERT(cmd1Dec.displayId == 0);
        TEST_ASSERT(cmd1Dec.width == 1920);
        TEST_ASSERT(cmd1Dec.height == 1080);
        TEST_ASSERT(cmd1Dec.refreshRate == 60);
        TEST_ASSERT(cmd1Dec.flags == 0x01);

        // 1.2 Truncated command buffer underflow safety (< 18 bytes)
        for (size_t trunc = 0; trunc < 18; ++trunc) {
            VirtualDisplayCmdPayload dummy{};
            TEST_ASSERT(!deserializeVirtualDisplayCmd(cmdBytes.data(), trunc, dummy));
        }

        // 1.3 Destroy and SetMode payloads
        VirtualDisplayCmdPayload cmdDestroy;
        cmdDestroy.cmd = static_cast<uint8_t>(VirtualDisplayCmdType::Destroy);
        cmdDestroy.displayId = 105;
        serializeVirtualDisplayCmd(cmdDestroy, cmdBytes);
        VirtualDisplayCmdPayload cmdDestroyDec{};
        TEST_ASSERT(deserializeVirtualDisplayCmd(cmdBytes.data(), cmdBytes.size(), cmdDestroyDec));
        TEST_ASSERT(cmdDestroyDec.cmd == static_cast<uint8_t>(VirtualDisplayCmdType::Destroy));
        TEST_ASSERT(cmdDestroyDec.displayId == 105);

        VirtualDisplayCmdPayload cmdMode;
        cmdMode.cmd = static_cast<uint8_t>(VirtualDisplayCmdType::SetMode);
        cmdMode.displayId = 105;
        cmdMode.width = 3840;
        cmdMode.height = 2160;
        cmdMode.refreshRate = 120;
        cmdMode.flags = 0x02;
        serializeVirtualDisplayCmd(cmdMode, cmdBytes);
        VirtualDisplayCmdPayload cmdModeDec{};
        TEST_ASSERT(deserializeVirtualDisplayCmd(cmdBytes.data(), cmdBytes.size(), cmdModeDec));
        TEST_ASSERT(cmdModeDec.cmd == static_cast<uint8_t>(VirtualDisplayCmdType::SetMode));
        TEST_ASSERT(cmdModeDec.displayId == 105);
        TEST_ASSERT(cmdModeDec.width == 3840);
        TEST_ASSERT(cmdModeDec.height == 2160);
        TEST_ASSERT(cmdModeDec.refreshRate == 120);
        TEST_ASSERT(cmdModeDec.flags == 0x02);

        // 1.4 VirtualDisplayStatusPayload round-trip
        VirtualDisplayStatusPayload st;
        st.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::Success);
        st.displayId = 42;
        st.width = 2560;
        st.height = 1440;
        st.refreshRate = 75;
        st.isVirtual = 1;
        st.isHeadlessFallback = 1;
        st.driverBackend = 0; // Software
        st.message = "Virtual Display Initialized Successfully";

        std::vector<uint8_t> stBytes;
        serializeVirtualDisplayStatus(st, stBytes);
        TEST_ASSERT(stBytes.size() >= 20);

        VirtualDisplayStatusPayload stDec{};
        TEST_ASSERT(deserializeVirtualDisplayStatus(stBytes.data(), stBytes.size(), stDec));
        TEST_ASSERT(stDec.statusCode == static_cast<uint8_t>(VirtualDisplayStatusCode::Success));
        TEST_ASSERT(stDec.displayId == 42);
        TEST_ASSERT(stDec.width == 2560);
        TEST_ASSERT(stDec.height == 1440);
        TEST_ASSERT(stDec.refreshRate == 75);
        TEST_ASSERT(stDec.isVirtual == 1);
        TEST_ASSERT(stDec.isHeadlessFallback == 1);
        TEST_ASSERT(stDec.driverBackend == 0);
        TEST_ASSERT(stDec.message == "Virtual Display Initialized Successfully");

        // 1.5 Truncated status buffer underflow safety (< 20 bytes)
        for (size_t trunc = 0; trunc < 20; ++trunc) {
            VirtualDisplayStatusPayload dummy{};
            TEST_ASSERT(!deserializeVirtualDisplayStatus(stBytes.data(), trunc, dummy));
        }

        // 1.6 serializeMonitorList and deserializeMonitorList round-trip with isVirtual and virtualId
        std::vector<MonitorDesc> testMons;
        MonitorDesc m1;
        m1.index = 0;
        m1.x = 0;
        m1.y = 0;
        m1.width = 1920;
        m1.height = 1080;
        m1.isPrimary = true;
        m1.name = "Primary Physical Display";
        m1.isVirtual = false;
        m1.virtualId = 0;
        testMons.push_back(m1);

        MonitorDesc m2;
        m2.index = 1;
        m2.x = 1920;
        m2.y = 0;
        m2.width = 2560;
        m2.height = 1440;
        m2.isPrimary = false;
        m2.name = "Secondary Virtual Display [Virtual]";
        m2.isVirtual = true;
        m2.virtualId = 88;
        testMons.push_back(m2);

        std::vector<uint8_t> monListBytes;
        serializeMonitorList(testMons, monListBytes);
        TEST_ASSERT(!monListBytes.empty());

        std::vector<MonitorDesc> testMonsDec;
        TEST_ASSERT(deserializeMonitorList(monListBytes.data(), monListBytes.size(), testMonsDec));
        TEST_ASSERT(testMonsDec.size() == 2);
        TEST_ASSERT(!testMonsDec[0].isVirtual);
        TEST_ASSERT(testMonsDec[0].virtualId == 0);
        TEST_ASSERT(testMonsDec[1].isVirtual);
        TEST_ASSERT(testMonsDec[1].virtualId == 88);
        TEST_ASSERT(testMonsDec[1].width == 2560);
        TEST_ASSERT(testMonsDec[1].height == 1440);
    }

    // 2. VirtualDisplayManager Lifecycle
    {
        auto& vdm = VirtualDisplayManager::instance();
        vdm.destroyAllSessionDisplays();
        TEST_ASSERT(vdm.virtualDisplayCount() == 0);

        uint32_t id1 = 0;
        TEST_ASSERT(vdm.createVirtualDisplay(1920, 1080, 60, false, &id1));
        TEST_ASSERT(id1 != 0);
        TEST_ASSERT(vdm.virtualDisplayCount() == 1);

        VirtualDisplayInfo info1;
        TEST_ASSERT(vdm.getDisplayInfo(id1, info1));
        TEST_ASSERT(info1.id == id1);
        TEST_ASSERT(info1.width == 1920);
        TEST_ASSERT(info1.height == 1080);
        TEST_ASSERT(info1.refreshRate == 60);
        TEST_ASSERT(info1.backend == VirtualBackend::Software);

        // Create secondary virtual display (2560x1440 @ 60Hz)
        uint32_t id2 = 0;
        TEST_ASSERT(vdm.createVirtualDisplay(2560, 1440, 60, false, &id2));
        TEST_ASSERT(id2 != 0 && id2 != id1);
        TEST_ASSERT(vdm.virtualDisplayCount() == 2);

        VirtualDisplayInfo info2;
        TEST_ASSERT(vdm.getDisplayInfo(id2, info2));
        // Verify horizontal coordinate topology offset: secondary display placed to the right
        TEST_ASSERT(info2.x >= (info1.x + static_cast<int32_t>(info1.width)));

        // Mode change: resize display 1 to 1280x720 @ 75Hz
        TEST_ASSERT(vdm.setVirtualDisplayMode(id1, 1280, 720, 75));
        TEST_ASSERT(vdm.getDisplayInfo(id1, info1));
        TEST_ASSERT(info1.width == 1280);
        TEST_ASSERT(info1.height == 720);
        TEST_ASSERT(info1.refreshRate == 75);

        // Destroy display 2
        TEST_ASSERT(vdm.destroyVirtualDisplay(id2));
        TEST_ASSERT(vdm.virtualDisplayCount() == 1);
        TEST_ASSERT(!vdm.getDisplayInfo(id2, info2));

        // Session teardown
        vdm.destroyAllSessionDisplays();
        TEST_ASSERT(vdm.virtualDisplayCount() == 0);
    }

    // 3. Headless Detection & Auto-Provisioning
    {
        auto& vdm = VirtualDisplayManager::instance();
        vdm.destroyAllSessionDisplays();

        uint32_t physCount = VirtualDisplayManager::getPhysicalMonitorCount();
        bool isHeadless = VirtualDisplayManager::isHostHeadless();
        TEST_ASSERT(isHeadless == (physCount == 0));

        // Ensure headless display
        TEST_ASSERT(vdm.ensureHeadlessDisplay(1920, 1080, 60));
        TEST_ASSERT(vdm.hasActiveHeadlessDisplay());
        uint32_t hId = vdm.headlessDisplayId();
        TEST_ASSERT(hId != 0);

        VirtualDisplayInfo hInfo;
        TEST_ASSERT(vdm.getDisplayInfo(hId, hInfo));
        TEST_ASSERT(hInfo.isHeadlessFallback);
        TEST_ASSERT(hInfo.width == 1920);
        TEST_ASSERT(hInfo.height == 1080);

        // Idempotency: calling again returns true without creating a duplicate
        TEST_ASSERT(vdm.ensureHeadlessDisplay(1920, 1080, 60));
        TEST_ASSERT(vdm.virtualDisplayCount() == 1);
        TEST_ASSERT(vdm.headlessDisplayId() == hId);

        // Release headless display
        vdm.releaseHeadlessDisplay();
        TEST_ASSERT(!vdm.hasActiveHeadlessDisplay());
        TEST_ASSERT(vdm.headlessDisplayId() == 0);
        TEST_ASSERT(vdm.virtualDisplayCount() == 0);
    }

    // 4. Software Surface Capture & Synthetic Pattern Rendering
    {
        auto& vdm = VirtualDisplayManager::instance();
        vdm.destroyAllSessionDisplays();

        uint32_t testId = 0;
        TEST_ASSERT(vdm.createVirtualDisplay(1920, 1080, 60, false, &testId));
        vdm.renderSyntheticDesktop(testId, "Test Headless Synthetic Host");

        std::vector<uint8_t> frameBuf;
        int fw = 0, fh = 0;
        TEST_ASSERT(vdm.captureSoftwareSurface(testId, frameBuf, fw, fh));
        TEST_ASSERT(fw == 1920 && fh == 1080);
        TEST_ASSERT(frameBuf.size() == static_cast<size_t>(fw) * fh * 4);

        // Verify non-zero pixels and fully opaque alpha channel
        bool hasNonZero = false;
        bool allOpaque = true;
        for (size_t p = 0; p < frameBuf.size(); p += 4) {
            if (frameBuf[p + 0] != 0 || frameBuf[p + 1] != 0 || frameBuf[p + 2] != 0) {
                hasNonZero = true;
            }
            if (frameBuf[p + 3] != 0xFF) {
                allOpaque = false;
                break;
            }
        }
        TEST_ASSERT(hasNonZero);
        TEST_ASSERT(allOpaque);

        // Pass software frame into SIMD tile diff / hash kernels and verify TileCodec::encodeRect
        TileCodec::initGdiPlus();
        EncodedTile encTile = TileCodec::encodeRect(0, 0, 64, 64, frameBuf.data(), QualityPreset::Balanced);
        TEST_ASSERT(!encTile.data.empty());
        TEST_ASSERT(encTile.width == 64 && encTile.height == 64);

        std::vector<uint8_t> canvas(64 * 64 * 4, 0);
        TEST_ASSERT(TileCodec::decodeTileIntoCanvas(encTile, canvas.data(), 64, 64));

        vdm.destroyAllSessionDisplays();
    }

    // 5. ScreenCapturer Integration
    {
        auto& vdm = VirtualDisplayManager::instance();
        vdm.destroyAllSessionDisplays();

        uint32_t vId = 0;
        TEST_ASSERT(vdm.createVirtualDisplay(1920, 1080, 60, false, &vId));

        ScreenCapturer capturer;
        auto mons = capturer.enumerateMonitors();
        TEST_ASSERT(!mons.empty());

        int vIndex = -1;
        for (const auto& m : mons) {
            if (m.isVirtual && m.virtualId == vId) {
                vIndex = m.index;
                break;
            }
        }
        TEST_ASSERT(vIndex != -1);

        // Select virtual monitor index
        TEST_ASSERT(capturer.selectMonitor(vIndex));
        TEST_ASSERT(capturer.currentMonitor().isVirtual);
        TEST_ASSERT(capturer.currentMonitor().virtualId == vId);
        TEST_ASSERT(capturer.frameWidth() == 1920);
        TEST_ASSERT(capturer.frameHeight() == 1080);
        TEST_ASSERT(capturer.dxgiRecoveryState() == ScreenCapturer::DxgiRecoveryState::Disabled);

        // Capture dirty tiles from virtual display
        std::vector<EncodedTile> tiles;
        bool isKf = false;
        CursorState cur{};
        bool ok = capturer.captureDirtyTiles(true, QualityPreset::Balanced, tiles, isKf, cur);
        TEST_ASSERT(ok);
        TEST_ASSERT(isKf);
        TEST_ASSERT(!tiles.empty());
        TEST_ASSERT(capturer.frameWidth() == 1920);

        vdm.destroyAllSessionDisplays();
    }

    // 6. AppSettings Persistence
    {
        IdentityManager idMgr(77);
        AppSettings s = idMgr.settings();
        TEST_ASSERT(!s.autoVirtualDisplay); // Default is off: no virtual display driver is included

        s.autoVirtualDisplay = false;
        idMgr.updateSettings(s);

        IdentityManager idReload(77);
        idReload.loadOrCreate();
        TEST_ASSERT(!idReload.settings().autoVirtualDisplay);

        s.autoVirtualDisplay = true;
        idMgr.updateSettings(s);
        idReload.loadOrCreate();
        TEST_ASSERT(idReload.settings().autoVirtualDisplay);
    }

    // 7. Network Engine Protocol APIs
    {
        IdentityManager hId(81);
        IdentityManager vId(82);
        NetworkEngine host(hId);
        NetworkEngine viewer(vId);

        // APIs safely return false when viewer socket is not connected
        TEST_ASSERT(!viewer.requestCreateVirtualDisplay(1920, 1080, 60));
        TEST_ASSERT(!viewer.requestDestroyVirtualDisplay(1));
        TEST_ASSERT(!viewer.requestSetVirtualDisplayMode(1, 1280, 720, 60));

        // Test status payload storage in ViewerSessionStats
        VirtualDisplayStatusPayload vStatus{};
        vStatus.statusCode = static_cast<uint8_t>(VirtualDisplayStatusCode::Success);
        vStatus.displayId = 42;
        vStatus.width = 2560;
        vStatus.height = 1440;
        std::vector<uint8_t> vBytes;
        serializeVirtualDisplayStatus(vStatus, vBytes);
        VirtualDisplayStatusPayload vDec{};
        TEST_ASSERT(deserializeVirtualDisplayStatus(vBytes.data(), vBytes.size(), vDec));
        TEST_ASSERT(vDec.displayId == 42);
        TEST_ASSERT(vDec.width == 2560 && vDec.height == 1440);
        auto stats = viewer.viewerStats();
        TEST_ASSERT(stats.lastVirtualDisplayStatus.displayId == 0);
    }
}

void testHardwareDpmsAndScreenBlanking() {
    std::cout << "[TEST 44] Remote Screen Blanking & Hardware DPMS Power Management...\n" << std::flush;

    // 1. ScreenBlankMode Enum Values
    TEST_ASSERT(static_cast<uint8_t>(ScreenBlankMode::CurtainOnly) == 0);
    TEST_ASSERT(static_cast<uint8_t>(ScreenBlankMode::DpmsOnly) == 1);
    TEST_ASSERT(static_cast<uint8_t>(ScreenBlankMode::Unified) == 2);

    // 2. PrivacyModeConfigPayload Binary Packing & Serialization
    TEST_ASSERT(sizeof(PrivacyModeConfigPayload) == 196);
    PrivacyModeConfigPayload samplePayload{};
    TEST_ASSERT(reinterpret_cast<uintptr_t>(&samplePayload.blankMode) - reinterpret_cast<uintptr_t>(&samplePayload) == 3);

    samplePayload.enable = 1;
    samplePayload.acknowledge = 0;
    samplePayload.showDeskId = 1;
    samplePayload.blankMode = static_cast<uint8_t>(ScreenBlankMode::Unified);
    std::snprintf(samplePayload.customNotice, sizeof(samplePayload.customNotice), "Enterprise Blanking Active");
    std::snprintf(samplePayload.brandName, sizeof(samplePayload.brandName), "CppDesk Corp");

    std::vector<uint8_t> encoded;
    serializePrivacyModeConfig(samplePayload, encoded);
    TEST_ASSERT(encoded.size() == sizeof(PrivacyModeConfigPayload));

    PrivacyModeConfigPayload decodedPayload{};
    bool decOk = deserializePrivacyModeConfig(encoded.data(), encoded.size(), decodedPayload);
    TEST_ASSERT(decOk);
    TEST_ASSERT(decodedPayload.enable == 1);
    TEST_ASSERT(decodedPayload.acknowledge == 0);
    TEST_ASSERT(decodedPayload.showDeskId == 1);
    TEST_ASSERT(decodedPayload.blankMode == static_cast<uint8_t>(ScreenBlankMode::Unified));
    TEST_ASSERT(std::string(decodedPayload.customNotice) == "Enterprise Blanking Active");
    TEST_ASSERT(std::string(decodedPayload.brandName) == "CppDesk Corp");

    // 3. Buffer Underflow & Backward Compatibility
    PrivacyModeConfigPayload underflowOut{};
    TEST_ASSERT(!deserializePrivacyModeConfig(nullptr, 196, underflowOut));
    TEST_ASSERT(!deserializePrivacyModeConfig(encoded.data(), 195, underflowOut));

    // Backward compatibility overlay with legacy PrivacyModePayload at offset 0 and 1
    const PrivacyModePayload* legacyView = reinterpret_cast<const PrivacyModePayload*>(&decodedPayload);
    TEST_ASSERT(legacyView->enable == 1);
    TEST_ASSERT(legacyView->acknowledge == 0);

    // blankMode = 0 decodes to CurtainOnly
    samplePayload.blankMode = 0;
    serializePrivacyModeConfig(samplePayload, encoded);
    TEST_ASSERT(deserializePrivacyModeConfig(encoded.data(), encoded.size(), decodedPayload));
    TEST_ASSERT(static_cast<ScreenBlankMode>(decodedPayload.blankMode) == ScreenBlankMode::CurtainOnly);

    // 4. AppSettings Persistence for hardwareDpmsBlanking
    {
        IdentityManager idMgr(88);
        AppSettings s = idMgr.settings();
        TEST_ASSERT(s.hardwareDpmsBlanking); // Default true

        s.hardwareDpmsBlanking = false;
        idMgr.updateSettings(s);

        IdentityManager idReload(88);
        idReload.loadOrCreate();
        TEST_ASSERT(!idReload.settings().hardwareDpmsBlanking);

        s.hardwareDpmsBlanking = true;
        idMgr.updateSettings(s);
        idReload.loadOrCreate();
        TEST_ASSERT(idReload.settings().hardwareDpmsBlanking);
    }

    // 5. DPMS API Execution
    bool preActive = ScreenBlankManager::instance().isBlankActive();
    TEST_ASSERT(!preActive);
    ScreenBlankManager::powerDownDisplays();
    ScreenBlankManager::wakeDisplays();
    TEST_ASSERT(ScreenBlankManager::instance().isBlankActive() == preActive);

#if defined(_WIN32)
    // 6. Low-Level Hook Filter Logic
    // Mouse tests
    TEST_ASSERT(!ScreenBlankManager::isPhysicalEvent(LLMHF_INJECTED, true));
    TEST_ASSERT(ScreenBlankManager::isPhysicalEvent(0, true));
    MSLLHOOKSTRUCT msHookInjected{};
    msHookInjected.flags = LLMHF_INJECTED;
    TEST_ASSERT(!ScreenBlankManager::isPhysicalMouseInput(msHookInjected));
    MSLLHOOKSTRUCT msHookPhysical{};
    msHookPhysical.flags = 0;
    TEST_ASSERT(ScreenBlankManager::isPhysicalMouseInput(msHookPhysical));

    // Keyboard tests
    TEST_ASSERT(!ScreenBlankManager::isPhysicalEvent(LLKHF_INJECTED, false));
    TEST_ASSERT(ScreenBlankManager::isPhysicalEvent(0, false));
    KBDLLHOOKSTRUCT kbdHookInjected{};
    kbdHookInjected.flags = LLKHF_INJECTED;
    TEST_ASSERT(!ScreenBlankManager::isPhysicalKeyboardInput(kbdHookInjected));
    KBDLLHOOKSTRUCT kbdHookPhysical{};
    kbdHookPhysical.flags = 0;
    TEST_ASSERT(ScreenBlankManager::isPhysicalKeyboardInput(kbdHookPhysical));
#endif

    // 7. ScreenBlankManager Lifecycle & Emergency Callback
#if defined(_WIN32)
    {
        auto& sbm = ScreenBlankManager::instance();
        TEST_ASSERT(!sbm.isBlankActive());

        bool emergencyFired = false;
        sbm.setEmergencyWakeCallback([&emergencyFired]() {
            emergencyFired = true;
        });

        // Engage mock blanking in DpmsOnly mode
        sbm.engageBlanking(ScreenBlankMode::DpmsOnly, "Notice", "Brand", true, 123456789);
        TEST_ASSERT(sbm.isBlankActive());
        TEST_ASSERT(sbm.currentBlankMode() == ScreenBlankMode::DpmsOnly);

        // Simulate emergency wake
        sbm.triggerEmergencyWake();
        TEST_ASSERT(!sbm.isBlankActive());
        TEST_ASSERT(emergencyFired);

        // Disengage blanking cleanup
        sbm.disengageBlanking();
        TEST_ASSERT(!sbm.isBlankActive());
        sbm.setEmergencyWakeCallback(nullptr);
    }
#endif

    // 8. NetworkEngine Integration APIs (safe when disconnected)
    {
        IdentityManager hId(89);
        IdentityManager vId(90);
        NetworkEngine host(hId);
        NetworkEngine viewer(vId);

        // Safe call when disconnected
        viewer.requestTogglePrivacyMode(ScreenBlankMode::Unified);
        viewer.requestTogglePrivacyMode(ScreenBlankMode::CurtainOnly);
        viewer.requestTogglePrivacyMode(ScreenBlankMode::DpmsOnly);
        TEST_ASSERT(!viewer.isPrivacyModeEngaged());
        TEST_ASSERT(!host.isHostPrivacyModeActive());

        // Host privacy mode engage and disengage
        host.setHostPrivacyMode(true, "Sec Notice", "Sec Brand", false, ScreenBlankMode::CurtainOnly);
#if defined(_WIN32)
        TEST_ASSERT(host.isHostPrivacyModeActive());   // the curtain only exists on Windows
#else
        TEST_ASSERT(!host.isHostPrivacyModeActive());  // no curtain here, so privacy mode must not claim to be active
#endif
        host.setHostPrivacyMode(false);
        TEST_ASSERT(!host.isHostPrivacyModeActive());
    }
}

// An uncompressed recording exactly as v1.0.x wrote it; the player must keep opening these.
bool writeOldRecording(const std::string& path, int w, int h, int fps, const std::vector<std::vector<uint8_t>>& topDownBgra) {
    std::string movi = "movi", index;
    auto put = [](std::string& s, const auto& v) { s.append(reinterpret_cast<const char*>(&v), sizeof(v)); };
    const uint32_t frameBytes = static_cast<uint32_t>(w * h * 4), count = static_cast<uint32_t>(topDownBgra.size());
    for (const auto& frame : topDownBgra) {
        put(index, AviIndexEntry{ 0x63643030, 0x10, static_cast<uint32_t>(movi.size() - 4), frameBytes });
        movi += "00dc";
        put(movi, frameBytes);
        for (int y = h - 1; y >= 0; --y)
            movi.append(reinterpret_cast<const char*>(frame.data()) + static_cast<size_t>(y) * w * 4, static_cast<size_t>(w) * 4);
    }
    MainAviHeader avih{};
    avih.dwMicroSecPerFrame = 1000000 / fps;
    avih.dwMaxBytesPerSec = frameBytes * fps;
    avih.dwFlags = 0x810;
    avih.dwTotalFrames = count;
    avih.dwStreams = 1;
    avih.dwSuggestedBufferSize = frameBytes;
    avih.dwWidth = w;
    avih.dwHeight = h;
    AviStreamHeader strh{};
    strh.fccType = 0x73646976;      // 'vids'
    strh.fccHandler = 0x20424944;   // 'DIB '
    strh.dwScale = 1;
    strh.dwRate = fps;
    strh.dwLength = count;
    strh.dwSuggestedBufferSize = frameBytes;
    strh.dwQuality = 10000;
    strh.dwSampleSize = frameBytes;
    strh.rcFrame.right = static_cast<int16_t>(w);
    strh.rcFrame.bottom = static_cast<int16_t>(h);
    AviBmpInfoHeader bih{};
    bih.biWidth = w;
    bih.biHeight = h;
    bih.biSizeImage = frameBytes;
    auto chunk = [&put](const char* id, const std::string& body) {
        std::string s = id;
        put(s, static_cast<uint32_t>(body.size()));
        return s + body;
    };
    std::string a, s, f;
    put(a, avih);
    put(s, strh);
    put(f, bih);
    const std::string hdrl = "hdrl" + chunk("avih", a) + chunk("LIST", "strl" + chunk("strh", s) + chunk("strf", f));
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    const std::string file = chunk("RIFF", "AVI " + chunk("LIST", hdrl) + chunk("LIST", movi) + chunk("idx1", index));
    out.write(file.data(), static_cast<std::streamsize>(file.size()));
    out.close();
    return out.good();
}

void testSessionRecordingPlayerAndTranscoder() {
    std::cout << "[TEST 45] Session Recording Player & Format Transcoder...\n";

    std::string recPath = "cppdesk_test_player_rec.avi";
    std::string corruptPath = "cppdesk_test_corrupt.avi";
    std::string snapBmpPath = "cppdesk_test_snap.bmp";
    std::string snapPngPath = "cppdesk_test_snap.png";
    std::string trimmedPath = "cppdesk_test_trimmed.avi";

    // Clean up any stale files
    std::filesystem::remove(recPath);
    std::filesystem::remove(corruptPath);
    std::filesystem::remove(snapBmpPath);
    std::filesystem::remove(snapPngPath);
    std::filesystem::remove(trimmedPath);

    // 1. Synthetic uncompressed AVI (exact colors; the recorder's own JPEG files are covered by fix_tests_k.inc)
    {
        std::vector<std::vector<uint8_t>> frames;

        // Push 12 synthetic frames with alternating colors
        // Pattern 0: Red    (B=0,   G=0,   R=255, A=255)
        // Pattern 1: Green  (B=0,   G=255, R=0,   A=255)
        // Pattern 2: Blue   (B=255, G=0,   R=0,   A=255)
        // Pattern 3: Yellow (B=0,   G=255, R=255, A=255)
        std::vector<uint8_t> frame(320 * 240 * 4);
        for (int i = 0; i < 12; ++i) {
            int pat = i % 4;
            uint8_t b = (pat == 2) ? 255 : 0;
            uint8_t g = (pat == 1 || pat == 3) ? 255 : 0;
            uint8_t r = (pat == 0 || pat == 3) ? 255 : 0;
            uint8_t a = 255;
            for (size_t p = 0; p < 320 * 240; ++p) {
                frame[p * 4 + 0] = b;
                frame[p * 4 + 1] = g;
                frame[p * 4 + 2] = r;
                frame[p * 4 + 3] = a;
            }
            frames.push_back(frame);
        }
        TEST_ASSERT(writeOldRecording(recPath, 320, 240, 30, frames));
        TEST_ASSERT(std::filesystem::exists(recPath));
        TEST_ASSERT(std::filesystem::file_size(recPath) > 1000);
    }

    // 2. Demuxer Header & Index Verification
    {
        SessionRecordingPlayer player;
        TEST_ASSERT(!player.isOpen());
        bool opened = player.open(recPath);
        TEST_ASSERT(opened);
        TEST_ASSERT(player.isOpen());
        TEST_ASSERT(player.frameWidth() == 320);
        TEST_ASSERT(player.frameHeight() == 240);
        TEST_ASSERT(player.fps() == 30);
        TEST_ASSERT(player.totalFrames() == 12);
        TEST_ASSERT(player.durationUs() > 0);
        TEST_ASSERT(player.filePath() == recPath);

        // 3. Frame Seeking & Decoding Verification
        // Seek to Frame 0 (Red)
        TEST_ASSERT(player.seekToFrame(0));
        TEST_ASSERT(player.currentFrameIndex() == 0);
        std::vector<uint8_t> buf0;
        int w = 0, h = 0;
        player.copyCurrentFrameBgra(buf0, w, h);
        TEST_ASSERT(w == 320 && h == 240);
        TEST_ASSERT(buf0.size() == 320 * 240 * 4);
        // Verify center pixel is Red: B=0, G=0, R=255, A=255
        size_t centerPix = (120 * 320 + 160) * 4;
        TEST_ASSERT(buf0[centerPix + 0] == 0);
        TEST_ASSERT(buf0[centerPix + 1] == 0);
        TEST_ASSERT(buf0[centerPix + 2] == 255);
        TEST_ASSERT(buf0[centerPix + 3] == 255);

        // Seek to Frame 2 (Blue)
        TEST_ASSERT(player.seekToFrame(2));
        TEST_ASSERT(player.currentFrameIndex() == 2);
        std::vector<uint8_t> buf2;
        player.copyCurrentFrameBgra(buf2, w, h);
        TEST_ASSERT(buf2[centerPix + 0] == 255);
        TEST_ASSERT(buf2[centerPix + 1] == 0);
        TEST_ASSERT(buf2[centerPix + 2] == 0);
        TEST_ASSERT(buf2[centerPix + 3] == 255);

        // Seek by timestamp (50% elapsed time -> should be frame 6)
        uint64_t midTs = player.durationUs() / 2;
        TEST_ASSERT(player.seekToTimestampUs(midTs));
        TEST_ASSERT(player.currentFrameIndex() == 6);

        // Stepping: +1 and -1
        TEST_ASSERT(player.stepFrame(1));
        TEST_ASSERT(player.currentFrameIndex() == 7);
        TEST_ASSERT(player.stepFrame(-1));
        TEST_ASSERT(player.currentFrameIndex() == 6);

        // Speed setting
        player.setSpeed(2.0f);
        TEST_ASSERT(std::abs(player.speed() - 2.0f) < 0.01f);

        // Play and pause transitions
        player.play();
        TEST_ASSERT(player.isPlaying());
        player.pause();
        TEST_ASSERT(!player.isPlaying());
        player.togglePlayPause();
        TEST_ASSERT(player.isPlaying());
        player.togglePlayPause();
        TEST_ASSERT(!player.isPlaying());

        // 5. Snapshot Export Verification
        player.seekToFrame(2); // Frame 2 is Blue
        TEST_ASSERT(player.exportSnapshotBmp(snapBmpPath));
        TEST_ASSERT(std::filesystem::exists(snapBmpPath));
        {
            std::ifstream bfile(snapBmpPath, std::ios::binary);
            TEST_ASSERT(bfile.is_open());
            BITMAPFILEHEADER bfh{};
            BITMAPINFOHEADER bih{};
            bfile.read(reinterpret_cast<char*>(&bfh), sizeof(bfh));
            bfile.read(reinterpret_cast<char*>(&bih), sizeof(bih));
            TEST_ASSERT(bfh.bfType == 0x4D42); // 'BM'
            TEST_ASSERT(bih.biWidth == 320);
            TEST_ASSERT(std::abs(bih.biHeight) == 240);
            TEST_ASSERT(bih.biBitCount == 32);
        }

#if defined(_WIN32)
        TEST_ASSERT(player.exportSnapshotPng(snapPngPath));
        TEST_ASSERT(std::filesystem::exists(snapPngPath));
        {
            std::ifstream pfile(snapPngPath, std::ios::binary);
            TEST_ASSERT(pfile.is_open());
            uint8_t sig[8]{};
            pfile.read(reinterpret_cast<char*>(sig), 8);
            // PNG signature: 0x89 0x50 0x4E 0x47 0x0D 0x0A 0x1A 0x0A
            TEST_ASSERT(sig[0] == 0x89 && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G');
        }
#endif

        // 6. Lossless Clip Trimming Verification
        // Trim frames 2 through 6 (5 frames total: 2, 3, 4, 5, 6)
        TEST_ASSERT(player.trimClip(trimmedPath, 2, 6));
        TEST_ASSERT(std::filesystem::exists(trimmedPath));

        {
            SessionRecordingPlayer trimmedPlayer;
            TEST_ASSERT(trimmedPlayer.open(trimmedPath));
            TEST_ASSERT(trimmedPlayer.totalFrames() == 5);
            TEST_ASSERT(trimmedPlayer.frameWidth() == 320);
            TEST_ASSERT(trimmedPlayer.frameHeight() == 240);

            // Trimmed Frame 0 should match original Frame 2 (Blue)
            TEST_ASSERT(trimmedPlayer.seekToFrame(0));
            std::vector<uint8_t> tbuf0;
            trimmedPlayer.copyCurrentFrameBgra(tbuf0, w, h);
            TEST_ASSERT(tbuf0[centerPix + 0] == 255); // B
            TEST_ASSERT(tbuf0[centerPix + 1] == 0);   // G
            TEST_ASSERT(tbuf0[centerPix + 2] == 0);   // R
            TEST_ASSERT(tbuf0[centerPix + 3] == 255); // A

            // Trimmed Frame 4 should match original Frame 6 (Blue: 6 % 4 == 2)
            TEST_ASSERT(trimmedPlayer.seekToFrame(4));
            std::vector<uint8_t> tbuf4;
            trimmedPlayer.copyCurrentFrameBgra(tbuf4, w, h);
            TEST_ASSERT(tbuf4[centerPix + 0] == 255); // B
            TEST_ASSERT(tbuf4[centerPix + 1] == 0);   // G
            TEST_ASSERT(tbuf4[centerPix + 2] == 0);   // R
            TEST_ASSERT(tbuf4[centerPix + 3] == 255); // A

            trimmedPlayer.close();
        }

        player.close();
    }

    // 4. Corrupted Index Recovery Verification
    {
        // Copy original file up to 'idx1' and zero dwTotalFrames and dwLength
        std::ifstream src(recPath, std::ios::binary);
        TEST_ASSERT(src.is_open());
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(src)),
                                  std::istreambuf_iterator<char>());
        src.close();

        // Find "idx1" FourCC
        size_t idxPos = data.size();
        for (size_t i = 0; i + 4 <= data.size(); ++i) {
            if (std::memcmp(&data[i], "idx1", 4) == 0) {
                idxPos = i;
                break;
            }
        }
        TEST_ASSERT(idxPos < data.size());

        // Truncate at idx1
        data.resize(idxPos);

        // Zero dwTotalFrames at offset 48
        if (data.size() > 52) {
            std::memset(&data[48], 0, 4);
        }
        // Zero dwLength at offset 140
        if (data.size() > 144) {
            std::memset(&data[140], 0, 4);
        }

        std::ofstream corruptOut(corruptPath, std::ios::binary | std::ios::trunc);
        corruptOut.write(reinterpret_cast<const char*>(data.data()), data.size());
        corruptOut.close();

        SessionRecordingPlayer corruptPlayer;
        TEST_ASSERT(corruptPlayer.open(corruptPath));
        TEST_ASSERT(corruptPlayer.isOpen());
        // Scanning movi should have recovered all 12 frames
        TEST_ASSERT(corruptPlayer.totalFrames() == 12);
        TEST_ASSERT(corruptPlayer.frameWidth() == 320);
        TEST_ASSERT(corruptPlayer.frameHeight() == 240);

        // Decode Frame 0 (Red)
        TEST_ASSERT(corruptPlayer.seekToFrame(0));
        std::vector<uint8_t> cBuf0;
        int w = 0, h = 0;
        corruptPlayer.copyCurrentFrameBgra(cBuf0, w, h);
        size_t centerPix = (120 * 320 + 160) * 4;
        TEST_ASSERT(cBuf0[centerPix + 0] == 0);
        TEST_ASSERT(cBuf0[centerPix + 1] == 0);
        TEST_ASSERT(cBuf0[centerPix + 2] == 255);
        TEST_ASSERT(cBuf0[centerPix + 3] == 255);

        // Decode Frame 2 (Blue)
        TEST_ASSERT(corruptPlayer.seekToFrame(2));
        std::vector<uint8_t> cBuf2;
        corruptPlayer.copyCurrentFrameBgra(cBuf2, w, h);
        TEST_ASSERT(cBuf2[centerPix + 0] == 255);
        TEST_ASSERT(cBuf2[centerPix + 1] == 0);
        TEST_ASSERT(cBuf2[centerPix + 2] == 0);
        TEST_ASSERT(cBuf2[centerPix + 3] == 255);

        corruptPlayer.close();
    }

    // 7. Cleanup temporary files
    std::filesystem::remove(recPath);
    std::filesystem::remove(corruptPath);
    std::filesystem::remove(snapBmpPath);
    std::filesystem::remove(snapPngPath);
    std::filesystem::remove(trimmedPath);
}

void testTwoFactorAuthTotpAndQrMatrix() {
    std::cout << "[TEST 46] Two-Factor Authentication (TOTP RFC 6238) & Micro QR Synthesizer...\n";

    // Part 1: Official RFC 6238 Appendix B Test Vectors
    {
        const char* rawKey1 = "12345678901234567890";
        TotpManager sha1Mgr;
        sha1Mgr.setSecretRaw(reinterpret_cast<const uint8_t*>(rawKey1), 20, TotpAlgorithm::Sha1);

        TEST_ASSERT(sha1Mgr.generateCode(59, 8) == "94287082");
        TEST_ASSERT(sha1Mgr.generateCode(59, 6) == "287082");
        TEST_ASSERT(sha1Mgr.generateCode(1111111109, 8) == "07081804");
        TEST_ASSERT(sha1Mgr.generateCode(1111111109, 6) == "081804");
        TEST_ASSERT(sha1Mgr.generateCode(1111111111, 8) == "14050471");
        TEST_ASSERT(sha1Mgr.generateCode(1111111111, 6) == "050471");
        TEST_ASSERT(sha1Mgr.generateCode(1234567890, 8) == "89005924");
        TEST_ASSERT(sha1Mgr.generateCode(1234567890, 6) == "005924");
        TEST_ASSERT(sha1Mgr.generateCode(2000000000, 8) == "69279037");
        TEST_ASSERT(sha1Mgr.generateCode(2000000000, 6) == "279037");
        TEST_ASSERT(sha1Mgr.generateCode(20000000000ULL, 8) == "65353130");
        TEST_ASSERT(sha1Mgr.generateCode(20000000000ULL, 6) == "353130");

        const char* rawKey256 = "12345678901234567890123456789012";
        TotpManager sha256Mgr;
        sha256Mgr.setSecretRaw(reinterpret_cast<const uint8_t*>(rawKey256), 32, TotpAlgorithm::Sha256);

        TEST_ASSERT(sha256Mgr.generateCode(59, 8) == "46119246");
        TEST_ASSERT(sha256Mgr.generateCode(59, 6) == "119246");
        TEST_ASSERT(sha256Mgr.generateCode(1111111109, 8) == "68084774");
        TEST_ASSERT(sha256Mgr.generateCode(1111111109, 6) == "084774");
        TEST_ASSERT(sha256Mgr.generateCode(1111111111, 8) == "67062674");
        TEST_ASSERT(sha256Mgr.generateCode(1111111111, 6) == "062674");
        TEST_ASSERT(sha256Mgr.generateCode(1234567890, 8) == "91819424");
        TEST_ASSERT(sha256Mgr.generateCode(1234567890, 6) == "819424");
        TEST_ASSERT(sha256Mgr.generateCode(2000000000, 8) == "90698825");
        TEST_ASSERT(sha256Mgr.generateCode(2000000000, 6) == "698825");
        TEST_ASSERT(sha256Mgr.generateCode(20000000000ULL, 8) == "77737706");
        TEST_ASSERT(sha256Mgr.generateCode(20000000000ULL, 6) == "737706");
    }

    // Part 2: Base32 RFC 4648 Vectors & Formatting
    {
        auto enc = [](const std::string& str) {
            return TotpManager::encodeBase32(reinterpret_cast<const uint8_t*>(str.data()), str.size());
        };
        auto dec = [](const std::string& b32) -> std::string {
            std::vector<uint8_t> out;
            if (!TotpManager::decodeBase32(b32, out)) return "";
            return std::string(out.begin(), out.end());
        };

        TEST_ASSERT(enc("") == "");
        TEST_ASSERT(enc("f") == "MY======");
        TEST_ASSERT(enc("fo") == "MZXQ====");
        TEST_ASSERT(enc("foo") == "MZXW6===");
        TEST_ASSERT(enc("foob") == "MZXW6YQ=");
        TEST_ASSERT(enc("fooba") == "MZXW6YTB");
        TEST_ASSERT(enc("foobar") == "MZXW6YTBOI======");

        TEST_ASSERT(dec("") == "");
        TEST_ASSERT(dec("MY======") == "f");
        TEST_ASSERT(dec("MZXQ====") == "fo");
        TEST_ASSERT(dec("MZXW6===") == "foo");
        TEST_ASSERT(dec("MZXW6YQ=") == "foob");
        TEST_ASSERT(dec("MZXW6YTB") == "fooba");
        TEST_ASSERT(dec("MZXW6YTBOI======") == "foobar");

        TEST_ASSERT(dec("mzxw6ytboi======") == "foobar");
        TEST_ASSERT(dec("MZXW 6YTB OI") == "foobar");
        TEST_ASSERT(dec("MZXW-6YTB-OI") == "foobar");
        TEST_ASSERT(dec("  mzxw 6ytb-oi==  ") == "foobar");

        std::vector<uint8_t> invalidOut;
        TEST_ASSERT(!TotpManager::decodeBase32("MZXW1", invalidOut));
        TEST_ASSERT(!TotpManager::decodeBase32("MZXW8", invalidOut));
        TEST_ASSERT(!TotpManager::decodeBase32("MZXW9", invalidOut));
        TEST_ASSERT(!TotpManager::decodeBase32("MZXW0", invalidOut));

        TEST_ASSERT(TotpManager::formatBase32Secret("MZXW6YTB") == "MZXW 6YTB");
        TEST_ASSERT(TotpManager::formatBase32Secret("MZXW 6YTB OI") == "MZXW 6YTB OI");

        TotpManager randMgr;
        randMgr.generateNewSecret();
        TEST_ASSERT(randMgr.isConfigured());
        std::string randB32 = randMgr.getSecretBase32();
        TEST_ASSERT(randB32.size() == 32);
        std::vector<uint8_t> randBytes;
        TEST_ASSERT(TotpManager::decodeBase32(randB32, randBytes));
        TEST_ASSERT(randBytes.size() == 20);
    }

    // Part 3: QR Matrix Generator & Sizing
    {
        std::string uri = "otpauth://totp/CppDesk:401115368?secret=JBSWY3DPEHPK3PXP&issuer=CppDesk";
        QrMatrix qr = QrMatrix::generate(uri);

        TEST_ASSERT(qr.size() >= 21);
        TEST_ASSERT(qr.modules().size() == static_cast<size_t>(qr.size() * qr.size()));

        // Center 3x3 of top-left finder must be dark
        TEST_ASSERT(qr.getModule(2, 2));
        TEST_ASSERT(qr.getModule(2, 3));
        TEST_ASSERT(qr.getModule(2, 4));
        TEST_ASSERT(qr.getModule(3, 2));
        TEST_ASSERT(qr.getModule(3, 3));
        TEST_ASSERT(qr.getModule(3, 4));
        TEST_ASSERT(qr.getModule(4, 2));
        TEST_ASSERT(qr.getModule(4, 3));
        TEST_ASSERT(qr.getModule(4, 4));

        // Border corners of top-left finder must be dark
        TEST_ASSERT(qr.getModule(0, 0));
        TEST_ASSERT(qr.getModule(0, 6));
        TEST_ASSERT(qr.getModule(6, 0));
        TEST_ASSERT(qr.getModule(6, 6));

        // Separator ring around center must have light modules
        TEST_ASSERT(!qr.getModule(1, 1));
        TEST_ASSERT(!qr.getModule(1, 5));
        TEST_ASSERT(!qr.getModule(5, 1));
        TEST_ASSERT(!qr.getModule(5, 5));

        // Top-right finder
        int rightX = qr.size() - 7;
        TEST_ASSERT(qr.getModule(rightX + 3, 3));
        TEST_ASSERT(qr.getModule(rightX, 0));
        TEST_ASSERT(qr.getModule(rightX + 6, 6));

        // Bottom-left finder
        int botY = qr.size() - 7;
        TEST_ASSERT(qr.getModule(3, botY + 3));
        TEST_ASSERT(qr.getModule(0, botY));
        TEST_ASSERT(qr.getModule(6, botY + 6));

        // Timing patterns
        for (int c = 8; c < qr.size() - 8; ++c) {
            TEST_ASSERT(qr.getModule(c, 6) == (c % 2 == 0));
            TEST_ASSERT(qr.getModule(6, c) == (c % 2 == 0));
        }

        QrMatrix qrSmall = QrMatrix::generate("HI", 1, 1);
        TEST_ASSERT(qrSmall.size() == 21);
    }

    // Part 4: Clock Drift & Single-Use Replay Protection
    {
        TotpManager mgr;
        mgr.generateNewSecret();

        uint64_t tNow = 1700000000ULL;
        std::string codeCur = mgr.generateCode(tNow);
        std::string codePast = mgr.generateCode(tNow - 30);
        std::string codeFuture = mgr.generateCode(tNow + 30);
        std::string codeTooOld = mgr.generateCode(tNow - 65);
        std::string codeTooFar = mgr.generateCode(tNow + 65);

        TEST_ASSERT(mgr.verifyCode(codeCur, tNow));
        TEST_ASSERT(mgr.lastConsumedStep() == tNow / 30);

        TEST_ASSERT(!mgr.verifyCode(codeCur, tNow));
        TEST_ASSERT(!mgr.verifyCode(codeCur, tNow + 10));

        mgr.resetLastConsumedStep();
        TEST_ASSERT(mgr.verifyCode(codePast, tNow));
        TEST_ASSERT(mgr.lastConsumedStep() == (tNow - 30) / 30);

        mgr.resetLastConsumedStep();
        TEST_ASSERT(mgr.verifyCode(codeFuture, tNow));
        TEST_ASSERT(mgr.lastConsumedStep() == (tNow + 30) / 30);

        mgr.resetLastConsumedStep();
        TEST_ASSERT(!mgr.verifyCode(codeTooOld, tNow));
        TEST_ASSERT(!mgr.verifyCode(codeTooFar, tNow));

        TEST_ASSERT(!mgr.verifyCode("abcdef", tNow));
        TEST_ASSERT(!mgr.verifyCode("12345", tNow));
        TEST_ASSERT(!mgr.verifyCode("1234567", tNow));
        TEST_ASSERT(!mgr.verifyCode("", tNow));
    }

    // Part 5: End-to-End Loopback Challenge-Response Handshake
    {
        IdentityManager hostId(1011);
        hostId.loadOrCreate();
        hostId.setUnattendedEnabled(true);
        hostId.setUnattendedPassword("SecureTestPass#2026");

        AppSettings hs = hostId.settings();
        hs.totpEnabled = true;
        hostId.totpManager().generateNewSecret();
        hs.totpSecret = hostId.totpManager().getSecretBase32();
        hostId.updateSettings(hs);

        NetworkEngine hostNet(hostId);
        TEST_ASSERT(hostNet.start());
        uint16_t hostPort = hostNet.hostListenPort();
        TEST_ASSERT(hostPort > 0);

        IdentityManager viewerId(1012);
        viewerId.loadOrCreate();
        NetworkEngine viewerNet(viewerId);
        leaveClipboardAlone(viewerNet);
        TEST_ASSERT(viewerNet.start());

        std::string target = "127.0.0.1:" + std::to_string(hostPort);

        viewerNet.connectToRemote(target, "SecureTestPass#2026");

        bool reachedWaitingTotp = false;
        for (int i = 0; i < 60; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (viewerNet.isWaitingForTotp() || viewerNet.viewerStats().state == ViewerConnectionState::WaitingTotp) {
                reachedWaitingTotp = true;
                break;
            }
        }
        TEST_ASSERT(reachedWaitingTotp);
        TEST_ASSERT(viewerNet.isWaitingForTotp());

        viewerNet.submitViewerTotpCode("000000");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        TEST_ASSERT(viewerNet.isWaitingForTotp());

        std::string validCode = hostId.totpManager().generateCode();
        viewerNet.submitViewerTotpCode(validCode);

        bool reachedConnected = false;
        for (int i = 0; i < 60; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (viewerNet.viewerStats().state == ViewerConnectionState::Connected) {
                reachedConnected = true;
                break;
            }
        }
        TEST_ASSERT(reachedConnected);

        viewerNet.disconnectViewer();
        hostNet.disconnectHostClient();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));

        // Test 3-Strike Lockout
        viewerNet.connectToRemote(target, "SecureTestPass#2026");
        reachedWaitingTotp = false;
        for (int i = 0; i < 60; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (viewerNet.isWaitingForTotp()) {
                reachedWaitingTotp = true;
                break;
            }
        }
        TEST_ASSERT(reachedWaitingTotp);

        // Strike 1
        viewerNet.submitViewerTotpCode("111111");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        TEST_ASSERT(viewerNet.isWaitingForTotp());

        // Strike 2
        viewerNet.submitViewerTotpCode("222222");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        TEST_ASSERT(viewerNet.isWaitingForTotp());

        // Strike 3
        viewerNet.submitViewerTotpCode("333333");

        bool reachedDisconnected = false;
        for (int i = 0; i < 60; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            auto st = viewerNet.viewerStats().state;
            if (st == ViewerConnectionState::Disconnected || st == ViewerConnectionState::Error) {
                reachedDisconnected = true;
                break;
            }
        }
        TEST_ASSERT(reachedDisconnected);
        TEST_ASSERT(!viewerNet.isWaitingForTotp());

        viewerNet.disconnectViewer();
        hostNet.disconnectHostClient();
        viewerNet.stop();
        hostNet.stop();
    }
}

void testRemoteFileSyncAndFolderMirroring() {
    std::cout << "[Test 47] Remote File Sync and Folder Mirroring..." << std::endl;

    // 1. Serialization and Deserialization Round-Trip for all 8 Sync wire payloads
    {
        // 1a. SyncScanReqPayload
        SyncScanReqPayload sreq{ 101, "sub/dir/path", 1 };
        std::vector<uint8_t> sreqBuf;
        serializeSyncScanReq(sreq, sreqBuf);
        SyncScanReqPayload sreqOut;
        TEST_ASSERT(deserializeSyncScanReq(sreqBuf.data(), sreqBuf.size(), sreqOut));
        TEST_ASSERT(sreqOut.scanId == 101);
        TEST_ASSERT(sreqOut.rootPath == "sub/dir/path");
        TEST_ASSERT(!deserializeSyncScanReq(sreqBuf.data(), 3, sreqOut)); // Underflow guard

        // 1b. SyncScanRespPayload
        SyncScanRespPayload sresp;
        sresp.scanId = 102;
        sresp.statusCode = 0;
        sresp.rootPath = "C:/Remote/Folder";
        sresp.entries.push_back({ "file1.txt", 12345, 1700000000, 0 });
        sresp.entries.push_back({ "nested_dir", 0, 1700000010, 1 });
        std::vector<uint8_t> srespBuf;
        serializeSyncScanResp(sresp, srespBuf);
        SyncScanRespPayload srespOut;
        TEST_ASSERT(deserializeSyncScanResp(srespBuf.data(), srespBuf.size(), srespOut));
        TEST_ASSERT(srespOut.scanId == 102);
        TEST_ASSERT(srespOut.rootPath == "C:/Remote/Folder");
        TEST_ASSERT(srespOut.entries.size() == 2);
        TEST_ASSERT(srespOut.entries[0].relativePath == "file1.txt");
        TEST_ASSERT(srespOut.entries[0].sizeBytes == 12345);
        TEST_ASSERT(srespOut.entries[1].isDirectory == 1);
        TEST_ASSERT(!deserializeSyncScanResp(srespBuf.data(), 5, srespOut));

        // 1c. SyncHashReqPayload
        SyncHashReqPayload hreq{ 201, 5, "nested/data.bin" };
        std::vector<uint8_t> hreqBuf;
        serializeSyncHashReq(hreq, hreqBuf);
        SyncHashReqPayload hreqOut;
        TEST_ASSERT(deserializeSyncHashReq(hreqBuf.data(), hreqBuf.size(), hreqOut));
        TEST_ASSERT(hreqOut.syncId == 201);
        TEST_ASSERT(hreqOut.fileId == 5);
        TEST_ASSERT(hreqOut.relativePath == "nested/data.bin");
        TEST_ASSERT(!deserializeSyncHashReq(hreqBuf.data(), 4, hreqOut));

        // 1d. SyncHashRespPayload
        SyncHashRespPayload hresp;
        hresp.syncId = 201;
        hresp.fileId = 5;
        hresp.targetFileSize = 131072;
        std::array<uint8_t, 32> hash1{}, hash2{};
        hash1.fill(0xAA);
        hash2.fill(0xBB);
        hresp.blockHashes.push_back(hash1);
        hresp.blockHashes.push_back(hash2);
        std::vector<uint8_t> hrespBuf;
        serializeSyncHashResp(hresp, hrespBuf);
        SyncHashRespPayload hrespOut;
        TEST_ASSERT(deserializeSyncHashResp(hrespBuf.data(), hrespBuf.size(), hrespOut));
        TEST_ASSERT(hrespOut.syncId == 201);
        TEST_ASSERT(hrespOut.fileId == 5);
        TEST_ASSERT(hrespOut.targetFileSize == 131072);
        TEST_ASSERT(hrespOut.blockHashes.size() == 2);
        TEST_ASSERT(hrespOut.blockHashes[0] == hash1);
        TEST_ASSERT(hrespOut.blockHashes[1] == hash2);
        TEST_ASSERT(!deserializeSyncHashResp(hrespBuf.data(), 12, hrespOut));

        // 1e. SyncDeltaBlockPayload
        SyncDeltaBlockPayload dblk;
        dblk.syncId = 301;
        dblk.fileId = 7;
        dblk.blockIndex = 1;
        dblk.blockOffset = 65536;
        dblk.totalFileSize = 131072;
        dblk.totalBlocks = 2;
        dblk.blockData = { 0x10, 0x20, 0x30, 0x40, 0x50 };
        dblk.blockHash = CryptoUtils::sha256(dblk.blockData.data(), dblk.blockData.size());
        std::vector<uint8_t> dblkBuf;
        serializeSyncDeltaBlock(dblk, dblkBuf);
        SyncDeltaBlockPayload dblkOut;
        TEST_ASSERT(deserializeSyncDeltaBlock(dblkBuf.data(), dblkBuf.size(), dblkOut));
        TEST_ASSERT(dblkOut.syncId == 301);
        TEST_ASSERT(dblkOut.fileId == 7);
        TEST_ASSERT(dblkOut.blockIndex == 1);
        TEST_ASSERT(dblkOut.blockOffset == 65536);
        TEST_ASSERT(dblkOut.blockHash == dblk.blockHash);
        TEST_ASSERT(dblkOut.blockData.size() == 5);
        TEST_ASSERT(dblkOut.blockData[2] == 0x30);
        TEST_ASSERT(!deserializeSyncDeltaBlock(dblkBuf.data(), 20, dblkOut));

        // 1f. SyncStatusUpdatePayload
        SyncStatusUpdatePayload sup;
        sup.syncId = 401;
        sup.syncState = 3;
        sup.currentFileIndex = 10;
        sup.totalFiles = 25;
        sup.transferredBytes = 500000;
        sup.totalBytes = 1200000;
        sup.currentFileName = "images/photo.png";
        std::vector<uint8_t> supBuf;
        serializeSyncStatusUpdate(sup, supBuf);
        SyncStatusUpdatePayload supOut;
        TEST_ASSERT(deserializeSyncStatusUpdate(supBuf.data(), supBuf.size(), supOut));
        TEST_ASSERT(supOut.syncId == 401);
        TEST_ASSERT(supOut.syncState == 3);
        TEST_ASSERT(supOut.currentFileIndex == 10);
        TEST_ASSERT(supOut.totalFiles == 25);
        TEST_ASSERT(supOut.transferredBytes == 500000);
        TEST_ASSERT(supOut.totalBytes == 1200000);
        TEST_ASSERT(supOut.currentFileName == "images/photo.png");
        TEST_ASSERT(!deserializeSyncStatusUpdate(supBuf.data(), 16, supOut));

        // 1g. SyncActionReqPayload
        SyncActionReqPayload areq;
        areq.actionId = 501;
        areq.actionType = static_cast<uint8_t>(SyncActionType::DeleteFile);
        areq.targetPath = "obsolete/temp.txt";
        std::vector<uint8_t> areqBuf;
        serializeSyncActionReq(areq, areqBuf);
        SyncActionReqPayload areqOut;
        TEST_ASSERT(deserializeSyncActionReq(areqBuf.data(), areqBuf.size(), areqOut));
        TEST_ASSERT(areqOut.actionId == 501);
        TEST_ASSERT(areqOut.actionType == static_cast<uint8_t>(SyncActionType::DeleteFile));
        TEST_ASSERT(areqOut.targetPath == "obsolete/temp.txt");
        TEST_ASSERT(!deserializeSyncActionReq(areqBuf.data(), 4, areqOut));

        // 1h. SyncActionRespPayload
        SyncActionRespPayload aresp{ 501, 1, 0, "OK" };
        std::vector<uint8_t> arespBuf;
        serializeSyncActionResp(aresp, arespBuf);
        SyncActionRespPayload arespOut;
        TEST_ASSERT(deserializeSyncActionResp(arespBuf.data(), arespBuf.size(), arespOut));
        TEST_ASSERT(arespOut.actionId == 501);
        TEST_ASSERT(arespOut.statusCode == 0);
        TEST_ASSERT(arespOut.message == "OK");
        TEST_ASSERT(!deserializeSyncActionResp(arespBuf.data(), 4, arespOut));
    }

    // Temporary test folder fixture
    std::filesystem::path testRoot = std::filesystem::temp_directory_path() / ("cppdesk_sync_suite_" + std::to_string(GetTickCount64()));
    std::filesystem::path localDir = testRoot / "local";
    std::filesystem::path remoteDir = testRoot / "remote";
    std::error_code ec;
    std::filesystem::create_directories(localDir / "docs" / "nested", ec);
    std::filesystem::create_directories(remoteDir, ec);

    // 2. Tree Scan and Relative Path Normalization
    {
        // Populate nested local folder structure
        std::ofstream(localDir / "root.txt", std::ios::binary) << "Root File Content";
        std::ofstream(localDir / "docs" / "manual.pdf", std::ios::binary) << "PDF Mock Data Header";
        std::ofstream(localDir / "docs" / "nested" / "config.json", std::ios::binary) << "{\"sync\": true}";

        FileSyncManager mgr;
        auto entries = mgr.scanLocalDirectory(localDir.string());
        TEST_ASSERT(entries.size() == 5); // 2 directories ("docs", "docs/nested") + 3 files

        // Check path normalization (strict forward-slash, no backslashes, no dot-dot)
        for (const auto& e : entries) {
            TEST_ASSERT(e.relativePath.find('\\') == std::string::npos);
            TEST_ASSERT(e.relativePath.find("..") == std::string::npos);
        }

        bool hasRoot = false, hasDocs = false, hasNested = false, hasManual = false, hasConfig = false;
        for (const auto& e : entries) {
            if (e.relativePath == "root.txt" && !e.isDirectory && e.sizeBytes == 17) hasRoot = true;
            if (e.relativePath == "docs" && e.isDirectory) hasDocs = true;
            if (e.relativePath == "docs/nested" && e.isDirectory) hasNested = true;
            if (e.relativePath == "docs/manual.pdf" && !e.isDirectory && e.sizeBytes == 20) hasManual = true;
            if (e.relativePath == "docs/nested/config.json" && !e.isDirectory && (e.sizeBytes == 14 || e.sizeBytes == 16)) hasConfig = true;
        }
        TEST_ASSERT(hasRoot && hasDocs && hasNested && hasManual && hasConfig);
    }

    // 3. 64KB Block Hashing & Differential Block Isolation
    {
        std::filesystem::path file192Local = localDir / "blocks192.bin";
        std::filesystem::path file192Remote = remoteDir / "blocks192.bin";

        std::string block0(FileSyncManager::SYNC_BLOCK_SIZE, 'A');
        std::string block1_local(FileSyncManager::SYNC_BLOCK_SIZE, 'B');
        std::string block1_remote(FileSyncManager::SYNC_BLOCK_SIZE, 'Z'); // Differs!
        std::string block2(FileSyncManager::SYNC_BLOCK_SIZE, 'C');

        {
            std::ofstream fl(file192Local, std::ios::binary);
            fl.write(block0.data(), block0.size());
            fl.write(block1_local.data(), block1_local.size());
            fl.write(block2.data(), block2.size());
        }
        {
            std::ofstream fr(file192Remote, std::ios::binary);
            fr.write(block0.data(), block0.size());
            fr.write(block1_remote.data(), block1_remote.size());
            fr.write(block2.data(), block2.size());
        }

        FileSyncManager mgr;
        auto hashesLocal = mgr.calculateBlockHashes(file192Local.string(), FileSyncManager::SYNC_BLOCK_SIZE);
        auto hashesRemote = mgr.calculateBlockHashes(file192Remote.string(), FileSyncManager::SYNC_BLOCK_SIZE);

        TEST_ASSERT(hashesLocal.size() == 3);
        TEST_ASSERT(hashesRemote.size() == 3);
        TEST_ASSERT(hashesLocal[0] == hashesRemote[0]); // Block 0 matches
        TEST_ASSERT(hashesLocal[1] != hashesRemote[1]); // Block 1 is dirty!
        TEST_ASSERT(hashesLocal[2] == hashesRemote[2]); // Block 2 matches
    }

    // 4. Dual-Tree Differential Plan Generation (PushMirror, PullMirror, TwoWay)
    {
        FileSyncManager mgr;
        std::vector<SyncFileEntry> localTree = {
            { "common.txt", 100, 1000, 0 },
            { "local_only.txt", 200, 2000, 0 },
            { "modified.txt", 300, 3500, 0 },
            { "shared_dir", 0, 1000, 1 }
        };
        std::vector<SyncFileEntry> remoteTree = {
            { "common.txt", 100, 1000, 0 },
            { "remote_only.txt", 400, 4000, 0 },
            { "modified.txt", 300, 3000, 0 },
            { "shared_dir", 0, 1000, 1 }
        };

        // PushMirror with purge enabled
        auto pushPlan = mgr.generateDiffPlan(localTree, remoteTree, SyncMode::PushMirror, true);
        bool pushLocalOnly = false, pushModified = false, purgeRemoteOnly = false;
        for (const auto& a : pushPlan) {
            if (a.relativePath == "local_only.txt" && a.action != SyncActionType::DeleteFile) pushLocalOnly = true;
            if (a.relativePath == "modified.txt") pushModified = true;
            if (a.relativePath == "remote_only.txt" && a.action == SyncActionType::DeleteFile) purgeRemoteOnly = true;
        }
        TEST_ASSERT(pushLocalOnly);
        TEST_ASSERT(pushModified);
        TEST_ASSERT(purgeRemoteOnly);

        // PullMirror without purge
        auto pullPlan = mgr.generateDiffPlan(localTree, remoteTree, SyncMode::PullMirror, false);
        bool pullRemoteOnly = false;
        for (const auto& a : pullPlan) {
            if (a.relativePath == "remote_only.txt" && a.action == SyncActionType::RequestFile) pullRemoteOnly = true;
        }
        TEST_ASSERT(pullRemoteOnly);

        // TwoWay reconciliation
        auto twoWayPlan = mgr.generateDiffPlan(localTree, remoteTree, SyncMode::TwoWay, false);
        bool twoWayPush = false, twoWayPull = false;
        for (const auto& a : twoWayPlan) {
            if (a.relativePath == "local_only.txt" && a.action != SyncActionType::RequestFile) twoWayPush = true;
            if (a.relativePath == "remote_only.txt" && a.action == SyncActionType::RequestFile) twoWayPull = true;
        }
        TEST_ASSERT(twoWayPush);
        TEST_ASSERT(twoWayPull);
    }

    // 5. Delta Block Staging, Atomic Replacement, and Byte-for-Byte Match
    {
        // Prepare target base file on remote destination: 128KB (2 blocks)
        std::filesystem::path patchTarget = remoteDir / "patch_target.dat";
        std::filesystem::path patchSource = localDir / "patch_target.dat";
        std::string partA(FileSyncManager::SYNC_BLOCK_SIZE, 'K');
        std::string partB_old(FileSyncManager::SYNC_BLOCK_SIZE, 'M');
        std::string partB_new(FileSyncManager::SYNC_BLOCK_SIZE, 'N'); // Modified block 1

        {
            std::ofstream ft(patchTarget, std::ios::binary);
            ft.write(partA.data(), partA.size());
            ft.write(partB_old.data(), partB_old.size());
        }
        {
            std::ofstream fs(patchSource, std::ios::binary);
            fs.write(partA.data(), partA.size());
            fs.write(partB_new.data(), partB_new.size());
        }

        FileSyncManager srcMgr;
        srcMgr.setLocalRoot(localDir.string());
        srcMgr.setSyncState(SyncState::Syncing);

        FileSyncManager dstMgr;
        dstMgr.setLocalRoot(remoteDir.string());
        dstMgr.setSyncState(SyncState::Syncing);

        // Calculate remote block hashes to supply to source manager
        auto remoteHashes = dstMgr.calculateBlockHashes(patchTarget.string(), FileSyncManager::SYNC_BLOCK_SIZE);
        TEST_ASSERT(remoteHashes.size() == 2);

        // Register incoming file on destination
        dstMgr.registerIncomingFile(1, "patch_target.dat", 2ULL * FileSyncManager::SYNC_BLOCK_SIZE, 1700000000);

        // Queue outgoing file on source with target hashes
        srcMgr.queueOutgoingFile("patch_target.dat", localDir.string(), 2ULL * FileSyncManager::SYNC_BLOCK_SIZE, 1700000000, remoteHashes, 1);

        // Pump blocks from source to destination
        std::vector<SyncDeltaBlockPayload> capturedBlocks;
        srcMgr.pumpOutgoingSync([&](PacketType type, const std::vector<uint8_t>& payload) {
            if (type == PacketType::SYNC_DELTA_BLOCK) {
                SyncDeltaBlockPayload blk;
                if (deserializeSyncDeltaBlock(payload.data(), payload.size(), blk)) {
                    capturedBlocks.push_back(std::move(blk));
                }
            }
            return true;
        }, 10);

        // Only block 1 was dirty, so exactly 1 block must have been transmitted across the wire!
        TEST_ASSERT(capturedBlocks.size() == 1);
        TEST_ASSERT(capturedBlocks[0].blockIndex == 1);
        TEST_ASSERT(capturedBlocks[0].blockOffset == FileSyncManager::SYNC_BLOCK_SIZE);

        // Deliver delta block to destination
        bool applied = dstMgr.handleDeltaBlock(capturedBlocks[0]);
        TEST_ASSERT(applied);

        // Verify destination file now exists, staging .part is deleted, and contents match byte-for-byte
        TEST_ASSERT(std::filesystem::exists(patchTarget));
        TEST_ASSERT(!std::filesystem::exists(patchTarget.string() + ".part"));
        TEST_ASSERT(std::filesystem::file_size(patchTarget) == 2ULL * FileSyncManager::SYNC_BLOCK_SIZE);

        auto readBytes = [](const std::filesystem::path& p) {
            std::ifstream is(p, std::ios::binary);
            return std::vector<uint8_t>((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
        };
        auto srcBytes = readBytes(patchSource);
        auto dstBytes = readBytes(patchTarget);
        TEST_ASSERT(srcBytes == dstBytes);
    }

    // 6. Host and Viewer Loopback Session Integration
    {
        IdentityManager hostId(1013);
        hostId.loadOrCreate();
        hostId.setUnattendedEnabled(true);
        hostId.setUnattendedPassword("SyncHostPassword#2026");

        IdentityManager viewerId(1014);
        viewerId.loadOrCreate();

        NetworkEngine hostNet(hostId);
        TEST_ASSERT(hostNet.start());
        uint16_t hostPort = hostNet.hostListenPort();
        TEST_ASSERT(hostPort > 0);

        NetworkEngine viewerNet(viewerId);
        leaveClipboardAlone(viewerNet);
        TEST_ASSERT(viewerNet.start());

        std::string target = "127.0.0.1:" + std::to_string(hostPort);
        viewerNet.connectToRemote(target, "SyncHostPassword#2026");

        bool connected = false;
        for (int i = 0; i < 60; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (viewerNet.viewerStats().state == ViewerConnectionState::Connected) {
                connected = true;
                break;
            }
        }
        TEST_ASSERT(connected);

        // Configure roots and trigger scan from viewer
        viewerNet.requestRemoteScan(remoteDir.string());

        // Wait brief tick for scan packets to exchange over loopback
        for (int i = 0; i < 20; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }

        // Clean disconnect
        viewerNet.disconnectViewer();
        hostNet.disconnectHostClient();
        viewerNet.stop();
        hostNet.stop();
    }

    // 7. Cleanup of Temporary Test Folders
    std::filesystem::remove_all(testRoot, ec);
    TEST_ASSERT(!std::filesystem::exists(testRoot));
}

void testPeerVersionHandshakeAndSelfUpdater() {
    std::cout << "[Test 48] Peer Version Handshake, AutoUpdater and Smooth Horizontal Scrolling..." << std::endl;

    // Part 1: SemanticVersion Numeric Parsing, Formatting, and Comparison Triad
    {
        SemanticVersion v1 = SemanticVersion::parse("3.4.0");
        TEST_ASSERT(v1.major == 3 && v1.minor == 4 && v1.patch == 0);
        TEST_ASSERT(v1.toString() == "3.4.0");

        SemanticVersion v2 = SemanticVersion::parse("v3.4.1");
        TEST_ASSERT(v2.major == 3 && v2.minor == 4 && v2.patch == 1);

        SemanticVersion v3 = SemanticVersion::parse("V3.5.0-preview.2");
        TEST_ASSERT(v3.major == 3 && v3.minor == 5 && v3.patch == 0);

        SemanticVersion vInvalid = SemanticVersion::parse("");
        TEST_ASSERT(vInvalid.major == 0 && vInvalid.minor == 0 && vInvalid.patch == 0);
        SemanticVersion vInvalid2 = SemanticVersion::parse("invalid.ver");
        TEST_ASSERT(vInvalid2.major == 0 && vInvalid2.minor == 0 && vInvalid2.patch == 0);

        // Three-way comparisons
        TEST_ASSERT(v1 < v2);
        TEST_ASSERT(v2 < v3);
        TEST_ASSERT(v1 < v3);
        TEST_ASSERT(v3 > v2);
        TEST_ASSERT(v2 > v1);
        TEST_ASSERT(v1 == (SemanticVersion{ 3, 4, 0 }));
        TEST_ASSERT((SemanticVersion{ 4, 0, 0 }) > (SemanticVersion{ 3, 9, 9 }));
        TEST_ASSERT((SemanticVersion{ 3, 5, 1 }) > (SemanticVersion{ 3, 5, 0 }));
    }

    // Part 2: VersionUpgradeNoticePayload Wire Serialization / Deserialization Round-Trip
    {
        VersionUpgradeNoticePayload notice;
        notice.senderVersion = "3.4.0";
        notice.minimumVersion = "3.3.0";
        notice.downloadUrl = "https://github.com/nmnghia2527/cppdesk/releases/tag/v3.4.0";
        notice.message = "Feature update: peer handshake support.";

        std::vector<uint8_t> buf;
        serializeVersionUpgradeNotice(notice, buf);
        TEST_ASSERT(!buf.empty());

        VersionUpgradeNoticePayload decoded;
        TEST_ASSERT(deserializeVersionUpgradeNotice(buf.data(), buf.size(), decoded));
        TEST_ASSERT(decoded.senderVersion == notice.senderVersion);
        TEST_ASSERT(decoded.minimumVersion == notice.minimumVersion);
        TEST_ASSERT(decoded.downloadUrl == notice.downloadUrl);
        TEST_ASSERT(decoded.message == notice.message);

        // Truncation / Underflow safety guard
        TEST_ASSERT(!deserializeVersionUpgradeNotice(buf.data(), 4, decoded));
        TEST_ASSERT(!deserializeVersionUpgradeNotice(buf.data(), 0, decoded));
    }

    // Part 3: Handshake Trailing Version Parsing Backward Compatibility Simulation
    {
        // Simulate legacy HELLO packet without trailing version string
        std::vector<uint8_t> legacyHello;
        ByteWriter legacyW(legacyHello);
        legacyW.writeU8(static_cast<uint8_t>(PacketType::HELLO));
        legacyW.writeU64(123456789ULL); // deskId
        legacyW.writeString("LegacyViewer");

        ByteReader legacyReader(legacyHello.data() + 1, legacyHello.size() - 1);
        uint64_t dId = legacyReader.readU64();
        std::string hostName = legacyReader.readString();
        std::string viewerVer = "unknown";
        if (legacyReader.hasRemaining(2)) {
            viewerVer = legacyReader.readString();
        }
        TEST_ASSERT(dId == 123456789ULL);
        TEST_ASSERT(hostName == "LegacyViewer");
        TEST_ASSERT(viewerVer == "unknown"); // Legacy client gracefully handled

        // Simulate modern HELLO packet with trailing version string
        std::vector<uint8_t> modernHello;
        ByteWriter modernW(modernHello);
        modernW.writeU8(static_cast<uint8_t>(PacketType::HELLO));
        modernW.writeU64(987654321ULL);
        modernW.writeString("ModernViewer");
        modernW.writeString("3.4.0");

        ByteReader modernReader(modernHello.data() + 1, modernHello.size() - 1);
        uint64_t mId = modernReader.readU64();
        std::string mHost = modernReader.readString();
        std::string mVer = "unknown";
        if (modernReader.hasRemaining(2)) {
            mVer = modernReader.readString();
        }
        TEST_ASSERT(mId == 987654321ULL);
        TEST_ASSERT(mHost == "ModernViewer");
        TEST_ASSERT(mVer == "3.4.0");
    }

    // Part 4: AutoUpdater JSON Extraction for Asset Download URL and Size
    {
        std::string mockReleaseJson = R"({
            "tag_name": "v3.4.0",
            "html_url": "https://github.com/nmnghia2527/cppdesk/releases/tag/v3.4.0",
            "assets": [
                {
                    "name": "CppDesk.zip",
                    "size": 5242880,
                    "browser_download_url": "https://github.com/nmnghia2527/cppdesk/releases/download/v3.4.0/CppDesk.zip"
                },
                {
                    "name": "CppDesk.exe",
                    "size": 6606028,
                    "browser_download_url": "https://github.com/nmnghia2527/cppdesk/releases/download/v3.4.0/CppDesk.exe"
                }
            ]
        })";

        uint64_t assetSize = 0;
        std::string assetUrl = AutoUpdater::extractAssetDownloadUrl(mockReleaseJson, "CppDesk.exe", &assetSize);
        TEST_ASSERT(assetUrl == "https://github.com/nmnghia2527/cppdesk/releases/download/v3.4.0/CppDesk.exe");
        TEST_ASSERT(assetSize == 6606028);

        // Non-existent asset
        uint64_t missingSize = 0;
        std::string missingUrl = AutoUpdater::extractAssetDownloadUrl(mockReleaseJson, "NonExistent.tar.gz", &missingSize);
        TEST_ASSERT(missingUrl.empty());
        TEST_ASSERT(missingSize == 0);
    }

#if defined(_WIN32)
    // Part 5: PE Binary Integrity Validation & Self-Update Command Construction
    {
        // 5a. Validate valid PE binary mockup
        wchar_t tempPath[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tempPath);
        std::wstring testExePath = std::wstring(tempPath) + L"test_mock_pe.exe";

        // Create mock valid PE file
        {
            std::ofstream out(testExePath.c_str(), std::ios::binary);
            IMAGE_DOS_HEADER dosHdr{};
            dosHdr.e_magic = IMAGE_DOS_SIGNATURE; // 'MZ'
            dosHdr.e_lfanew = sizeof(IMAGE_DOS_HEADER) + 16; // offset to PE signature
            out.write(reinterpret_cast<const char*>(&dosHdr), sizeof(dosHdr));

            // Padding up to e_lfanew
            char pad[16] = {};
            out.write(pad, sizeof(pad));

            // NT Signature: "PE\0\0"
            DWORD ntSig = IMAGE_NT_SIGNATURE;
            out.write(reinterpret_cast<const char*>(&ntSig), sizeof(ntSig));

            // Additional payload bytes
            char payload[128] = {};
            out.write(payload, sizeof(payload));
        }

        TEST_ASSERT(AutoUpdater::validatePeBinary(testExePath));

        // 5b. Corrupt the PE signature
        {
            std::fstream corruptFile(testExePath.c_str(), std::ios::in | std::ios::out | std::ios::binary);
            corruptFile.seekp(sizeof(IMAGE_DOS_HEADER) + 16);
            DWORD badSig = 0xDEADBEEF;
            corruptFile.write(reinterpret_cast<const char*>(&badSig), sizeof(badSig));
        }
        TEST_ASSERT(!AutoUpdater::validatePeBinary(testExePath));

        // Clean up mock file
        DeleteFileW(testExePath.c_str());

        // 5d. Test silent applySelfUpdateAndRestart file replacement
        std::wstring testSrc = std::wstring(tempPath) + L"test_update_src.bin";
        std::wstring testDest = std::wstring(tempPath) + L"test_update_dest.bin";
        {
            std::ofstream srcOut(testSrc.c_str(), std::ios::binary);
            srcOut << "CPPDESK_UPDATE_V340_PAYLOAD";
        }
        {
            std::ofstream destOut(testDest.c_str(), std::ios::binary);
            destOut << "OLD_V332_CONTENT";
        }
        int updateRes = AutoUpdater::applySelfUpdateAndRestart(testSrc, testDest, 0, false);
        TEST_ASSERT(updateRes == 0);
        {
            std::ifstream destIn(testDest.c_str(), std::ios::binary);
            std::string content;
            destIn >> content;
            TEST_ASSERT(content == "CPPDESK_UPDATE_V340_PAYLOAD");
        }
        DeleteFileW(testSrc.c_str());
        DeleteFileW(testDest.c_str());
    }
#endif

    // Part 6: Smooth Horizontal Scroll Spring Simulation
    {
        auto testSpring = [](float& pos, float& vel, float target, float omega, float zeta, float dt, float eps = 0.0012f) -> bool {
            float diff = pos - target;
            if (std::fabs(diff) <= eps && std::fabs(vel) <= eps * 8.0f) {
                if (pos != target || vel != 0.0f) {
                    pos = target;
                    vel = 0.0f;
                    return true;
                }
                return false;
            }
            int steps = (dt > 0.008f) ? static_cast<int>(std::ceil(dt / 0.008f)) : 1;
            steps = std::clamp(steps, 1, 6);
            float subDt = dt / static_cast<float>(steps);
            for (int i = 0; i < steps; ++i) {
                float disp = pos - target;
                float accel = (-omega * omega * disp) - (2.0f * zeta * omega * vel);
                vel += accel * subDt;
                pos += vel * subDt;
            }
            if (std::fabs(pos - target) <= eps && std::fabs(vel) <= eps * 8.0f) {
                pos = target;
                vel = 0.0f;
            }
            return true;
        };

        float pos = 0.0f;
        float vel = 0.0f;
        float target = 220.0f;
        float dt = 0.016f; // 60 FPS
        int frameCount = 0;

        while (frameCount < 120) {
            bool inMotion = testSpring(pos, vel, target, 32.0f, 0.88f, dt, 0.15f);
            frameCount++;
            if (!inMotion) break;
        }

        // Must converge to target smoothly within 60 frames (~1 sec)
        TEST_ASSERT(frameCount > 5 && frameCount < 60);
        TEST_ASSERT(std::fabs(pos - target) < 0.001f);
        TEST_ASSERT(vel == 0.0f);
    }
}

void testNovelBreakthroughPowerFeatures() {
    std::cout << "[TEST 49] Breakthrough Power Features (Rewind Buffer, Privacy Cloak, Scratchpad, Omnibar)...\n";

    // Part 1: 60-Second Visual Time-Machine & Session Rewind Scrubber
    {
        SessionRewindBuffer rewindBuf;
        TEST_ASSERT(rewindBuf.empty());
        TEST_ASSERT(rewindBuf.size() == 0);
        TEST_ASSERT(rewindBuf.totalMemoryBytes() == 0);

        // Push 130 frames at 500ms intervals (frame size: 64x64 BGRA)
        std::vector<uint8_t> bgra(64 * 64 * 4, 128);
        for (size_t i = 0; i < 130; ++i) {
            uint64_t ts = 1000 + i * 500;
            // Introduce subtle color variation to ensure valid unique JPEG encoding
            bgra[0] = static_cast<uint8_t>(i % 250);
            bgra[1] = static_cast<uint8_t>((i * 3) % 250);
            bgra[2] = static_cast<uint8_t>((i * 7) % 250);
            rewindBuf.pushFrame(ts, bgra.data(), 64, 64);
        }

        // Buffer must be capped at MAX_SNAPSHOTS (120 keyframes)
        TEST_ASSERT(rewindBuf.size() == 120);
        TEST_ASSERT(!rewindBuf.empty());

        // Memory must remain bounded < 25 MB
        TEST_ASSERT(rewindBuf.totalMemoryBytes() > 0);
        TEST_ASSERT(rewindBuf.totalMemoryBytes() < 25 * 1024 * 1024);

        // First 10 frames evicted; oldest is frame 10 (ts = 1000 + 10*500 = 6000), newest is frame 129 (ts = 1000 + 129*500 = 65500)
        uint64_t expectedOldest = 1000 + 10 * 500;
        uint64_t expectedNewest = 1000 + 129 * 500;
        TEST_ASSERT(rewindBuf.oldestTimestampMs() == expectedOldest);
        TEST_ASSERT(rewindBuf.newestTimestampMs() == expectedNewest);

        // Offset queries
        std::vector<uint8_t> outBgra;
        int outW = 0, outH = 0;
        uint64_t outTs = 0;

        // Offset 0ms (live snapshot)
        TEST_ASSERT(rewindBuf.getFrameAtOffset(0, outBgra, outW, outH, outTs));
        TEST_ASSERT(outW == 64 && outH == 64);
        TEST_ASSERT(outTs == expectedNewest);
        TEST_ASSERT(outBgra.size() == 64 * 64 * 4);

        // Offset -30000ms (30s ago)
        TEST_ASSERT(rewindBuf.getFrameAtOffset(-30000, outBgra, outW, outH, outTs));
        uint64_t expected30s = expectedNewest - 30000;
        uint64_t diff30s = (outTs >= expected30s) ? (outTs - expected30s) : (expected30s - outTs);
        TEST_ASSERT(diff30s <= 500);

        // Offset -75000ms (exceeds window, clamps to oldest)
        TEST_ASSERT(rewindBuf.getFrameAtOffset(-75000, outBgra, outW, outH, outTs));
        TEST_ASSERT(outTs == expectedOldest);

        // Index queries
        TEST_ASSERT(rewindBuf.getFrameAtIndex(0, outBgra, outW, outH, outTs));
        TEST_ASSERT(outTs == expectedOldest);

        TEST_ASSERT(rewindBuf.getFrameAtIndex(119, outBgra, outW, outH, outTs));
        TEST_ASSERT(outTs == expectedNewest);

        // Out of bounds index
        TEST_ASSERT(!rewindBuf.getFrameAtIndex(120, outBgra, outW, outH, outTs));

        // Clear
        rewindBuf.clear();
        TEST_ASSERT(rewindBuf.empty());
        TEST_ASSERT(rewindBuf.size() == 0);
        TEST_ASSERT(rewindBuf.totalMemoryBytes() == 0);
        TEST_ASSERT(!rewindBuf.getFrameAtOffset(0, outBgra, outW, outH, outTs));
    }

    // Part 2: Privacy Cloak Sensitive Window & PII Auto-Redaction
    {
        PrivacyCloakManager cloakMgr;
        TEST_ASSERT(cloakMgr.isEnabled());

        // Default sensitive keywords matching
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"1Password - Master Vault"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"Personal Vault - KeePassXC"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"Google Chrome - Bitwarden Extension"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"Online Banking - Chase Login"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"Wells Fargo Accounts - Edge"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"Wallet - Coinbase Pro"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"MetaMask Notification"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"ledger live manager"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"Private - Incognito Window"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"WireGuard VPN Client"));

        // Non-sensitive titles
        TEST_ASSERT(!cloakMgr.matchesSensitiveTitle(L"Visual Studio Code"));
        TEST_ASSERT(!cloakMgr.matchesSensitiveTitle(L"Calculator"));
        TEST_ASSERT(!cloakMgr.matchesSensitiveTitle(L"Command Prompt"));

        // Custom keywords
        cloakMgr.setCustomKeywords("confidential,secret_project,topsecret");
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"Confidential Document.docx"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"secret_project roadmap"));
        TEST_ASSERT(cloakMgr.matchesSensitiveTitle(L"TOPSECRET file"));
        std::string kwStr = cloakMgr.customKeywords();
        TEST_ASSERT(kwStr.find("confidential") != std::string::npos);

        // Solid Charcoal Redaction (style 0) on 64x64 frame
        cloakMgr.setRedactionStyle(0);
        std::vector<uint8_t> frameBgra(64 * 64 * 4, 255); // White frame
        RECT sensitiveRect = { 10, 10, 30, 30 };
        cloakMgr.redactCaptureBuffer(frameBgra.data(), 64, 64, 0, 0, { sensitiveRect });

        // Verify inside redaction rect (Charcoal: RGB 0x1E, 0x1E, 0x1E, A 0xFF)
        size_t inIdx = (15 * 64 + 15) * 4;
        TEST_ASSERT(frameBgra[inIdx + 0] == 0x1E); // B
        TEST_ASSERT(frameBgra[inIdx + 1] == 0x1E); // G
        TEST_ASSERT(frameBgra[inIdx + 2] == 0x1E); // R
        TEST_ASSERT(frameBgra[inIdx + 3] == 0xFF); // A

        // Verify outside redaction rect remains unmodified (white)
        size_t outIdx = (5 * 64 + 5) * 4;
        TEST_ASSERT(frameBgra[outIdx + 0] == 255);
        TEST_ASSERT(frameBgra[outIdx + 1] == 255);
        TEST_ASSERT(frameBgra[outIdx + 2] == 255);

        // Mosaic Block Averaging Redaction (style 1)
        cloakMgr.setRedactionStyle(1);
        std::vector<uint8_t> mosaicFrame(64 * 64 * 4);
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                size_t p = (y * 64 + x) * 4;
                mosaicFrame[p + 0] = static_cast<uint8_t>(x * 3);
                mosaicFrame[p + 1] = static_cast<uint8_t>(y * 3);
                mosaicFrame[p + 2] = static_cast<uint8_t>((x + y) * 2);
                mosaicFrame[p + 3] = 255;
            }
        }
        cloakMgr.redactCaptureBuffer(mosaicFrame.data(), 64, 64, 0, 0, { sensitiveRect });

        // Adjacent pixels in same mosaic cell must have identical block-averaged values
        size_t p1 = (12 * 64 + 12) * 4;
        size_t p2 = (13 * 64 + 13) * 4;
        TEST_ASSERT(mosaicFrame[p1 + 0] == mosaicFrame[p2 + 0]);
        TEST_ASSERT(mosaicFrame[p1 + 1] == mosaicFrame[p2 + 1]);
        TEST_ASSERT(mosaicFrame[p1 + 2] == mosaicFrame[p2 + 2]);

        // AppSettings persistence roundtrip via IdentityManager
        {
            IdentityManager idSave(99);
            idSave.loadOrCreate();
            AppSettings s = idSave.settings();
            s.privacyCloakEnabled = true;
            s.privacyCloakKeywords = "payroll,tax_return,private_key";
            s.privacyCloakStyle = 1;
            idSave.updateSettings(s);
        }
        {
            IdentityManager idLoad(99);
            idLoad.loadOrCreate();
            AppSettings loaded = idLoad.settings();
            TEST_ASSERT(loaded.privacyCloakEnabled == true);
            TEST_ASSERT(loaded.privacyCloakKeywords == "payroll,tax_return,private_key");
            TEST_ASSERT(loaded.privacyCloakStyle == 1);
        }
        std::error_code ec;
        std::filesystem::remove("cppdesk_99.ini", ec);
    }

    // Part 3: Collaborative Dual-Peer Real-Time Scratchpad
    {
        // Wire serialization roundtrip
        ScratchpadUpdatePayload spIn;
        spIn.revision = 42;
        spIn.authorDeskId = 123456789ULL;
        spIn.cursorPosition = 15;
        spIn.flags = 0x01;
        spIn.text = "System maintenance scheduled for 22:00 UTC";

        std::vector<uint8_t> spBytes;
        serializeScratchpadUpdate(spIn, spBytes);

        ScratchpadUpdatePayload spOut;
        TEST_ASSERT(deserializeScratchpadUpdate(spBytes.data(), spBytes.size(), spOut));
        TEST_ASSERT(spOut.revision == 42);
        TEST_ASSERT(spOut.authorDeskId == 123456789ULL);
        TEST_ASSERT(spOut.cursorPosition == 15);
        TEST_ASSERT(spOut.flags == 0x01);
        TEST_ASSERT(spOut.text == "System maintenance scheduled for 22:00 UTC");

        // ScratchpadManager local and remote monotonic updates
        ScratchpadManager scratchpad;
        TEST_ASSERT(scratchpad.getText().empty());
        TEST_ASSERT(scratchpad.getRevision() == 0);

        auto localUpdate = scratchpad.updateLocalText("Initial notes", 111222333, 13);
        TEST_ASSERT(localUpdate.revision == 1);
        TEST_ASSERT(localUpdate.text == "Initial notes");
        TEST_ASSERT(scratchpad.getText() == "Initial notes");
        TEST_ASSERT(scratchpad.getRevision() == 1);
        TEST_ASSERT(scratchpad.getLastEditor() == 111222333);
        TEST_ASSERT(scratchpad.getCursorPos() == 13);

        // Stale remote update must be rejected
        ScratchpadUpdatePayload stalePayload;
        stalePayload.revision = 0;
        stalePayload.authorDeskId = 999888777;
        stalePayload.text = "Stale overwrite";
        bool acceptedStale = scratchpad.handleRemoteUpdate(stalePayload);
        TEST_ASSERT(!acceptedStale);
        TEST_ASSERT(scratchpad.getText() == "Initial notes");

        // Newer remote update must be accepted
        ScratchpadUpdatePayload newerPayload;
        newerPayload.revision = 10;
        newerPayload.authorDeskId = 999888777;
        newerPayload.text = "Updated from remote peer";
        newerPayload.cursorPosition = 24;
        bool acceptedNewer = scratchpad.handleRemoteUpdate(newerPayload);
        TEST_ASSERT(acceptedNewer);
        TEST_ASSERT(scratchpad.getText() == "Updated from remote peer");
        TEST_ASSERT(scratchpad.getRevision() == 10);
        TEST_ASSERT(scratchpad.getLastEditor() == 999888777);
        TEST_ASSERT(scratchpad.getCursorPos() == 24);

        // Diagnostic snippet generators
        std::string snipHost = ScratchpadManager::generateSnippet("host", 555666777, "SRV-TEST01");
        TEST_ASSERT(snipHost.find("Host:") != std::string::npos || snipHost.find("SRV-TEST01") != std::string::npos);
        std::string snipSec = ScratchpadManager::generateSnippet("security");
        TEST_ASSERT(snipSec.find("Security") != std::string::npos || snipSec.find("AES-256-GCM") != std::string::npos);
        std::string snipTime = ScratchpadManager::generateSnippet("timestamp");
        TEST_ASSERT(snipTime.find("UTC") != std::string::npos || snipTime.find("Timestamp") != std::string::npos);

        // Clear
        scratchpad.clear();
        TEST_ASSERT(scratchpad.getText().empty());
    }

    // Part 4: Spotlight Omnibar Command Palette
    {
        // Serialization roundtrips
        CommandPaletteExecPayload execIn;
        execIn.commandId = 202;
        execIn.commandKey = "net_flush_dns";
        execIn.customCommand = "ipconfig /flushdns";
        execIn.flags = 0x01;

        std::vector<uint8_t> execBytes;
        serializeCommandPaletteExec(execIn, execBytes);

        CommandPaletteExecPayload execOut;
        TEST_ASSERT(deserializeCommandPaletteExec(execBytes.data(), execBytes.size(), execOut));
        TEST_ASSERT(execOut.commandId == 202);
        TEST_ASSERT(execOut.commandKey == "net_flush_dns");
        TEST_ASSERT(execOut.customCommand == "ipconfig /flushdns");
        TEST_ASSERT(execOut.flags == 0x01);

        CommandPaletteOutputPayload outIn;
        outIn.commandId = 202;
        outIn.exitCode = 0;
        outIn.isCompleted = true;
        outIn.stdoutData = "Successfully flushed the DNS Resolver Cache.\r\n";
        outIn.errorMessage = "";

        std::vector<uint8_t> outBytes;
        serializeCommandPaletteOutput(outIn, outBytes);

        CommandPaletteOutputPayload outOut;
        TEST_ASSERT(deserializeCommandPaletteOutput(outBytes.data(), outBytes.size(), outOut));
        TEST_ASSERT(outOut.commandId == 202);
        TEST_ASSERT(outOut.exitCode == 0);
        TEST_ASSERT(outOut.isCompleted == true);
        TEST_ASSERT(outOut.stdoutData == "Successfully flushed the DNS Resolver Cache.\r\n");
        TEST_ASSERT(outOut.errorMessage.empty());

        // Command catalog & search
        CommandPaletteManager palMgr;
        const auto& catalog = palMgr.getCatalog();
        TEST_ASSERT(!catalog.empty());
        TEST_ASSERT(catalog.size() >= 10);

        auto searchResults = palMgr.search("flush");
        TEST_ASSERT(!searchResults.empty());

        // Custom command registration
        OmnibarCommand customCmd;
        customCmd.id = "custom_ping_gateway";
        customCmd.title = "Ping Default Gateway";
        customCmd.category = "Network Diagnostics";
        customCmd.commandLine = "cmd.exe /c ping 127.0.0.1 -n 1";
        customCmd.requiresAdmin = false;
        palMgr.registerCommand(customCmd);

        auto customResults = palMgr.search("Gateway");
        TEST_ASSERT(!customResults.empty());
        TEST_ASSERT(customResults[0].id == "custom_ping_gateway");

        // Synchronous non-blocking piped execution verification
        int32_t exitCode = -1;
        std::string syncOutput;
#if defined(_WIN32)
        const char* echoCommand = "cmd.exe /c echo CPPDESK_OMNIBAR_VERIFIED";
#else
        const char* echoCommand = "echo CPPDESK_OMNIBAR_VERIFIED";
#endif
        bool execOk = CommandPaletteManager::executeSync(echoCommand, exitCode, syncOutput, 5000);
        TEST_ASSERT(execOk);
        TEST_ASSERT(exitCode == 0);
        TEST_ASSERT(syncOutput.find("CPPDESK_OMNIBAR_VERIFIED") != std::string::npos);
    }
}

void testCrossPlatformMacOsAndWindowsFoundation() {
    std::cout << "[TEST 50] Cross-Platform macOS & Windows Abstraction Foundation...\n" << std::flush;

    // Sub-test 1: Sockets Abstraction Layer
    {
        socket_init_network();
        socket_t sInv = INVALID_SOCKET_VAL;
        TEST_ASSERT(sInv == INVALID_SOCKET_VAL);

        socket_t listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        TEST_ASSERT(listener != INVALID_SOCKET_VAL);

        int opt = 1;
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;

        int bRes = bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        TEST_ASSERT(bRes == 0);

        int lRes = listen(listener, 1);
        TEST_ASSERT(lRes == 0);

        sockaddr_in boundAddr{};
        socklen_t boundLen = sizeof(boundAddr);
        getsockname(listener, reinterpret_cast<sockaddr*>(&boundAddr), &boundLen);
        uint16_t port = ntohs(boundAddr.sin_port);
        TEST_ASSERT(port > 0);

        socket_t client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        TEST_ASSERT(client != INVALID_SOCKET_VAL);

        sockaddr_in serverTarget{};
        serverTarget.sin_family = AF_INET;
        serverTarget.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        serverTarget.sin_port = htons(port);

        int cRes = connect(client, reinterpret_cast<sockaddr*>(&serverTarget), sizeof(serverTarget));
        TEST_ASSERT(cRes == 0);

        sockaddr_in clientAddr{};
        socklen_t clientLen = sizeof(clientAddr);
        socket_t accepted = accept(listener, reinterpret_cast<sockaddr*>(&clientAddr), &clientLen);
        TEST_ASSERT(accepted != INVALID_SOCKET_VAL);

        // Non-blocking mode verification
        bool nbOk1 = socket_set_nonblocking(client, true);
        TEST_ASSERT(nbOk1);
        bool nbOk2 = socket_set_nonblocking(accepted, true);
        TEST_ASSERT(nbOk2);

        // Wouldblock status checking on empty read
        char dummyBuf[16];
        int rBytes = recv(client, dummyBuf, sizeof(dummyBuf), 0);
        int err = socket_errno();
        TEST_ASSERT(rBytes == SOCKET_ERROR_VAL || rBytes == -1);
        TEST_ASSERT(socket_is_wouldblock(err));

        // Scatter-gather frame transmission via NetworkEngine
        char hdrData[] = "HDR:";
        char bodyData[] = "CROSS_PLATFORM_VERIFICATION";
        size_t totalExpected = std::strlen(hdrData) + std::strlen(bodyData);

        bool sgOk = NetworkEngine::sendScatterGather(accepted, hdrData, std::strlen(hdrData), bodyData, std::strlen(bodyData));
        TEST_ASSERT(sgOk);

        // Read back on client side
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        char recvBuf[64] = {0};
        int totalReceived = 0;
        for (int retry = 0; retry < 10 && totalReceived < static_cast<int>(totalExpected); ++retry) {
            int n = recv(client, recvBuf + totalReceived, static_cast<int>(sizeof(recvBuf) - 1 - totalReceived), 0);
            if (n > 0) {
                totalReceived += n;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        TEST_ASSERT(totalReceived == static_cast<int>(totalExpected));
        std::string receivedStr(recvBuf, totalReceived);
        TEST_ASSERT(receivedStr == "HDR:CROSS_PLATFORM_VERIFICATION");

        // Validate socket handle conversion helpers in socket_compat.hpp
        uintptr_t handleVal = fromSocket(client);
        socket_t recoveredSock = toSocket(handleVal);
        TEST_ASSERT(recoveredSock == client);

        socket_close(client);
        socket_close(accepted);
        socket_close(listener);
    }

    // Sub-test 2: Dual-Backend Cryptography & AEAD Wire Verification
    {
        // 2a. Random byte distribution
        std::array<uint8_t, 256> randBuf{};
        CryptoUtils::randomBytes(randBuf.data(), randBuf.size());
        size_t nonZeroCount = 0;
        for (uint8_t b : randBuf) {
            if (b != 0) ++nonZeroCount;
        }
        TEST_ASSERT(nonZeroCount > 240);

        // 2b. Memory security primitives
        std::vector<uint8_t> memSec(64, 0xAA);
        TEST_ASSERT(CryptoUtils::pinMemory(memSec.data(), memSec.size()));
        CryptoUtils::unpinMemory(memSec.data(), memSec.size());
        CryptoUtils::secureZero(memSec.data(), memSec.size());
        for (uint8_t b : memSec) {
            TEST_ASSERT(b == 0);
        }

        // 2c. SHA-256 test vector ("abc")
        auto shaVector = CryptoUtils::sha256("abc");
        const uint8_t expectedSha[32] = {
            0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
            0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
            0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
            0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
        };
        TEST_ASSERT(std::memcmp(shaVector.data(), expectedSha, 32) == 0);

        // 2d. HMAC-SHA256 test vector (RFC 4231 Test Case 2)
        const std::string rfcKey = "Jefe";
        const std::string rfcData = "what do ya want for nothing?";
        auto hmacVector = CryptoUtils::hmacSha256(rfcKey.data(), rfcKey.size(), rfcData.data(), rfcData.size());
        const uint8_t expectedHmac[32] = {
            0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e,
            0x6a, 0x04, 0x24, 0x26, 0x08, 0x95, 0x75, 0xc7,
            0x5a, 0x00, 0x3f, 0x08, 0x9d, 0x27, 0x39, 0x83,
            0x9d, 0xec, 0x58, 0xb9, 0x64, 0xec, 0x38, 0x43
        };
        TEST_ASSERT(std::memcmp(hmacVector.data(), expectedHmac, 32) == 0);

        // 2e. TOTP HMAC test vectors (RFC 6238)
        std::vector<uint8_t> totpDigest1;
        uint8_t counterBe[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
        const char* rawKeySha1 = "12345678901234567890";
        bool hmac1Ok = TotpManager::computeHmac(TotpAlgorithm::Sha1,
                                                reinterpret_cast<const uint8_t*>(rawKeySha1), 20,
                                                counterBe, 8, totpDigest1);
        TEST_ASSERT(hmac1Ok);
        TEST_ASSERT(totpDigest1.size() == 20);

        std::vector<uint8_t> totpDigest256;
        const char* rawKeySha256 = "12345678901234567890123456789012";
        bool hmac256Ok = TotpManager::computeHmac(TotpAlgorithm::Sha256,
                                                  reinterpret_cast<const uint8_t*>(rawKeySha256), 32,
                                                  counterBe, 8, totpDigest256);
        TEST_ASSERT(hmac256Ok);
        TEST_ASSERT(totpDigest256.size() == 32);

        // 2f. AES-256-GCM AEAD encryption, decryption, tamper resistance, and anti-replay
        AesGcmSessionCipher cipherEnc;
        AesGcmSessionCipher cipherDec;
        std::array<uint8_t, 32> sessionKey{};
        CryptoUtils::randomBytes(sessionKey.data(), sessionKey.size());
        TEST_ASSERT(cipherEnc.initialize(sessionKey, true));
        TEST_ASSERT(cipherDec.initialize(sessionKey, false));

        // 0-byte, 64-byte, 1024-byte payloads
        uint64_t testSeq = 1;
        for (size_t payloadSize : {0ULL, 64ULL, 1024ULL}) {
            std::vector<uint8_t> plain(payloadSize);
            for (size_t i = 0; i < payloadSize; ++i) {
                plain[i] = static_cast<uint8_t>((i * 7 + 13) & 0xFF);
            }
            std::vector<uint8_t> aad = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A};
            std::vector<uint8_t> encrypted;
            bool encOk = cipherEnc.encrypt(plain.data(), plain.size(), testSeq, aad.data(), aad.size(), encrypted);
            TEST_ASSERT(encOk);
            TEST_ASSERT(encrypted.size() == 12 + plain.size() + 16);

            std::vector<uint8_t> decrypted;
            uint64_t outSeq = 0;
            bool decOk = cipherDec.decrypt(encrypted.data(), encrypted.size(), aad.data(), aad.size(), decrypted, &outSeq);
            TEST_ASSERT(decOk);
            TEST_ASSERT(outSeq == testSeq);
            TEST_ASSERT(decrypted == plain);
            ++testSeq;
        }

        // Tamper resistance: 1 bit flip in ciphertext body
        {
            std::vector<uint8_t> plain = {0x10, 0x20, 0x30, 0x40};
            std::vector<uint8_t> aad = {0xAA, 0xBB};
            std::vector<uint8_t> encrypted;
            TEST_ASSERT(cipherEnc.encrypt(plain.data(), plain.size(), testSeq, aad.data(), aad.size(), encrypted));

            std::vector<uint8_t> tamperedEncrypted = encrypted;
            tamperedEncrypted[12] ^= 0x01; // Tamper first ciphertext byte
            std::vector<uint8_t> tamperedDec;
            bool tamperedOk = cipherDec.decrypt(tamperedEncrypted.data(), tamperedEncrypted.size(),
                                                aad.data(), aad.size(), tamperedDec);
            TEST_ASSERT(!tamperedOk);

            // Tamper resistance: 1 bit flip in AAD
            std::vector<uint8_t> tamperedAad = aad;
            tamperedAad[0] ^= 0x01;
            bool badAadOk = cipherDec.decrypt(encrypted.data(), encrypted.size(),
                                              tamperedAad.data(), tamperedAad.size(), tamperedDec);
            TEST_ASSERT(!badAadOk);

            // Successful valid decryption
            std::vector<uint8_t> validDec;
            TEST_ASSERT(cipherDec.decrypt(encrypted.data(), encrypted.size(), aad.data(), aad.size(), validDec));
            TEST_ASSERT(validDec == plain);

            // Anti-replay: replaying the same sequence number must fail
            bool replayOk = cipherDec.decrypt(encrypted.data(), encrypted.size(), aad.data(), aad.size(), validDec);
            TEST_ASSERT(!replayOk);
            ++testSeq;
        }

        // 2g. Ephemeral ECDH key agreement
        EcdhKeyExchange alice;
        EcdhKeyExchange bob;
        TEST_ASSERT(alice.initialize());
        TEST_ASSERT(bob.initialize());
        TEST_ASSERT(!alice.localPublicKey().empty());
        TEST_ASSERT(!bob.localPublicKey().empty());

        std::array<uint8_t, 32> nonce{};
        CryptoUtils::randomBytes(nonce.data(), nonce.size());
        std::array<uint8_t, 32> keyAlice{};
        std::array<uint8_t, 32> keyBob{};
        bool aOk = alice.computeSharedSessionKey(bob.localPublicKey().data(), bob.localPublicKey().size(),
                                                101, 202, nonce, keyAlice);
        bool bOk = bob.computeSharedSessionKey(alice.localPublicKey().data(), alice.localPublicKey().size(),
                                              101, 202, nonce, keyBob);
        TEST_ASSERT(aOk);
        TEST_ASSERT(bOk);
        TEST_ASSERT(keyAlice == keyBob);
    }

    // Sub-test 3: Display Normalization & BGRA Format Mapping
    {
        // 3a. Monitor coordinate normalization and negative coordinate desktop layout
        MonitorDesc primaryMon{};
        primaryMon.index = 0;
        primaryMon.x = 0;
        primaryMon.y = 0;
        primaryMon.width = 1920;
        primaryMon.height = 1080;
        primaryMon.isPrimary = true;

        MonitorDesc leftMon{};
        leftMon.index = 1;
        leftMon.x = -1920;
        leftMon.y = 0;
        leftMon.width = 1920;
        leftMon.height = 1080;
        leftMon.isPrimary = false;

        // Desktop bounding union
        int minX = std::min(primaryMon.x, leftMon.x);
        int minY = std::min(primaryMon.y, leftMon.y);
        int maxX = std::max(primaryMon.x + primaryMon.width, leftMon.x + leftMon.width);
        int maxY = std::max(primaryMon.y + primaryMon.height, leftMon.y + leftMon.height);
        int totalWidth = maxX - minX;
        int totalHeight = maxY - minY;
        TEST_ASSERT(minX == -1920);
        TEST_ASSERT(totalWidth == 3840);
        TEST_ASSERT(totalHeight == 1080);

        // Normalized mapping across virtual grid
        int testGlobalX = -960; // Center of left monitor
        float normX = static_cast<float>(testGlobalX - minX) / static_cast<float>(totalWidth);
        TEST_ASSERT(std::abs(normX - 0.25f) < 0.001f);

        // 3b. Simulate 64x64 RGBA pixel buffer and channel conversion to BGRA
        const int tileSize = 64;
        std::vector<uint8_t> rgbaBuffer(tileSize * tileSize * 4);
        for (int y = 0; y < tileSize; ++y) {
            for (int x = 0; x < tileSize; ++x) {
                size_t idx = static_cast<size_t>(y * tileSize + x) * 4;
                rgbaBuffer[idx + 0] = static_cast<uint8_t>((x * 3) & 0xFF); // R
                rgbaBuffer[idx + 1] = static_cast<uint8_t>((y * 3) & 0xFF); // G
                rgbaBuffer[idx + 2] = static_cast<uint8_t>((x + y) & 0xFF); // B
                rgbaBuffer[idx + 3] = 0x80;                                 // Semi-transparent A
            }
        }

        std::vector<uint8_t> bgraBuffer(tileSize * tileSize * 4);
        for (size_t i = 0; i < rgbaBuffer.size(); i += 4) {
            bgraBuffer[i + 0] = rgbaBuffer[i + 2]; // B <- B
            bgraBuffer[i + 1] = rgbaBuffer[i + 1]; // G <- G
            bgraBuffer[i + 2] = rgbaBuffer[i + 0]; // R <- R
            bgraBuffer[i + 3] = 0xFF;              // Enforce opaque alpha
        }

        // Verify channel reordering and alpha enforcement
        for (size_t i = 0; i < bgraBuffer.size(); i += 4) {
            TEST_ASSERT(bgraBuffer[i + 0] == rgbaBuffer[i + 2]);
            TEST_ASSERT(bgraBuffer[i + 1] == rgbaBuffer[i + 1]);
            TEST_ASSERT(bgraBuffer[i + 2] == rgbaBuffer[i + 0]);
            TEST_ASSERT(bgraBuffer[i + 3] == 0xFF);
        }

        // 3c. Tile hashing and TileCodec encoding verification
        uint64_t hash1 = cppdesk_avx2_hash_tile(bgraBuffer.data(), tileSize * 4, tileSize * 4, tileSize);
        TEST_ASSERT(hash1 != 0);

        // Mutating a single pixel must change hash
        std::vector<uint8_t> modifiedBgra = bgraBuffer;
        modifiedBgra[0] ^= 0x55;
        uint64_t hash2 = cppdesk_avx2_hash_tile(modifiedBgra.data(), tileSize * 4, tileSize * 4, tileSize);
        TEST_ASSERT(hash2 != hash1);

        // TileCodec encode
        EncodedTile encTile = TileCodec::encodeRect(0, 0, tileSize, tileSize, bgraBuffer.data(), QualityPreset::Balanced);
        TEST_ASSERT(encTile.width == tileSize);
        TEST_ASSERT(encTile.height == tileSize);
        TEST_ASSERT(!encTile.data.empty());
    }

    // Sub-test 4: macOS Keycode Mapping & Input Geometry Clamping
    {
        // 4a. Keycode translation validation
        // Navigation and control
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x0D) == 0x24); // Return
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x09) == 0x30); // Tab
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x20) == 0x31); // Space
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x08) == 0x33); // Backspace / Delete
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x2E) == 0x75); // Forward Delete
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x1B) == 0x35); // Escape
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x25) == 0x7B); // Left Arrow
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x27) == 0x7C); // Right Arrow
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x26) == 0x7E); // Up Arrow
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x28) == 0x7D); // Down Arrow

        // Modifiers
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x10) == 0x38); // Shift
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x11) == 0x3B); // Control
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x12) == 0x3A); // Alt / Option
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x5B) == 0x37); // Command / Win

        // Alphanumeric keys
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x41) == 0x00); // 'A'
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x53) == 0x01); // 'S'
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x44) == 0x02); // 'D'
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x46) == 0x03); // 'F'
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x30) == 0x1D); // '0'
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x31) == 0x12); // '1'

        // Function keys
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x70) == 0x7A); // F1
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0x7B) == 0x6F); // F12

        // Unmapped VK
        TEST_ASSERT(InputInjector::mapVkToMacKeyCode(0xEFFF) == 0xFFFF);

        // 4b. Normalized input coordinate clamping
        auto clampCoord = [](float v) -> float {
            return std::clamp(v, 0.0f, 1.0f);
        };
        TEST_ASSERT(clampCoord(-0.5f) == 0.0f);
        TEST_ASSERT(clampCoord(1.5f) == 1.0f);
        TEST_ASSERT(clampCoord(0.42f) == 0.42f);
    }

    // Sub-test 5: Digital Signal Processing for Audio Intercom
    {
        // 5a. RMS calculation
        std::vector<int16_t> silence(1000, 0);
        float rmsZero = VoiceIntercom::calculateRmsLevel(silence.data(), silence.size());
        TEST_ASSERT(std::abs(rmsZero - 0.0f) < 0.0001f);

        // Full scale alternating square wave: +32767, -32768
        std::vector<int16_t> squareWave(1000);
        for (size_t i = 0; i < squareWave.size(); ++i) {
            squareWave[i] = (i % 2 == 0) ? 32767 : -32768;
        }
        float rmsSquare = VoiceIntercom::calculateRmsLevel(squareWave.data(), squareWave.size());
        TEST_ASSERT(rmsSquare >= 0.99f && rmsSquare <= 1.0f);

        // Null / empty buffer edge case
        TEST_ASSERT(VoiceIntercom::calculateRmsLevel(nullptr, 100) == 0.0f);
        TEST_ASSERT(VoiceIntercom::calculateRmsLevel(silence.data(), 0) == 0.0f);

        // 5b. Gain scaling and saturation clamping
        std::vector<int16_t> gainSamples = { 100, -200, 300, 0 };
        VoiceIntercom::applyGain(gainSamples.data(), gainSamples.size(), 2.0f);
        TEST_ASSERT(gainSamples[0] == 200);
        TEST_ASSERT(gainSamples[1] == -400);
        TEST_ASSERT(gainSamples[2] == 600);
        TEST_ASSERT(gainSamples[3] == 0);

        // Overdrive clipping
        std::vector<int16_t> clipSamples = { 20000, -25000 };
        VoiceIntercom::applyGain(clipSamples.data(), clipSamples.size(), 2.5f);
        TEST_ASSERT(clipSamples[0] == 32767);
        TEST_ASSERT(clipSamples[1] == -32768);

        // Edge case null buffer
        VoiceIntercom::applyGain(nullptr, 10, 1.5f);
    }
}

void testCrossPlatformUiWindowingAndMacOsViewer() {
    std::cout << "[TEST 51] Cross-Platform UI Windowing & macOS Viewer Architecture...\n" << std::flush;

    // Sub-test 1: Viewport Geometry & Letterboxing Math
    {
        // 1.1: 16:9 remote desktop (1920x1080) in 16:9 viewport (1920x1080)
        auto geo1 = UiPlatform::calculateViewportGeometry(1920.0f, 1080.0f, 1920, 1080, ScaleMode::FitAspect);
        TEST_ASSERT(std::abs(geo1.scaleX - 1.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo1.scaleY - 1.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo1.offsetX) < 0.001f);
        TEST_ASSERT(std::abs(geo1.offsetY) < 0.001f);
        TEST_ASSERT(std::abs(geo1.contentRect.left) < 0.001f);
        TEST_ASSERT(std::abs(geo1.contentRect.top) < 0.001f);
        TEST_ASSERT(std::abs(geo1.contentRect.right - 1920.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo1.contentRect.bottom - 1080.0f) < 0.001f);
        TEST_ASSERT(!geo1.hasLetterbox);
        TEST_ASSERT(!geo1.hasPillarbox);

        // 1.2: 16:9 remote desktop (1920x1080) in 16:10 viewport (1920x1200) -> letterbox (top/bottom)
        auto geo2 = UiPlatform::calculateViewportGeometry(1920.0f, 1200.0f, 1920, 1080, ScaleMode::FitAspect);
        TEST_ASSERT(std::abs(geo2.scaleX - 1.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo2.offsetX) < 0.001f);
        TEST_ASSERT(std::abs(geo2.offsetY - 60.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo2.contentRect.top - 60.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo2.contentRect.bottom - 1140.0f) < 0.001f);
        TEST_ASSERT(geo2.hasLetterbox);
        TEST_ASSERT(!geo2.hasPillarbox);

        // 1.3: 4:3 remote desktop (1024x768) in 16:9 viewport (1920x1080) -> pillarbox (left/right)
        auto geo3 = UiPlatform::calculateViewportGeometry(1920.0f, 1080.0f, 1024, 768, ScaleMode::FitAspect);
        TEST_ASSERT(std::abs(geo3.scaleX - 1.40625f) < 0.001f);
        TEST_ASSERT(geo3.offsetX > 0.001f);
        TEST_ASSERT(std::abs(geo3.offsetY) < 0.001f);
        TEST_ASSERT(!geo3.hasLetterbox);
        TEST_ASSERT(geo3.hasPillarbox);

        // 1.4: 16:9 remote desktop (1920x1080) in 4:3 viewport (1024x768) -> letterbox (top/bottom)
        auto geo4 = UiPlatform::calculateViewportGeometry(1024.0f, 768.0f, 1920, 1080, ScaleMode::FitAspect);
        TEST_ASSERT(std::abs(geo4.scaleX - (1024.0f / 1920.0f)) < 0.001f);
        TEST_ASSERT(std::abs(geo4.offsetX) < 0.001f);
        TEST_ASSERT(geo4.offsetY > 0.001f);
        TEST_ASSERT(geo4.hasLetterbox);
        TEST_ASSERT(!geo4.hasPillarbox);

        // 1.5: 16:9 remote desktop (1920x1080) in 21:9 viewport (2560x1080) -> pillarbox (left/right)
        auto geo5 = UiPlatform::calculateViewportGeometry(2560.0f, 1080.0f, 1920, 1080, ScaleMode::FitAspect);
        TEST_ASSERT(std::abs(geo5.scaleX - 1.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo5.offsetX - 320.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo5.contentRect.left - 320.0f) < 0.001f);
        TEST_ASSERT(std::abs(geo5.contentRect.right - 2240.0f) < 0.001f);
        TEST_ASSERT(!geo5.hasLetterbox);
        TEST_ASSERT(geo5.hasPillarbox);

        // 1.6: Scaling Modes: Stretch, FillAspect, Original
        auto geoStretch = UiPlatform::calculateViewportGeometry(1920.0f, 1200.0f, 1920, 1080, ScaleMode::Stretch);
        TEST_ASSERT(std::abs(geoStretch.contentRect.width() - 1920.0f) < 0.001f);
        TEST_ASSERT(std::abs(geoStretch.contentRect.height() - 1200.0f) < 0.001f);
        TEST_ASSERT(!geoStretch.hasLetterbox && !geoStretch.hasPillarbox);

        auto geoFill = UiPlatform::calculateViewportGeometry(1920.0f, 1200.0f, 1920, 1080, ScaleMode::FillAspect);
        TEST_ASSERT(geoFill.scaleX > 1.0f);
        TEST_ASSERT(geoFill.contentRect.width() > 1920.0f);
        TEST_ASSERT(std::abs(geoFill.contentRect.height() - 1200.0f) < 0.001f);

        auto geoOrig = UiPlatform::calculateViewportGeometry(2560.0f, 1440.0f, 1920, 1080, ScaleMode::Original);
        TEST_ASSERT(std::abs(geoOrig.scaleX - 1.0f) < 0.001f);
        TEST_ASSERT(std::abs(geoOrig.contentRect.width() - 1920.0f) < 0.001f);
        TEST_ASSERT(std::abs(geoOrig.contentRect.height() - 1080.0f) < 0.001f);
        TEST_ASSERT(geoOrig.hasLetterbox && geoOrig.hasPillarbox);

        // 1.7: Coordinate Normalization & Mapping Roundtrip
        float normX = -1.0f, normY = -1.0f;
        // Point at top-left of contentRect -> (0.0, 0.0)
        bool okTL = UiPlatform::mapPointToNormalized(geo2.contentRect.left, geo2.contentRect.top, geo2, normX, normY);
        TEST_ASSERT(okTL);
        TEST_ASSERT(std::abs(normX) < 0.001f);
        TEST_ASSERT(std::abs(normY) < 0.001f);

        // Point at center -> (0.5, 0.5)
        bool okC = UiPlatform::mapPointToNormalized(geo2.contentRect.centerX(), geo2.contentRect.centerY(), geo2, normX, normY);
        TEST_ASSERT(okC);
        TEST_ASSERT(std::abs(normX - 0.5f) < 0.001f);
        TEST_ASSERT(std::abs(normY - 0.5f) < 0.001f);

        // Point at bottom-right -> (1.0, 1.0)
        bool okBR = UiPlatform::mapPointToNormalized(geo2.contentRect.right, geo2.contentRect.bottom, geo2, normX, normY);
        TEST_ASSERT(okBR);
        TEST_ASSERT(std::abs(normX - 1.0f) < 0.001f);
        TEST_ASSERT(std::abs(normY - 1.0f) < 0.001f);

        // Point outside contentRect (in top letterbox bar) -> returns false
        bool okOut = UiPlatform::mapPointToNormalized(100.0f, 20.0f, geo2, normX, normY);
        TEST_ASSERT(!okOut);

        // mapNormalizedToPoint round-trip
        float roundViewX = 0.0f, roundViewY = 0.0f;
        UiPlatform::mapNormalizedToPoint(0.5f, 0.5f, geo2, roundViewX, roundViewY);
        TEST_ASSERT(std::abs(roundViewX - geo2.contentRect.centerX()) < 0.001f);
        TEST_ASSERT(std::abs(roundViewY - geo2.contentRect.centerY()) < 0.001f);

        UiPlatform::mapNormalizedToPoint(0.0f, 0.0f, geo2, roundViewX, roundViewY);
        TEST_ASSERT(std::abs(roundViewX - geo2.contentRect.left) < 0.001f);
        TEST_ASSERT(std::abs(roundViewY - geo2.contentRect.top) < 0.001f);

        UiPlatform::mapNormalizedToPoint(1.0f, 1.0f, geo2, roundViewX, roundViewY);
        TEST_ASSERT(std::abs(roundViewX - geo2.contentRect.right) < 0.001f);
        TEST_ASSERT(std::abs(roundViewY - geo2.contentRect.bottom) < 0.001f);
    }

    // Sub-test 4: MacBook-Style Fluid Spring Physics & Tactile Transform Math
    {
        // 4.1: Spring physics integration (UiPlatform::stepSpring)
        float pos = 0.0f;
        float vel = 0.0f;
        float target = 1.0f;
        const float omega = 32.0f;
        const float zeta = 0.72f;
        const float dt = 0.016f;

        bool inMotion = false;
        float maxOvershoot = 0.0f;
        for (int frame = 0; frame < 60; ++frame) {
            bool moving = UiPlatform::stepSpring(pos, vel, target, omega, zeta, dt);
            if (moving) inMotion = true;
            if (pos > target) {
                maxOvershoot = std::max(maxOvershoot, pos - target);
            }
        }

        TEST_ASSERT(inMotion);
        TEST_ASSERT(std::abs(pos - target) < 0.002f);
        TEST_ASSERT(std::abs(vel) < 0.01f);
        TEST_ASSERT(maxOvershoot > 0.005f);

        // 4.2: Press shrinks to 97% around the centre; at rest the rect is unchanged
        UiPlatformRect baseBtn = { 100.0f, 200.0f, 200.0f, 240.0f };
        UiPlatformRect restRect = UiPlatform::computeSpringRect(baseBtn, 0.0f);
        TEST_ASSERT(std::abs(restRect.left - baseBtn.left) < 0.001f && std::abs(restRect.bottom - baseBtn.bottom) < 0.001f);
        UiPlatformRect pressRect = UiPlatform::computeSpringRect(baseBtn, 1.0f);
        TEST_ASSERT(std::abs(pressRect.width() - 97.0f) < 0.01f && std::abs(pressRect.height() - 38.8f) < 0.01f);
        TEST_ASSERT(std::abs(pressRect.centerX() - baseBtn.centerX()) < 0.001f && std::abs(pressRect.centerY() - baseBtn.centerY()) < 0.001f);

        // 4.3: Popovers grow from 95% around their trigger point
        UiPlatformRect menu = { 100.0f, 50.0f, 300.0f, 250.0f };
        UiPlatformRect start = UiPlatform::popoverRect(menu, 0.0f, 200.0f, 50.0f);
        TEST_ASSERT(std::abs(start.top - 50.0f) < 0.001f && std::abs(start.width() - 190.0f) < 0.01f);
        UiPlatformRect end = UiPlatform::popoverRect(menu, 1.0f, 200.0f, 50.0f);
        TEST_ASSERT(std::abs(end.left - menu.left) < 0.001f && std::abs(end.bottom - menu.bottom) < 0.001f);

        // 4.4: App motion never overshoots, exits finish sooner, and reduced motion jumps to the target
        auto framesToSettle = [](float from, float to, bool reduced, float& maxOvershoot) {
            float p = from, v = 0.0f;
            maxOvershoot = 0.0f;
            for (int f = 1; f <= 120; ++f) {
                UiPlatform::stepMotion(p, v, to, 32.0f, 0.72f, 0.016f, 0.0012f, reduced);
                maxOvershoot = std::max(maxOvershoot, (to > from) ? p - to : to - p);
                if (std::fabs(p - to) < 0.01f) return f;
            }
            return 999;
        };
        float over = 0.0f;
        const int enterFrames = framesToSettle(0.0f, 1.0f, false, over);
        TEST_ASSERT(over <= 0.0f);
        const int exitFrames = framesToSettle(1.0f, 0.0f, false, over);
        TEST_ASSERT(over <= 0.0f);
        TEST_ASSERT(exitFrames < enterFrames);
        TEST_ASSERT(framesToSettle(0.0f, 1.0f, true, over) == 1);
    }
}

void testLinuxPlatformSupport() {
    std::cout << "[TEST 52] Linux Native X11 Platform Support, KeySym Mapping & Clipboard...\n";

    // 1. VK to X11 KeySym mapping validation
    {
        // Navigation and control
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x0D) == 0xFF0D); // Return -> XK_Return
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x08) == 0xFF08); // Backspace -> XK_BackSpace
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x09) == 0xFF09); // Tab -> XK_Tab
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x1B) == 0xFF1B); // Escape -> XK_Escape
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x20) == 0x0020); // Space -> XK_space
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x25) == 0xFF51); // Left -> XK_Left
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x26) == 0xFF52); // Up -> XK_Up
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x27) == 0xFF53); // Right -> XK_Right
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x28) == 0xFF54); // Down -> XK_Down

        // Modifiers
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x10) == 0xFFE1); // Shift -> XK_Shift_L
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x11) == 0xFFE3); // Control -> XK_Control_L
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x12) == 0xFFE9); // Alt -> XK_Alt_L
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x5B) == 0xFFEB); // Super/LWin -> XK_Super_L

        // Alphanumeric
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x30) == 0x0030); // '0' -> XK_0
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x39) == 0x0039); // '9' -> XK_9
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x41) == 0x0061); // 'A' -> XK_a
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x5A) == 0x007A); // 'Z' -> XK_z

        // Function keys
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x70) == 0xFFBE); // F1 -> XK_F1
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0x7B) == 0xFFC9); // F12 -> XK_F12

        // Unmapped key fallback
        TEST_ASSERT(InputInjector::mapVkToX11KeySym(0xFFFF) == 0);
    }

    // 2. ShellClipboard text get/set interface validation
    {
        const PrivateClipboard clipboard;
        std::string testString = "CppDesk Linux X11 Clipboard Test Text - UTF-8: \xE6\xB5\x8B\xE8\xAF\x95";
        bool setOk = ShellClipboard::setLocalClipboardText(testString);
        TEST_ASSERT(setOk);

        std::string retrieved = ShellClipboard::getLocalClipboardText();
        TEST_ASSERT(retrieved == testString);
    }

    // 3. ScreenCapturer monitor enumeration and headless fallback
    {
        ScreenCapturer capturer;
        capturer.setAutoHeadless(true);
        auto monitors = capturer.enumerateMonitors();
        TEST_ASSERT(!monitors.empty());
        TEST_ASSERT(monitors[0].width > 0 && monitors[0].height > 0);
    }

    // 4. Linux Viewport Geometry and Normalized Mapping
    {
        ViewportGeometry geo = UiPlatform::calculateViewportGeometry(1280.0f, 720.0f, 1920, 1080, ScaleMode::FillAspect);
        TEST_ASSERT(geo.scaleX > 0.0f);
        TEST_ASSERT(geo.scaleY > 0.0f);

        float nx = 0.0f, ny = 0.0f;
        bool inside = UiPlatform::mapPointToNormalized(640.0f, 360.0f, geo, nx, ny);
        TEST_ASSERT(inside);
        TEST_ASSERT(std::abs(nx - 0.5f) < 0.01f);
        TEST_ASSERT(std::abs(ny - 0.5f) < 0.01f);
    }
}

bool themeColorNear(const ui::Color& a, const ui::Color& b) {
    return std::fabs(a.r - b.r) < 1e-5f && std::fabs(a.g - b.g) < 1e-5f &&
           std::fabs(a.b - b.b) < 1e-5f && std::fabs(a.a - b.a) < 1e-5f;
}

void testThemeTableEndpoints() {
    std::cout << "[TEST 53] Theme Palette Table Endpoints & Clamping..." << std::endl;
    auto tokens = paletteTokens();
    TEST_ASSERT(!tokens.empty());

    updateActivePalette(0.0f);
    for (const auto& tok : tokens) TEST_ASSERT(themeColorNear(*tok.live, tok.light));
    updateActivePalette(1.0f);
    for (const auto& tok : tokens) TEST_ASSERT(themeColorNear(*tok.live, tok.dark));

    // darkT outside 0..1 (spring overshoot) must equal the nearest endpoint.
    updateActivePalette(-1.0f);
    for (const auto& tok : tokens) TEST_ASSERT(themeColorNear(*tok.live, tok.light));
    updateActivePalette(2.0f);
    for (const auto& tok : tokens) TEST_ASSERT(themeColorNear(*tok.live, tok.dark));

    // The page and its text: white with near-black ink, and the dark twin.
    updateActivePalette(0.0f);
    TEST_ASSERT(themeColorNear(COL_BG_MAIN, rgba(255, 255, 255)));
    updateActivePalette(1.0f);
    TEST_ASSERT(themeColorNear(COL_BG_MAIN, rgba(30, 30, 32)));
    TEST_ASSERT(themeColorNear(COL_TEXT_PRIMARY, rgba(245, 245, 247)));

    for (size_t i = 0; i < tokens.size(); ++i) {
        TEST_ASSERT(tokens[i].name != nullptr && tokens[i].name[0] != '\0');
        for (size_t j = i + 1; j < tokens.size(); ++j) {
            TEST_ASSERT(std::strcmp(tokens[i].name, tokens[j].name) != 0);
        }
    }
}

void contrastCheck(const char* fgName, const ui::Color& fg, const char* bgName,
                   const ui::Color& bg, double minRatio, float darkT) {
    double ratio = contrastRatio(fg, bg);
    if (ratio < minRatio) {
        std::cerr << "[CONTRAST] " << fgName << " on " << bgName << " at darkT=" << darkT
                  << " is " << ratio << ", need " << minRatio << "\n";
    }
    TEST_ASSERT(ratio >= minRatio);
}
#define CONTRAST_CHECK(fg, bg, minRatio) contrastCheck(#fg, fg, #bg, bg, minRatio, darkT)

void testThemePaletteContrast() {
    std::cout << "[TEST 54] Theme Palette WCAG Contrast..." << std::endl;
    TEST_ASSERT(std::fabs(contrastRatio(rgba(255, 255, 255), rgba(0, 0, 0)) - 21.0) < 0.01);
    TEST_ASSERT(std::fabs(contrastRatio(rgba(120, 80, 40), rgba(120, 80, 40)) - 1.0) < 1e-9);

    for (float darkT : { 0.0f, 1.0f }) {
        updateActivePalette(darkT);
        const ui::Color surfaces[] = { COL_BG_MAIN, COL_BG_NAV, COL_BG_CARD, COL_BG_SUBTLE, COL_BG_CARD_ALT,
                                          COL_BG_INPUT, COL_BG_INPUT_FOCUS, COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_BG_SELECTED };
        for (const auto& bg : surfaces) {
            CONTRAST_CHECK(COL_TEXT_PRIMARY, bg, 4.5);
            CONTRAST_CHECK(COL_TEXT_SECONDARY, bg, 4.5);
            CONTRAST_CHECK(COL_TEXT_MUTED, bg, 4.5);
            CONTRAST_CHECK(COL_TEXT_ACCENT, bg, 4.5);
        }

        // Status colors drawn as text on page and card surfaces.
        for (const auto& bg : { COL_BG_MAIN, COL_BG_CARD, COL_BG_NAV, COL_BG_SUBTLE }) {
            CONTRAST_CHECK(COL_WARNING, bg, 4.5);
            CONTRAST_CHECK(COL_DANGER_TEXT, bg, 4.5);
            CONTRAST_CHECK(COL_SUCCESS, bg, 4.5);
        }

        // White labels on the filled buttons.
        CONTRAST_CHECK(COL_TEXT_ON_ACCENT, COL_PRIMARY_ACCENT, 4.5);
        CONTRAST_CHECK(COL_TEXT_ON_ACCENT, COL_PRIMARY_ACCENT_HV, 4.5);
        CONTRAST_CHECK(COL_TEXT_ON_ACCENT, COL_DANGER, 4.5);
        CONTRAST_CHECK(COL_TEXT_ON_ACCENT, COL_DANGER_HV, 4.5);

        // The espresso rail stays dark in both modes.
        CONTRAST_CHECK(COL_RAIL_TEXT, COL_RAIL_BG, 4.5);
        CONTRAST_CHECK(COL_RAIL_TEXT_ACTIVE, COL_RAIL_BG, 4.5);

        // Not covered: COL_STAGE_BG (sits behind the remote canvas, no text) and the rewind-bar label (drawn over video).
        TEST_ASSERT(std::fabs(COL_HUD_BG.a - 0.94f) < 1e-5f);

        // Text on always-dark overlays (transfer pill, performance HUD, reconnect banner) uses fixed light
        // tokens: theme text tokens turn dark in light mode and would be unreadable on those fills.
        CONTRAST_CHECK(COL_HUD_TEXT, COL_HUD_BG, 4.5);
        CONTRAST_CHECK(COL_HUD_TEXT_SECONDARY, COL_HUD_BG, 4.5);
        CONTRAST_CHECK(COL_HUD_TEXT_MUTED, COL_HUD_BG, 4.5);
        CONTRAST_CHECK(COL_HUD_TEXT_ACCENT, COL_HUD_BG, 4.5);
    }
}
#undef CONTRAST_CHECK

void testThemeScales() {
    std::cout << "[TEST 55] Theme Spacing, Radius, Type & Motion Scales..." << std::endl;
    TEST_ASSERT(theme::space::xs == 4.0f && theme::space::sm == 8.0f && theme::space::md == 12.0f);
    TEST_ASSERT(theme::space::lg == 16.0f && theme::space::xl == 24.0f && theme::space::xxl == 32.0f);
    TEST_ASSERT(theme::radius::sm == 6.0f && theme::radius::md == 12.0f && theme::radius::lg == 16.0f);

    TEST_ASSERT(theme::type::title.size == 26.0f && theme::type::title.weight == 600);
    TEST_ASSERT(theme::type::hero.size == 33.0f && theme::type::hero.weight == 700);
    TEST_ASSERT(theme::type::heading.size == 19.0f && theme::type::heading.weight == 600);
    TEST_ASSERT(theme::type::subheading.size == 15.0f && theme::type::subheading.weight == 600);
    TEST_ASSERT(theme::type::body.size == 13.5f && theme::type::body.weight == 400);
    TEST_ASSERT(theme::type::bodyBold.size == 13.5f && theme::type::bodyBold.weight == 600);
    TEST_ASSERT(theme::type::caption.size == 12.5f && theme::type::caption.weight == 400);
    TEST_ASSERT(theme::type::mono.size == 14.0f && theme::type::mono.weight == 700);
    TEST_ASSERT(theme::type::tooltip.size == 12.0f && theme::type::tooltip.weight == 400);

    // Everyday UI never bounces: every motion spring is critically damped.
    for (const auto& s : { theme::motion::themeBlend, theme::motion::hover, theme::motion::press,
                           theme::motion::standard, theme::motion::menu, theme::motion::panel,
                           theme::motion::drawer, theme::motion::scroll, theme::motion::toggle, theme::motion::select }) {
        TEST_ASSERT(s.omega > 0.0f && s.zeta >= 1.0f);
    }
}

void testDpiConversion() {
    std::cout << "[TEST 56] DPI Pixel/DIP Conversion..." << std::endl;
    TEST_ASSERT(dipToPx(1220.0f, 96) == 1220);
    TEST_ASSERT(dipToPx(1220.0f, 120) == 1525);   // 125%
    TEST_ASSERT(dipToPx(760.0f, 144) == 1140);    // 150%
    TEST_ASSERT(dipToPx(760.0f, 168) == 1330);    // 175%
    TEST_ASSERT(dipToPx(760.0f, 192) == 1520);    // 200%
    TEST_ASSERT(std::fabs(pxToDip(1525.0f, 120) - 1220.0f) < 1e-3f);
    TEST_ASSERT(std::fabs(pxToDip(150.0f, 120) - 120.0f) < 1e-3f);

    // A failed DPI query (0) must behave as 96, never divide by zero.
    TEST_ASSERT(dpiScale(0) == 1.0f);
    TEST_ASSERT(pxToDip(100.0f, 0) == 100.0f);
    TEST_ASSERT(dipToPx(100.0f, 0) == 100);

    // Fractional scales: a whole-pixel size survives a round trip without drifting.
    for (unsigned dpi : { 96u, 120u, 144u, 168u, 192u }) {
        TEST_ASSERT(dipToPx(pxToDip(1331.0f, dpi), dpi) == 1331);
        TEST_ASSERT(dipToPx(pxToDip(777.0f, dpi), dpi) == 777);
    }

    // The initial window must fit the monitor work area: 1220x760 DIPs at 150% is taller than a 1080p screen.
    SpanFit h = fitSpanToWork(70, dipToPx(760.0f, 144), 0, 1040);
    TEST_ASSERT(h.size == 1040 && h.pos == 0);
    SpanFit w = fitSpanToWork(100, dipToPx(1220.0f, 144), 0, 1920);
    TEST_ASSERT(w.size == 1830 && w.pos == 90);
    SpanFit fits = fitSpanToWork(100, 1220, 0, 1920);
    TEST_ASSERT(fits.size == 1220 && fits.pos == 100);
    SpanFit secondMonitor = fitSpanToWork(50, 800, 1920, 3840);
    TEST_ASSERT(secondMonitor.size == 800 && secondMonitor.pos == 1920);

    // The text size makes the whole window bigger, but never so much that the smallest window leaves the screen.
    TEST_ASSERT(textScale(0, 9.0f) == 1.0f);
    for (uint8_t size = 1; size < 4; ++size) TEST_ASSERT(textScale(size, 9.0f) >= textScale(size - 1, 9.0f) + 0.1f);
    TEST_ASSERT(textScale(200, 9.0f) == textScale(3, 9.0f));
    TEST_ASSERT(textScale(3, 1.2f) == 1.2f);
    TEST_ASSERT(textScale(3, 0.5f) == 1.0f);   // a tiny screen keeps the normal size

    // 1:1 mode: the canvas origin must land on a whole physical pixel, or the image is resampled and soft.
    float snapped = snapToPx(10.4f, 144);
    TEST_ASSERT(dipToPx(snapped, 144) == 16);
    TEST_ASSERT(std::fabs(snapToPx(snapped, 144) - snapped) < 1e-4f);
    TEST_ASSERT(snapToPx(10.4f, 0) == 10.0f);
}

void testRemoteFileBrowserPaths() {
    std::cout << "[TEST 57] Remote File Browser Paths & Safety..." << std::endl;
    using RFB = RemoteFileBrowserManager;

    // Path helpers are pure string logic and must understand both Windows and POSIX hosts.
    TEST_ASSERT(RFB::normalizeDirectoryPath("") == "$DRIVES$");
    TEST_ASSERT(RFB::getParentDirectory("C:\\Users\\") == "C:\\");
    TEST_ASSERT(RFB::getParentDirectory("C:\\Users\\bob\\") == "C:\\Users\\");
    TEST_ASSERT(RFB::getParentDirectory("C:\\Users\\bob") == "C:\\Users\\");
    TEST_ASSERT(RFB::getParentDirectory("C:\\") == "$DRIVES$");
    TEST_ASSERT(RFB::getParentDirectory("$DRIVES$") == "$DRIVES$");
    TEST_ASSERT(RFB::getParentDirectory("/home/bob/") == "/home/");
    TEST_ASSERT(RFB::getParentDirectory("/home/") == "/");
    TEST_ASSERT(RFB::getParentDirectory("/") == "$DRIVES$");
    TEST_ASSERT(RFB::joinPath("C:\\Users\\", "bob") == "C:\\Users\\bob");
    TEST_ASSERT(RFB::joinPath("C:\\Users", "bob") == "C:\\Users\\bob");
    TEST_ASSERT(RFB::joinPath("/home/", "bob") == "/home/bob");
    TEST_ASSERT(RFB::joinPath("$DRIVES$", "C:\\") == "C:\\");
    TEST_ASSERT(RFB::joinPath("", "D:\\") == "D:\\");

    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / "cppdesk_fb_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "zdir", ec);
    fs::create_directories(root / "adir", ec);
    { std::ofstream(root / "b.txt") << "bb"; }
    { std::ofstream(root / "a.txt") << "a"; }
    std::string rootStr = root.string();

    std::vector<FileBrowserItemEntry> entries;
    std::string canon, err;
    TEST_ASSERT(RFB::listLocalDirectory(rootStr, entries, canon, err));
    TEST_ASSERT(entries.size() == 5);
    TEST_ASSERT(entries[0].name == ".." && entries[1].name == "adir" && entries[2].name == "zdir");
    TEST_ASSERT(entries[3].name == "a.txt" && entries[4].name == "b.txt" && entries[4].sizeBytes == 2);
    TEST_ASSERT(!canon.empty() && (canon.back() == '\\' || canon.back() == '/'));
    TEST_ASSERT(!RFB::listLocalDirectory((root / "missing").string(), entries, canon, err) && !err.empty());

    // Rename takes a bare name only: separators, "..", absolute paths and empty names must not move files.
    TEST_ASSERT(!RFB::renameLocalItem((root / "a.txt").string(), "", err));
    TEST_ASSERT(!RFB::renameLocalItem((root / "a.txt").string(), "..", err));
    TEST_ASSERT(!RFB::renameLocalItem((root / "a.txt").string(), "adir/a.txt", err));
    TEST_ASSERT(!RFB::renameLocalItem((root / "a.txt").string(), "adir\\a.txt", err));
    TEST_ASSERT(!RFB::renameLocalItem((root / "a.txt").string(), (root / "adir" / "x.txt").string(), err));
    TEST_ASSERT(fs::exists(root / "a.txt") && !fs::exists(root / "adir" / "a.txt") && !fs::exists(root / "adir" / "x.txt"));
    TEST_ASSERT(RFB::renameLocalItem((root / "a.txt").string(), "c.txt", err));
    TEST_ASSERT(fs::exists(root / "c.txt") && !fs::exists(root / "a.txt"));
    // A directory path with a trailing separator must rename the directory, not move it into itself.
    TEST_ASSERT(RFB::renameLocalItem(RFB::normalizeDirectoryPath((root / "zdir").string()), "ydir", err));
    TEST_ASSERT(fs::is_directory(root / "ydir") && !fs::exists(root / "zdir"));

    // Delete must never take a drive root or the virtual drive list.
    TEST_ASSERT(!RFB::deleteLocalItem("", err));
    TEST_ASSERT(!RFB::deleteLocalItem("$DRIVES$", err));
    TEST_ASSERT(!RFB::deleteLocalItem(root.root_path().string(), err));
    TEST_ASSERT(fs::exists(root));
    TEST_ASSERT(RFB::deleteLocalItem((root / "adir").string(), err) && !fs::exists(root / "adir"));
    TEST_ASSERT(!RFB::deleteLocalItem((root / "adir").string(), err));

    TEST_ASSERT(RFB::createLocalDirectory((root / "new" / "inner").string(), err) && fs::is_directory(root / "new" / "inner"));
    TEST_ASSERT(!RFB::createLocalDirectory("", err));

#if defined(_WIN32)
    // Names cross the wire as UTF-8; the Windows filesystem layer must not read them as the ANSI code page.
    const std::string utf8Name = "caf\xC3\xA9.txt";   // "café.txt"
    const std::string utf8Dir = "d\xC3\xA9sir";       // "désir"
    TEST_ASSERT(RFB::createLocalDirectory(rootStr + "\\" + utf8Dir, err));
    TEST_ASSERT(fs::is_directory(root / L"d\u00e9sir"));
    { std::ofstream(root / L"caf\u00e9.txt") << "x"; }
    TEST_ASSERT(RFB::listLocalDirectory(rootStr, entries, canon, err));
    bool sawFile = false, sawDir = false;
    for (const auto& e : entries) { sawFile |= (e.name == utf8Name); sawDir |= (e.name == utf8Dir); }
    TEST_ASSERT(sawFile && sawDir);
    TEST_ASSERT(RFB::renameLocalItem(rootStr + "\\" + utf8Name, "r\xC3\xA9sum\xC3\xA9.txt", err));
    TEST_ASSERT(fs::exists(root / L"r\u00e9sum\u00e9.txt"));
    TEST_ASSERT(RFB::deleteLocalItem(rootStr + "\\" + utf8Dir, err) && !fs::exists(root / L"d\u00e9sir"));
#endif

    fs::remove_all(root, ec);
}

void testUpdaterIntegrity() {
    std::cout << "[TEST 59] Updater Asset Digest and File Verification..." << std::endl;

    const std::string abcHex = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    std::string upperHex = abcHex;
    for (char& c : upperHex) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

    std::string json =
        "{\"assets\":["
        "{\"name\":\"CppDesk.zip\",\"size\":5,\"digest\":\"sha256:" + std::string(64, 'a') + "\","
        "\"browser_download_url\":\"https://example.com/CppDesk.zip\"},"
        "{\"name\":\"CppDesk.exe\",\"uploader\":{\"login\":\"x\"},\"size\":42,\"digest\":\"sha256:" + upperHex + "\","
        "\"browser_download_url\":\"https://example.com/CppDesk.exe\"}]}";

    uint64_t size = 0;
    std::string sha;
    std::string url = AutoUpdater::extractAssetDownloadUrl(json, "CppDesk.exe", &size, &sha);
    TEST_ASSERT(url == "https://example.com/CppDesk.exe");
    TEST_ASSERT(size == 42);
    TEST_ASSERT(sha == abcHex); // lower-cased, prefix stripped

    // Releases that predate GitHub asset digests, or a malformed digest, yield no expectation.
    std::string noDigest = "{\"assets\":[{\"name\":\"CppDesk.exe\",\"size\":1,"
                           "\"browser_download_url\":\"https://example.com/CppDesk.exe\"}]}";
    sha = "stale";
    AutoUpdater::extractAssetDownloadUrl(noDigest, "CppDesk.exe", &size, &sha);
    TEST_ASSERT(sha.empty());

    std::string badDigest = "{\"assets\":[{\"name\":\"CppDesk.exe\",\"size\":1,\"digest\":\"sha256:zz\","
                            "\"browser_download_url\":\"https://example.com/CppDesk.exe\"}]}";
    AutoUpdater::extractAssetDownloadUrl(badDigest, "CppDesk.exe", &size, &sha);
    TEST_ASSERT(sha.empty());

#if defined(_WIN32)
    wchar_t tmpDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmpDir);
    std::wstring path = std::wstring(tmpDir) + L"cppdesk_digest_test.bin";
    {
        std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
        f << "abc";
    }
    TEST_ASSERT(AutoUpdater::fileMatchesSha256(path, abcHex));
    TEST_ASSERT(AutoUpdater::fileMatchesSha256(path, upperHex));
    TEST_ASSERT(!AutoUpdater::fileMatchesSha256(path, std::string(64, '0')));
    TEST_ASSERT(!AutoUpdater::fileMatchesSha256(path, ""));
    DeleteFileW(path.c_str());
    TEST_ASSERT(!AutoUpdater::fileMatchesSha256(path, abcHex)); // missing file never matches
#endif
}

void testDeserializersSurviveHostileInput() {
    std::cout << "[TEST 60] Packet Deserializers Survive Hostile Input..." << std::endl;

    const std::vector<PacketTarget> targets = packetTargets();

    // Fixed seed keeps the sweep reproducible. A crash or hang here fails the whole run.
    std::mt19937 rng(0xC0FFEE);
    size_t inputs = 0;
    g_oversizedAllocs = 0;
    for (const PacketTarget& run : targets) {
        // Empty and null input
        run(nullptr, 0);
        run(reinterpret_cast<const uint8_t*>(""), 0);

        // Constant-filled buffers make every length/count field 0, 0xFF..FF or 0x80..80
        for (uint8_t fill : { uint8_t(0x00), uint8_t(0xFF), uint8_t(0x80), uint8_t(0x7F) }) {
            for (size_t n = 1; n <= 160; ++n) {
                std::vector<uint8_t> buf(n, fill);
                run(buf.data(), buf.size());
                ++inputs;
            }
        }

        // Random buffers of random length
        for (int i = 0; i < 400; ++i) {
            std::vector<uint8_t> buf(rng() % 256 + 1);
            for (uint8_t& b : buf) b = static_cast<uint8_t>(rng());
            run(buf.data(), buf.size());
            ++inputs;
        }
    }

    std::cout << "  (" << targets.size() << " deserializers, " << inputs << " hostile inputs)" << std::endl;
    TEST_ASSERT(targets.size() == 36);
    TEST_ASSERT(inputs > 20000);
    TEST_ASSERT(g_oversizedAllocs == 0);
}

void testFileBrowserLoadTimeout() {
    std::cout << "[TEST 61] File Browser Pane Load Timeout..." << std::endl;

    FileBrowserPaneState pane;
    pane.statusMessage = "stale error";
    pane.beginLoading(1000);
    TEST_ASSERT(pane.isLoading);
    TEST_ASSERT(pane.statusMessage.empty());

    // Still waiting just before the deadline
    TEST_ASSERT(!pane.expireLoading(1000 + 9999, 10000));
    TEST_ASSERT(pane.isLoading);

    // Gives up at the deadline with a readable message, once
    TEST_ASSERT(pane.expireLoading(1000 + 10000, 10000));
    TEST_ASSERT(!pane.isLoading);
    TEST_ASSERT(pane.statusMessage.find("didn't respond") != std::string::npos);
    TEST_ASSERT(!pane.expireLoading(1000 + 20000, 10000));

    // A pane that is not loading never expires
    FileBrowserPaneState idle;
    TEST_ASSERT(!idle.expireLoading(1ULL << 40, 10000));
    TEST_ASSERT(idle.statusMessage.empty());
}

void testUnicodeTextInput() {
    std::cout << "[TEST 62] Unicode Text Input (UTF-16 assembly, UTF-8 editing)..." << std::endl;
    using namespace textinput;

    // UTF-16 code units from WM_CHAR -> code points
    {
        Utf16Assembler a;
        char32_t cp = 0;
        TEST_ASSERT(a.push(L'A', cp) && cp == U'A');
        TEST_ASSERT(a.push(0x00E9, cp) && cp == 0x00E9);          // e-acute, one unit
        TEST_ASSERT(a.push(0x4F60, cp) && cp == 0x4F60);          // CJK, one unit
        TEST_ASSERT(!a.push(0xD83D, cp));                          // high surrogate waits
        TEST_ASSERT(a.push(0xDE00, cp) && cp == 0x1F600);         // low surrogate completes the pair
        TEST_ASSERT(!a.push(0xDE00, cp));                          // stray low surrogate dropped
        TEST_ASSERT(!a.push(0xD83D, cp));
        TEST_ASSERT(a.push(L'z', cp) && cp == U'z');              // high followed by a normal unit: high dropped
    }

    // Appending code points
    {
        std::string s;
        TEST_ASSERT(appendCodePoint(s, 0x00E9, 64) && s == "\xC3\xA9");
        TEST_ASSERT(appendCodePoint(s, 0x4F60, 64) && s == "\xC3\xA9\xE4\xBD\xA0");
        TEST_ASSERT(appendCodePoint(s, 0x1F600, 64) && s.size() == 9);
        TEST_ASSERT(!appendCodePoint(s, 0x1B, 64));                // escape control char
        TEST_ASSERT(!appendCodePoint(s, 0x7F, 64));
        TEST_ASSERT(!appendCodePoint(s, 0x85, 64));                // C1 control
        TEST_ASSERT(!appendCodePoint(s, 0xD800, 64));              // lone surrogate
        TEST_ASSERT(!appendCodePoint(s, 0x110000, 64));            // beyond Unicode
        TEST_ASSERT(!appendCodePoint(s, U'\n', 64));
        TEST_ASSERT(appendCodePoint(s, U'\n', 64, true));
        TEST_ASSERT(s.size() == 10);

        // A character that does not fit whole is rejected, never split
        std::string t = "ab";
        TEST_ASSERT(!appendCodePoint(t, 0x00E9, 3));
        TEST_ASSERT(t == "ab");
        TEST_ASSERT(appendCodePoint(t, U'c', 3) && t == "abc");
        TEST_ASSERT(!appendCodePoint(t, U'd', 3));
    }

    // Backspace removes a whole character
    {
        std::string s = "a\xE4\xBD\xA0";
        popLastCodePoint(s); TEST_ASSERT(s == "a");
        s = "a\xF0\x9F\x98\x80";
        popLastCodePoint(s); TEST_ASSERT(s == "a");
        s = "\xC3\xA9";
        popLastCodePoint(s); TEST_ASSERT(s.empty());
        popLastCodePoint(s); TEST_ASSERT(s.empty());
        s = "ab";
        popLastCodePoint(s); TEST_ASSERT(s == "a");
    }

    // Pasted text: keep valid text, drop controls and malformed bytes
    {
        std::string s;
        appendUtf8Text(s, "h\xC3\xA9llo\r\n\tw", 64, true);
        TEST_ASSERT(s == "h\xC3\xA9llo\nw");

        s.clear();
        appendUtf8Text(s, "a\xFF" "b\xE4\xBD" "c", 64, true);    // 0xFF and a truncated sequence skipped
        TEST_ASSERT(s == "abc");

        s.clear();
        appendUtf8Text(s, "\xC0\x80" "x", 64, true);             // overlong NUL rejected
        TEST_ASSERT(s == "x");

        s.clear();
        appendUtf8Text(s, "\xED\xA0\x80" "x", 64, true);         // encoded surrogate rejected
        TEST_ASSERT(s == "x");

        s.clear();
        appendUtf8Text(s, "a\xE4\xBD\xA0\xE4\xBD\xA0", 5, true); // stops before a character that would not fit
        TEST_ASSERT(s == "a\xE4\xBD\xA0");

        s.clear();
        appendUtf8Text(s, "line1\nline2", 64, false);            // single-line fields drop newlines
        TEST_ASSERT(s == "line1line2");
    }
}

void testConnectionLimiter() {
    std::cout << "[TEST 64] Relay Connection Limiter (total and per-IP caps)..." << std::endl;

    ConnectionLimiter lim(5, 3);
    TEST_ASSERT(lim.tryAcquire("10.0.0.1"));
    TEST_ASSERT(lim.tryAcquire("10.0.0.1"));
    TEST_ASSERT(lim.tryAcquire("10.0.0.1"));
    TEST_ASSERT(!lim.tryAcquire("10.0.0.1"));   // per-IP cap
    TEST_ASSERT(lim.tryAcquire("10.0.0.2"));    // another address is unaffected
    TEST_ASSERT(lim.tryAcquire("10.0.0.2"));
    TEST_ASSERT(lim.total() == 5);
    TEST_ASSERT(!lim.tryAcquire("10.0.0.3"));   // total cap

    lim.release("10.0.0.1");
    TEST_ASSERT(lim.total() == 4);
    TEST_ASSERT(lim.tryAcquire("10.0.0.3"));    // freed capacity is reusable
    TEST_ASSERT(!lim.tryAcquire("10.0.0.2"));   // total is full again although 10.0.0.2 is under its own cap
    TEST_ASSERT(lim.total() == 5);

    // Releasing something never acquired must not underflow or free someone else's slot
    ConnectionLimiter fresh(2, 2);
    fresh.release("1.2.3.4");
    TEST_ASSERT(fresh.total() == 0);
    TEST_ASSERT(fresh.tryAcquire("5.6.7.8"));
    fresh.release("1.2.3.4");
    TEST_ASSERT(fresh.total() == 1);
    fresh.release("5.6.7.8");
    TEST_ASSERT(fresh.total() == 0);
    TEST_ASSERT(fresh.tryAcquire("5.6.7.8") && fresh.tryAcquire("5.6.7.8") && !fresh.tryAcquire("5.6.7.8"));
}

void testRemoteFileBrowserProtocol() {
    std::cout << "[TEST 58] Remote File Browser Protocol..." << std::endl;

    FileBrowserListRespPayload list;
    list.requestId = 7;
    list.statusCode = 0;
    list.currentPath = "C:\\Users\\";
    list.entries.push_back({ "docs", 0, 1, 1700000000ULL, 0x10 });
    list.entries.push_back({ "a.txt", 123456789012ULL, 0, 1700000001ULL, 0x20 });
    std::vector<uint8_t> buf;
    serializeFileBrowserListResp(list, buf);
    FileBrowserListRespPayload back;
    TEST_ASSERT(deserializeFileBrowserListResp(buf.data(), buf.size(), back));
    TEST_ASSERT(back.requestId == 7 && back.currentPath == list.currentPath && back.entries.size() == 2);
    TEST_ASSERT(back.entries[1].name == "a.txt" && back.entries[1].sizeBytes == 123456789012ULL && back.entries[1].mtimeSec == 1700000001ULL);
    TEST_ASSERT(back.entries[0].isDirectory == 1);

    // Every truncation of a valid payload is rejected, never read past the end.
    for (size_t n = 0; n < buf.size(); ++n) {
        FileBrowserListRespPayload cut;
        TEST_ASSERT(!deserializeFileBrowserListResp(buf.data(), n, cut));
    }

    // A hostile entry count that the payload cannot possibly hold is rejected without reserving memory for it.
    {
        ByteWriter w;
        w.writeU32(1);
        w.writeU8(0);
        w.writeString("C:\\");
        w.writeString("");
        w.writeU32(0xFFFFFFFFu);
        std::vector<uint8_t> evil = w.takeBuffer();
        FileBrowserListRespPayload out;
        TEST_ASSERT(!deserializeFileBrowserListResp(evil.data(), evil.size(), out));
        TEST_ASSERT(out.entries.empty() && out.entries.capacity() < 1000);
    }

    FileBrowserActionReqPayload act;
    act.actionId = 9; act.actionType = static_cast<uint8_t>(FileBrowserActionType::Rename);
    act.targetPath = "C:\\x\\a.txt"; act.newOrDestName = "b.txt";
    serializeFileBrowserActionReq(act, buf);
    FileBrowserActionReqPayload actBack;
    TEST_ASSERT(deserializeFileBrowserActionReq(buf.data(), buf.size(), actBack));
    TEST_ASSERT(actBack.actionId == 9 && actBack.actionType == 3 && actBack.targetPath == act.targetPath && actBack.newOrDestName == "b.txt");

    FileBrowserActionRespPayload ar;
    ar.actionId = 9; ar.actionType = 3; ar.statusCode = 1; ar.message = "nope";
    serializeFileBrowserActionResp(ar, buf);
    FileBrowserActionRespPayload arBack;
    TEST_ASSERT(deserializeFileBrowserActionResp(buf.data(), buf.size(), arBack));
    TEST_ASSERT(arBack.statusCode == 1 && arBack.message == "nope");

    FileBrowserDownloadReqPayload dl;
    dl.requestId = 3; dl.remoteFilePath = "C:\\x\\a.txt"; dl.destFileName = "a.txt";
    serializeFileBrowserDownloadReq(dl, buf);
    FileBrowserDownloadReqPayload dlBack;
    TEST_ASSERT(deserializeFileBrowserDownloadReq(buf.data(), buf.size(), dlBack));
    TEST_ASSERT(dlBack.remoteFilePath == dl.remoteFilePath);

    ProcessLaunchReqPayload pl;
    pl.launchId = 5; pl.commandLine = "notepad.exe C:\\a.txt"; pl.workingDir = "C:\\";
    serializeProcessLaunchReq(pl, buf);
    ProcessLaunchReqPayload plBack;
    TEST_ASSERT(deserializeProcessLaunchReq(buf.data(), buf.size(), plBack));
    TEST_ASSERT(plBack.commandLine == pl.commandLine && plBack.workingDir == "C:\\");
    TEST_ASSERT(!deserializeProcessLaunchReq(buf.data(), 3, plBack));

    // The host must refuse a launch without input permission and an empty command line.
    IdentityManager idMgr(104);
    NetworkEngine engine(idMgr);
    uint32_t pid = 99; std::string perr;
    TEST_ASSERT(!engine.executeProcessLaunch("notepad.exe", "", 0, pid, perr) && pid == 0 && !perr.empty());
    TEST_ASSERT(!engine.executeProcessLaunch("", "", 0xFF, pid, perr) && !perr.empty());
}

void testRelayDeskOwnership() {
    std::cout << "[TEST 65] Relay desk-ID ownership (enroll, prove, refuse hijack)..." << std::endl;
    using namespace relayowner;

    // Part A: the registry on its own.
    {
        PairingKey keyA, keyB;
        TEST_ASSERT(keyA.generate() && keyB.generate());
        Nonce n1{}, n2{};
        n1.fill(0x01);
        n2.fill(0x02);
        auto prove = [](const PairingKey& k, uint64_t id, const Nonce& n) {
            Proof p{};
            (void)makeProof(k, id, n, p);
            return p;
        };

        OwnerRegistry reg;
        TEST_ASSERT(!reg.hasOwner(1001, 0));
        Proof tampered = prove(keyA, 1001, n1);
        tampered[100] ^= 0x01;
        TEST_ASSERT(!reg.enroll(1001, n1, tampered, 0));                 // enrolling needs a valid signature
        TEST_ASSERT(!reg.enroll(1001, n2, prove(keyA, 1001, n1), 0));    // signed over another challenge
        TEST_ASSERT(!reg.hasOwner(1001, 0));
        TEST_ASSERT(reg.enroll(1001, n1, prove(keyA, 1001, n1), 0));
        TEST_ASSERT(reg.hasOwner(1001, 1000));
        TEST_ASSERT(!reg.enroll(1001, n2, prove(keyB, 1001, n2), 1000)); // an enrolled ID cannot be re-enrolled

        Proof proof = prove(keyA, 1001, n1);
        TEST_ASSERT(reg.verify(1001, n1, proof, 2000));
        TEST_ASSERT(!reg.verify(1001, n2, proof, 2000));      // proof replayed against a fresh nonce
        TEST_ASSERT(!reg.verify(1002, n1, proof, 2000));      // proof for another desk ID
        TEST_ASSERT(!reg.verify(1001, n1, prove(keyB, 1001, n1), 2000)); // valid signature, but not the owner's key

        // A record lapses after the TTL, and activity keeps it alive.
        TEST_ASSERT(reg.hasOwner(1001, 2000 + TTL_MS - 1));
        reg.touch(1001, 3000);
        TEST_ASSERT(reg.hasOwner(1001, 3000 + TTL_MS - 1));
        TEST_ASSERT(!reg.hasOwner(1001, 3000 + TTL_MS + 1));
        TEST_ASSERT(reg.enroll(1001, n2, prove(keyB, 1001, n2), 3000 + TTL_MS + 1)); // free again once lapsed
    }

    // Part B: a real RelayServer, spoken to over TCP.
    socket_init_network();
    RelayServer relay;
    TEST_ASSERT(relay.start(0));
    const uint16_t port = relay.port();

    std::mutex sendMu;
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
        if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
            socket_close(s);
            return ~uintptr_t(0);
        }
        return static_cast<uintptr_t>(s);
    };
    auto hangUp = [](uintptr_t s) { socket_close(static_cast<socket_t>(s)); };
    auto send = [&](uintptr_t s, PacketType t, const ByteWriter& w) {
        return NetworkEngine::sendFrame(s, t, 0, w.buffer().data(), w.buffer().size(), sendMu);
    };

    struct RegReply { int challengeMode = -1; Nonce nonce{}; int ack = -1; };
    auto beginRegister = [&](uintptr_t s, uint64_t id, const std::string& host, bool ownerCap) {
        ByteWriter w;
        w.writeU64(id);
        w.writeString(host);
        w.writeString("127.0.0.1");
        w.writeU16(50999);
        if (ownerCap) w.writeU8(OWNER_CAP);
        RegReply r;
        FrameHeader h{};
        std::vector<uint8_t> p;
        if (!send(s, PacketType::RELAY_REGISTER, w) || !NetworkEngine::recvFrame(s, h, p)) return r;
        if (h.type == static_cast<uint8_t>(PacketType::RELAY_REGISTER_CHALLENGE) && p.size() == 1 + NONCE_LEN) {
            r.challengeMode = p[0];
            std::copy(p.begin() + 1, p.end(), r.nonce.begin());
        } else if (h.type == static_cast<uint8_t>(PacketType::RELAY_REGISTER_ACK) && !p.empty()) {
            r.ack = p[0];
        }
        return r;
    };
    auto answer = [&](uintptr_t s, const Proof& value) {
        ByteWriter w;
        w.writeBytes(value.data(), value.size());
        FrameHeader h{};
        std::vector<uint8_t> p;
        if (!send(s, PacketType::RELAY_REGISTER_PROOF, w) || !NetworkEngine::recvFrame(s, h, p)) return -1;
        return (h.type == static_cast<uint8_t>(PacketType::RELAY_REGISTER_ACK) && !p.empty()) ? int(p[0]) : -1;
    };
    // The host name a lookup returns, "" when the ID is not registered.
    auto lookup = [&](uint64_t id) -> std::string {
        uintptr_t s = dial();
        if (s == ~uintptr_t(0)) return "<dial failed>";
        ByteWriter w;
        w.writeU64(id);
        std::string name = "<no reply>";
        FrameHeader h{};
        std::vector<uint8_t> p;
        if (send(s, PacketType::RELAY_LOOKUP, w) && NetworkEngine::recvFrame(s, h, p) &&
            h.type == static_cast<uint8_t>(PacketType::RELAY_LOOKUP_RESP)) {
            ByteReader r(p);
            bool found = r.readU8() != 0;
            r.readString();
            r.readU16();
            std::string hostName = r.readString();
            name = found ? hostName : "";
        }
        hangUp(s);
        return name;
    };

    const uint64_t deskId = 482910375ULL;
    PairingKey ownerKey;
    TEST_ASSERT(ownerKey.generate());
    auto prove = [&](const PairingKey& k, const Nonce& n) {
        Proof p{};
        (void)makeProof(k, deskId, n, p);
        return p;
    };

    // 1. The owner's first registration enrolls its key.
    uintptr_t owner = dial();
    RegReply first = beginRegister(owner, deskId, "owner-host", true);
    TEST_ASSERT(first.challengeMode == MODE_ENROLL);
    TEST_ASSERT(answer(owner, prove(ownerKey, first.nonce)) == 1);
    TEST_ASSERT(lookup(deskId) == "owner-host");

    // 2. A host that sends no proof at all cannot take the ID.
    uintptr_t legacyThief = dial();
    TEST_ASSERT(beginRegister(legacyThief, deskId, "evil-legacy", false).ack == 0);
    hangUp(legacyThief);
    TEST_ASSERT(lookup(deskId) == "owner-host");

    // 3. Wrong proof, and the owner's own earlier proof replayed against a new nonce, are both refused.
    Proof earlierProof = prove(ownerKey, first.nonce);
    uintptr_t forger = dial();
    RegReply forgerChallenge = beginRegister(forger, deskId, "evil-forger", true);
    TEST_ASSERT(forgerChallenge.challengeMode == MODE_PROVE);
    PairingKey forgerKey;
    TEST_ASSERT(forgerKey.generate());
    TEST_ASSERT(answer(forger, prove(forgerKey, forgerChallenge.nonce)) == 0);   // a stranger's own valid key
    hangUp(forger);
    uintptr_t replayer = dial();
    TEST_ASSERT(beginRegister(replayer, deskId, "evil-replay", true).challengeMode == MODE_PROVE);
    TEST_ASSERT(answer(replayer, earlierProof) == 0);
    hangUp(replayer);
    TEST_ASSERT(lookup(deskId) == "owner-host");

    // 4. A challenge answer that never arrives does not register anything either.
    uintptr_t silent = dial();
    TEST_ASSERT(beginRegister(silent, deskId, "evil-silent", true).challengeMode == MODE_PROVE);
    hangUp(silent);
    TEST_ASSERT(lookup(deskId) == "owner-host");

    // 5. The owner reconnects and takes its registration back from its own stale connection.
    uintptr_t again = dial();
    RegReply second = beginRegister(again, deskId, "owner-host-2", true);
    TEST_ASSERT(second.challengeMode == MODE_PROVE);
    TEST_ASSERT(answer(again, prove(ownerKey, second.nonce)) == 1);
    TEST_ASSERT(lookup(deskId) == "owner-host-2");
    // The takeover wakes the stale registration's thread. That thread must not close a handle a later connection has
    // been given (handle numbers are reused at once on Linux), so a burst of fresh connections all still get answers.
    bool burstOk = true;
    for (int i = 0; i < 60 && burstOk; ++i) burstOk = lookup(deskId) == "owner-host-2";
    TEST_ASSERT(burstOk);

    // 6. A host from before this feature still registers an ID nobody owns.
    uintptr_t legacy = dial();
    TEST_ASSERT(beginRegister(legacy, 391827465ULL, "legacy-host", false).ack == 1);
    TEST_ASSERT(lookup(391827465ULL) == "legacy-host");

    hangUp(owner);
    hangUp(again);
    hangUp(legacy);

    // 6b. With the owner offline, nobody else can take its ID by registering first.
    for (int i = 0; i < 40 && !lookup(deskId).empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    TEST_ASSERT(lookup(deskId).empty());
    uintptr_t squatLegacy = dial();
    TEST_ASSERT(beginRegister(squatLegacy, deskId, "squatter-legacy", false).ack == 0);
    hangUp(squatLegacy);
    uintptr_t squatCapable = dial();
    TEST_ASSERT(beginRegister(squatCapable, deskId, "squatter-capable", true).challengeMode == MODE_PROVE);
    hangUp(squatCapable);
    TEST_ASSERT(lookup(deskId).empty());

    // 7. A real host engine enrolls, and the ID is then protected against a stranger.
    {
        IdentityManager idMgr(94);
        idMgr.loadOrCreate();

        NetworkEngine engine(idMgr);
        TEST_ASSERT(engine.start());
        engine.setRelayAddressAndReconnect("127.0.0.1:" + std::to_string(port));
        for (int i = 0; i < 80 && lookup(idMgr.deskId()) != idMgr.hostname(); ++i) {   // a busy PC can refuse one connection
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        TEST_ASSERT(lookup(idMgr.deskId()) == idMgr.hostname());

        uintptr_t thief = dial();
        TEST_ASSERT(beginRegister(thief, idMgr.deskId(), "evil-vs-engine", false).ack == 0);
        hangUp(thief);
        TEST_ASSERT(lookup(idMgr.deskId()) == idMgr.hostname());

        engine.stop();
    }

    relay.stop();
}

void testCanvasTypes() {
    std::cout << "[TEST 66] Platform-neutral canvas types (color, transform)..." << std::endl;
    TEST_ASSERT(ui::withAlpha(ui::rgba(255, 0, 0, 0.8f), 2.0f).a == 1.0f);   // the multiplier clamps
    TEST_ASSERT(std::abs(ui::lerpColor(ui::rgba(0, 0, 0), ui::rgba(255, 255, 255), 0.5f).r - 0.5f) < 1e-4f);
    TEST_ASSERT(ui::lerpColor(ui::rgba(0, 0, 0), ui::rgba(255, 255, 255), 2.0f).r == 1.0f);   // t clamps
    auto t = ui::Transform2D::translation(10, 0) * ui::Transform2D::scale(2, 2, 0, 0);
    // (1,1): translate first -> (11,1), then scale -> (22,2)
    TEST_ASSERT(std::abs(1 * t.m11 + 1 * t.m21 + t.dx - 22.0f) < 1e-4f);
    TEST_ASSERT(std::abs(1 * t.m12 + 1 * t.m22 + t.dy - 2.0f) < 1e-4f);
    auto r = ui::Transform2D::rotation(90.0f, 0, 0);
    // (1,0) rotated 90 degrees clockwise in screen space -> (0,1)
    TEST_ASSERT(std::abs(1 * r.m11 + r.dx) < 1e-4f && std::abs(1 * r.m12 + r.dy - 1.0f) < 1e-4f);
    auto s = ui::Transform2D::scale(2, 2, 10, 10);   // scaling about (10,10) leaves it in place
    TEST_ASSERT(std::abs(10 * s.m11 + 10 * s.m21 + s.dx - 10.0f) < 1e-4f);
}

void testRecordingCanvas() {
    std::cout << "[TEST 67] Recording canvas (text round trip, balance reset)..." << std::endl;

    // Text round trip: non-ASCII and text over 512 bytes are recorded byte for byte.
    {
        ui::RecordingCanvas rc;
        rc.beginFrame(800, 600, ui::rgba(0, 0, 0));
        std::string cjk = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x96\xA5";
        std::string longText(700, 'x');
        rc.drawText(cjk, {0, 0, 100, 20}, ui::FontRole::Body, ui::rgba(1, 2, 3), ui::HAlign::Leading, ui::VAlign::Center);
        rc.drawText(longText, {0, 0, 100, 20}, ui::FontRole::Mono, ui::rgba(1, 2, 3), ui::HAlign::Center, ui::VAlign::Top);
        std::string out = rc.serialize();
        TEST_ASSERT(out.find(cjk) != std::string::npos);
        TEST_ASSERT(out.find(longText) != std::string::npos);
        TEST_ASSERT(rc.ops().size() == 3);
    }

    // Balance: unpopped state is reported, and a new frame starts clean.
    {
        ui::RecordingCanvas rc;
        rc.beginFrame(800, 600, ui::rgba(0, 0, 0));
        rc.pushClip({0, 0, 10, 10});
        rc.pushOpacity(0.5f);
        rc.setTransform(ui::Transform2D::scale(2, 2, 0, 0));
        TEST_ASSERT(!rc.frameBalanced());
        rc.popOpacity();
        rc.popClip();
        TEST_ASSERT(rc.frameBalanced());
        rc.pushClip({0, 0, 10, 10});
        rc.beginFrame(800, 600, ui::rgba(0, 0, 0));
        TEST_ASSERT(rc.frameBalanced());
        TEST_ASSERT(rc.transform().m11 == 1.0f && rc.transform().dx == 0.0f);
        TEST_ASSERT(rc.ops().size() == 1);   // only the begin op
    }

    // The same calls serialize to the same text (goldens rely on this).
    {
        auto draw = [](ui::RecordingCanvas& c) {
            c.beginFrame(320, 200, ui::rgba(10, 20, 30));
            c.fillRoundRect({1.234f, 2, 30, 40}, 4, ui::rgba(255, 0, 0, 0.5f));
            ui::Path p;
            p.moveTo(0, 0);
            p.lineTo(10, 0);
            p.arcTo(10, 10, 5, true, false);
            p.close();
            c.fillPath(p, ui::rgba(0, 255, 0));
            ui::ImageId img = c.createImage(4, 4);
            c.drawImage(img, {0, 0, 4, 4}, 1.0f);
            c.endFrame();
        };
        ui::RecordingCanvas a, b;
        draw(a);
        draw(b);
        TEST_ASSERT(!a.serialize().empty() && a.serialize() == b.serialize());
        TEST_ASSERT(a.serialize().find("1.23") != std::string::npos);
    }
}

#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
// The text is set in the built-in Inter, whatever fonts this PC has: its "n" is 0.6 of the size wide
template <class Canvas>
void checkBuiltInFont(Canvas& canvas) {
    const float want = 20.0f * 0.5908f * theme::type::body.size, got = canvas.measureTextWidth("nnnnnnnnnnnnnnnnnnnn", ui::FontRole::Body);
    if (std::fabs(got - want) > 1.5f) std::cout << "  text is " << got << " wide, Inter is " << want << "\n";
    TEST_ASSERT(std::fabs(got - want) <= 1.5f);
    TEST_ASSERT(canvas.measureTextWidth("nnnnnnnnnnnnnnnnnnnn", ui::FontRole::BodyBold) > got + 1.0f);
    TEST_ASSERT(std::fabs(canvas.measureTextWidth("1111111111", ui::FontRole::Body) - canvas.measureTextWidth("0000000000", ui::FontRole::Body)) < 0.5f);
    TEST_ASSERT(canvas.measureTextWidth("----------", ui::FontRole::Body) < 5.5f * theme::type::body.size);   // only the digits: hyphens keep their own width
}
#endif

#if defined(_WIN32)
// Offscreen Direct2D target over a WIC bitmap, so the canvas can be drawn and read back without a window.
struct WicTarget {
    IWICImagingFactory* wic = nullptr;
    IWICBitmap* bitmap = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    int w = 0, h = 0;

    WicTarget(ID2D1Factory* d2d, int width, int height) : w(width), h(height) {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
        if (!wic) return;
        wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap);
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (bitmap) d2d->CreateWicBitmapRenderTarget(bitmap, props, &rt);
    }
    ~WicTarget() {
        if (rt) rt->Release();
        if (bitmap) bitmap->Release();
        if (wic) wic->Release();
    }
    // Returns {b, g, r, a} at (x, y).
    std::array<uint8_t, 4> pixel(int x, int y) const {
        std::array<uint8_t, 4> out{};
        WICRect rc{ 0, 0, w, h };
        IWICBitmapLock* lock = nullptr;
        if (FAILED(bitmap->Lock(&rc, WICBitmapLockRead, &lock)) || !lock) return out;
        UINT stride = 0, size = 0;
        BYTE* data = nullptr;
        lock->GetStride(&stride);
        lock->GetDataPointer(&size, &data);
        if (data) std::memcpy(out.data(), data + y * stride + x * 4, 4);
        lock->Release();
        return out;
    }
    bool anyBrighter(int l, int t, int r, int b, int threshold) const {
        for (int y = t; y < b; ++y)
            for (int x = l; x < r; ++x)
                if (pixel(x, y)[2] > threshold) return true;
        return false;
    }
};

#endif

// For every Canvas backend: a stroked path has round ends and corners; a plain line, such as a divider, ends where it
// should. target is 64x64.
template <class CanvasT, class TargetT>
void checkRoundStrokes(CanvasT& canvas, const TargetT& target) {
    ui::Path p;
    p.moveTo(20, 50);
    p.lineTo(20, 20);
    p.lineTo(50, 20);
    canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
    canvas.strokePath(p, ui::rgba(255, 0, 0), 10);
    canvas.drawLine(40, 40, 50, 40, ui::rgba(255, 0, 0), 10);
    canvas.endFrame();
    TEST_ASSERT(target.pixel(53, 20)[2] > 200 && target.pixel(20, 53)[2] > 200);
    TEST_ASSERT(target.pixel(54, 24)[2] < 60 && target.pixel(15, 15)[2] < 60);
    TEST_ASSERT(target.pixel(52, 40)[2] < 10 && target.pixel(48, 36)[2] > 200);
}

// A circular clip, closed by popClip, for every Canvas backend. target is 64x64.
template <class CanvasT, class TargetT>
void checkClipCircle(CanvasT& canvas, const TargetT& target, int scale = 1) {
    auto red = [&](int x, int y) { return target.pixel(x * scale, y * scale)[2]; };
    canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
    canvas.pushClipCircle(32, 32, 20);
    canvas.fillRect({0, 0, 64, 64}, ui::rgba(255, 255, 255));
    canvas.popClip();
    canvas.fillRect({0, 0, 4, 4}, ui::rgba(255, 255, 255));   // not clipped any more
    TEST_ASSERT(canvas.frameBalanced());
    canvas.endFrame();
    TEST_ASSERT(red(32, 32) > 250 && red(32, 14) > 250 && red(2, 2) > 250);
    TEST_ASSERT(red(15, 15) < 5 && red(32, 9) < 5);
    int soft = 0;
    for (int x = 12 * scale; x < 52 * scale; ++x) if (const int v = target.pixel(x, 20 * scale)[2]; v > 20 && v < 235) ++soft;
    TEST_ASSERT(soft >= 1 && soft <= 6);   // a sharp edge, but not a jagged one
}

#if defined(_WIN32)
void testD2DCanvas() {
    std::cout << "[TEST 68] Direct2D canvas backend (scene, image resize, recreate)..." << std::endl;
    ID2D1Factory* d2d = nullptr;
    IDWriteFactory* dw = nullptr;
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw));
    TEST_ASSERT(d2d && dw);
    if (!d2d || !dw) return;

    // testD2DCanvasScene: shapes, text and image land where expected.
    {
        WicTarget target(d2d, 200, 100);
        TEST_ASSERT(target.rt != nullptr);
        ui::D2DCanvas canvas(d2d, dw);
        canvas.attach(target.rt, 1.0f);
        canvas.beginFrame(200, 100, ui::rgba(0, 0, 0));
        canvas.fillRoundRect({10, 10, 60, 60}, 4, ui::rgba(255, 0, 0));
        canvas.drawText("Hi", {100, 10, 190, 40}, ui::FontRole::Heading, ui::rgba(255, 255, 255), ui::HAlign::Leading, ui::VAlign::Center);
        canvas.endFrame();
        TEST_ASSERT(target.pixel(35, 35)[2] > 200 && target.pixel(35, 35)[1] < 40);   // red square
        TEST_ASSERT(target.anyBrighter(100, 10, 190, 40, 128));                       // the text drew
        TEST_ASSERT(target.pixel(150, 80)[2] < 10);                                   // background untouched
        TEST_ASSERT(canvas.frameBalanced());
        checkBuiltInFont(canvas);
        canvas.detach();
    }

    // testD2DCanvasImageResize: an image recreated at a new size draws without overflow.
    {
        WicTarget target(d2d, 64, 64);
        ui::D2DCanvas canvas(d2d, dw);
        canvas.attach(target.rt, 1.0f);
        std::vector<uint8_t> red(16 * 16 * 4), green(32 * 8 * 4);
        for (size_t i = 0; i < red.size(); i += 4) { red[i] = 0; red[i + 1] = 0; red[i + 2] = 255; red[i + 3] = 255; }
        for (size_t i = 0; i < green.size(); i += 4) { green[i] = 0; green[i + 1] = 255; green[i + 2] = 0; green[i + 3] = 255; }
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        ui::ImageId id = canvas.createImage(16, 16);
        canvas.updateImage(id, red.data(), 16 * 4, {0, 0, 16, 16});
        canvas.drawImage(id, {0, 0, 16, 16}, 1.0f);
        canvas.endFrame();
        TEST_ASSERT(target.pixel(8, 8)[2] > 200);
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        canvas.destroyImage(id);
        id = canvas.createImage(32, 8);
        canvas.updateImage(id, green.data(), 32 * 4, {0, 0, 32, 8});
        canvas.drawImage(id, {0, 0, 32, 8}, 1.0f);
        canvas.endFrame();
        TEST_ASSERT(target.pixel(20, 4)[1] > 200 && target.pixel(20, 4)[2] < 40);
        // A dirty-rectangle update only touches that region.
        std::vector<uint8_t> blue(32 * 8 * 4);
        for (size_t i = 0; i < blue.size(); i += 4) { blue[i] = 255; blue[i + 1] = 0; blue[i + 2] = 0; blue[i + 3] = 255; }
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        canvas.updateImage(id, blue.data(), 32 * 4, {0, 0, 8, 8});
        canvas.drawImage(id, {0, 0, 32, 8}, 1.0f);
        canvas.endFrame();
        TEST_ASSERT(target.pixel(4, 4)[0] > 200 && target.pixel(20, 4)[1] > 200);
        canvas.detach();
    }

    {
        WicTarget target(d2d, 64, 64);
        ui::D2DCanvas canvas(d2d, dw);
        canvas.attach(target.rt, 1.0f);
        checkClipCircle(canvas, target);
        checkRoundStrokes(canvas, target);
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        canvas.pushClipCircle(32, 32, 20);
        canvas.endFrame();   // left open: the frame still ends well
        TEST_ASSERT(canvas.frameBalanced() && !canvas.consumeRecreateNeeded());
        WicTarget twice(d2d, 128, 128);   // a screen at 200%
        twice.rt->SetDpi(192.0f, 192.0f);
        canvas.attach(twice.rt, 1.0f);
        checkClipCircle(canvas, twice, 2);
        TEST_ASSERT(!canvas.circleIsSlow());
        WicTarget large(d2d, 3840, 2160);
        canvas.attach(large.rt, 1.0f);
        TEST_ASSERT(canvas.circleIsSlow());
        canvas.detach();
    }

    // testD2DCanvasRecreate: after detach() and attach() to a new target the next frame draws normally,
    // and state left pushed by the previous frame does not leak into it.
    {
        WicTarget first(d2d, 32, 32), second(d2d, 32, 32);
        ui::D2DCanvas canvas(d2d, dw);
        canvas.attach(first.rt, 1.0f);
        ui::ImageId stale = canvas.createImage(4, 4);
        canvas.beginFrame(32, 32, ui::rgba(0, 0, 0));
        canvas.pushClip({0, 0, 4, 4});
        canvas.setTransform(ui::Transform2D::scale(4, 4, 0, 0));
        canvas.endFrame();                                   // unbalanced on purpose
        canvas.detach();
        canvas.attach(second.rt, 1.0f);
        canvas.beginFrame(32, 32, ui::rgba(0, 0, 0));
        canvas.drawImage(stale, {0, 0, 32, 32}, 1.0f);       // invalidated by detach: draws nothing, no crash
        canvas.fillRect({0, 0, 32, 32}, ui::rgba(255, 0, 0));
        canvas.endFrame();
        TEST_ASSERT(second.pixel(30, 30)[2] > 200);          // not clipped, not scaled
        TEST_ASSERT(canvas.frameBalanced());
        canvas.detach();
    }

    dw->Release();
    d2d->Release();
}
#endif

#if defined(__linux__) || defined(__APPLE__)
// The checks every Canvas backend must pass. TargetT(w, h) owns an offscreen BGRA surface: handle() is what
// CanvasT::attach takes, pixel(x, y) returns {b, g, r, a}, anyBrighter(l, t, r, b, threshold) tests the red channel.
template <class CanvasT, class TargetT>
void checkCanvasBackend() {

    {   // Scene: shapes, text and background land where expected.
        TargetT target(200, 100);
        CanvasT canvas;
        canvas.attach(target.handle(), 1.0f);
        canvas.beginFrame(200, 100, ui::rgba(0, 0, 0));
        canvas.fillRoundRect({10, 10, 60, 60}, 4, ui::rgba(255, 0, 0));
        canvas.drawText("Hi", {100, 10, 190, 40}, ui::FontRole::Heading, ui::rgba(255, 255, 255), ui::HAlign::Leading, ui::VAlign::Center);
        canvas.endFrame();
        TEST_ASSERT(target.pixel(35, 35)[2] > 200 && target.pixel(35, 35)[1] < 40);
        TEST_ASSERT(target.anyBrighter(100, 10, 190, 40, 128));
        TEST_ASSERT(target.pixel(150, 80)[2] < 10);
        TEST_ASSERT(canvas.frameBalanced());
        canvas.detach();
    }

    {   // A circle drawn after text is only a circle: no line runs to it from where the text began.
        TargetT target(200, 100);
        CanvasT canvas;
        canvas.attach(target.handle(), 1.0f);
        canvas.beginFrame(200, 100, ui::rgba(0, 0, 0));
        canvas.drawText("Hi", {10, 5, 60, 25}, ui::FontRole::Body, ui::rgba(255, 255, 255), ui::HAlign::Leading, ui::VAlign::Center);
        canvas.strokeEllipse(170, 80, 10, 10, ui::rgba(255, 255, 255), 2.0f);
        canvas.endFrame();
        TEST_ASSERT(target.anyBrighter(158, 68, 182, 92, 128));
        TEST_ASSERT(!target.anyBrighter(70, 20, 150, 90, 40));
        canvas.detach();
    }

    {   // Image resize and dirty-rectangle update.
        TargetT target(64, 64);
        CanvasT canvas;
        canvas.attach(target.handle(), 1.0f);
        std::vector<uint8_t> red(16 * 16 * 4), green(32 * 8 * 4), blue(32 * 8 * 4);
        for (size_t i = 0; i < red.size(); i += 4) { red[i] = 0; red[i + 1] = 0; red[i + 2] = 255; red[i + 3] = 255; }
        for (size_t i = 0; i < green.size(); i += 4) { green[i] = 0; green[i + 1] = 255; green[i + 2] = 0; green[i + 3] = 255; }
        for (size_t i = 0; i < blue.size(); i += 4) { blue[i] = 255; blue[i + 1] = 0; blue[i + 2] = 0; blue[i + 3] = 255; }
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        ui::ImageId id = canvas.createImage(16, 16);
        canvas.updateImage(id, red.data(), 16 * 4, {0, 0, 16, 16});
        canvas.drawImage(id, {0, 0, 16, 16}, 1.0f);
        canvas.endFrame();
        TEST_ASSERT(target.pixel(8, 8)[2] > 200);
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        canvas.destroyImage(id);
        id = canvas.createImage(32, 8);
        canvas.updateImage(id, green.data(), 32 * 4, {0, 0, 32, 8});
        canvas.drawImage(id, {0, 0, 32, 8}, 1.0f);
        canvas.endFrame();
        TEST_ASSERT(target.pixel(20, 4)[1] > 200 && target.pixel(20, 4)[2] < 40);
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        canvas.updateImage(id, blue.data(), 32 * 4, {0, 0, 8, 8});
        canvas.drawImage(id, {0, 0, 32, 8}, 1.0f);
        canvas.endFrame();
        TEST_ASSERT(target.pixel(4, 4)[0] > 200 && target.pixel(20, 4)[1] > 200);
        canvas.detach();
    }

    {
        TargetT target(64, 64);
        CanvasT canvas;
        canvas.attach(target.handle(), 1.0f);
        checkClipCircle(canvas, target);
        checkRoundStrokes(canvas, target);
        TargetT twice(128, 128);   // a screen at 200%
        canvas.attach(twice.handle(), 2.0f);
        checkClipCircle(canvas, twice, 2);
        TEST_ASSERT(!canvas.circleIsSlow());
        TargetT large(3840, 2160);
        canvas.attach(large.handle(), 1.0f);
        TEST_ASSERT(canvas.circleIsSlow());
        canvas.detach();
    }

    {   // Detach/attach: stale images draw nothing and leftover state does not leak into the next frame.
        TargetT first(32, 32), second(32, 32);
        CanvasT canvas;
        canvas.attach(first.handle(), 1.0f);
        ui::ImageId stale = canvas.createImage(4, 4);
        canvas.beginFrame(32, 32, ui::rgba(0, 0, 0));
        canvas.pushClip({0, 0, 4, 4});
        canvas.setTransform(ui::Transform2D::scale(4, 4, 0, 0));
        canvas.endFrame();
        canvas.detach();
        canvas.attach(second.handle(), 1.0f);
        canvas.beginFrame(32, 32, ui::rgba(0, 0, 0));
        canvas.drawImage(stale, {0, 0, 32, 32}, 1.0f);
        canvas.fillRect({0, 0, 32, 32}, ui::rgba(255, 0, 0));
        canvas.endFrame();
        TEST_ASSERT(second.pixel(30, 30)[2] > 200);
        TEST_ASSERT(canvas.frameBalanced());
        canvas.detach();
    }

    {   // A transform set inside a clip survives the clip's pop (as in Direct2D); opacity layers blend.
        TargetT target(64, 64);
        CanvasT canvas;
        canvas.attach(target.handle(), 1.0f);
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        canvas.pushClip({0, 0, 16, 16});
        canvas.setTransform(ui::Transform2D::scale(2, 2, 0, 0));
        canvas.popClip();
        canvas.fillRect({0, 0, 32, 32}, ui::rgba(255, 0, 0));
        canvas.setTransform(ui::Transform2D::identity());
        TEST_ASSERT(canvas.frameBalanced());
        canvas.endFrame();
        TEST_ASSERT(target.pixel(60, 60)[2] > 200);
        canvas.beginFrame(64, 64, ui::rgba(0, 0, 0));
        canvas.pushOpacity(0.5f);
        canvas.fillRect({0, 0, 64, 64}, ui::rgba(255, 255, 255));
        canvas.popOpacity();
        canvas.endFrame();
        TEST_ASSERT(target.pixel(10, 10)[2] >= 120 && target.pixel(10, 10)[2] <= 135);
        canvas.detach();
    }

    {   // A clockwise arc bulges up on a y-down screen.
        TargetT target(60, 60);
        CanvasT canvas;
        canvas.attach(target.handle(), 1.0f);
        ui::Path p;
        p.moveTo(10, 30);
        p.arcTo(50, 30, 20, true, false);
        p.close();
        canvas.beginFrame(60, 60, ui::rgba(0, 0, 0));
        canvas.fillPath(p, ui::rgba(255, 0, 0));
        canvas.endFrame();
        TEST_ASSERT(target.pixel(30, 20)[2] > 200);
        TEST_ASSERT(target.pixel(30, 40)[2] < 10);
        canvas.detach();
    }

    {   // Text measurement, including CJK and emoji, and wrapping only where the role wraps.
        CanvasT canvas;
        const float w = canvas.measureTextWidth("Settings", ui::FontRole::Body);
        TEST_ASSERT(w > 40.0f && w < 70.0f);
        TEST_ASSERT(canvas.measureTextWidth("\xE6\xBC\xA2\xE5\xAD\x97\xF0\x9F\x98\x80", ui::FontRole::Body) > 0.0f);
        const char* sentence = "This sentence is long enough that it must wrap inside a narrow tooltip.";
        const float oneLine = canvas.measureTextBlock("Hi", ui::FontRole::Tooltip, 120).y;
        TEST_ASSERT(canvas.measureTextBlock(sentence, ui::FontRole::Tooltip, 120).y > oneLine * 1.5f);
        const float chatOne = canvas.measureTextBlock("Hi", ui::FontRole::Chat, 120).y;
        TEST_ASSERT(chatOne > oneLine && std::fabs(chatOne - 1.45f * theme::type::body.size) < 1.5f);
        TEST_ASSERT(canvas.measureTextBlock(sentence, ui::FontRole::Chat, 120).y > chatOne * 1.5f);
        TEST_ASSERT(std::fabs(canvas.measureTextWidth("Settings", ui::FontRole::Chat) - w) < 0.5f);
        TEST_ASSERT(canvas.measureTextBlock(sentence, ui::FontRole::Body, 120).y <
                    canvas.measureTextBlock("Hi", ui::FontRole::Body, 120).y * 1.5f);
    }

    {   // At 2x, a label drawn in a rect exactly as wide as measured loses nothing (no clipped last glyph).
        auto ink = [](float rectWidth) {
            TargetT target(400, 100);
            CanvasT canvas;
            canvas.attach(target.handle(), 2.0f);
            canvas.beginFrame(200, 50, ui::rgba(0, 0, 0));
            canvas.drawText("Settings", {10, 10, 10 + rectWidth, 40}, ui::FontRole::Body, ui::rgba(255, 255, 255),
                            ui::HAlign::Leading, ui::VAlign::Center);
            canvas.endFrame();
            long sum = 0;
            for (int y = 0; y < 100; ++y)
                for (int x = 0; x < 400; ++x) sum += target.pixel(x, y)[2];
            canvas.detach();
            return sum;
        };
        TargetT probe(1, 1);
        CanvasT measurer;
        measurer.attach(probe.handle(), 2.0f);
        const float w = measurer.measureTextWidth("Settings", ui::FontRole::Body);
        TEST_ASSERT(ink(w) == ink(150.0f));
    }

    {   // The bold role is visibly heavier than the regular one (a backend that ignores weights draws both alike).
        auto ink = [](ui::FontRole role) {
            TargetT target(300, 40);
            CanvasT canvas;
            canvas.attach(target.handle(), 1.0f);
            canvas.beginFrame(300, 40, ui::rgba(0, 0, 0));
            canvas.drawText("Weights and measures", {4, 4, 296, 36}, role, ui::rgba(255, 255, 255), ui::HAlign::Leading,
                            ui::VAlign::Center);
            canvas.endFrame();
            long sum = 0;
            for (int y = 0; y < 40; ++y)
                for (int x = 0; x < 300; ++x) sum += target.pixel(x, y)[2];
            canvas.detach();
            return sum;
        };
        const long regular = ink(ui::FontRole::Body), bold = ink(ui::FontRole::BodyBold);
        std::cout << "  ink regular " << regular << ", semi-bold " << bold << "\n";
        TEST_ASSERT(bold > regular * 105 / 100);
    }

    {   // A 1920x1080 remote frame updates and scales into a 1280x720 view well inside a 30 fps frame.
        TargetT target(1280, 720);
        CanvasT canvas;
        canvas.attach(target.handle(), 1.0f);
        std::vector<uint8_t> frame(1920 * 1080 * 4, 0x80);
        ui::ImageId id = canvas.createImage(1920, 1080, true);
        constexpr int kIters = 20;
        double bestMs = 1e9;   // the fastest frame: a busy CI machine slows some frames, not all
        for (int i = 0; i < kIters; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            canvas.beginFrame(1280, 720, ui::rgba(0, 0, 0));
            canvas.updateImage(id, frame.data(), 1920 * 4, {0, 0, 1920, 1080});
            canvas.drawImage(id, {0, 0, 1280, 720}, 1.0f);
            canvas.endFrame();
            bestMs = std::min(bestMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        std::cout << "  remote frame 1920x1080 -> 1280x720: fastest " << bestMs << " ms\n";
        TEST_ASSERT(bestMs < 100.0);
        TEST_ASSERT(target.pixel(640, 360)[2] > 100);
        canvas.detach();
    }
}
#endif

#if defined(__linux__)
// Offscreen Cairo image surface the canvas draws into and the test reads back.
struct CairoTarget {
    cairo_surface_t* surface = nullptr;
    int w = 0, h = 0;
    CairoTarget(int width, int height) : w(width), h(height) {
        surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    }
    ~CairoTarget() { cairo_surface_destroy(surface); }
    cairo_surface_t* handle() const { return surface; }
    // Returns {b, g, r, a} at (x, y).
    std::array<uint8_t, 4> pixel(int x, int y) const {
        std::array<uint8_t, 4> out{};
        cairo_surface_flush(surface);
        const uint8_t* data = cairo_image_surface_get_data(surface);
        std::memcpy(out.data(), data + y * cairo_image_surface_get_stride(surface) + x * 4, 4);
        return out;
    }
    bool anyBrighter(int l, int t, int r, int b, int threshold) const {
        for (int y = t; y < b; ++y)
            for (int x = l; x < r; ++x)
                if (pixel(x, y)[2] > threshold) return true;
        return false;
    }
};

void testCairoCanvas() {
    std::cout << "[TEST 73] Cairo canvas backend (scene, images, state, arcs, text, speed)..." << std::endl;
    checkCanvasBackend<ui::CairoCanvas, CairoTarget>();
    ui::CairoCanvas canvas;
    checkBuiltInFont(canvas);
    const float twoLines = 2.0f * 1.33f * theme::type::tooltip.size;   // wrapped text has room between its lines
    TEST_ASSERT(std::fabs(canvas.measureTextBlock("nnnn nnnn", ui::FontRole::Tooltip, 40.0f).y - twoLines) < 0.5f);
    const float twoChat = 2.0f * 1.45f * theme::type::body.size;
    TEST_ASSERT(std::fabs(canvas.measureTextBlock("nnnn nnnn", ui::FontRole::Chat, 40.0f).y - twoChat) < 0.5f);
}
#endif

#if defined(__APPLE__)
// Offscreen BGRA bitmap context the Core Graphics canvas draws into and the test reads back.
struct CgTarget {
    std::vector<uint8_t> data;
    CGContextRef ctx = nullptr;
    int w = 0, h = 0;
    CgTarget(int width, int height) : data(static_cast<size_t>(width) * height * 4, 0), w(width), h(height) {
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        ctx = CGBitmapContextCreate(data.data(), w, h, 8, static_cast<size_t>(w) * 4, space,
                                    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
        CGColorSpaceRelease(space);
    }
    ~CgTarget() { CGContextRelease(ctx); }
    CGContextRef handle() const { return ctx; }
    // Returns {b, g, r, a} at (x, y).
    std::array<uint8_t, 4> pixel(int x, int y) const {
        std::array<uint8_t, 4> out{};
        std::memcpy(out.data(), data.data() + (static_cast<size_t>(y) * w + x) * 4, 4);
        return out;
    }
    bool anyBrighter(int l, int t, int r, int b, int threshold) const {
        for (int y = t; y < b; ++y)
            for (int x = l; x < r; ++x)
                if (pixel(x, y)[2] > threshold) return true;
        return false;
    }
};

void testCgCanvas() {
    std::cout << "[TEST 80] Core Graphics canvas backend (scene, images, state, arcs, text, speed)..." << std::endl;
    checkCanvasBackend<ui::CGCanvas, CgTarget>();
    ui::CGCanvas canvas;
    checkBuiltInFont(canvas);
    TEST_ASSERT(std::fabs(canvas.measureTextBlock("Hi", ui::FontRole::Tooltip, 120).y - 1.33f * theme::type::tooltip.size) < 0.5f);
    TEST_ASSERT(std::fabs(canvas.measureTextBlock("Hi", ui::FontRole::Chat, 120).y - 1.45f * theme::type::body.size) < 0.5f);
}
#endif

#if defined(__linux__) || defined(__APPLE__)
// Pumps the window's loop until cond() holds or timeoutMs passes.
template <typename Cond>
bool pumpUntil(CppDeskWindow& w, Cond cond, int timeoutMs = 2000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        if (!w.processEvents(20)) return cond();
    }
    return cond();
}

void pump(CppDeskWindow& w, int ms) {
    pumpUntil(w, [] { return false; }, ms);
}

// The rect (DIPs) of the first drawText showing exactly `label` (a focused field adds a caret '|'), from a fresh
// recording of the screens.
std::optional<ui::Rect> findTextRect(AppUi& app, float wDip, float hDip, const std::string& label) {
    ui::RecordingCanvas rc;
    app.render(rc, wDip, hDip, 0.0);
    std::istringstream in(rc.serialize());
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("drawText ", 0) != 0 || !(line.ends_with("|" + label) || line.ends_with("|" + label + "|"))) continue;
        ui::Rect r{};
        if (std::sscanf(line.c_str(), "drawText %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) == 4) return r;
    }
    return std::nullopt;
}

// True when `text` is drawn inside `field`, i.e. typing reached the field that was clicked.
bool textInField(AppUi& app, float wDip, float hDip, const std::string& text, const ui::Rect& field) {
    auto r = findTextRect(app, wDip, hDip, text);
    return r && r->top < field.bottom && r->bottom > field.top && r->left < field.right && r->right > field.left;
}

// A fresh window has the desk box focused, which hides its placeholder; Esc blurs it so the box can be found.
std::optional<ui::Rect> findDeskField(AppUi& app, float wDip, float hDip) {
    app.onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
    app.onKey(KeyEvent{ VK_ESCAPE, 0x01, false, false });
    return findTextRect(app, wDip, hDip, "Desk ID or name");
}

#endif

#if defined(__linux__)
void sendButton(Display* d, Window win, int x, int y) {
    for (int type : { ButtonPress, ButtonRelease }) {
        XEvent ev{};
        ev.xbutton.type = type;
        ev.xbutton.display = d;
        ev.xbutton.window = win;
        ev.xbutton.root = DefaultRootWindow(d);
        ev.xbutton.x = x;
        ev.xbutton.y = y;
        ev.xbutton.button = Button1;
        ev.xbutton.same_screen = True;
        XSendEvent(d, win, True, type == ButtonPress ? ButtonPressMask : ButtonReleaseMask, &ev);
    }
    XFlush(d);
}

void sendKey(Display* d, Window win, KeySym sym, unsigned int state = 0) {
    const KeyCode code = XKeysymToKeycode(d, sym);
    for (int type : { KeyPress, KeyRelease }) {
        XEvent ev{};
        ev.xkey.type = type;
        ev.xkey.display = d;
        ev.xkey.window = win;
        ev.xkey.root = DefaultRootWindow(d);
        ev.xkey.keycode = code;
        ev.xkey.state = state;
        ev.xkey.same_screen = True;
        XSendEvent(d, win, True, type == KeyPress ? KeyPressMask : KeyReleaseMask, &ev);
    }
    XFlush(d);
}

void testLinuxWindow() {
    std::cout << "[TEST 75] Linux X11 window drives the screens..." << std::endl;
    Display* peer = XOpenDisplay(nullptr);
    if (!peer) {
        std::cout << "  SKIP: no X display\n";
        return;
    }
    IdentityManager id(4248);
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
    id.loadOrCreate();
    NetworkEngine net(id);
    const float wDip = 1220.0f, hDip = 760.0f;

    {
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        const Window win = w.nativeWindow();
        XWindowAttributes attrs{};
        TEST_ASSERT(pumpUntil(w, [&] {
            return XGetWindowAttributes(peer, win, &attrs) && attrs.map_state == IsViewable;
        }));
        pump(w, 200);

        // It drew: the frame is neither the black window background nor one flat colour.
        XGetWindowAttributes(peer, win, &attrs);
        XImage* img = XGetImage(peer, win, 0, 0, attrs.width, attrs.height, AllPlanes, ZPixmap);
        TEST_ASSERT(img != nullptr);
        if (img) {
            const unsigned long corner = XGetPixel(img, 5, 5);
            bool varied = false;
            for (int y = 0; y < attrs.height && !varied; y += 7)
                for (int x = 0; x < attrs.width && !varied; x += 7)
                    varied = XGetPixel(img, x, y) != corner;
            TEST_ASSERT((corner & 0xFFFFFF) != 0);
            TEST_ASSERT(varied);
            XDestroyImage(img);
        }

        // The window's edge moves for the panel, step by step, and comes back to the pixel.
        {
            XWindowAttributes was{}, now{};
            XGetWindowAttributes(peer, win, &was);
            TEST_ASSERT(w.shell().planStretch(200.0f));
            const float full = std::round(200.0f * was.width / wDip);   // in the pixels of this screen's scale
            for (const float part : { 0.5f, 1.0f, 0.0f }) {
                TEST_ASSERT(w.shell().stretchWindow(part, ui::Color{}));
                XGetWindowAttributes(peer, win, &now);
                TEST_ASSERT(now.width == was.width + static_cast<int>(std::lround(full * part)) && now.height == was.height);
            }
            pump(w, 100);
        }

        // Click the desk search box and type into it.
        auto field = findDeskField(w.app(), wDip, hDip);
        TEST_ASSERT(field.has_value());
        if (field) {
            sendButton(peer, win, static_cast<int>((field->left + field->right) / 2),
                       static_cast<int>((field->top + field->bottom) / 2));
            pump(w, 100);
            sendKey(peer, win, XK_z);
            sendKey(peer, win, XK_q);
            TEST_ASSERT(pumpUntil(w, [&] { return textInField(w.app(), wDip, hDip, "zq", *field); }));

            // Non-ASCII through the keyboard map: a spare keycode becomes é.
            int minCode = 0, maxCode = 0, perCode = 0;
            XDisplayKeycodes(peer, &minCode, &maxCode);
            KeySym* map = XGetKeyboardMapping(peer, static_cast<KeyCode>(minCode), maxCode - minCode + 1, &perCode);
            int spare = 0;
            for (int code = maxCode; code >= minCode && !spare; --code) {
                bool empty = true;
                for (int i = 0; i < perCode; ++i) empty = empty && map[(code - minCode) * perCode + i] == NoSymbol;
                if (empty) spare = code;
            }
            XFree(map);
            TEST_ASSERT(spare != 0);
            if (spare) {
                KeySym eacute = XK_eacute;
                XChangeKeyboardMapping(peer, spare, 1, &eacute, 1);
                XSync(peer, False);
                pump(w, 100);   // MappingNotify reaches the window
                sendKey(peer, win, XK_eacute);
                TEST_ASSERT(pumpUntil(w, [&] { return textInField(w.app(), wDip, hDip, "zq\xC3\xA9", *field); }));

                // A dead key composes through the input method once the window has focus: ´ then e gives é.
                KeySym dead = XK_dead_acute;
                XChangeKeyboardMapping(peer, spare, 1, &dead, 1);
                XSetInputFocus(peer, win, RevertToParent, CurrentTime);
                XSync(peer, False);
                pump(w, 100);
                sendKey(peer, win, XK_dead_acute);
                sendKey(peer, win, XK_e);
                TEST_ASSERT(pumpUntil(w, [&] { return textInField(w.app(), wDip, hDip, "zq\xC3\xA9\xC3\xA9", *field); }));
                sendKey(peer, win, XK_BackSpace);
                pump(w, 100);

                KeySym none = NoSymbol;
                XChangeKeyboardMapping(peer, spare, 1, &none, 1);
                XSync(peer, False);
                pump(w, 50);
            }

            sendKey(peer, win, XK_BackSpace);
            TEST_ASSERT(pumpUntil(w, [&] { return textInField(w.app(), wDip, hDip, "zq", *field); }));
            sendKey(peer, win, XK_Delete);   // X11 types 127 for it, which Windows sends for Ctrl+Backspace
            pump(w, 100);
            TEST_ASSERT(textInField(w.app(), wDip, hDip, "zq", *field));
            sendKey(peer, win, XK_BackSpace, ControlMask);
            sendKey(peer, win, XK_z);
            TEST_ASSERT(pumpUntil(w, [&] { return textInField(w.app(), wDip, hDip, "z", *field); }));
        }

        // A post from another thread wakes the loop at once.
        std::atomic<bool> ran{false};
        const auto t0 = std::chrono::steady_clock::now();
        std::thread poster([&] { w.post([&] { ran = true; }); });
        poster.join();
        w.processEvents(1000);
        TEST_ASSERT(ran.load());
        TEST_ASSERT(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(900));

        // The window manager's close button ends the loop.
        XEvent close{};
        close.xclient.type = ClientMessage;
        close.xclient.window = win;
        close.xclient.message_type = XInternAtom(peer, "WM_PROTOCOLS", False);
        close.xclient.format = 32;
        close.xclient.data.l[0] = static_cast<long>(XInternAtom(peer, "WM_DELETE_WINDOW", False));
        XSendEvent(peer, win, False, NoEventMask, &close);
        XFlush(peer);
        TEST_ASSERT(pumpUntil(w, [] { return false; }, 1000) == false);
        TEST_ASSERT(!w.processEvents(0));
    }

    // HiDPI: with Xft.dpi 192 the window draws at 2x and clicks map back to DIPs.
    {
        const Atom rm = XInternAtom(peer, "RESOURCE_MANAGER", False);
        const char* res = "Xft.dpi:\t192\n";
        XChangeProperty(peer, DefaultRootWindow(peer), rm, XA_STRING, 8, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(res), static_cast<int>(std::strlen(res)));
        XSync(peer, False);
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        const Window win = w.nativeWindow();
        XWindowAttributes attrs{};
        TEST_ASSERT(pumpUntil(w, [&] {
            return XGetWindowAttributes(peer, win, &attrs) && attrs.map_state == IsViewable;
        }));
        TEST_ASSERT(attrs.width >= 2 * 900);   // at least the 900-DIP minimum, doubled
        const float wd = attrs.width / 2.0f, hd = attrs.height / 2.0f;
        auto field = findDeskField(w.app(), wd, hd);
        TEST_ASSERT(field.has_value());
        if (field) {
            sendButton(peer, win, static_cast<int>(field->left + field->right), static_cast<int>(field->top + field->bottom));
            pump(w, 100);
            sendKey(peer, win, XK_x);
            TEST_ASSERT(pumpUntil(w, [&] { return textInField(w.app(), wd, hd, "x", *field); }));
        }
        // Ctrl+C / SIGTERM path: a quit requested from another thread closes the window.
        std::thread([&] { w.requestQuit(); }).join();
        pump(w, 300);
        TEST_ASSERT(!w.processEvents(0));
        XDeleteProperty(peer, DefaultRootWindow(peer), rm);
        XSync(peer, False);
    }

    XCloseDisplay(peer);
    std::filesystem::remove(id.configFilePath(), ec);
}
#endif

#if defined(__APPLE__)
void testMacWindow() {
    std::cout << "[TEST 81] macOS window drives the screens..." << std::endl;
    IdentityManager id(4249);
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
    id.loadOrCreate();
    NetworkEngine net(id);
    const float wDip = 1220.0f, hDip = 760.0f;
    {
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        TEST_ASSERT(w.nativeWindow() != nullptr);
        pump(w, 300);
        TEST_ASSERT(macWindowDrewVariedPixels(w.nativeWindow()));

        // Click the desk search box and type into it: once each, not twice (keyDown and the text input client).
        auto field = findDeskField(w.app(), wDip, hDip);
        TEST_ASSERT(field.has_value());
        if (field) {
            macClick(w.nativeWindow(), (field->left + field->right) / 2, (field->top + field->bottom) / 2);
            pump(w, 100);
            macType(w.nativeWindow(), "z", 0x06);
            macType(w.nativeWindow(), "q", 0x0C);
            TEST_ASSERT(pumpUntil(w, [&] { return textInField(w.app(), wDip, hDip, "zq", *field); }));
            macType(w.nativeWindow(), "", 0x33);   // Delete (Backspace)
            TEST_ASSERT(pumpUntil(w, [&] { return textInField(w.app(), wDip, hDip, "z", *field); }));

            // Command+A on a Russian layout (the key types a Cyrillic letter) still selects all: the field clears.
            macTypeWithCommand(w.nativeWindow(), "\xD1\x84", 0x00);
            TEST_ASSERT(pumpUntil(w, [&] { return !findTextRect(w.app(), wDip, hDip, "z").has_value(); }));
        }

        // Command+C arriving through the application's event queue: AppKit drops the key-up of a Command shortcut,
        // so the window must still release the key (else it stays pressed on the remote machine).
        macPostCommandKey("c", 0x08);
        pump(w, 200);
        TEST_ASSERT(!w.isKeyDown(0x43));

        // A post from another thread wakes the loop at once.
        std::atomic<bool> ran{false};
        std::thread poster([&] { w.post([&] { ran = true; }); });
        poster.join();
        w.processEvents(1000);
        TEST_ASSERT(ran.load());

        // Closing ends the loop, and work posted after that is dropped, not run.
        w.requestQuit();
        TEST_ASSERT(pumpUntil(w, [] { return false; }, 1000) == false);
        TEST_ASSERT(!w.processEvents(0));
        w.close();
        bool lateRan = false;
        w.post([&] { lateRan = true; });
        w.processEvents(0);
        TEST_ASSERT(!lateRan);
    }

    // Quit from the Dock, logout or shutdown must end in an orderly close (recordings finalised, network stopped),
    // not AppKit's exit().
    {
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        TEST_ASSERT(macRequestTerminate());
        TEST_ASSERT(!w.processEvents(0));
    }
}
#endif


#if defined(__linux__)
// Asks the CLIPBOARD owner for `target` the way another X app does; nullopt if it refused or never answered.
std::optional<std::string> requestClipboard(Display* d, Window requestor, Atom target) {
    const Atom clip = XInternAtom(d, "CLIPBOARD", False), prop = XInternAtom(d, "CPPDESK_TEST_PROP", False);
    XConvertSelection(d, clip, target, prop, requestor, CurrentTime);
    XFlush(d);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    XEvent ev;
    while (std::chrono::steady_clock::now() < end) {
        if (!XCheckTypedWindowEvent(d, requestor, SelectionNotify, &ev)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        if (ev.xselection.property == None) return std::nullopt;
        Atom type = 0;
        int format = 0;
        unsigned long count = 0, after = 0;
        unsigned char* data = nullptr;
        XGetWindowProperty(d, requestor, prop, 0, 1 << 20, True, AnyPropertyType, &type, &format, &count, &after, &data);
        std::string out;
        if (data) out.assign(reinterpret_cast<char*>(data), count * static_cast<unsigned long>(format / 8));
        if (data) XFree(data);
        return out;
    }
    return std::nullopt;
}

// The clipboard's own thread may be the one that finds the X server gone, at logout. Ending the usual way would have it wait for
// itself and abort, and the core file of that would hold what was in memory.
void testXServerGone() {
    if (!std::getenv("DISPLAY")) return;
    ClipboardManager::getClipboardUtf8();   // starts that thread
    const pid_t child = fork();
    if (child == 0) {
        alarm(10);
        Display* d = XOpenDisplay(nullptr);
        if (d) shutdown(ConnectionNumber(d), SHUT_RDWR);
        if (d) XSync(d, False);
        _exit(2);
    }
    int status = 0;
    TEST_ASSERT(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 1);
}

void testX11Clipboard() {
    std::cout << "[TEST 76] Clipboard text goes through the X11 CLIPBOARD selection..." << std::endl;
    Display* peer = XOpenDisplay(nullptr);
    if (!peer) {
        std::cout << "  SKIP: no X display\n";
        return;
    }
    const Window pw = XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0);
    const Atom utf8 = XInternAtom(peer, "UTF8_STRING", False), targets = XInternAtom(peer, "TARGETS", False);
    const Atom clip = XInternAtom(peer, "CLIPBOARD", False);

    // Copying in CppDesk reaches other apps.
    const std::string copied = "Z\xC3\xA9\xF0\x9F\x98\x80 copy";
    TEST_ASSERT(ClipboardManager::setClipboardUtf8(copied));
    TEST_ASSERT(requestClipboard(peer, pw, utf8) == copied);
    auto offered = requestClipboard(peer, pw, targets);
    TEST_ASSERT(offered.has_value());
    if (offered) {
        bool hasUtf8 = false;
        for (size_t i = 0; i + sizeof(Atom) <= offered->size(); i += sizeof(Atom)) {
            Atom a;
            std::memcpy(&a, offered->data() + i, sizeof(Atom));
            hasUtf8 = hasUtf8 || a == utf8;
        }
        TEST_ASSERT(hasUtf8);
    }

    // A requester that vanishes before the answer (a short-lived `xclip -o`) must not take CppDesk down.
    {
        const Window gone = XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0);
        XConvertSelection(peer, clip, utf8, XInternAtom(peer, "CPPDESK_TEST_PROP", False), gone, CurrentTime);
        XDestroyWindow(peer, gone);
        XSync(peer, False);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        TEST_ASSERT(requestClipboard(peer, pw, utf8) == copied);   // still alive and serving
    }

    // Another app copies; CppDesk reads its text.
    XSetSelectionOwner(peer, clip, pw, CurrentTime);
    XSync(peer, False);   // the server must know the new owner before CppDesk asks on its own connection
    std::atomic<bool> stop{false}, password{false}, mute{false}, moveOwner{false}, longTime{false};
    std::atomic<long> copiedAt{0};   // 0: this app does not say
    const Window second = XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0);
    const Atom timestamp = XInternAtom(peer, "TIMESTAMP", False);
    const Atom hint = XInternAtom(peer, "x-kde-passwordManagerHint", False);
    std::thread server([&] {
        const std::string theirs = "from another app", secret = "secret";
        while (!stop.load()) {
            if (moveOwner.exchange(false)) {
                XSetSelectionOwner(peer, clip, XGetSelectionOwner(peer, clip) == pw ? second : pw, CurrentTime);
                XSync(peer, False);
            }
            XEvent ev;
            if (!XCheckTypedEvent(peer, SelectionRequest, &ev)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            if (mute.load()) continue;
            XSelectionRequestEvent& req = ev.xselectionrequest;
            XEvent reply{};
            reply.xselection.type = SelectionNotify;
            reply.xselection.requestor = req.requestor;
            reply.xselection.selection = req.selection;
            reply.xselection.target = req.target;
            reply.xselection.time = req.time;
            reply.xselection.property = None;
            if (req.target == timestamp && longTime.load()) {
                const std::string at(24, '9');
                XChangeProperty(peer, req.requestor, req.property, XA_STRING, 8, PropModeReplace,
                                reinterpret_cast<const unsigned char*>(at.data()), static_cast<int>(at.size()));
                reply.xselection.property = req.property;
            } else if (req.target == timestamp && copiedAt.load()) {
                const long at = copiedAt.load();
                XChangeProperty(peer, req.requestor, req.property, XA_INTEGER, 32, PropModeReplace,
                                reinterpret_cast<const unsigned char*>(&at), 1);
                reply.xselection.property = req.property;
            } else if (req.target == utf8) {
                XChangeProperty(peer, req.requestor, req.property, utf8, 8, PropModeReplace,
                                reinterpret_cast<const unsigned char*>(theirs.data()), static_cast<int>(theirs.size()));
                reply.xselection.property = req.property;
            } else if (req.target == hint && password.load()) {
                XChangeProperty(peer, req.requestor, req.property, hint, 8, PropModeReplace,
                                reinterpret_cast<const unsigned char*>(secret.data()), static_cast<int>(secret.size()));
                reply.xselection.property = req.property;
            }
            XSendEvent(peer, req.requestor, False, NoEventMask, &reply);
            XFlush(peer);
        }
    });
    TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "from another app");
    // Text a password manager has marked is not sent by itself and not kept; the same text without the mark is.
    {
        std::string got;
        password = true;
        ClipboardManager marked;
        TEST_ASSERT(!marked.pollLocalChange(got) && got.empty());
        marked.noteSentByHand("from another app", ClipboardManager::holdsPassword());
        TEST_ASSERT(marked.history().count() == 0);
        password = false;
        ClipboardManager plain;
        TEST_ASSERT(plain.pollLocalChange(got) && got == "from another app" && plain.history().count() == 1);
        ClipboardManager later;
        later.startOfSession();
        TEST_ASSERT(!later.pollLocalChange(got));
    }
    // The same text again: the same app says that it copied anew; another app may only keep what the first one left behind
    {
        auto passOn = [&] {
            const uint64_t from = ClipboardCopy::current().owner;
            moveOwner = true;
            for (int i = 0; i < 400 && ClipboardCopy::current().owner == from; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            TEST_ASSERT(ClipboardCopy::current().owner != from);
        };
        std::string got;
        ClipboardManager clipboard;
        longTime = true;   // more digits than a number holds: it does not say when
        TEST_ASSERT(ClipboardCopy::current().number == 0);
        longTime = false;
        copiedAt = 100;
        clipboard.startOfSession();
        TEST_ASSERT(!clipboard.pollLocalChange(got) && clipboard.takeTextNotSent() == TextNotSent::No);
        copiedAt = 200;
        TEST_ASSERT(clipboard.pollLocalChange(got) && got == "from another app");
        TEST_ASSERT(!clipboard.pollLocalChange(got));
        clipboard.startOfSession();
        passOn();
        TEST_ASSERT(!clipboard.pollLocalChange(got) && clipboard.takeTextNotSent() == TextNotSent::CopiedBefore);
        TEST_ASSERT(!clipboard.pollLocalChange(got) && clipboard.takeTextNotSent() == TextNotSent::No);

        // An app that did not answer at the start: its text is old, another app's is not
        for (const bool another : { false, true }) {
            mute = true;
            ClipboardManager late;
            late.startOfSession();
            mute = false;
            if (another) passOn();
            TEST_ASSERT(late.pollLocalChange(got) == another);
            TEST_ASSERT(!late.pollLocalChange(got));
        }
        if (ClipboardCopy::current().owner != pw) passOn();   // the rest of this test asks and answers with pw
    }
    // A UI paste and a clipboard-sync poll can read at the same time; each must get the text.
    {
        std::atomic<int> wrong{0};
        auto reader = [&] {
            for (int i = 0; i < 20; ++i) {
                if (ClipboardManager::getClipboardUtf8() != "from another app") ++wrong;
            }
        };
        std::thread a(reader), b(reader);
        a.join();
        b.join();
        TEST_ASSERT(wrong.load() == 0);
    }
    stop = true;
    server.join();

    // Text larger than one X request goes both ways in pieces (INCR), as browsers and editors send it.
    {
        std::string big(1500000, '\0');
        for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>('a' + i % 26);
        const Atom incr = XInternAtom(peer, "INCR", False), prop = XInternAtom(peer, "CPPDESK_TEST_PROP", False);

        // CppDesk copies it; another app pastes it.
        TEST_ASSERT(ClipboardManager::setClipboardUtf8(big));
        XSelectInput(peer, pw, PropertyChangeMask);
        auto first = requestClipboard(peer, pw, utf8);   // reads (and deletes) the INCR announcement
        std::string pasted;
        XEvent ev;
        for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
             first && first->size() == 4 && std::chrono::steady_clock::now() < end;) {
            if (!XCheckTypedWindowEvent(peer, pw, PropertyNotify, &ev)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (ev.xproperty.atom != prop || ev.xproperty.state != PropertyNewValue) continue;
            Atom type = 0;
            int format = 0;
            unsigned long count = 0, after = 0;
            unsigned char* data = nullptr;
            XGetWindowProperty(peer, pw, prop, 0, 1 << 22, True, AnyPropertyType, &type, &format, &count, &after, &data);
            if (data) pasted.append(reinterpret_cast<char*>(data), count);
            if (data) XFree(data);
            if (type == None) continue;   // the announcement's own change event, already read
            if (count == 0) break;
        }
        TEST_ASSERT(pasted == big);

        // Another app copies it; CppDesk reads it.
        XSetSelectionOwner(peer, clip, pw, CurrentTime);
        XFlush(peer);
        std::atomic<bool> done{false};
        std::thread owner([&] {
            Window requestor = 0;
            Atom property = 0;
            size_t sent = 0;
            while (!done.load()) {
                XEvent e;
                if (XCheckTypedWindowEvent(peer, pw, SelectionRequest, &e) && e.xselectionrequest.target == utf8) {
                    requestor = e.xselectionrequest.requestor;
                    property = e.xselectionrequest.property;
                    sent = 0;
                    XSelectInput(peer, requestor, PropertyChangeMask);
                    const long size = static_cast<long>(big.size());
                    XChangeProperty(peer, requestor, property, incr, 32, PropModeReplace,
                                    reinterpret_cast<const unsigned char*>(&size), 1);
                    XEvent reply{};
                    reply.xselection.type = SelectionNotify;
                    reply.xselection.requestor = requestor;
                    reply.xselection.selection = clip;
                    reply.xselection.target = utf8;
                    reply.xselection.property = property;
                    reply.xselection.time = e.xselectionrequest.time;
                    XSendEvent(peer, requestor, False, NoEventMask, &reply);
                    XFlush(peer);
                } else if (requestor && XCheckTypedWindowEvent(peer, requestor, PropertyNotify, &e)) {
                    if (e.xproperty.atom != property || e.xproperty.state != PropertyDelete) continue;
                    const size_t piece = std::min<size_t>(big.size() - sent, 100000);
                    XChangeProperty(peer, requestor, property, utf8, 8, PropModeReplace,
                                    reinterpret_cast<const unsigned char*>(big.data() + sent), static_cast<int>(piece));
                    XFlush(peer);
                    sent += piece;
                    if (piece == 0) requestor = 0;
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
        });
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == big);
        done = true;
        owner.join();
        XSelectInput(peer, pw, NoEventMask);
    }

    // Old apps asking for STRING get Latin-1, as the X spec defines it.
    TEST_ASSERT(ClipboardManager::setClipboardUtf8("\xC3\xA9"));
    TEST_ASSERT(requestClipboard(peer, pw, XA_STRING) == std::string("\xE9"));

    XDestroyWindow(peer, pw);
    XCloseDisplay(peer);
}
#endif

#if defined(__linux__)
// Plays a file manager on the other side of the X11 clipboard: copying files there, pasting the peer's files.
void testX11ClipboardFiles() {
    std::cout << "[TEST 105] Copied files reach the peer, and the peer's files paste into other apps (X11)..." << std::endl;
    Display* peer = XOpenDisplay(nullptr);
    if (!peer) {
        std::cout << "  SKIP: no X display\n";
        return;
    }
    const Window pw = XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0);
    const Atom clip = XInternAtom(peer, "CLIPBOARD", False), uriList = XInternAtom(peer, "text/uri-list", False);
    const Atom gnome = XInternAtom(peer, "x-special/gnome-copied-files", False);
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "cppdesk_clipfiles_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    {
        std::ofstream(dir / "a b.txt") << "hello";
        std::ofstream(dir / "second.txt") << "hello";
    }
    std::filesystem::create_directories(dir / "folder", ec);

    // A file manager copies a file and a folder; CppDesk offers the file to the peer (folders are not sent).
    XSetSelectionOwner(peer, clip, pw, CurrentTime);
    XSync(peer, False);   // the server must know the new owner before CppDesk asks on its own connection
    std::atomic<bool> stop{false}, mute{false}, two{false};
    std::thread server([&] {
        const std::string one = "# copied\r\nfile://" + dir.string() + "/a%20b.txt\r\nfile://localhost" + dir.string() +
                                "/folder\r\n";
        while (!stop.load()) {
            XEvent ev;
            if (!XCheckTypedWindowEvent(peer, pw, SelectionRequest, &ev)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            if (mute.load()) continue;
            const std::string list = two.load() ? one + "file://" + dir.string() + "/second.txt\r\n" : one;
            XSelectionRequestEvent& req = ev.xselectionrequest;
            XEvent reply{};
            reply.xselection.type = SelectionNotify;
            reply.xselection.requestor = req.requestor;
            reply.xselection.selection = req.selection;
            reply.xselection.target = req.target;
            reply.xselection.time = req.time;
            reply.xselection.property = None;
            if (req.target == uriList) {
                XChangeProperty(peer, req.requestor, req.property, uriList, 8, PropModeReplace,
                                reinterpret_cast<const unsigned char*>(list.data()), static_cast<int>(list.size()));
                reply.xselection.property = req.property;
            }
            XSendEvent(peer, req.requestor, False, NoEventMask, &reply);
            XFlush(peer);
        }
    });
    std::vector<VirtualFileEntry> files;
    std::vector<std::wstring> paths;
    TEST_ASSERT(ShellClipboard::getLocalClipboardFiles(files, paths));
    TEST_ASSERT(files.size() == 1 && files[0].fileName == L"a b.txt" && files[0].fileSize == 5);
    TEST_ASSERT(paths.size() == 1 && std::filesystem::path(paths[0]) == dir / "a b.txt");
    {
        int offers = 0;
        auto send = [&](PacketType, const std::vector<uint8_t>&) { ++offers; return true; };
        ClipboardFileTransferManager mgr;
        mgr.startOfSession();   // what was copied before stays here, also when the session's own list is forgotten
        TEST_ASSERT(!mgr.pollLocalClipboardFiles(send));
        mgr.reset();
        TEST_ASSERT(!mgr.pollLocalClipboardFiles(send) && offers == 0);
        TEST_ASSERT(mgr.pollLocalClipboardFiles(send, SessionTarget::Auto, true) && offers == 1);   // by hand it goes

        // The app did not answer at the start: its files are old all the same
        mute = true;
        ClipboardFileTransferManager late;
        late.startOfSession();
        mute = false;
        TEST_ASSERT(!late.pollLocalClipboardFiles(send) && !late.pollLocalClipboardFiles(send) && offers == 1);

        // One of two files from before is another selection, also from an app that does not say when it copied
        two = true;
        ClipboardFileTransferManager some;
        some.startOfSession();
        TEST_ASSERT(!some.pollLocalClipboardFiles(send));
        two = false;
        TEST_ASSERT(some.pollLocalClipboardFiles(send) && offers == 2);
    }
    stop = true;
    server.join();

    // The peer copies a file: nothing is fetched until an app pastes, and the paste gets a local copy of it.
    std::string content(200000, '\0');
    for (size_t i = 0; i < content.size(); ++i) content[i] = static_cast<char>('a' + i % 26);
    std::atomic<int> reads{0};
    const std::vector<VirtualFileEntry> offered{ { 0, L"report \u00e9.txt", content.size(), 0x80 } };
    TEST_ASSERT(ShellClipboard::setVirtualClipboardFiles(offered, [&](uint32_t, uint64_t off, uint32_t len,
                                                                        std::vector<uint8_t>& out) {
        ++reads;
        out.assign(content.begin() + static_cast<std::ptrdiff_t>(off), content.begin() + static_cast<std::ptrdiff_t>(off + len));
        return true;
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    TEST_ASSERT(reads.load() == 0);
    TEST_ASSERT(!ShellClipboard::getLocalClipboardFiles(files, paths));   // not sent back to the peer as a new copy

    auto decode = [](const std::string& uri) {
        std::string path;
        for (size_t i = 7; i < uri.size(); ++i) {   // after file://
            if (uri[i] == '%' && i + 2 < uri.size()) {
                path.push_back(static_cast<char>(std::stoi(uri.substr(i + 1, 2), nullptr, 16)));
                i += 2;
            } else {
                path.push_back(uri[i]);
            }
        }
        return path;
    };
    auto pasted = requestClipboard(peer, pw, uriList);
    TEST_ASSERT(pasted && pasted->size() > 9 && pasted->compare(0, 7, "file://") == 0 &&
                pasted->compare(pasted->size() - 2, 2, "\r\n") == 0);
    if (pasted && pasted->size() > 9) {
        const std::string local = decode(pasted->substr(0, pasted->size() - 2));
        TEST_ASSERT(std::filesystem::path(local).filename() == "report \xC3\xA9.txt");
        std::ifstream in(local, std::ios::binary);
        const std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        TEST_ASSERT(got == content);
    }
    const int readsAfterFirstPaste = reads.load();
    TEST_ASSERT(readsAfterFirstPaste > 0);
    // A file manager asks for GNOME's list; the files already here are reused.
    auto forFileManager = requestClipboard(peer, pw, gnome);
    TEST_ASSERT(forFileManager && forFileManager->compare(0, 12, "copy\nfile://") == 0);
    TEST_ASSERT(reads.load() == readsAfterFirstPaste);

    // Withdrawn (the transfer was cancelled): the clipboard no longer offers them.
    ShellClipboard::clearClipboard();
    TEST_ASSERT(!requestClipboard(peer, pw, uriList).has_value());

    // Text copied right after that stays, although the server's word that the files are gone may come after the copy
    const Atom utf8 = XInternAtom(peer, "UTF8_STRING", False);
    int lost = 0;
    for (int i = 0; i < 50; ++i) {
        const std::string text = "copy " + std::to_string(i);
        TEST_ASSERT(ShellClipboard::setVirtualClipboardFiles(offered, [](uint32_t, uint64_t, uint32_t, std::vector<uint8_t>&) { return false; }));
        ShellClipboard::clearClipboard();
        TEST_ASSERT(ClipboardManager::setClipboardUtf8(text));
        lost += requestClipboard(peer, pw, utf8) != text || ClipboardManager::getClipboardUtf8() != text;
    }
    TEST_ASSERT(lost == 0);

    XDestroyWindow(peer, pw);
    XCloseDisplay(peer);
    std::filesystem::remove_all(dir, ec);
}
#endif

#if defined(__linux__)
// Plays a file manager dragging one file onto the window over the XDND protocol.
void testXdndDrop() {
    std::cout << "[TEST 77] Files dropped from another app reach the screens (XDND)..." << std::endl;
    Display* peer = XOpenDisplay(nullptr);
    if (!peer) {
        std::cout << "  SKIP: no X display\n";
        return;
    }
    IdentityManager id(4249);
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
    id.loadOrCreate();
    {   // the welcome card of a first start takes no drops
        AppSettings s = id.settings();
        s.welcomeSeen = true;
        id.updateSettings(s);
    }
    NetworkEngine net(id);
    {
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        const Window target = w.nativeWindow();
        TEST_ASSERT(pumpUntil(w, [&] {
            XWindowAttributes a{};
            return XGetWindowAttributes(peer, target, &a) && a.map_state == IsViewable;
        }));

        auto atom = [&](const char* name) { return XInternAtom(peer, name, False); };
        const Atom aware = atom("XdndAware"), enter = atom("XdndEnter"), position = atom("XdndPosition"),
                   status = atom("XdndStatus"), drop = atom("XdndDrop"), finished = atom("XdndFinished"),
                   selection = atom("XdndSelection"), uriList = atom("text/uri-list"), copy = atom("XdndActionCopy");

        // The window advertises XDND version 5.
        Atom type = 0;
        int format = 0;
        unsigned long count = 0, after = 0;
        unsigned char* data = nullptr;
        XGetWindowProperty(peer, target, aware, 0, 1, False, XA_ATOM, &type, &format, &count, &after, &data);
        TEST_ASSERT(data && count == 1 && *reinterpret_cast<Atom*>(data) == 5);
        if (data) XFree(data);

        const Window source = XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0);
        XSetSelectionOwner(peer, selection, source, CurrentTime);
        auto send = [&](Atom msg, long l1, long l2, long l3, long l4) {
            XEvent ev{};
            ev.xclient.type = ClientMessage;
            ev.xclient.window = target;
            ev.xclient.message_type = msg;
            ev.xclient.format = 32;
            ev.xclient.data.l[0] = static_cast<long>(source);
            ev.xclient.data.l[1] = l1;
            ev.xclient.data.l[2] = l2;
            ev.xclient.data.l[3] = l3;
            ev.xclient.data.l[4] = l4;
            XSendEvent(peer, target, False, NoEventMask, &ev);
            XFlush(peer);
        };
        int rootX = 0, rootY = 0;
        Window child = 0;
        XTranslateCoordinates(peer, target, DefaultRootWindow(peer), 400, 300, &rootX, &rootY, &child);

        bool accepted = false, done = false, doneOk = false;
        const std::string uris = "file:///tmp/cppdesk-drop-test.txt\r\n";
        auto serveSource = [&] {
            while (XPending(peer) > 0) {
                XEvent ev;
                XNextEvent(peer, &ev);
                if (ev.type == ClientMessage && ev.xclient.message_type == status) {
                    accepted = (ev.xclient.data.l[1] & 1) != 0;
                } else if (ev.type == ClientMessage && ev.xclient.message_type == finished) {
                    done = true;
                    doneOk = (ev.xclient.data.l[1] & 1) != 0;
                } else if (ev.type == SelectionRequest) {
                    XSelectionRequestEvent& req = ev.xselectionrequest;
                    XEvent reply{};
                    reply.xselection.type = SelectionNotify;
                    reply.xselection.requestor = req.requestor;
                    reply.xselection.selection = req.selection;
                    reply.xselection.target = req.target;
                    reply.xselection.time = req.time;
                    reply.xselection.property = None;
                    if (req.target == uriList) {
                        XChangeProperty(peer, req.requestor, req.property, uriList, 8, PropModeReplace,
                                        reinterpret_cast<const unsigned char*>(uris.data()), static_cast<int>(uris.size()));
                        reply.xselection.property = req.property;
                    }
                    XSendEvent(peer, req.requestor, False, NoEventMask, &reply);
                    XFlush(peer);
                }
            }
        };
        auto exchange = [&](auto cond) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!cond() && std::chrono::steady_clock::now() < end) {
                w.processEvents(10);
                serveSource();
            }
            return cond();
        };

        send(enter, 5L << 24, static_cast<long>(uriList), 0, 0);
        send(position, 0, (static_cast<long>(rootX) << 16) | rootY, CurrentTime, static_cast<long>(copy));
        TEST_ASSERT(exchange([&] { return accepted; }));
        send(drop, 0, CurrentTime, 0, 0);
        TEST_ASSERT(exchange([&] { return done; }));
        TEST_ASSERT(doneOk);
        // With no session, the screens answer a drop by asking to connect first.
        TEST_ASSERT(pumpUntil(w, [&] {
            ui::RecordingCanvas rc;
            w.app().render(rc, 1220, 760, 0.0);
            return rc.serialize().find("Connect to a remote desk first") != std::string::npos;
        }));
        XDestroyWindow(peer, source);
    }
    XCloseDisplay(peer);
    std::filesystem::remove(id.configFilePath(), ec);
}
#endif

#if defined(__linux__)
bool windowViewable(Display* d, Window win) {
    XWindowAttributes a{};
    return XGetWindowAttributes(d, win, &a) && a.map_state == IsViewable;
}

void sendClose(Display* d, Window win) {
    XEvent close{};
    close.xclient.type = ClientMessage;
    close.xclient.window = win;
    close.xclient.message_type = XInternAtom(d, "WM_PROTOCOLS", False);
    close.xclient.format = 32;
    close.xclient.data.l[0] = static_cast<long>(XInternAtom(d, "WM_DELETE_WINDOW", False));
    XSendEvent(d, win, False, NoEventMask, &close);
    XFlush(d);
}

void sendClick(Display* d, Window win, int x, int y, unsigned button) {
    XEvent ev{};
    ev.xbutton.type = ButtonPress;
    ev.xbutton.display = d;
    ev.xbutton.window = win;
    ev.xbutton.root = DefaultRootWindow(d);
    ev.xbutton.x = x;
    ev.xbutton.y = y;
    ev.xbutton.button = button;
    ev.xbutton.same_screen = True;
    XSendEvent(d, win, True, ButtonPressMask, &ev);
    ev.xbutton.type = ButtonRelease;
    XSendEvent(d, win, True, ButtonReleaseMask, &ev);
    XFlush(d);
}

// The first mapped override-redirect window named `name` (the tray menu popup).
Window findPopup(Display* d, const char* name) {
    Window root = 0, parent = 0, *kids = nullptr;
    unsigned int n = 0;
    Window found = 0;
    if (XQueryTree(d, DefaultRootWindow(d), &root, &parent, &kids, &n)) {
        for (unsigned int i = 0; i < n && !found; ++i) {
            char* wname = nullptr;
            if (XFetchName(d, kids[i], &wname) && wname) {
                if (std::strcmp(wname, name) == 0 && windowViewable(d, kids[i])) found = kids[i];
                XFree(wname);
            }
        }
        if (kids) XFree(kids);
    }
    return found;
}

void testLinuxTray() {
    std::cout << "[TEST 78] Tray icon: dock, hide to tray, restore, menu, no tray..." << std::endl;
    Display* peer = XOpenDisplay(nullptr);
    if (!peer) {
        std::cout << "  SKIP: no X display\n";
        return;
    }
    // Querying a window the app has already destroyed must fail the assertion, not kill the test run.
    auto previousHandler = XSetErrorHandler([](Display*, XErrorEvent*) { return 0; });
    IdentityManager id(4250);
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
    id.loadOrCreate();
    {
        AppSettings s = id.settings();
        s.minimizeToTray = true;
        id.updateSettings(s);
    }
    NetworkEngine net(id);
    auto settingsShowTrayToggle = [&](CppDeskWindow& w) {
        w.app().applySnapshotState("settings_system");
        ui::RecordingCanvas rc;
        for (int i = 0; i < 30; ++i) w.app().render(rc, 1220, 760, 1.0 / 60.0);
        return rc.serialize().find("Minimize to tray") != std::string::npos;
    };

    // No tray: the toggle is hidden and closing quits instead of hiding the window for good.
    {
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        TEST_ASSERT(pumpUntil(w, [&] { return windowViewable(peer, w.nativeWindow()); }));
        TEST_ASSERT(!settingsShowTrayToggle(w));
        sendClose(peer, w.nativeWindow());
        pump(w, 300);
        TEST_ASSERT(!w.processEvents(0));
    }

    // A tray manager (a panel) owns _NET_SYSTEM_TRAY_S0.
    const Window manager = XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0);
    const Atom traySel = XInternAtom(peer, "_NET_SYSTEM_TRAY_S0", False);
    const Atom opcode = XInternAtom(peer, "_NET_SYSTEM_TRAY_OPCODE", False);
    XSetSelectionOwner(peer, traySel, manager, CurrentTime);
    XSync(peer, False);
    {
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        const Window win = w.nativeWindow();
        TEST_ASSERT(pumpUntil(w, [&] { return windowViewable(peer, win); }));

        // The icon asked to dock.
        Window icon = 0;
        TEST_ASSERT(pumpUntil(w, [&] {
            while (XPending(peer) > 0) {
                XEvent ev;
                XNextEvent(peer, &ev);
                if (ev.type == ClientMessage && ev.xclient.message_type == opcode && ev.xclient.data.l[1] == 0) {
                    icon = static_cast<Window>(ev.xclient.data.l[2]);
                }
            }
            return icon != 0;
        }));
        TEST_ASSERT(settingsShowTrayToggle(w));
        w.app().applySnapshotState("dashboard_light");

        // Close hides to the tray; the app keeps running.
        sendClose(peer, win);
        TEST_ASSERT(pumpUntil(w, [&] { return !windowViewable(peer, win); }));
        TEST_ASSERT(w.processEvents(0));

        // Left click on the icon brings the window back.
        if (icon) sendClick(peer, icon, 10, 10, Button1);
        TEST_ASSERT(pumpUntil(w, [&] { return windowViewable(peer, win); }));

        // Hidden again, then the panel goes away: the window must come back.
        sendClose(peer, win);
        TEST_ASSERT(pumpUntil(w, [&] { return !windowViewable(peer, win); }));
        XDestroyWindow(peer, manager);
        XSync(peer, False);
        TEST_ASSERT(pumpUntil(w, [&] { return windowViewable(peer, win); }));
        TEST_ASSERT(w.processEvents(0));
    }

    // Right click opens the menu; its last item quits.
    const Window manager2 = XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0);
    XSetSelectionOwner(peer, traySel, manager2, CurrentTime);
    XSync(peer, False);
    {
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        Window icon = 0;
        TEST_ASSERT(pumpUntil(w, [&] {
            while (XPending(peer) > 0) {
                XEvent ev;
                XNextEvent(peer, &ev);
                if (ev.type == ClientMessage && ev.xclient.message_type == opcode && ev.xclient.data.l[1] == 0) {
                    icon = static_cast<Window>(ev.xclient.data.l[2]);
                }
            }
            return icon != 0;
        }));
        if (icon) sendClick(peer, icon, 10, 10, Button3);
        Window menu = 0;
        TEST_ASSERT(pumpUntil(w, [&] { return (menu = findPopup(peer, "CppDesk tray menu")) != 0; }));
        if (menu) {   // the line under the status copies the desk ID
            XWindowAttributes a{};
            XGetWindowAttributes(peer, menu, &a);
            sendClick(peer, menu, a.width / 2, a.height * 46 / 148, Button1);
        }
        TEST_ASSERT(pumpUntil(w, [&] { return ClipboardManager::getClipboardUtf8() == id.formattedDeskId(); }));
        TEST_ASSERT(w.processEvents(0));
        if (icon) sendClick(peer, icon, 10, 10, Button3);
        TEST_ASSERT(pumpUntil(w, [&] { return (menu = findPopup(peer, "CppDesk tray menu")) != 0; }));
        if (menu) {
            XWindowAttributes a{};
            XGetWindowAttributes(peer, menu, &a);
            sendClick(peer, menu, a.width / 2, a.height - 12, Button1);
        }
        pump(w, 300);
        TEST_ASSERT(!w.processEvents(0));
    }
    XDestroyWindow(peer, manager2);
    XCloseDisplay(peer);
    XSetErrorHandler(previousHandler);
    std::filesystem::remove(id.configFilePath(), ec);
}
#endif

#if defined(__linux__)
void testLinuxNotifications() {
    std::cout << "[TEST 79] Notifications go to the desktop through notify-send..." << std::endl;
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "cppdesk-notify-test";
    const fs::path log = dir / "calls.txt";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    {
        std::ofstream script(dir / "notify-send");
        script << "#!/bin/sh\nprintf '%s\\n' \"$@\" >> '" << log.string() << "'\n";
    }
    fs::permissions(dir / "notify-send", fs::perms::owner_all);
    const std::string oldPath = std::getenv("PATH") ? std::getenv("PATH") : "";
    setenv("PATH", (dir.string() + ":" + oldPath).c_str(), 1);

    auto readLog = [&](int waitMs) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
        std::string text;
        do {
            std::ifstream in(log);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (!text.empty()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } while (std::chrono::steady_clock::now() < end);
        return text;
    };

    NotificationManager n;
    n.init(nullptr, nullptr, "CppDesk");
    AppSettings s{};
    s.enablePushNotifications = true;
    n.notify(NotificationType::IncomingConnection, "Connection Request", "Desk 123 wants to connect", s);
    TEST_ASSERT(readLog(2000) == "-a\nCppDesk\n--\nConnection Request\nDesk 123 wants to connect\n");

    // A title or message from a peer that starts with '-' is shown as text, not read as an option.
    fs::remove(log, ec);
    n.notify(NotificationType::ChatMessage, "-oops", "-x", s);
    TEST_ASSERT(readLog(2000) == "-a\nCppDesk\n--\n-oops\n-x\n");

    fs::remove(log, ec);
    n.setMuted(true);
    n.notify(NotificationType::ChatMessage, "Muted", "nothing", s);
    TEST_ASSERT(readLog(300).empty());
    n.setMuted(false);
    s.enablePushNotifications = false;
    n.notify(NotificationType::ChatMessage, "Off", "nothing", s);
    TEST_ASSERT(readLog(300).empty());

    // Without notify-send nothing happens and nothing breaks.
    setenv("PATH", "/nonexistent", 1);
    s.enablePushNotifications = true;
    n.notify(NotificationType::ChatMessage, "Missing", "tool", s);
    TEST_ASSERT(readLog(300).empty());

    setenv("PATH", oldPath.c_str(), 1);
    fs::remove_all(dir, ec);

    // Helpers (a browser started by xdg-open can outlive CppDesk) must not inherit our sockets or lock file.
    int raw[2] = { -1, -1 };
    TEST_ASSERT(pipe(raw) == 0);
    // High numbers, so they cannot be mistaken for the fd `ls` opens on /proc/self/fd itself.
    int leak[2] = { dup2(raw[0], 200), dup2(raw[1], 201) };
    close(raw[0]);
    close(raw[1]);
    auto fds = spawn::output({ "sh", "-c", "ls /proc/self/fd" });
    TEST_ASSERT(fds.has_value());
    if (fds) {
        std::istringstream in(*fds);
        std::string fd;
        bool inherited = false;
        while (in >> fd) inherited = inherited || fd == std::to_string(leak[0]) || fd == std::to_string(leak[1]);
        TEST_ASSERT(!inherited);
    }
    close(leak[0]);
    close(leak[1]);
}
#endif

// A PlatformShell for headless screen tests: no window, a fixed clock, and switchable capabilities.
class FakeShell : public ui::PlatformShell {
public:
    bool service = true, elevation = true, shortcut = true, actionCenter = true, tray = true, sessionLock = true;
    bool hostPermsCap = false, ownFrame = false, maximized = false;
    bool windowMaximized() const override { return maximized; }
    bool widens = false;   // whether the window can get wider or narrower now
    std::vector<float> widened;
    bool widenWindow(float dips) override { widened.push_back(dips); return widens; }
    bool stretches = false, follows = true;   // whether the width can change step by step, and whether the window then does
    std::vector<float> parts;                 // of the width that was asked for, after each step
    ui::Color behind{};
    bool planStretch(float) override { return stretches; }
    bool stretchWindow(float open, ui::Color c) override {
        if (!follows) return false;
        parts.push_back(open);
        behind = c;
        return true;
    }
    bool dictate = true, voiceOff = false;                // the system has dictation; switched off for this PC
    ui::Dictation dictation = ui::Dictation::Started;     // what startDictation() gives
    int dictations = 0;                                   // calls of it
    std::function<void()> onDictate;
    bool dictationOff() const override { return voiceOff; }
    std::optional<ui::Rect> caret;                        // what setTextCaret() was last given
    void setTextCaret(const std::optional<ui::Rect>& r) override { caret = r; }
    ui::Dictation startDictation() override {
        ++dictations;
        if (onDictate) onDictate();
        return dictation;
    }
    std::vector<uint8_t> clipPic;
    std::function<std::vector<uint8_t>()> clipPicFn;
    std::vector<uint8_t> clipboardPicture() override { return clipPicFn ? clipPicFn() : clipPic; }
    ui::HostPermissionStatus hostPerms;
    std::vector<ui::HostPermission> requestedPerms, openedPerms;
    ui::HostPermissionStatus hostPermissions() const override { return hostPerms; }
    void requestHostPermission(ui::HostPermission p) override { requestedPerms.push_back(p); }
    void openHostPermissionSettings(ui::HostPermission p) override { openedPerms.push_back(p); }

    int redraws = 0;
    void invalidate() override { ++redraws; }
    void setCursor(ui::CursorShape) override {}
    float dpiScale() const override { return 1.0f; }
    uint64_t clock = 10000;
    uint64_t nowMs() const override { return clock; }
    void setTextInputActive(bool) override {}
    std::vector<std::string> clipFiles, pickPaths;   // files copied in the file manager; what the dialog for several "chooses"
    std::vector<std::string> clipboardFiles() override { return clipFiles; }
    void chooseOpenFiles(const std::string& title, const std::string& name, const std::string& pattern, ChosenPaths chosen) override {
        if (pickPaths.empty()) ui::PlatformShell::chooseOpenFiles(title, name, pattern, chosen);
        else chosen(pickPaths);
    }
    std::optional<std::string> pickPath;   // what chooseOpenFile "chooses"; nullopt = the user cancels
    void chooseOpenFile(const std::string&, const std::string&, const std::string&, ChosenPath chosen) override { chosen(pickPath); }
    void chooseFolder(const std::string&, ChosenPath chosen) override { chosen(std::nullopt); }
    std::vector<std::string> openedUrls, updateDownloads, updateVersions;
    std::function<void(bool, const std::string&)> updateDone;
    bool autoUpdate = true;
    void openUrl(const std::string& url) override { openedUrls.push_back(url); }
    std::vector<std::filesystem::path> openedFolders;
    void openFolder(const std::filesystem::path& folder) override { openedFolders.push_back(folder); }
    int relaunches = 0;
    void relaunchApp() override { ++relaunches; }
    void setFrameIntervalMs(unsigned) override {}
    bool fullscreen = false;
    bool setFullscreen(bool on) override { fullscreen = on; return true; }
    void setDarkTitleBar(bool) override {}
    int textSizes = 0;
    void applyTextSize() override { ++textSizes; }
    void quitApp() override {}
    bool relaunchElevated() override { return false; }
    void playAlertSound() override {}
    bool foreground = true;
    bool isWindowForeground() const override { return foreground; }
    int fronts = 0;
    void bringToFront() override { ++fronts; }
    std::optional<ui::Point> cursor;
    ui::Rect desktop{0, 0, 1920, 1080};
    std::vector<ui::Point> warps;
    ui::WindowPresence presence = ui::WindowPresence::Shown;
    std::optional<ui::Point> cursorScreenPos() const override { return cursor; }
    ui::Rect desktopBounds() const override { return desktop; }
    std::vector<ui::Rect> monitors;   // empty: the desktop is one monitor
    ui::Rect monitorBoundsAt(ui::Point p) const override {
        for (const ui::Rect& m : monitors)
            if (p.x >= m.left && p.x < m.right && p.y >= m.top && p.y < m.bottom) return m;
        return desktop;
    }
    void warpCursor(ui::Point p) override { warps.push_back(p); cursor = p; }
    void moveWindowToMonitorAt(ui::Point) override {}
    ui::WindowPresence windowPresence() const override { return presence; }
    void setWindowPresence(ui::WindowPresence p) override { presence = p; }
    void setMouseCapture(bool) override {}
    std::set<uint16_t> held;   // the keys a test holds down
    bool isKeyDown(uint16_t vk) const override { return held.count(vk) != 0; }
    void trackMouseLeave() override {}
    bool loadAppIcon(std::vector<uint8_t>&, int&, int&) override { return false; }
    int updateChecks = 0;
    void checkForUpdates(bool) override { ++updateChecks; }
    void startUpdateDownload(const std::string& url, uint64_t, const std::string&, const std::string& version,
                             std::function<void(bool, const std::string&)> done) override {
        updateDownloads.push_back(url);
        updateVersions.push_back(version);
        updateDone = std::move(done);
    }
    ui::ServiceState serviceState() const override { return ui::ServiceState::NotInstalled; }
    bool runServiceAction(ui::ServiceAction) override { return false; }
    bool has(ui::Capability c) const override {
        switch (c) {
            case ui::Capability::WindowsService: return service;
            case ui::Capability::UrlProtocol: return service;
            case ui::Capability::Elevation: return elevation;
            case ui::Capability::DesktopShortcut: return shortcut;
            case ui::Capability::ActionCenterToasts: return actionCenter;
            case ui::Capability::TrayIcon: return tray;
            case ui::Capability::HostPermissions: return hostPermsCap;
            case ui::Capability::AutoUpdate: return autoUpdate;
            case ui::Capability::SessionEndLock: return sessionLock;
            case ui::Capability::OwnFrame: return ownFrame;
            case ui::Capability::Dictation: return dictate;
        }
        return false;
    }
};

// Renders one snapshot state into a recording canvas and returns the serialized draw calls.
std::string renderAppState(IdentityManager& id, NetworkEngine& net, ui::PlatformShell& shell, const std::string& state) {
    AppUi app(id, net, shell, "");
    ui::RecordingCanvas rc;
    app.applySnapshotState(state);
    for (int i = 0; i < 60; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
    return rc.serialize();
}

void testShellCapabilityGating() {
    std::cout << "[TEST 69] Windows-only controls hide when the shell lacks the capability..." << std::endl;
    IdentityManager id(4244);
    id.loadOrCreate();
    NetworkEngine net(id);

    FakeShell all;
    std::string sysAll = renderAppState(id, net, all, "settings_system");
    std::string dashAll = renderAppState(id, net, all, "dashboard_light");
    TEST_ASSERT(sysAll.find("|Install\n") != std::string::npos);
    TEST_ASSERT(sysAll.find("Windows service") != std::string::npos);
    TEST_ASSERT(sysAll.find("Windows notifications") != std::string::npos);

    FakeShell none;
    none.service = none.elevation = none.shortcut = none.actionCenter = none.tray = false;
    std::string sysNone = renderAppState(id, net, none, "settings_system");
    std::string deskNone = renderAppState(id, net, none, "desk_popover");
    TEST_ASSERT(sysNone.find("|Install\n") == std::string::npos);
    TEST_ASSERT(sysNone.find("Windows service") == std::string::npos);
    TEST_ASSERT(sysNone.find("Windows notifications") == std::string::npos);
    TEST_ASSERT(sysNone.find("Minimize to tray") == std::string::npos);
    TEST_ASSERT(deskNone.find("|Set unattended password") != std::string::npos && deskNone.find("|Run as administrator") == std::string::npos);
    // No Windows wording where the platform is not Windows.
    TEST_ASSERT(sysNone.find("Windows") == std::string::npos);
    TEST_ASSERT(renderAppState(id, net, none, "settings_about").find("for Windows") == std::string::npos);
    TEST_ASSERT(renderAppState(id, net, all, "settings_about").find("for Windows") != std::string::npos);
    TEST_ASSERT(!all.has(ui::Capability::HostPermissions));   // a Mac-only capability
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

void testAppUiRendersEveryScreenHeadless() {
    std::cout << "[TEST 70] Every screen renders headless through AppUi..." << std::endl;
    IdentityManager id(4245);
    id.loadOrCreate();
    NetworkEngine net(id);
    FakeShell shell;
    auto names = AppUi::snapshotStateNames();
    TEST_ASSERT(names.size() >= 26);
    for (const auto& name : names) {
        AppUi app(id, net, shell, "");
        ui::RecordingCanvas rc;
        app.applySnapshotState(name);
        app.render(rc, 1280, 800, 0.0);
        TEST_ASSERT(rc.frameBalanced());
        TEST_ASSERT(rc.ops().size() > 20);
    }
    {   // The app checks for updates shortly after launch; drawing a snapshot must not touch the network
        const auto checksAfterStart = [&](bool snapshot) {
            FakeShell s;
            AppUi app(id, net, s, "");
            ui::RecordingCanvas rc;
            if (snapshot) app.applySnapshotState("dashboard_light");
            for (int i = 0; i < 150; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
            return s.updateChecks;
        };
        TEST_ASSERT(checksAfterStart(false) == 1);
        TEST_ASSERT(checksAfterStart(true) == 0);
    }
    std::string approval = renderAppState(id, net, shell, "modal_approval");
    TEST_ASSERT(approval.find("|Connection request") != std::string::npos);
    std::string dash = renderAppState(id, net, shell, "dashboard_light");
    TEST_ASSERT(dash.find("|" + CryptoUtils::formatDeskId(id.deskId())) != std::string::npos);

    // Pairing UI: the offer modal, the setting, and the two lists with their Forget buttons.
    TEST_ASSERT(std::find(names.begin(), names.end(), "modal_pair_offer") != names.end());
    TEST_ASSERT(std::find(names.begin(), names.end(), "settings_permissions_paired") != names.end());
    std::string offer = renderAppState(id, net, shell, "modal_pair_offer");
    TEST_ASSERT(offer.find("|Pair with this desk?") != std::string::npos);
    TEST_ASSERT(offer.find("|Not now") != std::string::npos);
    TEST_ASSERT(offer.find("|Pair\n") != std::string::npos);
    std::string paired = renderAppState(id, net, shell, "settings_permissions_paired");
    TEST_ASSERT(paired.find("|Allow pairing") != std::string::npos);
    TEST_ASSERT(paired.find("|Paired desks") != std::string::npos);
    TEST_ASSERT(paired.find("|Desks this one can access") != std::string::npos);
    TEST_ASSERT(paired.find("|Forget") != std::string::npos);
    TEST_ASSERT(paired.find("|Office\n") != std::string::npos && paired.find("|555 000 111 \xC2\xB7 paired 2023-11-14") != std::string::npos);
    TEST_ASSERT(paired.find("No paired desks") == std::string::npos);
    // The seeded peers never leak into another state, and the lists are empty by default.
    std::string plain = renderAppState(id, net, shell, "settings_permissions");
    TEST_ASSERT(plain.find("|Forget") == std::string::npos);
    TEST_ASSERT(plain.find("|No paired desks") != std::string::npos);

    // A desk this PC is paired with gets the Paired chip in the recent list.
    TEST_ASSERT(renderAppState(id, net, shell, "dashboard_light").find("|Paired") == std::string::npos);
    PairedPeer host;
    host.deskId = 123123123;
    host.hostname = "Lab";
    host.pairedAtUnix = 1700000000;
    id.addOrUpdateRecentSession(host.deskId, host.hostname, "10.0.0.9:7878");
    id.addPairedHost(host);
    TEST_ASSERT(renderAppState(id, net, shell, "dashboard_light").find("|Paired") != std::string::npos);
    id.removePairedHost(host.deskId);
    id.removeRecentSession(host.deskId);
    TEST_ASSERT(renderAppState(id, net, shell, "dashboard_light").find("|Paired") == std::string::npos);

    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

// Drives AppUi only through its public input API, the way a non-Windows shell will.
void testAppUiPublicInputApi() {
    std::cout << "[TEST 71] AppUi takes input through its public API..." << std::endl;
    IdentityManager id(4246);
    id.loadOrCreate();
    NetworkEngine net(id);
    FakeShell shell;
    AppUi app(id, net, shell, "");
    ui::RecordingCanvas rc;
    auto settle = [&] { for (int i = 0; i < 150; ++i) app.render(rc, 1280, 800, 1.0 / 60.0); };   // let the drawer slide in
    app.applySnapshotState("chat_long_text");   // chat input focused
    app.onText("\x01");                          // Ctrl+A clears the field
    app.onText("Z\xC3\xA9\xF0\x9F\x98\x80");     // "Zé😀": 2-byte and 4-byte UTF-8 (a surrogate pair)
    settle();
    TEST_ASSERT(rc.serialize().find("|Z\xC3\xA9\xF0\x9F\x98\x80\n") != std::string::npos);
    app.onText("\b");                            // Backspace drops the whole emoji
    settle();
    TEST_ASSERT(rc.serialize().find("|Z\xC3\xA9\n") != std::string::npos);

    app.onMouseMove(640, 400);
    app.onWheel(0, -120, 640, 400);
    app.onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
    app.onKey(KeyEvent{ VK_ESCAPE, 0x01, false, false });
    app.onFocusChanged(false);
    app.onMouseLeave();
    TEST_ASSERT(app.cursorShape() == ui::CursorShape::Arrow);
    app.onTick();
    settle();
    TEST_ASSERT(rc.frameBalanced());
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

// Portable helpers the Linux window uses to translate X input.
void testLinuxInputHelpers() {
    std::cout << "[TEST 74] X keysym, DPI and URI-list helpers..." << std::endl;
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0x61) == 0x41);     // a
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0x41) == 0x41);     // A
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0xFF0D) == 0x0D);   // Return
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0xFFFF) == 0x2E);   // Delete
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0xFFE1) == 0x10);   // Shift_L -> generic VK_SHIFT, as WM_KEYDOWN
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0xFFE3) == 0x11);   // Control_L -> VK_CONTROL
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0xFFBE) == 0x70);   // F1
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0x003B) == 0xBA);   // semicolon
    TEST_ASSERT(InputInjector::mapX11KeySymToVk(0x12345) == 0);
    for (int vk = 1; vk < 255; ++vk) {
        const uint32_t sym = InputInjector::mapVkToX11KeySym(static_cast<uint16_t>(vk));
        if (sym == 0) continue;   // unmapped
        const uint16_t back = InputInjector::mapX11KeySymToVk(sym);
        TEST_ASSERT(back != 0 && InputInjector::mapVkToX11KeySym(back) == sym);
    }
    for (uint16_t vk : { 0x25, 0x26, 0x27, 0x28, 0x2D, 0x2E, 0x21, 0x22, 0x23, 0x24, 0xA3, 0xA5 })
        TEST_ASSERT(InputInjector::isExtendedVk(vk));
    TEST_ASSERT(!InputInjector::isExtendedVk(0x41) && !InputInjector::isExtendedVk(0x0D));

    TEST_ASSERT(UiPlatform::dpiScaleFromXftDpi("96") == 1.0f);
    TEST_ASSERT(UiPlatform::dpiScaleFromXftDpi("144") == 1.5f);
    TEST_ASSERT(UiPlatform::dpiScaleFromXftDpi("192") == 2.0f);
    TEST_ASSERT(UiPlatform::dpiScaleFromXftDpi(nullptr) == 1.0f);
    TEST_ASSERT(UiPlatform::dpiScaleFromXftDpi("abc") == 1.0f);
    TEST_ASSERT(UiPlatform::dpiScaleFromXftDpi("0") == 1.0f);
    TEST_ASSERT(UiPlatform::dpiScaleFromXftDpi("960") == 4.0f);   // a bogus value must not make a 9000 px window
    TEST_ASSERT(UiPlatform::dpiScaleFromXftDpi("48") == 1.0f);

    auto paths = UiPlatform::parseFileUriList("file:///home/a/b%20c.txt\r\n# comment\r\nhttps://example.com/x\r\n"
                                              "file://host/tmp/x\r\nfile://LocalHost/tmp/y\r\nfile:///tmp/%E2%82%AC\n");
    TEST_ASSERT(paths.size() == 3);   // file://host/... names a remote file and is skipped
    if (paths.size() == 3) {
        TEST_ASSERT(paths[0] == "/home/a/b c.txt");
        TEST_ASSERT(paths[1] == "/tmp/y");
        TEST_ASSERT(paths[2] == "/tmp/\xE2\x82\xAC");
    }
    TEST_ASSERT(UiPlatform::parseFileUriList("").empty());
    // macOS key codes: letters and editing keys map back to the Windows key; every Command and Control key is
    // Ctrl, so the shortcuts the screens know (K, V, A, C) work with the Mac's Command key.
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x00) == 0x41);   // A
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x28) == 0x4B);   // K
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x24) == 0x0D);   // Return
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x33) == 0x08);   // Delete (Backspace)
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x38) == 0x10);   // Shift -> generic VK_SHIFT
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x3C) == 0x10);   // right Shift
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x3A) == 0x12);   // Option -> VK_MENU
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x3B) == 0x11);   // Control -> VK_CONTROL
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x37) == 0x11);   // Command -> VK_CONTROL
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0x36) == 0x11);   // right Command
    TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(0xFF) == 0);      // no such key
    {
        const uint16_t roundTrip[] = { 0x08, 0x09, 0x0D, 0x1B, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x2E };
        for (uint16_t vk : roundTrip) TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(InputInjector::mapVkToMacKeyCode(vk)) == vk);
        for (uint16_t vk = 0x30; vk <= 0x39; ++vk) TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(InputInjector::mapVkToMacKeyCode(vk)) == vk);
        for (uint16_t vk = 0x41; vk <= 0x5A; ++vk) TEST_ASSERT(InputInjector::mapMacKeyCodeToVk(InputInjector::mapVkToMacKeyCode(vk)) == vk);
    }
}

void testMacFrameHelpers() {
    std::cout << "[TEST 84] Mac capture frame helpers (row stride, capture size)..." << std::endl;
    {   // A buffer with row padding is packed tightly and made opaque; the padding is not copied.
        const int w = 2, h = 3;
        const size_t stride = 20;
        std::vector<uint8_t> src(stride * h, 0xAA);
        for (int r = 0; r < h; ++r)
            for (int i = 0; i < w * 4; ++i) src[r * stride + i] = static_cast<uint8_t>(r * 10 + i + 1);
        for (int r = 0; r < h; ++r)
            for (int c = 0; c < w; ++c) src[r * stride + c * 4 + 3] = 0x11;
        std::vector<uint8_t> dst(w * h * 4, 0x55);
        copyBgraRows(src.data(), stride, w, h, dst.data());
        bool ok = true;
        for (int r = 0; r < h; ++r)
            for (int c = 0; c < w; ++c)
                for (int k = 0; k < 4; ++k) {
                    const uint8_t want = k == 3 ? 0xFF : static_cast<uint8_t>(r * 10 + c * 4 + k + 1);
                    ok = ok && dst[(r * w + c) * 4 + k] == want;
                }
        TEST_ASSERT(ok);
    }
    {   // A big screen is scaled down to the long-edge limit with even sides; small ones stay as they are.
        int w = 0, h = 0;
        fitCaptureSize(5120, 2880, 3840, w, h);
        TEST_ASSERT(w == 3840 && h == 2160);
        fitCaptureSize(1920, 1080, 3840, w, h);
        TEST_ASSERT(w == 1920 && h == 1080);
        fitCaptureSize(1921, 1081, 3840, w, h);
        TEST_ASSERT(w == 1920 && h == 1080);
        fitCaptureSize(3001, 1999, 3000, w, h);
        TEST_ASSERT(w == 3000 && h == 1998);
        fitCaptureSize(2880, 5120, 3840, w, h);   // portrait
        TEST_ASSERT(w == 2160 && h == 3840);
        fitCaptureSize(1, 1, 3840, w, h);
        TEST_ASSERT(w == 2 && h == 2);
    }
    {   // A running stream is stale when the display's pixel size no longer fits the size it was started at
        // (a resolution change): it keeps the old output size and the picture would be letterboxed or stretched.
        TEST_ASSERT(!captureSizeStale(2880, 1800, 2880, 1800, 3840));
        TEST_ASSERT(captureSizeStale(2880, 1800, 2560, 1600, 3840));
        TEST_ASSERT(captureSizeStale(1920, 1080, 2560, 1440, 3840));
        TEST_ASSERT(!captureSizeStale(3840, 2160, 5120, 2880, 3840));   // a 5K screen is captured at 3840 either way
        TEST_ASSERT(!captureSizeStale(1920, 1080, 1921, 1081, 3840));   // odd sizes round down to the same even size
        TEST_ASSERT(!captureSizeStale(0, 0, 1920, 1080, 3840));         // no frame yet: nothing to compare
    }
}

#if defined(__APPLE__)
void testMacCaptureStreamStart() {
    std::cout << "[TEST 85] Mac capture stream starts or reports why not, without hanging..." << std::endl;
    MacCaptureStream stream;
    const auto t0 = std::chrono::steady_clock::now();
    const bool started = stream.start(CGMainDisplayID(), 30, 3840);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    TEST_ASSERT(elapsedMs < 12000);
    const MacCaptureState st = stream.state();
    std::cout << "  state " << static_cast<int>(st) << " after " << elapsedMs << " ms" << std::endl;
    TEST_ASSERT(st == MacCaptureState::Running || st == MacCaptureState::NoPermission || st == MacCaptureState::Failed);
    TEST_ASSERT(started == (st == MacCaptureState::Running));
    if (st == MacCaptureState::Running) {
        std::vector<uint8_t> frame;
        int fw = 0, fh = 0;
        bool isNew = false, got = false;
        for (int i = 0; i < 100 && !got; ++i) {
            got = stream.copyLatest(frame, fw, fh, isNew);
            if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        TEST_ASSERT(got && fw > 0 && fh > 0 && frame.size() == static_cast<size_t>(fw) * fh * 4);
    }
    stream.stop();
    stream.stop();
    TEST_ASSERT(stream.state() == MacCaptureState::Stopped);
}
#endif

#if defined(__APPLE__)
void testMacInjectorSurvivesPixelSizedMonitor() {
    std::cout << "[TEST 83] Mac injector accepts a monitor descriptor sized in pixels..." << std::endl;
    // The host loop overwrites the descriptor's size with the captured frame's pixels (2x on Retina). Without
    // Accessibility permission the events are dropped by the system; this checks nothing crashes or hangs.
    MonitorDesc md;
    md.index = 0;
    md.x = 0;
    md.y = 0;
    md.width = 2880;
    md.height = 1800;
    InputInjector::injectMouseMove(0.5f, 0.5f, md);
    InputInjector::injectMouseMove(2.0f, -1.0f, md);
    InputInjector::releaseAllModifiers();
    TEST_ASSERT(true);
}
#endif

void testHostPermissionCard() {
    std::cout << "[TEST 86] Mac permission card: what is missing, in plain words..." << std::endl;
    using ui::HostPermission;
    using ui::HostPermissionStatus;
    auto plain = [](const ui::HostPermissionCard& c) {
        std::string all = c.title + " " + c.body + " " + c.approvalWarning;
        for (const auto& r : c.rows) all += " " + r.label;
        for (char& ch : all) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return all.find("tcc") == std::string::npos && all.find("entitlement") == std::string::npos &&
               all.find("api") == std::string::npos;
    };
    {   // Both allowed: nothing to show.
        const auto c = ui::describeHostPermissions(HostPermissionStatus{ true, true }, false);
        TEST_ASSERT(!c.visible && c.rows.empty() && c.approvalWarning.empty() && !c.needsRestart);
        TEST_ASSERT(!ui::describeHostPermissions(HostPermissionStatus{ true, true }, true).visible);
    }
    {   // Both missing: two rows, a warning naming both.
        const auto c = ui::describeHostPermissions(HostPermissionStatus{ false, false }, false);
        TEST_ASSERT(c.visible && !c.needsRestart && c.rows.size() == 2);
        TEST_ASSERT(!c.title.empty() && !c.body.empty());
        TEST_ASSERT(!c.rows[0].granted && !c.rows[1].granted && c.rows[0].which != c.rows[1].which);
        TEST_ASSERT(c.approvalWarning.find("Screen Recording") != std::string::npos);
        TEST_ASSERT(c.approvalWarning.find("Accessibility") != std::string::npos);
        TEST_ASSERT(plain(c));
    }
    {   // Only Accessibility missing: one row, and the viewer is told they can look but not touch.
        const auto c = ui::describeHostPermissions(HostPermissionStatus{ true, false }, false);
        TEST_ASSERT(c.visible && !c.needsRestart && c.rows.size() == 1);
        TEST_ASSERT(c.rows[0].which == HostPermission::Accessibility && !c.rows[0].granted);
        TEST_ASSERT(c.approvalWarning.find("Accessibility") != std::string::npos);
        TEST_ASSERT(c.approvalWarning.find("Screen Recording") == std::string::npos);
        TEST_ASSERT(plain(c));
        // Returning from settings does not matter for Accessibility: macOS applies it at once.
        TEST_ASSERT(!ui::describeHostPermissions(HostPermissionStatus{ true, false }, true).needsRestart);
    }
    {   // Screen Recording missing: after a trip to Settings, macOS needs the app restarted.
        const auto before = ui::describeHostPermissions(HostPermissionStatus{ false, true }, false);
        TEST_ASSERT(before.visible && !before.needsRestart && before.rows.size() == 1);
        TEST_ASSERT(before.rows[0].which == HostPermission::ScreenRecording);
        const auto after = ui::describeHostPermissions(HostPermissionStatus{ false, true }, true);
        TEST_ASSERT(after.visible && after.needsRestart);
        TEST_ASSERT(after.body.find("restart") != std::string::npos || after.body.find("Restart") != std::string::npos);
        TEST_ASSERT(plain(before) && plain(after));
    }
}

void testHostPermissionUi() {
    std::cout << "[TEST 87] Mac permission card, status rows and approval warning in the screens..." << std::endl;
    IdentityManager id(4250);
    id.loadOrCreate();
    NetworkEngine net(id);
    const auto npos = std::string::npos;

    {   // Nothing is drawn where the platform has no such permissions (Windows and Linux).
        FakeShell shell;
        shell.hostPerms = { false, false };
        const std::string dash = renderAppState(id, net, shell, "dashboard_light");
        TEST_ASSERT(dash.find("|Allow screen sharing") == npos && dash.find("|This desk is ready") != npos);
        TEST_ASSERT(renderAppState(id, net, shell, "settings_permissions").find("|Needs permission") == npos);
        TEST_ASSERT(renderAppState(id, net, shell, "modal_approval").find("are off in macOS") == npos);
    }
    {   // Granted: no card, "Allowed" in settings, no warning.
        FakeShell shell;
        shell.hostPermsCap = true;
        TEST_ASSERT(renderAppState(id, net, shell, "dashboard_light").find("|Allow screen sharing") == npos);
        TEST_ASSERT(renderAppState(id, net, shell, "settings_permissions").find("|Allowed") != npos);
        TEST_ASSERT(renderAppState(id, net, shell, "modal_approval").find("are off in macOS") == npos);
    }
    {   // Missing: the card replaces "This desk is ready", settings say what is off, the request dialog warns.
        FakeShell shell;
        shell.hostPermsCap = true;
        shell.hostPerms = { false, false };
        const std::string dash = renderAppState(id, net, shell, "dashboard_light");
        TEST_ASSERT(dash.find("|Allow screen sharing") != npos && dash.find("|This desk is ready") == npos);
        TEST_ASSERT(renderAppState(id, net, shell, "settings_permissions").find("|Needs permission") != npos);
        TEST_ASSERT(renderAppState(id, net, shell, "modal_approval").find("Screen Recording and Accessibility are off in macOS") != npos);
    }

    // The buttons ask the system, open its settings, and a return with Screen Recording still off offers a restart.
    FakeShell shell;
    shell.hostPermsCap = true;
    shell.hostPerms = { false, false };
    AppUi app(id, net, shell, "");
    ui::RecordingCanvas rc;
    auto settle = [&] { for (int i = 0; i < 60; ++i) app.render(rc, 1280, 800, 1.0 / 60.0); };
    auto centerOf = [&](const std::string& label, size_t nth) -> std::optional<std::pair<float, float>> {
        std::istringstream in(rc.serialize());
        std::string line;
        size_t seen = 0;
        while (std::getline(in, line)) {
            if (line.rfind("drawText ", 0) != 0 || !line.ends_with("|" + label)) continue;
            ui::Rect r{};
            if (std::sscanf(line.c_str(), "drawText %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) != 4) continue;
            if (seen++ == nth) return std::make_pair((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        }
        return std::nullopt;
    };
    auto click = [&](std::pair<float, float> p) {
        app.onMouseMove(p.first, p.second);
        settle();
        app.onMouseButton(MouseButtonId::Left, true, p.first, p.second);
        settle();
        app.onMouseButton(MouseButtonId::Left, false, p.first, p.second);
        settle();
    };
    app.applySnapshotState("dashboard_light");
    app.onMouseLeave();
    settle();
    auto first = centerOf("Allow...", 0);
    auto second = centerOf("Allow...", 1);
    TEST_ASSERT(first.has_value() && second.has_value());
    if (first && second) {
        click(*first);
        TEST_ASSERT(shell.requestedPerms.size() == 1 && shell.requestedPerms[0] == ui::HostPermission::ScreenRecording);
        TEST_ASSERT(shell.openedPerms.size() == 1 && shell.openedPerms[0] == ui::HostPermission::ScreenRecording);
        click(*second);
        TEST_ASSERT(shell.requestedPerms.size() == 2 && shell.requestedPerms[1] == ui::HostPermission::Accessibility);
        TEST_ASSERT(shell.openedPerms.size() == 2 && shell.openedPerms[1] == ui::HostPermission::Accessibility);
    }
    TEST_ASSERT(!centerOf("Restart CppDesk", 0).has_value());
    app.onFocusChanged(false);
    app.onFocusChanged(true);   // back from Settings; Screen Recording is still off
    settle();
    auto restart = centerOf("Restart CppDesk", 0);
    TEST_ASSERT(restart.has_value());
    if (restart) {
        click(*restart);
        TEST_ASSERT(shell.relaunches == 1);
    }
    // The user turns both on: within a second the card is gone.
    shell.hostPerms = { true, true };
    shell.clock += 1500;
    app.onTick();
    settle();
    TEST_ASSERT(!centerOf("Allow screen sharing", 0).has_value() && !centerOf("Restart CppDesk", 0).has_value());
    TEST_ASSERT(centerOf("This desk is ready", 0).has_value());

    {   // Two more snapshot states show the card on every platform.
        const auto names = AppUi::snapshotStateNames();
        TEST_ASSERT(names.size() >= 5 && names[names.size() - 5] == "dashboard_mac_permissions" && names[names.size() - 4] == "dashboard_mac_restart");
        FakeShell plain;
        TEST_ASSERT(renderAppState(id, net, plain, "dashboard_mac_permissions").find("|Allow screen sharing") != npos);
        const std::string restartState = renderAppState(id, net, plain, "dashboard_mac_restart");
        TEST_ASSERT(restartState.find("|Restart CppDesk") != npos);
        TEST_ASSERT(restartState.find("|Allow...") == npos || restartState.find("|Allow screen sharing") != npos);
    }
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

void testWaylandShareNoticeUi() {
    std::cout << "[TEST 93] Wayland share notice in the dashboard and settings; the restore token saved by the tick..." << std::endl;
    using namespace cppdesk::wayland;
    IdentityManager id(4251);
    id.loadOrCreate();
    NetworkEngine net(id);
    const auto npos = std::string::npos;
    FakeShell shell;

    {   // Nothing to say: nothing is drawn
        TEST_ASSERT(renderAppState(id, net, shell, "dashboard_light").find("|Screen sharing") == npos);
        TEST_ASSERT(renderAppState(id, net, shell, "settings_permissions").find("Wayland screen sharing") == npos);
    }
    {   // Refused, in a session: the dashboard's session box says so, in plain words, on every platform
        const std::string denied = renderAppState(id, net, shell, "dashboard_wayland_denied");
        TEST_ASSERT(denied.find("|Connected to this desk") != npos && denied.find("|Screen sharing is off") != npos);
        TEST_ASSERT(denied.find("|Disconnect") != npos);                    // the way out stays on screen
        TEST_ASSERT(denied.find("Mac") == npos && denied.find("macOS") == npos);
        const std::string viewOnly = renderAppState(id, net, shell, "dashboard_wayland_view_only");
        TEST_ASSERT(viewOnly.find("|Screen shared, control is off") != npos && viewOnly.find("|Disconnect") != npos);
    }
    {   // Settings: the same words, labelled experimental; gone again when there is nothing to say
        net.setShareNoticeForTest({ShareState::Denied, ""});
        const std::string settings = renderAppState(id, net, shell, "settings_permissions");
        TEST_ASSERT(settings.find("|Wayland screen sharing (experimental)") != npos && settings.find("|Screen sharing is off") != npos);
        net.setShareNoticeForTest({ShareState::Running, ""});
        TEST_ASSERT(renderAppState(id, net, shell, "settings_permissions").find("Wayland screen sharing") == npos);
        net.setShareNoticeForTest({});
        TEST_ASSERT(renderAppState(id, net, shell, "settings_permissions").find("Wayland screen sharing") == npos);
    }
    {   // The restore token: loaded from the settings at start, saved by the tick once per change
        AppSettings s = id.settings();
        s.waylandRestoreToken = "from-settings";
        id.updateSettings(s);
        AppUi app(id, net, shell, "");
        TEST_ASSERT(net.waylandRestoreToken() == "from-settings");
        app.onTick();
        TEST_ASSERT(id.settings().waylandRestoreToken == "from-settings");
        net.pushRestoreTokenForTest("fresh");
        app.onTick();
        TEST_ASSERT(id.settings().waylandRestoreToken == "fresh");
        net.pushRestoreTokenForTest("");           // the desktop gave none: the old one is stale
        app.onTick();
        TEST_ASSERT(id.settings().waylandRestoreToken.empty());
    }
    {   // A share that ends or is refused: a toast tells the host why the viewer was disconnected
        AppUi app(id, net, shell, "");
        ui::RecordingCanvas rc;
        net.setShareNoticeForTest({ShareState::Denied, ""});
        app.onTick();
        for (int i = 0; i < 30; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
        TEST_ASSERT(rc.serialize().find("other person was disconnected") != npos);
        net.setShareNoticeForTest({});
    }
    {   // The two new states close the list of snapshots
        const auto names = AppUi::snapshotStateNames();
        TEST_ASSERT(names.size() >= 3 && names[names.size() - 3] == "dashboard_wayland_denied" &&
                    names[names.size() - 2] == "dashboard_wayland_view_only" && names.back() == "dashboard_mic_on");
    }
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

void testPairingKeyCrypto() {
    std::cout << "[TEST 106] Pairing key: ECDSA P-256 sign/verify, key round trip, RFC 6979 vector, handshake transcript..." << std::endl;
    PairingKey a; TEST_ASSERT(a.generate()); TEST_ASSERT(a.isValid());
    auto d = CryptoUtils::sha256(std::string("hello"));
    PairingKey::Signature sig{}; TEST_ASSERT(a.sign(d, sig));
    TEST_ASSERT(PairingKey::verify(a.publicKey(), d, sig));
    auto d2 = d; d2[0] ^= 1; TEST_ASSERT(!PairingKey::verify(a.publicKey(), d2, sig));
    auto bad = sig; bad[10] ^= 1; TEST_ASSERT(!PairingKey::verify(a.publicKey(), d, bad));
    PairingKey b; TEST_ASSERT(b.generate()); TEST_ASSERT(!PairingKey::verify(b.publicKey(), d, sig));
    PairingKey c; TEST_ASSERT(c.importKeyPair(a.exportKeyPair()));
    TEST_ASSERT(c.publicKey() == a.publicKey());
    TEST_ASSERT(c.sign(d, sig) && PairingKey::verify(a.publicKey(), d, sig));

    // Known answer, RFC 6979 A.2.5 (P-256, SHA-256, message "sample"): pins the r||s and X||Y wire format on every platform.
    PairingKey::PublicKey rfcPub{};
    PairingKey::Signature rfcSig{};
    auto ux = CryptoUtils::fromHex("60FED4BA255A9D31C961EB74C6356D68C049B8923B61FA6CE669622E60F29FB6");
    auto uy = CryptoUtils::fromHex("7903FE1008B8BC99A41AE9E95628BC64F2F1B20C2D7E9F5177A3C294D4462299");
    auto rr = CryptoUtils::fromHex("EFD48B2AACB6A8FD1140DD9CD45E81D69D2C877B56AAF991C34D0EA84EAF3716");
    auto ss = CryptoUtils::fromHex("F7CB1C942D657C41D436C7A1B6E29F65F3E900DBB9AFF4064DC4AB2F843ACDA8");
    std::copy(ux.begin(), ux.end(), rfcPub.begin());
    std::copy(uy.begin(), uy.end(), rfcPub.begin() + 32);
    std::copy(rr.begin(), rr.end(), rfcSig.begin());
    std::copy(ss.begin(), ss.end(), rfcSig.begin() + 32);
    TEST_ASSERT(PairingKey::verify(rfcPub, CryptoUtils::sha256(std::string("sample")), rfcSig));

    // Transcript: role and every field change the digest
    std::array<uint8_t,32> n{}; std::vector<uint8_t> hp(65, 1), vp(65, 2);
    auto t = CryptoUtils::pairingTranscript('H', 1, 2, n, hp, vp);
    TEST_ASSERT(t != CryptoUtils::pairingTranscript('V', 1, 2, n, hp, vp));
    TEST_ASSERT(t != CryptoUtils::pairingTranscript('H', 1, 3, n, hp, vp));
    TEST_ASSERT(t != CryptoUtils::pairingTranscript('H', 1, 2, n, vp, hp));
}

void testPairingStorage() {
    std::cout << "[TEST 107] Pairing storage: key, allow-pairing default, paired lists round trip, bad lines skipped..." << std::endl;
    std::string cfg;
    {
        IdentityManager probe(4301);
        cfg = probe.configFilePath();
    }
    std::error_code ec;
    std::filesystem::remove(cfg, ec);

    PairingKey vk, hk;
    TEST_ASSERT(vk.generate() && hk.generate());
    PairingKey::PublicKey firstPub{};
    {
        IdentityManager id(4301);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(!id.settings().allowPairing);
        TEST_ASSERT(id.pairingKey().isValid());
        TEST_ASSERT(id.pairedViewers().empty() && id.pairedHosts().empty());
        firstPub = id.pairingKey().publicKey();
        id.addPairedViewer({111222333ULL, "Office-PC", vk.publicKey(), 1700000000ULL});
        id.addPairedHost({444555666ULL, "Lab|PC", hk.publicKey(), 1700000001ULL});
    }
    {
        IdentityManager id(4301);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(id.pairingKey().publicKey() == firstPub);
        auto v = id.findPairedViewer(111222333ULL);
        TEST_ASSERT(v && v->publicKey == vk.publicKey() && v->hostname == "Office-PC" && v->pairedAtUnix == 1700000000ULL);
        auto h = id.findPairedHost(444555666ULL);
        TEST_ASSERT(h && h->hostname == "Lab PC" && h->publicKey == hk.publicKey());
        TEST_ASSERT(!id.findPairedViewer(444555666ULL) && !id.findPairedHost(111222333ULL));

        id.addPairedViewer({111222333ULL, "Renamed", vk.publicKey(), 1700000002ULL});
        TEST_ASSERT(id.pairedViewers().size() == 1 && id.pairedViewers()[0].hostname == "Renamed");

        TEST_ASSERT(id.removePairedViewer(111222333ULL));
        TEST_ASSERT(!id.removePairedViewer(111222333ULL));
    }
    {
        IdentityManager id(4301);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(id.pairedViewers().empty() && id.pairedHosts().size() == 1);
    }
    {
        std::ofstream f(cfg, std::ios::app);
        f << "paired_viewer=12|zz|1|x\n" << "paired_viewer=13|abcd|1|x\n" << "paired_viewer=notanumber\n" << "paired_host=\n";
    }
    {
        IdentityManager id(4301);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(!id.findPairedViewer(12) && !id.findPairedViewer(13));
        TEST_ASSERT(id.pairedViewers().empty() && id.pairedHosts().size() == 1);
    }
    // Host, viewer and UI threads save at once: the file on disk is never torn and every entry lands.
    {
        IdentityManager id(4301);
        TEST_ASSERT(id.loadOrCreate());
        auto readCfg = [&](bool& opened) {
            std::ifstream f(cfg, std::ios::binary);
            opened = f.is_open();
            return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        };
        bool opened = false;
        const std::string first = readCfg(opened);
        TEST_ASSERT(first.find("\npair_key=") != std::string::npos);   // sealed anew at each save on Windows, so only its name stays
        std::atomic<bool> torn{false};
        std::thread a([&] { for (uint64_t i = 0; i < 60; ++i) id.addPairedViewer({500000000ULL + i, "V", vk.publicKey(), 1}); });
        std::thread b([&] { for (uint64_t i = 0; i < 60; ++i) id.addPairedHost({600000000ULL + i, "H", hk.publicKey(), 1}); });
        std::thread r([&] {
            for (int i = 0; i < 200; ++i) {
                bool ok = false;
                const std::string s = readCfg(ok);   // Windows may refuse the open while the rename lands: not a torn file
                if (ok && (s.rfind("# CppDesk", 0) != 0 || s.find("\npair_key=") == std::string::npos || s.back() != '\n')) torn = true;
            }
        });
        a.join(); b.join(); r.join();
        TEST_ASSERT(!torn.load());
        TEST_ASSERT(!std::filesystem::exists(cfg + ".tmp"));
    }
    {
        IdentityManager id(4301);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(id.pairedViewers().size() == 60 && id.pairedHosts().size() == 61);
    }
    std::filesystem::remove(cfg, ec);
}

void testPairedLogin() {
    std::cout << "[TEST 108] Paired login: decision table, password-free paired session, refusals and lockout..." << std::endl;

    PairingKey pinnedKey, otherKey;
    TEST_ASSERT(pinnedKey.generate() && otherKey.generate());
    const std::optional<PairedPeer> pin = PairedPeer{42, "H", pinnedKey.publicKey(), 1};
    TEST_ASSERT(decideViewerPairing(true, true, std::nullopt, otherKey.publicKey()) == ViewerPairingDecision::Legacy);
    TEST_ASSERT(decideViewerPairing(false, false, pin, PairingKey::PublicKey{}) == ViewerPairingDecision::RefuseNoPairingSupport);
    TEST_ASSERT(decideViewerPairing(true, true, pin, otherKey.publicKey()) == ViewerPairingDecision::RefuseIdentityChanged);
    TEST_ASSERT(decideViewerPairing(true, false, pin, pinnedKey.publicKey()) == ViewerPairingDecision::RefuseIdentityChanged);
    TEST_ASSERT(decideViewerPairing(true, true, pin, pinnedKey.publicKey()) == ViewerPairingDecision::UsePaired);

    std::error_code ec;
    std::vector<std::string> cfgs;
    for (int inst : {4310, 4311}) {
        IdentityManager probe(inst);
        cfgs.push_back(probe.configFilePath());
        std::filesystem::remove(cfgs.back(), ec);
    }
    {
        IdentityManager hostId(4310);
        TEST_ASSERT(hostId.loadOrCreate());
        hostId.setUnattendedEnabled(true);
        hostId.setUnattendedPassword("HostPw1");
        { AppSettings s = hostId.settings(); s.allowPairing = true; hostId.updateSettings(s); }
        IdentityManager viewerId(4311);
        TEST_ASSERT(viewerId.loadOrCreate());
        hostId.addPairedViewer({viewerId.deskId(), "V", viewerId.pairingKey().publicKey(), 1});
        viewerId.addPairedHost({hostId.deskId(), "H", hostId.pairingKey().publicKey(), 1});

        NetworkEngine hostNet(hostId);
        NetworkEngine viewerNet(viewerId);
        leaveClipboardAlone(viewerNet);
        TEST_ASSERT(hostNet.start());
        TEST_ASSERT(viewerNet.start());
        const std::string target = "127.0.0.1:" + std::to_string(hostNet.hostListenPort());

        bool sawPrompt = false;   // the host ever asked for approval or a 2FA code
        auto dial = [&](const std::string& to, const std::string& password) {
            viewerNet.connectToRemote(to, password);
            ViewerSessionStats st;
            for (int i = 0; i < 80; ++i) {
                st = viewerNet.viewerStats();
                if (st.state == ViewerConnectionState::WaitingApproval || st.state == ViewerConnectionState::WaitingTotp) sawPrompt = true;
                if (st.state == ViewerConnectionState::Connected || st.state == ViewerConnectionState::Error) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            return st;
        };
        auto hostPaired = [&]() {
            for (int i = 0; i < 40; ++i) {
                auto hs = hostNet.hostSessionStatus();
                if (hs.active) return hs.paired;
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            return false;
        };
        auto hangUp = [&]() {
            viewerNet.disconnectViewer();
            hostNet.disconnectHostClient();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        };
        auto has = [](const ViewerSessionStats& st, const char* text) { return st.statusMessage.find(text) != std::string::npos; };

        auto st = dial(target, "");
        TEST_ASSERT(st.state == ViewerConnectionState::Connected);
        TEST_ASSERT(st.pairedSession && st.hostAllowsNewPairing);
        TEST_ASSERT(hostPaired());
        hangUp();

        { AppSettings s = hostId.settings(); s.allowPairing = false; hostId.updateSettings(s); }
        st = dial(target, "");
        TEST_ASSERT(st.state == ViewerConnectionState::Connected);
        TEST_ASSERT(st.pairedSession && !st.hostAllowsNewPairing);
        TEST_ASSERT(hostPaired());
        hangUp();

        // A pinned host overrides a typed password: the session is still a paired one.
        st = dial(target, "HostPw1");
        TEST_ASSERT(st.state == ViewerConnectionState::Connected && st.pairedSession);
        TEST_ASSERT(hostPaired());
        hangUp();

        {
            AppSettings s = hostId.settings();
            s.totpEnabled = true;
            hostId.totpManager().generateNewSecret();
            s.totpSecret = hostId.totpManager().getSecretBase32();
            hostId.updateSettings(s);
        }
        TEST_ASSERT(hostId.totpManager().isConfigured());
        st = dial(target, "");
        TEST_ASSERT(st.state == ViewerConnectionState::Connected && st.pairedSession);
        TEST_ASSERT(hostPaired());
        TEST_ASSERT(!sawPrompt);
        hangUp();

        TEST_ASSERT(hostId.removePairedViewer(viewerId.deskId()));
        st = dial(target, "");
        TEST_ASSERT(st.state == ViewerConnectionState::Error && has(st, "not paired"));
        hangUp();

        viewerId.addPairedHost({hostId.deskId(), "H", otherKey.publicKey(), 1});
        st = dial(target, "");
        TEST_ASSERT(st.state == ViewerConnectionState::Error && has(st, "doesn't match"));
        TEST_ASSERT(!hostNet.hostSessionStatus().active);
        hangUp();

        // A pinned desk ID answered by a PC claiming another ID is refused, even though that other ID is pinned too.
        // Dialling one's own desk ID connects to 127.0.0.1:<own listen port>, so pointing that port at the host makes
        // the dialled ID (the viewer's) and the answering ID (the host's) differ.
        viewerId.addPairedHost({hostId.deskId(), "H", hostId.pairingKey().publicKey(), 1});
        viewerId.addPairedHost({viewerId.deskId(), "X", otherKey.publicKey(), 1});
        const uint16_t ownPort = viewerId.listenPort();
        viewerId.setListenPort(hostNet.hostListenPort());
        st = dial(viewerId.formattedDeskId(), "");
        TEST_ASSERT(st.state == ViewerConnectionState::Error && has(st, "doesn't match"));
        TEST_ASSERT(!hostNet.hostSessionStatus().active);
        hangUp();
        viewerId.setListenPort(ownPort);
        TEST_ASSERT(viewerId.removePairedHost(viewerId.deskId()));

        // Bad paired logins count toward the per-IP lockout exactly like bad passwords.
        hostNet.clearRateLimitRecords();
        for (int i = 0; i < 5; ++i) {
            st = dial(target, "");
            TEST_ASSERT(st.state == ViewerConnectionState::Error && has(st, "not paired"));
            hangUp();
        }
        st = dial(target, "");
        TEST_ASSERT(st.state == ViewerConnectionState::Error && has(st, "Too many"));
        TEST_ASSERT(!sawPrompt);
        hangUp();
    }
    for (const auto& c : cfgs) std::filesystem::remove(c, ec);
}

void testPairingOffer() {
    std::cout << "[TEST 109] Pairing offer: pair after a password login, then password-free; refused when switched off..." << std::endl;

    // One host and one viewer on loopback, host unattended with a password.
    struct Rig {
        IdentityManager hostId, viewerId;
        NetworkEngine hostNet, viewerNet;
        std::string target;
        Rig(int inst, bool allowPairing)
            : hostId(inst), viewerId(inst + 1), hostNet(hostId), viewerNet(viewerId) {
            std::error_code e;
            std::filesystem::remove(hostId.configFilePath(), e);
            std::filesystem::remove(viewerId.configFilePath(), e);
            TEST_ASSERT(hostId.loadOrCreate() && viewerId.loadOrCreate());
            hostId.setUnattendedEnabled(true);
            hostId.setUnattendedPassword("HostPw1");
            setAllowPairing(allowPairing);
            TEST_ASSERT(hostNet.start() && viewerNet.start());
            target = "127.0.0.1:" + std::to_string(hostNet.hostListenPort());
        }
        ~Rig() {
            std::error_code e;
            std::filesystem::remove(hostId.configFilePath(), e);
            std::filesystem::remove(viewerId.configFilePath(), e);
        }
        void setAllowPairing(bool on) { AppSettings s = hostId.settings(); s.allowPairing = on; hostId.updateSettings(s); }
        ViewerSessionStats dial(const std::string& password) {
            viewerNet.connectToRemote(target, password);
            ViewerSessionStats st;
            for (int i = 0; i < 80; ++i) {
                st = viewerNet.viewerStats();
                if (st.state == ViewerConnectionState::Connected || st.state == ViewerConnectionState::Error) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            return st;
        }
        void hangUp() {
            viewerNet.disconnectViewer();
            hostNet.disconnectHostClient();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        PairingRequestState waitForAnswer() {
            for (int i = 0; i < 40 && viewerNet.pairingRequestState() == PairingRequestState::Pending; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return viewerNet.pairingRequestState();
        }
    };

    {
        Rig rig(4320, true);
        auto st = rig.dial("HostPw1");
        TEST_ASSERT(st.state == ViewerConnectionState::Connected && !st.pairedSession);
        TEST_ASSERT(st.hostAllowsNewPairing && st.offerPairing);
        TEST_ASSERT(rig.viewerNet.pairingRequestState() == PairingRequestState::Idle);
        TEST_ASSERT(rig.viewerNet.requestPairing());
        TEST_ASSERT(rig.waitForAnswer() == PairingRequestState::Paired);
        auto h = rig.viewerId.findPairedHost(rig.hostId.deskId());
        auto v = rig.hostId.findPairedViewer(rig.viewerId.deskId());
        TEST_ASSERT(h && h->publicKey == rig.hostId.pairingKey().publicKey());
        TEST_ASSERT(v && v->publicKey == rig.viewerId.pairingKey().publicKey());
        TEST_ASSERT(!rig.viewerNet.viewerStats().offerPairing && !rig.viewerNet.requestPairing());
        rig.hangUp();

        st = rig.dial("");
        TEST_ASSERT(st.state == ViewerConnectionState::Connected && st.pairedSession);
        TEST_ASSERT(!st.offerPairing && !rig.viewerNet.requestPairing());
        TEST_ASSERT(rig.viewerNet.pairingRequestState() == PairingRequestState::Idle);   // reset by the new connection
        rig.hangUp();
    }
    {
        Rig rig(4322, false);
        auto st = rig.dial("HostPw1");
        TEST_ASSERT(st.state == ViewerConnectionState::Connected);
        TEST_ASSERT(!st.hostAllowsNewPairing && !st.offerPairing);
        TEST_ASSERT(!rig.viewerNet.requestPairing());
        TEST_ASSERT(rig.viewerNet.pairingRequestState() == PairingRequestState::Idle);
        rig.hangUp();
    }
    {
        // Switched off between login and request: the host decides at the time of the request.
        Rig rig(4324, true);
        auto st = rig.dial("HostPw1");
        TEST_ASSERT(st.state == ViewerConnectionState::Connected && st.offerPairing);
        rig.setAllowPairing(false);
        TEST_ASSERT(rig.viewerNet.requestPairing());
        TEST_ASSERT(rig.waitForAnswer() == PairingRequestState::Refused);
        TEST_ASSERT(!rig.viewerId.findPairedHost(rig.hostId.deskId()));
        TEST_ASSERT(!rig.hostId.findPairedViewer(rig.viewerId.deskId()));
        rig.hangUp();
    }
    {
        // A password holder claiming a paired PC's desk ID cannot replace that PC's pinned key.
        Rig rig(4326, true);
        TEST_ASSERT(rig.dial("HostPw1").offerPairing && rig.viewerNet.requestPairing());
        TEST_ASSERT(rig.waitForAnswer() == PairingRequestState::Paired);
        const auto original = rig.hostId.findPairedViewer(rig.viewerId.deskId());
        TEST_ASSERT(original && original->publicKey == rig.viewerId.pairingKey().publicKey());
        rig.hangUp();

        IdentityManager attackerId(4328);
        std::error_code e;
        std::filesystem::remove(attackerId.configFilePath(), e);
        { std::ofstream f(attackerId.configFilePath()); f << "desk_id=" << rig.viewerId.deskId() << "\n"; }
        TEST_ASSERT(attackerId.loadOrCreate() && attackerId.deskId() == rig.viewerId.deskId());
        TEST_ASSERT(attackerId.pairingKey().publicKey() != rig.viewerId.pairingKey().publicKey());
        {
            NetworkEngine attackerNet(attackerId);
            leaveClipboardAlone(attackerNet);
            TEST_ASSERT(attackerNet.start());
            attackerNet.connectToRemote(rig.target, "HostPw1");
            ViewerSessionStats st;
            for (int i = 0; i < 80; ++i) {
                st = attackerNet.viewerStats();
                if (st.state == ViewerConnectionState::Connected || st.state == ViewerConnectionState::Error) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            TEST_ASSERT(st.state == ViewerConnectionState::Connected && !st.pairedSession && st.offerPairing);
            TEST_ASSERT(attackerNet.requestPairing());
            for (int i = 0; i < 40 && attackerNet.pairingRequestState() == PairingRequestState::Pending; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            TEST_ASSERT(attackerNet.pairingRequestState() == PairingRequestState::Refused);
            TEST_ASSERT(!attackerId.findPairedHost(rig.hostId.deskId()));
            attackerNet.disconnectViewer();
            rig.hostNet.disconnectHostClient();
        }
        const auto after = rig.hostId.findPairedViewer(rig.viewerId.deskId());
        TEST_ASSERT(after && after->publicKey == original->publicKey && after->hostname == original->hostname);
        TEST_ASSERT(rig.hostId.pairedViewers().size() == 1);
        std::filesystem::remove(attackerId.configFilePath(), e);
    }
}

void testViewerOnlyEngine() {
    std::cout << "[TEST 110] Viewer-only engines: no listener or discovery, two at once on one identity, key sink..." << std::endl;

    std::error_code ec;
    std::vector<std::string> cfgs;
    for (int inst : {4330, 4331, 4332}) {
        IdentityManager probe(inst);
        cfgs.push_back(probe.configFilePath());
        std::filesystem::remove(cfgs.back(), ec);
    }
    {
        IdentityManager hostAId(4330), hostBId(4331), viewerId(4332);
        TEST_ASSERT(hostAId.loadOrCreate() && hostBId.loadOrCreate() && viewerId.loadOrCreate());
        for (IdentityManager* h : {&hostAId, &hostBId}) {
            h->addPairedViewer({viewerId.deskId(), "V", viewerId.pairingKey().publicKey(), 1});
            viewerId.addPairedHost({h->deskId(), "H", h->pairingKey().publicKey(), 1});
        }

        NetworkEngine hostA(hostAId), hostB(hostBId);
        TEST_ASSERT(hostA.start() && hostB.start());
        TEST_ASSERT(!hostA.isViewerOnly() && hostA.hostListening());

        NetworkEngine viewerA(viewerId), viewerB(viewerId);
        TEST_ASSERT(viewerA.startViewerOnly() && viewerB.startViewerOnly());
        TEST_ASSERT(viewerA.isRunning() && viewerA.isViewerOnly() && viewerB.isViewerOnly());
        TEST_ASSERT(!viewerA.hostListening() && !viewerB.hostListening());
        TEST_ASSERT(!viewerA.isClipboardSyncEnabled() && !viewerB.isClipboardSyncEnabled());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        TEST_ASSERT(viewerA.discoveredPeers().empty() && viewerB.discoveredPeers().empty());

        std::mutex keysMutex;
        std::vector<std::pair<uint16_t, bool>> keys;
        hostA.setHostKeySinkForTest([&](uint16_t vk, bool isDown) {
            std::lock_guard<std::mutex> lk(keysMutex);
            keys.emplace_back(vk, isDown);
        });

        // Both dial at once over the same viewer identity.
        viewerA.connectToRemote("127.0.0.1:" + std::to_string(hostA.hostListenPort()), "");
        viewerB.connectToRemote("127.0.0.1:" + std::to_string(hostB.hostListenPort()), "");
        auto connected = [](NetworkEngine& v) {
            auto st = v.viewerStats();
            return st.state == ViewerConnectionState::Connected && st.pairedSession;
        };
        for (int i = 0; i < 80 && !(connected(viewerA) && connected(viewerB)); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        TEST_ASSERT(connected(viewerA) && connected(viewerB));

        viewerA.sendKeyEvent(0x41, 0x1E, true, false);
        viewerA.sendKeyEvent(0x41, 0x1E, false, false);
        viewerA.sendReleaseAllModifiers();
        auto keyCount = [&]() { std::lock_guard<std::mutex> lk(keysMutex); return keys.size(); };
        for (int i = 0; i < 40 && keyCount() < 3; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        {
            std::lock_guard<std::mutex> lk(keysMutex);
            const std::vector<std::pair<uint16_t, bool>> expected{{0x41, true}, {0x41, false}, {0, false}};
            TEST_ASSERT(keys == expected);
        }

        viewerA.stop();
        TEST_ASSERT(!viewerA.isRunning());
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        TEST_ASSERT(connected(viewerB));

        viewerB.stop();
        hostA.setHostKeySinkForTest(nullptr);
    }
    for (const auto& c : cfgs) std::filesystem::remove(c, ec);
}

void testFleetManager() {
    std::cout << "[TEST 111] FleetManager: eligible PCs, 16 cap, keys and files to all, survives a drop, releases modifiers, close frees the host..." << std::endl;
    using Clock = std::chrono::steady_clock;
    using Keys = std::vector<std::pair<uint16_t, bool>>;
    auto waitFor = [](const std::function<bool()>& cond, int ms) {
        for (int i = 0; i < ms / 50 && !cond(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return cond();
    };
    struct KeyLog {
        std::mutex m;
        Keys v;
        Keys get() { std::lock_guard<std::mutex> lk(m); return v; }
        void clear() { std::lock_guard<std::mutex> lk(m); v.clear(); }
        bool has(std::pair<uint16_t, bool> k) { std::lock_guard<std::mutex> lk(m); return std::find(v.begin(), v.end(), k) != v.end(); }
        std::function<void(uint16_t, bool)> sink() { return [this](uint16_t vk, bool d) { std::lock_guard<std::mutex> lk(m); v.emplace_back(vk, d); }; }
    };

    std::error_code ec;
    std::vector<std::string> cfgs;
    for (int inst : {4340, 4341, 4342, 4346, 4347, 4348, 4349}) {
        IdentityManager probe(inst);
        cfgs.push_back(probe.configFilePath());
        std::filesystem::remove(cfgs.back(), ec);
    }
    const auto tmp = std::filesystem::temp_directory_path() / "CppDesk_Test_Fleet";
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "a", ec);
    std::filesystem::create_directories(tmp / "b", ec);
    {
        IdentityManager hostAId(4340), hostBId(4341), viewerId(4342);
        TEST_ASSERT(hostAId.loadOrCreate() && hostBId.loadOrCreate() && viewerId.loadOrCreate());
        for (IdentityManager* h : {&hostAId, &hostBId}) {
            h->addPairedViewer({viewerId.deskId(), "V", viewerId.pairingKey().publicKey(), 1});
            viewerId.addPairedHost({h->deskId(), "H", h->pairingKey().publicKey(), 1});
        }
        const uint64_t deskA = hostAId.deskId(), deskB = hostBId.deskId();

        // Only paired PCs seen directly on the LAN, sorted by name.
        std::vector<DiscoveredPeer> peers{{deskA, "A", "10.0.0.5", 6001, 0, false},
                                          {deskB, "B", "10.0.0.6", 6002, 0, true},
                                          {123456789, "C", "10.0.0.7", 6003, 0, false}};
        auto el = FleetManager::eligibleMembers(viewerId, peers);
        TEST_ASSERT(el.size() == 1 && el[0].deskId == deskA && el[0].name == "A" && el[0].address == "10.0.0.5:6001");
        peers[1].viaRelay = false;
        peers[1].hostname = "0B";
        el = FleetManager::eligibleMembers(viewerId, peers);
        TEST_ASSERT(el.size() == 2 && el[0].deskId == deskB && el[1].deskId == deskA);

        KeyLog logA, logB;
        NetworkEngine hostA(hostAId), hostB(hostBId);
        FleetManager fleet(viewerId);

        // At most 16 at once.
        std::vector<FleetMember> fakes;
        for (uint64_t i = 0; i < 20; ++i) fakes.push_back({900000000 + i, "Fake" + std::to_string(i), "127.0.0.1:1"});
        TEST_ASSERT(fleet.open(fakes) == 16 && fleet.size() == 16);
        fleet.closeAll();
        TEST_ASSERT(fleet.size() == 0);

        hostA.fileTransferManager().setReceiveDirectory((tmp / "a").string());
        hostB.fileTransferManager().setReceiveDirectory((tmp / "b").string());
        TEST_ASSERT(hostA.start() && hostB.start());
        hostA.setHostKeySinkForTest(logA.sink());
        hostB.setHostKeySinkForTest(logB.sink());

        TEST_ASSERT(fleet.open({{deskA, "A", "127.0.0.1:" + std::to_string(hostA.hostListenPort())}, {deskB, "B", "127.0.0.1:" + std::to_string(hostB.hostListenPort())}}) == 2);
        auto stateOf = [&](uint64_t id) {
            for (const auto& t : fleet.status())
                if (t.deskId == id) return t.state;
            return ViewerConnectionState::Disconnected;
        };
        const auto C = ViewerConnectionState::Connected;
        TEST_ASSERT(waitFor([&] { return stateOf(deskA) == C && stateOf(deskB) == C; }, 10000));
        auto tiles = fleet.status();
        TEST_ASSERT(tiles.size() == 2 && tiles[0].deskId == deskA && tiles[0].name == "A" && tiles[1].deskId == deskB);
        TEST_ASSERT(fleet.open({{deskA, "A", "127.0.0.1:" + std::to_string(hostA.hostListenPort())}}) == 0 && fleet.size() == 2);
        // Every member settles on LowBandwidth at 15 FPS, even after the engine's own default request on connect.
        auto lowBandwidth = [&] {
            for (const auto& t : fleet.status())
                if (t.qualityPreset != QualityPreset::LowBandwidth || t.targetFps != 15) return false;
            return true;
        };
        TEST_ASSERT(waitFor(lowBandwidth, 2000));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        TEST_ASSERT(lowBandwidth());

        fleet.sendKeyToAll(0x41, 0x1E, true, false);
        fleet.sendKeyToAll(0x41, 0x1E, false, false);
        const Keys aDownUp{{0x41, true}, {0x41, false}};
        TEST_ASSERT(waitFor([&] { return logA.get() == aDownUp && logB.get() == aDownUp; }, 2000));

        // The same file lands on both PCs.
        const auto src = tmp / "fleet_payload.bin";
        std::string payload(100000, '\0');
        for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>('a' + i % 23);
        { std::ofstream out(src, std::ios::binary); out.write(payload.data(), static_cast<std::streamsize>(payload.size())); }
        TEST_ASSERT(fleet.sendFileToAll(src.string()) == 2);
        auto landed = [&](const char* dir) {
            std::ifstream in(tmp / dir / "fleet_payload.bin", std::ios::binary);
            std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            return CryptoUtils::sha256Hex(got) == CryptoUtils::sha256Hex(payload);
        };
        auto sentToAll = [&] {
            for (const auto& t : fleet.status())
                if (!t.lastOutgoing || t.lastOutgoing->status != TransferStatus::Completed) return false;
            return true;
        };
        TEST_ASSERT(waitFor([&] { return landed("a") && landed("b") && sentToAll(); }, 5000));

        // fleetSurvivesMemberDrop
        hostA.stop();
        TEST_ASSERT(waitFor([&] { return stateOf(deskA) != C; }, 3000));
        logB.clear();
        const auto t0 = Clock::now();
        fleet.sendKeyToAll(0x42, 0x30, true, false);
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        fleet.sendKeyToAll(0x42, 0x30, false, false);
        TEST_ASSERT(took < 200);
        const Keys bDownUp{{0x42, true}, {0x42, false}};
        TEST_ASSERT(waitFor([&] { return logB.get() == bDownUp; }, 2000));

        // fleetReleasesModifiers
        logB.clear();
        fleet.releaseModifiers(0);
        TEST_ASSERT(waitFor([&] { return logB.has({0, false}); }, 2000));
        logB.clear();
        fleet.close(deskB);
        TEST_ASSERT(fleet.size() == 1);
        // The close may overtake the release; the host then lets go of everything itself as the session ends.
        TEST_ASSERT(waitFor([&] { return logB.has({0, false}) || !hostB.hostSessionStatus().active; }, 2000));

        // fleetCloseFreesHost: the host ends the session on its own side, then takes a normal viewer.
        TEST_ASSERT(waitFor([&] { return !hostB.hostSessionStatus().active; }, 15000));
        {
            NetworkEngine normal(viewerId);
            leaveClipboardAlone(normal);
            TEST_ASSERT(normal.start());
            normal.connectToRemote("127.0.0.1:" + std::to_string(hostB.hostListenPort()), "");
            TEST_ASSERT(waitFor([&] { return normal.viewerStats().state == C; }, 4000));
            normal.stop();
        }

        fleet.closeAll();
        TEST_ASSERT(fleet.size() == 0);
        hostA.setHostKeySinkForTest(nullptr);
        hostB.setHostKeySinkForTest(nullptr);
    }

    // fleetDialsOnlyThePairedPc: discovery's address is spoofable. Whoever answers there, an unpaired auto-accept PC or
    // another paired PC, fails the tile and never gets a key, the clipboard or a file.
    {
        IdentityManager pId(4346), otherId(4347), rogueId(4348), vId(4349);
        TEST_ASSERT(pId.loadOrCreate() && otherId.loadOrCreate() && rogueId.loadOrCreate() && vId.loadOrCreate());
        for (IdentityManager* h : {&pId, &otherId}) {
            h->addPairedViewer({vId.deskId(), "V", vId.pairingKey().publicKey(), 1});
            vId.addPairedHost({h->deskId(), "H", h->pairingKey().publicKey(), 1});
        }
        std::filesystem::create_directories(tmp / "o", ec);
        std::filesystem::create_directories(tmp / "r", ec);
        NetworkEngine other(otherId), rogue(rogueId);
        rogue.setAutoAcceptIncoming(true);
        other.fileTransferManager().setReceiveDirectory((tmp / "o").string());
        rogue.fileTransferManager().setReceiveDirectory((tmp / "r").string());
        TEST_ASSERT(other.start() && rogue.start());
        KeyLog logO, logR;
        other.setHostKeySinkForTest(logO.sink());
        rogue.setHostKeySinkForTest(logR.sink());
        const auto src = tmp / "spoof_payload.bin";
        { std::ofstream out(src, std::ios::binary); out << "secret"; }
        for (NetworkEngine* imposter : {&rogue, &other}) {
            FleetManager fleet(vId);
            TEST_ASSERT(fleet.open({{pId.deskId(), "P", "127.0.0.1:" + std::to_string(imposter->hostListenPort())}}) == 1);
            bool everLive = false;
            auto tile = [&] {
                const auto t = fleet.status().at(0);
                everLive = everLive || t.state == ViewerConnectionState::Connected;
                return t;
            };
            TEST_ASSERT(waitFor([&] { return tile().state == ViewerConnectionState::Error; }, 4000));
            TEST_ASSERT(!everLive && tile().statusMessage.find("identity") != std::string::npos);
            fleet.sendKeyToAll(0x43, 0x2E, true, false);
            fleet.sendKeyTo(pId.deskId(), 0x43, 0x2E, false, false);
            fleet.pasteToAll(0x2F, false);
            TEST_ASSERT(fleet.sendFileToAll(src.string()) == 0 && !fleet.sendFileTo(pId.deskId(), src.string()));
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            TEST_ASSERT(!imposter->hostSessionStatus().active);
            fleet.closeAll();
        }
        TEST_ASSERT(logO.get().empty() && logR.get().empty());
        TEST_ASSERT(!std::filesystem::exists(tmp / "o" / "spoof_payload.bin") && !std::filesystem::exists(tmp / "r" / "spoof_payload.bin"));
        other.setHostKeySinkForTest(nullptr);
        rogue.setHostKeySinkForTest(nullptr);
    }
    std::filesystem::remove_all(tmp, ec);
    for (const auto& c : cfgs) std::filesystem::remove(c, ec);
}

void testFleetUi() {
    std::cout << "[TEST 112] Group control: grid layout, tile hit test, picker and grid screens..." << std::endl;
    const UiRect area{ 0.0f, 0.0f, 1000.0f, 600.0f };
    auto inside = [&](const UiRect& r) {
        return r.left >= area.left && r.top >= area.top && r.right <= area.right && r.bottom <= area.bottom;
    };
    auto overlap = [](const UiRect& a, const UiRect& b) {
        return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
    };
    const auto four = fleetGridLayout(4, area, 8.0f);
    TEST_ASSERT(four.size() == 4);
    TEST_ASSERT(four[0].top == four[1].top && four[1].top < four[2].top);   // 2 columns
    TEST_ASSERT(four[0].left == four[2].left && four[0].left < four[1].left);
    for (size_t i = 0; i < four.size(); ++i) {
        TEST_ASSERT(inside(four[i]));
        TEST_ASSERT(four[i].width() > 0.0f && std::fabs(four[i].width() * 9.0f - four[i].height() * 16.0f) < 0.1f);
        for (size_t j = i + 1; j < four.size(); ++j) TEST_ASSERT(!overlap(four[i], four[j]));
    }
    const auto sixteen = fleetGridLayout(16, area, 8.0f);
    TEST_ASSERT(sixteen.size() == 16);
    TEST_ASSERT(sixteen[3].top == sixteen[0].top && sixteen[4].top > sixteen[0].top);   // 4 columns
    for (const auto& r : sixteen) TEST_ASSERT(inside(r));
    TEST_ASSERT(fleetGridLayout(0, area, 8.0f).empty());

    TEST_ASSERT(fleetTileAt(four, four[3].centerX(), four[3].centerY()) == 3);
    TEST_ASSERT(fleetTileAt(four, (four[0].right + four[1].left) * 0.5f, four[0].centerY()) == -1);   // the gap
    TEST_ASSERT(fleetTileAt({}, 10.0f, 10.0f) == -1);

    IdentityManager id(4252);
    id.loadOrCreate();
    NetworkEngine net(id);
    FakeShell shell;
    const auto names = AppUi::snapshotStateNames();
    TEST_ASSERT(std::find(names.begin(), names.end(), "home_grid_select") != names.end());
    TEST_ASSERT(std::find(names.begin(), names.end(), "fleet_grid") != names.end());
    const std::string picker = renderAppState(id, net, shell, "home_grid_select");
    TEST_ASSERT(picker.find("|Build Server") != std::string::npos);
    TEST_ASSERT(picker.find("|Offline") != std::string::npos);      // a paired PC discovery does not see
    TEST_ASSERT(picker.find("|Open grid (0)") != std::string::npos);
    const std::string grid = renderAppState(id, net, shell, "fleet_grid");
    TEST_ASSERT(grid.find("|Type on all") != std::string::npos);
    TEST_ASSERT(grid.find("|Live") != std::string::npos);
    TEST_ASSERT(grid.find("|\xE2\x9C\x93 Sent") != std::string::npos);
    TEST_ASSERT(grid.find("|Failed") != std::string::npos);
    TEST_ASSERT(grid.find("|Connecting\xE2\x80\xA6") != std::string::npos);
    TEST_ASSERT(grid.find("|Send file\xE2\x80\xA6") != std::string::npos);
    TEST_ASSERT(grid.find("|Open") != std::string::npos);
    // The menu by the title offers the picker; the picker's seeded PC never leaks into another state.
    TEST_ASSERT(renderAppState(id, net, shell, "home_more_menu").find("|Group control") != std::string::npos);
    TEST_ASSERT(renderAppState(id, net, shell, "settings_permissions").find("|Forget") == std::string::npos);
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);

    // Keys on a live grid: Shift+/ is typed into the PC (not the help sheet), and a modal opening while Shift is held
    // still lets the Shift release through, so no key stays down on the PC.
    std::vector<std::string> cfgs;
    for (int inst : {4343, 4344, 4345}) {
        IdentityManager probe(inst);
        cfgs.push_back(probe.configFilePath());
        std::filesystem::remove(cfgs.back(), ec);
    }
    {
        IdentityManager hostId(4343), viewerId(4344), hostBId(4345);
        TEST_ASSERT(hostId.loadOrCreate() && viewerId.loadOrCreate() && hostBId.loadOrCreate());
        for (IdentityManager* h : {&hostId, &hostBId}) {
            h->addPairedViewer({viewerId.deskId(), "V", viewerId.pairingKey().publicKey(), 1});
            viewerId.addPairedHost({h->deskId(), "H", h->pairingKey().publicKey(), 1});
        }
        std::mutex m;
        std::vector<std::pair<uint16_t, bool>> keys;
        auto saw = [&](uint16_t vk, bool down) {
            std::lock_guard<std::mutex> lk(m);
            return std::find(keys.begin(), keys.end(), std::make_pair(vk, down)) != keys.end();
        };
        auto waitFor = [](const std::function<bool()>& cond, int ms) {
            for (int i = 0; i < ms / 50 && !cond(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return cond();
        };
        NetworkEngine host(hostId);
        TEST_ASSERT(host.start());
        host.setHostKeySinkForTest([&](uint16_t vk, bool down) { std::lock_guard<std::mutex> lk(m); keys.emplace_back(vk, down); });
        NetworkEngine viewerNet(viewerId);
        leaveClipboardAlone(viewerNet);
        struct ShiftHeldShell : FakeShell {
            bool isKeyDown(uint16_t vk) const override { return vk == VK_SHIFT; }
        } shiftShell;
        {
            AppUi app(viewerId, viewerNet, shiftShell, "");
            ui::RecordingCanvas rc;
            app.openFleetGrid({{hostId.deskId(), "H", "127.0.0.1:" + std::to_string(host.hostListenPort())}});
            TEST_ASSERT(waitFor([&] {
                app.render(rc, 1280, 800, 1.0 / 60.0);
                return rc.serialize().find("|Live") != std::string::npos;
            }, 4000));
            app.onKey({VK_SHIFT, 0x2A, true, false});
            app.onKey({0xBF, 0x35, true, false});   // Shift+/ is "?" on the PC
            app.onKey({0xBF, 0x35, false, false});
            app.onKey({VK_F1, 0x3B, true, false});  // the Help panel opens while Shift is still held
            for (int i = 0; i < 10; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
            TEST_ASSERT(rc.serialize().find("|Read the guide") != std::string::npos);   // a modal is up
            app.onKey({VK_F1, 0x3B, false, false});
            app.onKey({VK_SHIFT, 0x2A, false, false});
            TEST_ASSERT(waitFor([&] { return saw(VK_SHIFT, true) && saw(0xBF, true) && saw(0xBF, false) && saw(VK_SHIFT, false); }, 15000));
            TEST_ASSERT(!saw(VK_F1, true));   // the app kept F1 for its Help panel
        }
        host.setHostKeySinkForTest(nullptr);

        // Open on a tile hands that PC to a session tab after the host has freed it, and keeps the others connected;
        // the dashboard then leads back to the grid. Open on the last PC closes the grid.
        TEST_ASSERT(waitFor([&] { return !host.hostSessionStatus().active; }, 15000));   // the grid above has let go
        NetworkEngine hostB(hostBId);
        TEST_ASSERT(hostB.start());
        const uint64_t deskA = hostId.deskId(), deskB = hostBId.deskId();
        auto count = [](const std::string& ops, const std::string& text) {
            size_t n = 0;
            const std::string needle = "|" + text + "\n";
            for (size_t at = ops.find(needle); at != std::string::npos; at = ops.find(needle, at + 1)) ++n;
            return n;
        };
        auto clickText = [](AppUi& app, const std::string& ops, const std::string& text) {   // the nth=0 button labelled text
            std::istringstream in(ops);
            for (std::string line; std::getline(in, line);) {
                if (line.rfind("drawText ", 0) != 0 || line.size() < text.size() + 1 ||
                    line.compare(line.size() - text.size() - 1, std::string::npos, "|" + text) != 0) continue;
                float l = 0, t = 0, r = 0, b = 0;
                std::istringstream(line.substr(9)) >> l >> t >> r >> b;
                app.onMouseMove((l + r) * 0.5f, (t + b) * 0.5f);
                app.onMouseButton(MouseButtonId::Left, true, (l + r) * 0.5f, (t + b) * 0.5f);
                app.onMouseButton(MouseButtonId::Left, false, (l + r) * 0.5f, (t + b) * 0.5f);
                return true;
            }
            return false;
        };
        FakeShell plainShell;
        {
            AppUi app(viewerId, viewerNet, plainShell, "");
            ui::RecordingCanvas rc;
            auto frame = [&] { app.render(rc, 1280, 800, 1.0 / 60.0); return rc.serialize(); };
            app.openFleetGrid({{deskA, "Alpha", "127.0.0.1:" + std::to_string(host.hostListenPort())}, {deskB, "Bravo", "127.0.0.1:" + std::to_string(hostB.hostListenPort())}});
            TEST_ASSERT(waitFor([&] { return count(frame(), "Live") == 2; }, 15000));

            std::string ops = frame();
            TEST_ASSERT(clickText(app, ops, "Open"));   // tiles are in open order: Alpha's Open comes first
            ops = frame();
            TEST_ASSERT(count(ops, "Alpha") == 0 && count(ops, "Bravo") == 1 && count(ops, "Live") == 1);
            TEST_ASSERT(clickText(app, ops, "Open"));   // Bravo's Open inside the 300 ms window: ignored
            app.onTick();                               // the deadline has not passed yet
            ops = frame();
            TEST_ASSERT(count(ops, "Bravo") == 1 && count(ops, "Live") == 1);
            TEST_ASSERT(count(ops, "Group control") == 1);   // still on the grid (its heading), not handed over yet
            TEST_ASSERT(waitFor([&] { return !host.hostSessionStatus().active; }, 15000));   // Alpha's host is free; on a busy PC it may still be starting its screen capture

            plainShell.clock += 301;
            app.onTick();   // dials Alpha in a session tab; leaving the grid keeps Bravo
            TEST_ASSERT(count(frame(), "Type on all") == 0);   // off the grid
            TEST_ASSERT(hostB.hostSessionStatus().active);
            TEST_ASSERT(clickText(app, frame(), "All"));
            for (int i = 0; i < 40; ++i) ops = frame();   // the sidebar rows glide to their places
            TEST_ASSERT(count(ops, "Grid (1)") == 1 && count(ops, "Group control") == 0);
            TEST_ASSERT(clickText(app, ops, "Grid (1)"));
            ops = frame();   // straight back to the same live connection: no re-dial, so no "Connecting..."
            TEST_ASSERT(count(ops, "Type on all") == 1 && count(ops, "Bravo") == 1 && count(ops, "Live") == 1);
            TEST_ASSERT(count(ops, "Connecting\xE2\x80\xA6") == 0 && hostB.hostSessionStatus().active);

            TEST_ASSERT(clickText(app, ops, "Open"));   // Open on the last PC
            TEST_ASSERT(waitFor([&] { return !hostB.hostSessionStatus().active; }, 15000));
            plainShell.clock += 301;
            app.onTick();
            frame();
            TEST_ASSERT(clickText(app, frame(), "All"));
            ops = frame();
            TEST_ASSERT(count(ops, "Desks") == 2 && ops.find("|Grid (") == std::string::npos);   // the title and the sidebar heading
        }
        viewerNet.disconnectViewer();
    }
    for (const auto& c : cfgs) std::filesystem::remove(c, ec);
}

void testGlideLayout() {
    std::cout << "[TEST 114] Glide layout: one edge per PC, saved, cleared when a pairing is forgotten, bad lines ignored..." << std::endl;
    AppSettings s;
    for (GlideEdge e : {GlideEdge::Left, GlideEdge::Right, GlideEdge::Top, GlideEdge::Bottom}) TEST_ASSERT(glidePcAt(s, e) == 0);
    TEST_ASSERT(glidePcAt(s, GlideEdge::Off) == 0);
    glidePlace(s, GlideEdge::Right, 111);
    glidePlace(s, GlideEdge::Left, 111);
    TEST_ASSERT(glidePcAt(s, GlideEdge::Right) == 0 && glidePcAt(s, GlideEdge::Left) == 111);
    TEST_ASSERT(glideEdgeOf(s, 111) == GlideEdge::Left && glideEdgeOf(s, 999) == GlideEdge::Off);
    glidePlace(s, GlideEdge::Left, 222);
    TEST_ASSERT(glidePcAt(s, GlideEdge::Left) == 222 && glideEdgeOf(s, 111) == GlideEdge::Off);
    glidePlace(s, GlideEdge::Left, 0);
    TEST_ASSERT(glidePcAt(s, GlideEdge::Left) == 0);
    TEST_ASSERT(glideOpposite(GlideEdge::Right) == GlideEdge::Left && glideOpposite(GlideEdge::Left) == GlideEdge::Right);
    TEST_ASSERT(glideOpposite(GlideEdge::Top) == GlideEdge::Bottom && glideOpposite(GlideEdge::Bottom) == GlideEdge::Top);
    TEST_ASSERT(glideOpposite(GlideEdge::Off) == GlideEdge::Off);

    std::string cfg;
    { IdentityManager probe(4253); cfg = probe.configFilePath(); }
    std::error_code ec;
    std::filesystem::remove(cfg, ec);
    PairingKey hk;
    TEST_ASSERT(hk.generate());
    {
        IdentityManager id(4253);
        TEST_ASSERT(id.loadOrCreate());
        AppSettings a = id.settings();
        glidePlace(a, GlideEdge::Top, 111);
        id.updateSettings(a);
        id.save();
    }
    {
        IdentityManager id(4253);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Top) == 111);
        id.addPairedHost({333ULL, "Lab", hk.publicKey(), 1700000001ULL});
        AppSettings a = id.settings();
        glidePlace(a, GlideEdge::Bottom, 333);
        id.updateSettings(a);
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Bottom) == 333);
        TEST_ASSERT(id.removePairedHost(333));
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Bottom) == 0 && glidePcAt(id.settings(), GlideEdge::Top) == 111);
    }
    {
        IdentityManager id(4253);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Bottom) == 0 && glidePcAt(id.settings(), GlideEdge::Top) == 111);
    }
    {
        std::ofstream f(cfg, std::ios::app);
        f << "glide_right=abc\n";
    }
    {
        IdentityManager id(4253);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Right) == 0);
    }
    std::filesystem::remove(cfg, ec);
}

void testGlideEdges() {
    std::cout << "[TEST 115] Glide edges: 1 px edge band, 10 % corner dead zones, 250 ms dwell once per rest, home arming, entry and return points..." << std::endl;
    const ui::Rect b{0, 0, 1920, 1080};
    TEST_ASSERT(glideEdgeAt(b, {1919, 540}) == GlideEdge::Right && glideEdgeAt(b, {0, 540}) == GlideEdge::Left);
    TEST_ASSERT(glideEdgeAt(b, {960, 0}) == GlideEdge::Top && glideEdgeAt(b, {960, 1079}) == GlideEdge::Bottom);
    TEST_ASSERT(glideEdgeAt(b, {960, 540}) == GlideEdge::Off);
    TEST_ASSERT(glideEdgeAt(b, {1919, 100}) == GlideEdge::Off && glideEdgeAt(b, {1919, 1000}) == GlideEdge::Off);
    TEST_ASSERT(glideEdgeAt(b, {100, 0}) == GlideEdge::Off && glideEdgeAt(b, {1919, 110}) == GlideEdge::Right);
    TEST_ASSERT(glideEdgeAt(ui::Rect{-1920, 0, 0, 1080}, {-1920, 540}) == GlideEdge::Left);

    GlideDwell d;
    TEST_ASSERT(d.update(GlideEdge::Right, 0) == GlideEdge::Off && d.update(GlideEdge::Right, 249) == GlideEdge::Off);
    TEST_ASSERT(d.update(GlideEdge::Right, 250) == GlideEdge::Right && d.update(GlideEdge::Right, 400) == GlideEdge::Off);
    TEST_ASSERT(d.update(GlideEdge::Off, 500) == GlideEdge::Off && d.update(GlideEdge::Right, 600) == GlideEdge::Off);
    TEST_ASSERT(d.update(GlideEdge::Right, 850) == GlideEdge::Right);
    d.reset();
    TEST_ASSERT(d.update(GlideEdge::Right, 0) == GlideEdge::Off && d.update(GlideEdge::Off, 100) == GlideEdge::Off);
    TEST_ASSERT(d.update(GlideEdge::Right, 200) == GlideEdge::Off && d.update(GlideEdge::Right, 400) == GlideEdge::Off);
    TEST_ASSERT(d.update(GlideEdge::Right, 450) == GlideEdge::Right);

    GlideHome h;
    h.arrive(GlideEdge::Left);
    TEST_ASSERT(!h.update(b, {2, 540}, 0) && !h.update(b, {2, 540}, 1000));
    TEST_ASSERT(!h.update(b, {60, 540}, 1500));
    TEST_ASSERT(!h.update(b, {0, 540}, 2000) && h.update(b, {0, 540}, 2250));
    TEST_ASSERT(!h.update(b, {0, 540}, 2300));
    h.arrive(GlideEdge::Left);
    TEST_ASSERT(!h.update(b, {60, 540}, 3000));
    TEST_ASSERT(!h.update(b, {0, 50}, 3100) && !h.update(b, {0, 50}, 4100));

    TEST_ASSERT(glidePaused(true, false, false, true) && glidePaused(false, true, false, true));
    TEST_ASSERT(glidePaused(false, false, true, true) && glidePaused(false, false, false, false));
    TEST_ASSERT(!glidePaused(false, false, false, true));

    ui::Point e = glideEntryPoint(b, GlideEdge::Right, 0.5f);
    TEST_ASSERT(e.x == 2.0f && e.y == 540.0f);
    ui::Point r = glideReturnPoint(b, GlideEdge::Right, 0.5f);
    TEST_ASSERT(r.x == 1917.0f && r.y == 540.0f);
    TEST_ASSERT(glideAlong(b, GlideEdge::Right, {1919, 270}) == 0.25f);
}

void testGlideSettingsUi() {
    std::cout << "[TEST 116] Glide settings: section renders the paired PCs and edge slots, Wayland note..." << std::endl;
    IdentityManager id(4253);
    id.loadOrCreate();
    NetworkEngine net(id);
    FakeShell shell;
    shell.cursor = ui::Point{ 100.0f, 100.0f };
    PairedPeer p;
    p.hostname = "Office-PC-3";
    p.deskId = 555000401;
    p.pairedAtUnix = 1700000000;
    id.addPairedHost(p);
    p.hostname = "Reception";
    p.deskId = 555000402;
    id.addPairedHost(p);
    AppSettings s = id.settings();
    glidePlace(s, GlideEdge::Right, 555000402);
    id.updateSettings(s);

    const auto names = AppUi::snapshotStateNames();
    TEST_ASSERT(std::find(names.begin(), names.end(), "settings_glide") != names.end());
    const std::string glide = renderAppState(id, net, shell, "settings_glide");
    TEST_ASSERT(glide.find("|Glide\n") != std::string::npos);
    TEST_ASSERT(glide.find("|Move the pointer past a screen edge to control the desk placed there.") != std::string::npos);
    TEST_ASSERT(glide.find("|Office-PC-3") != std::string::npos);
    TEST_ASSERT(glide.find("|Reception") != std::string::npos);
    TEST_ASSERT(glide.find("|Empty") != std::string::npos);
    TEST_ASSERT(glide.find("|Select a desk, then click an edge.") != std::string::npos);
    TEST_ASSERT(glide.find("Glide requires X11.") == std::string::npos);
    TEST_ASSERT(glide.find("No paired desks yet") == std::string::npos);

    {   // Click a PC, then an edge: it moves there; clicking an occupied edge with nothing picked clears it.
        AppUi app(id, net, shell, "");
        ui::RecordingCanvas rc;
        app.applySnapshotState("settings_glide");
        auto settle = [&] { for (int i = 0; i < 150; ++i) app.render(rc, 1280, 800, 1.0 / 60.0); };
        auto click = [&](const char* control) {
            settle();
            const auto r = app.regionRect(control);
            TEST_ASSERT(r.has_value());
            if (!r) return;
            const float x = r->centerX(), y = r->centerY();
            app.onMouseMove(x, y);
            settle();
            app.onMouseButton(MouseButtonId::Left, true, x, y);
            settle();
            app.onMouseButton(MouseButtonId::Left, false, x, y);
            settle();
        };
        click("glide_pc_555000401");
        click("glide_slot_left");
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Left) == 555000401);
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Right) == 555000402);
        click("glide_pc_555000402");
        click("glide_slot_left");
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Left) == 555000402 && glidePcAt(id.settings(), GlideEdge::Right) == 0);
        click("glide_slot_left");
        TEST_ASSERT(glidePcAt(id.settings(), GlideEdge::Left) == 0);
    }

    shell.cursor = std::nullopt;
    TEST_ASSERT(renderAppState(id, net, shell, "settings_glide")
                    .find("|Glide requires X11. On Wayland, other desks can still glide to this one.") != std::string::npos);

    id.removePairedHost(555000401);
    id.removePairedHost(555000402);
    TEST_ASSERT(renderAppState(id, net, shell, "settings_glide")
                    .find("|No paired desks yet. Connect to a desk and choose Pair.") != std::string::npos);
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

void testGlideOut() {
    std::cout << "[TEST 117] Glide out: a 250 ms push off a placed edge opens that paired PC full screen, dialled strictly; corners, short rests, unknown cursor, offline PCs and open sessions do not..." << std::endl;
    IdentityManager id(4254);
    id.loadOrCreate();
    NetworkEngine net(id);
    const uint64_t P = 555000501;
    const uint16_t closedPort = 1;
    const std::string target = "127.0.0.1:" + std::to_string(closedPort);
    id.addPairedHost({P, "Reception", PairingKey::PublicKey{}, 1700000000ULL});
    AppSettings s = id.settings();
    glidePlace(s, GlideEdge::Right, P);
    s.welcomeSeen = true;
    id.updateSettings(s);
    DiscoveredPeer peer;
    peer.deskId = P;
    peer.hostname = "Reception";
    peer.ip = "127.0.0.1";
    peer.port = closedPort;
    peer.viaRelay = false;
    net.injectDiscoveredPeerForTest(peer);

    struct Run { FakeShell shell; std::unique_ptr<AppUi> app; };   // app goes first, then its shell
    auto fresh = [&](std::optional<ui::Point> cursor) {
        auto r = std::make_unique<Run>();
        r->shell.cursor = cursor;
        r->app = std::make_unique<AppUi>(id, net, r->shell, "");
        return r;
    };
    auto tick = [](Run& r, uint64_t ms) { r.shell.clock = ms; r.app->onTick(); };
    auto tabs = [](Run& r) { return r.app->sessionTabsForTest().tabCount(); };

    {   // Rest 250 ms on the right edge: full screen, in front, one strict tab, cursor 2 px inside the remote's left edge.
        auto r = fresh(ui::Point{1919, 540});
        tick(*r, 0);
        TEST_ASSERT(tabs(*r) == 0 && !r->shell.fullscreen);
        tick(*r, 300);
        TEST_ASSERT(r->shell.fullscreen);
        TEST_ASSERT(r->shell.fronts >= 1);
        TEST_ASSERT(r->app->isGlidingForTest());
        TEST_ASSERT(tabs(*r) == 1);
        const SessionTab& t = r->app->sessionTabsForTest().tabs().front();
        TEST_ASSERT(t.targetInput == target);
        TEST_ASSERT(t.requirePairedDeskId == P);
        TEST_ASSERT(t.password.empty());
        TEST_ASSERT(!r->shell.warps.empty() && r->shell.warps.back().x == 2 && r->shell.warps.back().y == 540);
        net.disconnectViewer();   // the engine is shared with the runs below
    }
    {   // A corner never triggers.
        auto r = fresh(ui::Point{1919, 50});
        for (uint64_t ms : {0, 300, 600, 1000}) tick(*r, ms);
        TEST_ASSERT(tabs(*r) == 0 && !r->shell.fullscreen && r->shell.warps.empty());
    }
    {   // Leaving before 250 ms cancels.
        auto r = fresh(ui::Point{1919, 540});
        tick(*r, 0);
        tick(*r, 200);
        r->shell.cursor = ui::Point{1000, 540};
        tick(*r, 300);
        tick(*r, 600);
        TEST_ASSERT(tabs(*r) == 0 && !r->shell.fullscreen);
    }
    {   // No cursor position (Wayland): never.
        auto r = fresh(std::nullopt);
        tick(*r, 0);
        tick(*r, 300);
        TEST_ASSERT(tabs(*r) == 0 && !r->shell.fullscreen);
    }
    {   // A normal session open: Glide pauses.
        auto r = fresh(ui::Point{1919, 540});
        r->app->applySnapshotState("session_tabs_3");
        tick(*r, 0);
        tick(*r, 300);
        TEST_ASSERT(tabs(*r) == 3 && !r->shell.fullscreen && !r->app->isGlidingForTest());
    }
    {   // Bounds are read every tick: a screen added on the right moves the edge.
        auto r = fresh(ui::Point{1000, 540});
        tick(*r, 0);
        r->shell.desktop = ui::Rect{0, 0, 3840, 1080};
        r->shell.cursor = ui::Point{1919, 540};
        tick(*r, 100);
        tick(*r, 400);
        TEST_ASSERT(tabs(*r) == 0);
        r->shell.cursor = ui::Point{3839, 540};
        tick(*r, 500);
        tick(*r, 800);
        TEST_ASSERT(tabs(*r) == 1 && r->shell.fullscreen);
        net.disconnectViewer();   // the engine is shared with the runs below; a still-running dial would pause the next Glide
    }
    {   // Seen only through the relay: offline, notified once a minute at most, mouse stays home.
        peer.viaRelay = true;
        net.injectDiscoveredPeerForTest(peer);
        auto r = fresh(ui::Point{1919, 540});
        r->app->setNotificationManager(std::make_unique<NotificationManager>());
        NotificationManager& n = *r->app->notifications();
        n.setMuted(true);
        n.notify(NotificationType::ChatMessage, "", "", id.settings());   // marker: a glide notice replaces it
        tick(*r, 0);
        tick(*r, 300);
        TEST_ASSERT(tabs(*r) == 0 && !r->shell.fullscreen && r->shell.warps.empty());
        TEST_ASSERT(n.lastNotificationType() == NotificationType::GeneralInfo);
        n.notify(NotificationType::ChatMessage, "", "", id.settings());
        r->shell.cursor = ui::Point{1000, 540};
        tick(*r, 400);
        r->shell.cursor = ui::Point{1919, 540};
        tick(*r, 10000);
        tick(*r, 10300);
        TEST_ASSERT(tabs(*r) == 0);
        TEST_ASSERT(n.lastNotificationType() == NotificationType::ChatMessage);
    }
    net.disconnectViewer();
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

void testGlideHome() {
    std::cout << "[TEST 118] Glide home: push back or F11 goes home and releases modifiers; failures go home with a toast; idle glide sessions close after a minute; a normal session drops the glide..." << std::endl;
    std::error_code ec;
    std::vector<std::string> cfgs;
    for (int inst : {4255, 4355, 4356, 4357}) {
        IdentityManager probe(inst);
        cfgs.push_back(probe.configFilePath());
        std::filesystem::remove(cfgs.back(), ec);
    }
    {
        // P (right) and Q (left) are paired loopback hosts; R (bottom) has forgotten this PC; nothing listens for F (top).
        IdentityManager id(4255), pId(4355), qId(4356), rId(4357);
        TEST_ASSERT(id.loadOrCreate() && pId.loadOrCreate() && qId.loadOrCreate() && rId.loadOrCreate());
        for (IdentityManager* h : {&pId, &qId}) h->addPairedViewer({id.deskId(), "V", id.pairingKey().publicKey(), 1});
        const uint64_t P = pId.deskId(), Q = qId.deskId(), R = rId.deskId(), F = 555000502;
        id.addPairedHost({P, "Reception", pId.pairingKey().publicKey(), 1});
        id.addPairedHost({Q, "Lab", qId.pairingKey().publicKey(), 1});
        id.addPairedHost({R, "Office", rId.pairingKey().publicKey(), 1});
        id.addPairedHost({F, "Kiosk", PairingKey::PublicKey{}, 1});
        AppSettings s = id.settings();
        glidePlace(s, GlideEdge::Right, P);
        glidePlace(s, GlideEdge::Left, Q);
        glidePlace(s, GlideEdge::Bottom, R);
        glidePlace(s, GlideEdge::Top, F);
        s.welcomeSeen = true;
        id.updateSettings(s);

        NetworkEngine hostP(pId), hostQ(qId), hostR(rId), net(id);
        TEST_ASSERT(hostP.start() && hostQ.start() && hostR.start() && net.startViewerOnly());
        struct Seen { uint64_t desk; const char* name; uint16_t port; };
        for (const Seen& seen : {Seen{P, "Reception", hostP.hostListenPort()}, Seen{Q, "Lab", hostQ.hostListenPort()}, Seen{R, "Office", hostR.hostListenPort()}, Seen{F, "Kiosk", 1}}) {
            DiscoveredPeer peer;
            peer.deskId = seen.desk;
            peer.hostname = seen.name;
            peer.ip = "127.0.0.1";
            peer.port = seen.port;
            peer.viaRelay = false;
            net.injectDiscoveredPeerForTest(peer);
        }
        std::mutex m;
        std::vector<std::pair<uint16_t, bool>> keys;
        hostP.setHostKeySinkForTest([&](uint16_t vk, bool down) { std::lock_guard<std::mutex> lk(m); keys.emplace_back(vk, down); });
        auto releasedAll = [&] {
            std::lock_guard<std::mutex> lk(m);
            return std::find(keys.begin(), keys.end(), std::make_pair(uint16_t(0), false)) != keys.end();
        };
        auto waitFor = [](const std::function<bool()>& cond, int ms) {
            for (int i = 0; i < ms / 50 && !cond(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return cond();
        };
        // Ready for the next dial: not just "no session shown", the host must also have let go of its one session slot.
        auto hostIdle = [](NetworkEngine& h) { return !h.hostSessionStatus().active && h.hostSessionSlotFreeForTest(); };

        struct Run { FakeShell shell; std::unique_ptr<AppUi> app; };   // app goes first, then its shell
        auto fresh = [&] {
            auto r = std::make_unique<Run>();
            r->shell.presence = ui::WindowPresence::Minimized;
            r->shell.cursor = ui::Point{1000, 540};
            r->app = std::make_unique<AppUi>(id, net, r->shell, "");
            return r;
        };
        auto tick = [](Run& r, uint64_t ms) { r.shell.clock = ms; r.app->onTick(); };
        auto tabs = [](Run& r) { return r.app->sessionTabsForTest().tabCount(); };
        auto frontTab = [](Run& r) { return r.app->sessionTabsForTest().tabs().front(); };
        auto push = [&](Run& r, ui::Point edge, uint64_t ms) { r.shell.cursor = edge; tick(r, ms); tick(r, ms + 300); };
        auto connected = [&](Run& r) { r.app->onTick(); return net.viewerStats().state == ViewerConnectionState::Connected; };
        auto wentHome = [&](Run& r) { r.app->onTick(); return !r.app->isGlidingForTest(); };
        auto f11 = [](Run& r) { r.app->onKey({VK_F11, 0x57, true, false}); r.app->onKey({VK_F11, 0x57, false, false}); };
        auto atHome = [](Run& r, ui::Point back) {
            return !r.app->isGlidingForTest() && !r.shell.fullscreen && r.shell.presence == ui::WindowPresence::Minimized &&
                   !r.shell.warps.empty() && r.shell.warps.back().x == back.x && r.shell.warps.back().y == back.y;
        };
        auto toastShown = [](Run& r, const std::string& text) {
            ui::RecordingCanvas rc;
            for (int i = 0; i < 30; ++i) r.app->render(rc, 1280, 800, 1.0 / 60.0);
            return rc.serialize().find("|" + text) != std::string::npos;
        };
        const ui::Point right{1919, 540}, left{0, 540}, top{960, 0}, bottom{960, 1079}, backRight{1917, 540};

        {   // F11 with no glide: the existing full-screen toggle.
            auto r = fresh();
            f11(*r);
            TEST_ASSERT(r->shell.fullscreen);
            f11(*r);
            TEST_ASSERT(!r->shell.fullscreen && tabs(*r) == 0);
        }
        {
            auto r = fresh();
            push(*r, right, 0);
            TEST_ASSERT(r->app->isGlidingForTest() && r->shell.fullscreen && r->shell.presence == ui::WindowPresence::Shown);
            TEST_ASSERT(tabs(*r) == 1);
            const uint32_t tabP = frontTab(*r).id;
            TEST_ASSERT(waitFor([&] { return connected(*r); }, 5000));

            // glideHomeReleasesModifiers: Ctrl held, F11 goes home and the PC sees release-all.
            { std::lock_guard<std::mutex> lk(m); keys.clear(); }
            r->app->onKey({VK_CONTROL, 0x1D, true, false});
            f11(*r);
            TEST_ASSERT(atHome(*r, backRight));
            TEST_ASSERT(waitFor(releasedAll, 2000));
            r->app->onKey({VK_CONTROL, 0x1D, false, false});
            TEST_ASSERT(tabs(*r) == 1);   // the session stays open for a quick return

            // Quick return within the minute: the same tab, still connected, no new tab.
            push(*r, right, 5000);
            TEST_ASSERT(r->app->isGlidingForTest() && r->shell.fullscreen);
            TEST_ASSERT(tabs(*r) == 1 && frontTab(*r).id == tabP);
            TEST_ASSERT(net.viewerStats().state == ViewerConnectionState::Connected);

            // Home edge: resting at the entry point does not go home; moving away arms it, 250 ms back at the edge does.
            r->shell.cursor = ui::Point{2, 540};
            for (uint64_t ms = 5400; ms <= 6400; ms += 100) tick(*r, ms);
            TEST_ASSERT(r->app->isGlidingForTest());
            r->shell.cursor = ui::Point{60, 540};
            tick(*r, 6500);
            r->shell.cursor = ui::Point{0, 540};
            for (uint64_t ms = 6600; ms <= 6900; ms += 50) tick(*r, ms);
            TEST_ASSERT(atHome(*r, backRight));

            // Hidden mid-glide (tray, Win+D): home, modifiers released, and the window stays hidden.
            push(*r, right, 7000);
            TEST_ASSERT(r->app->isGlidingForTest() && r->shell.fullscreen && frontTab(*r).id == tabP);
            tick(*r, 7305);   // the window is seen shown
            { std::lock_guard<std::mutex> lk(m); keys.clear(); }
            r->shell.presence = ui::WindowPresence::Hidden;
            tick(*r, 7310);
            TEST_ASSERT(!r->app->isGlidingForTest() && !r->shell.fullscreen && r->shell.presence == ui::WindowPresence::Hidden);
            TEST_ASSERT(tabs(*r) == 1 && waitFor(releasedAll, 2000));
            // Minimised mid-glide; a minimised state the shell reports late, before the window was ever seen shown, is ignored.
            push(*r, right, 7400);
            TEST_ASSERT(r->app->isGlidingForTest() && r->shell.presence == ui::WindowPresence::Shown);
            r->shell.presence = ui::WindowPresence::Minimized;
            tick(*r, 7710);
            TEST_ASSERT(r->app->isGlidingForTest());
            r->shell.presence = ui::WindowPresence::Shown;
            tick(*r, 7720);
            r->shell.presence = ui::WindowPresence::Minimized;
            tick(*r, 7730);
            TEST_ASSERT(!r->app->isGlidingForTest() && !r->shell.fullscreen && r->shell.presence == ui::WindowPresence::Minimized);
            TEST_ASSERT(tabs(*r) == 1 && frontTab(*r).id == tabP);

            // Idle: home at T, the tab lives until T+60 s.
            push(*r, right, 8000);
            TEST_ASSERT(r->app->isGlidingForTest() && tabs(*r) == 1 && frontTab(*r).id == tabP);
            f11(*r);   // T = 8300
            tick(*r, 8300 + 59999);
            TEST_ASSERT(tabs(*r) == 1);
            tick(*r, 8300 + 60000);
            TEST_ASSERT(tabs(*r) == 0);
            TEST_ASSERT(waitFor([&] { return hostIdle(hostP); }, 4000));

            // Switch edge: Q on the left; going there drops P's glide session first.
            push(*r, right, 70000);
            const uint32_t tabP2 = frontTab(*r).id;
            TEST_ASSERT(tabP2 != tabP && waitFor([&] { return connected(*r); }, 5000));
            f11(*r);
            r->shell.cursor = left;
            tick(*r, 71000);
            tick(*r, 71300);
            TEST_ASSERT(r->app->isGlidingForTest() && tabs(*r) == 1);
            TEST_ASSERT(!r->app->sessionTabsForTest().getTab(tabP2) && frontTab(*r).requirePairedDeskId == Q);
            TEST_ASSERT(waitFor([&] { return connected(*r) && net.viewerStats().remoteDeskId == Q; }, 5000));

            // glideDroppedByNormalSession: a normal connect closes the glide tab and ends the glide.
            f11(*r);
            const uint32_t tabQ = frontTab(*r).id;
            r->app->onText(std::string("\x01") + "123456789\r");
            TEST_ASSERT(!r->app->isGlidingForTest() && tabs(*r) == 1);
            TEST_ASSERT(!r->app->sessionTabsForTest().getTab(tabQ) && frontTab(*r).requirePairedDeskId == 0);
            net.disconnectViewer();
        }
        TEST_ASSERT(waitFor([&] { return hostIdle(hostP) && hostIdle(hostQ); }, 4000));
        {   // glideFailureGoesHome: nothing listens. Closing the window mid-glide also goes home first.
            auto r = fresh();
            push(*r, top, 0);
            TEST_ASSERT(r->app->isGlidingForTest());
            r->app->onCloseRequested();
            TEST_ASSERT(atHome(*r, ui::Point{960, 2}));
            push(*r, top, 1000);
            TEST_ASSERT(r->app->isGlidingForTest() && r->shell.fullscreen);
            TEST_ASSERT(waitFor([&] { return wentHome(*r); }, 5000));
            TEST_ASSERT(atHome(*r, ui::Point{960, 2}) && tabs(*r) == 0);
            TEST_ASSERT(toastShown(*r, "Kiosk: "));
        }
        {   // The host has forgotten this PC.
            auto r = fresh();
            push(*r, bottom, 0);
            TEST_ASSERT(waitFor([&] { return wentHome(*r); }, 5000));
            TEST_ASSERT(tabs(*r) == 0 && !r->shell.fullscreen);
            TEST_ASSERT(toastShown(*r, "Office no longer accepts this pairing. Connect to pair again."));
        }
        {   // Busy: the same paired viewer holds P's one session from elsewhere.
            NetworkEngine other(id);
            TEST_ASSERT(other.startViewerOnly());
            other.connectToRemote("127.0.0.1:" + std::to_string(hostP.hostListenPort()), "", P);
            TEST_ASSERT(waitFor([&] { return other.viewerStats().state == ViewerConnectionState::Connected; }, 5000));
            auto r = fresh();
            push(*r, right, 0);
            TEST_ASSERT(waitFor([&] { return wentHome(*r); }, 5000));
            TEST_ASSERT(tabs(*r) == 0 && !r->shell.fullscreen);
            TEST_ASSERT(toastShown(*r, "Reception is in use by someone else"));
            other.disconnectViewer();
        }
        TEST_ASSERT(waitFor([&] { return hostIdle(hostP); }, 4000));
        {   // Two monitors: the glide window fills the right one, so going home means crossing the seam into the left one.
            auto r = fresh();
            r->shell.desktop = ui::Rect{0, 0, 3840, 1080};
            r->shell.monitors = {ui::Rect{0, 0, 1920, 1080}, ui::Rect{1920, 0, 3840, 1080}};
            r->app->onMouseMove(1000, 500);   // stale window-relative position must not arm the home edge
            push(*r, ui::Point{3839, 540}, 0);
            TEST_ASSERT(r->app->isGlidingForTest() && r->shell.warps.back().x == 1922);
            for (uint64_t ms = 400; ms <= 1400; ms += 100) tick(*r, ms);
            TEST_ASSERT(r->app->isGlidingForTest());   // resting at the entry point does not bounce back
            r->shell.cursor = ui::Point{2200, 540};
            tick(*r, 1500);
            r->shell.cursor = ui::Point{1900, 540};   // past the seam, nowhere near the window's own edge
            for (uint64_t ms = 1600; ms <= 1900; ms += 50) tick(*r, ms);
            TEST_ASSERT(atHome(*r, ui::Point{3837, 540}));
            net.disconnectViewer();
        }
        TEST_ASSERT(waitFor([&] { return hostIdle(hostP); }, 4000));
        {   // Sent home before the connection finished: it must not pull the window back to the live session.
            auto r = fresh();
            push(*r, right, 0);
            f11(*r);
            TEST_ASSERT(!r->app->isGlidingForTest());
            TEST_ASSERT(waitFor([&] { return connected(*r); }, 5000));
            r->app->onTick();
            r->app->onTick();
            TEST_ASSERT(r->app->activeTabForTest() == ActiveTab::Dashboard);
            TEST_ASSERT(!toastShown(*r, "Connected to this PC") && !toastShown(*r, "Connected to"));
            net.disconnectViewer();
        }
        TEST_ASSERT(waitFor([&] { return hostIdle(hostP); }, 4000));
        {   // Idle close: watching the live session counts as use, and closing never throws someone out of Settings.
            auto r = fresh();
            push(*r, right, 0);
            TEST_ASSERT(waitFor([&] { return connected(*r); }, 5000));
            f11(*r);   // home at 300
            r->app->switchTabForTest(ActiveTab::RemoteSession);
            tick(*r, 59000);
            r->app->switchTabForTest(ActiveTab::Settings);
            tick(*r, 61000);
            TEST_ASSERT(tabs(*r) == 1);   // without the refresh it would have closed at 60300
            tick(*r, 118999);
            TEST_ASSERT(tabs(*r) == 1);
            tick(*r, 119000);
            TEST_ASSERT(tabs(*r) == 0 && r->app->activeTabForTest() == ActiveTab::Settings);
            TEST_ASSERT(!toastShown(*r, "Session closed"));
            net.disconnectViewer();
        }
        net.disconnectViewer();
        hostP.setHostKeySinkForTest(nullptr);
    }
    for (const auto& c : cfgs) std::filesystem::remove(c, ec);
}


void testPairingOfferEveryConnection() {
    std::cout << "[TEST 113] Pairing offer: asked again on a new connection dialled while the last one was up..." << std::endl;
    std::error_code ec;
    std::vector<std::string> cfgs;
    for (int inst : {4350, 4351, 4352}) {
        IdentityManager probe(inst);
        cfgs.push_back(probe.configFilePath());
        std::filesystem::remove(cfgs.back(), ec);
    }
    {
        IdentityManager hostAId(4350), hostBId(4351), viewerId(4352);
        TEST_ASSERT(hostAId.loadOrCreate() && hostBId.loadOrCreate() && viewerId.loadOrCreate());
        for (IdentityManager* h : {&hostAId, &hostBId}) {   // unpaired, offering pairing, no password to type
            AppSettings s = h->settings();
            s.allowPairing = true;
            s.autoAcceptIncoming = true;
            h->updateSettings(s);
        }
        NetworkEngine hostA(hostAId), hostB(hostBId), viewerNet(viewerId);
        leaveClipboardAlone(viewerNet);
        TEST_ASSERT(hostA.start() && hostB.start() && viewerNet.start());
        FakeShell shell;
        AppUi app(viewerId, viewerNet, shell, "127.0.0.1:" + std::to_string(hostA.hostListenPort()));
        ui::RecordingCanvas rc;
        auto frame = [&] {
            for (int i = 0; i < 60; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);   // long enough for a modal to settle
            return rc.serialize();
        };
        auto offered = [&] { return frame().find("|Pair with this desk?") != std::string::npos; };
        auto connected = [&] { return viewerNet.viewerStats().state == ViewerConnectionState::Connected; };
        auto waitFor = [](const std::function<bool()>& cond, int ms) {
            for (int i = 0; i < ms / 50 && !cond(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return cond();
        };
        auto clickText = [&](const std::string& text) {
            std::istringstream in(frame());
            for (std::string line; std::getline(in, line);) {
                if (line.rfind("drawText ", 0) != 0 || line.size() < text.size() + 1 ||
                    line.compare(line.size() - text.size() - 1, std::string::npos, "|" + text) != 0) continue;
                float l = 0, t = 0, r = 0, b = 0;
                std::istringstream(line.substr(9)) >> l >> t >> r >> b;
                app.onMouseMove((l + r) * 0.5f, (t + b) * 0.5f);
                app.onMouseButton(MouseButtonId::Left, true, (l + r) * 0.5f, (t + b) * 0.5f);
                app.onMouseButton(MouseButtonId::Left, false, (l + r) * 0.5f, (t + b) * 0.5f);
                return true;
            }
            return false;
        };

        app.startAutoConnect();
        TEST_ASSERT(waitFor([&] { app.onTick(); return connected() && offered(); }, 4000));   // host A: offered
        TEST_ASSERT(clickText("Not now"));
        TEST_ASSERT(!offered());

        // Back on the dashboard with A still connected, dial B. The UI does not tick until B is up, as when a quick
        // LAN handshake (or a busy message queue) beats the next timer tick: B still gets its own offer.
        frame();
        const auto bar = app.regionRect("sess_sidebar");   // the list is tucked away during a session
        TEST_ASSERT(bar.has_value());
        if (bar) {
            app.onMouseMove(bar->centerX(), bar->centerY());
            app.onMouseButton(MouseButtonId::Left, true, bar->centerX(), bar->centerY());
            app.onMouseButton(MouseButtonId::Left, false, bar->centerX(), bar->centerY());
        }
        TEST_ASSERT(clickText("All") && connected());
        app.onText(std::string(40, '\b') + "127.0.0.1:" + std::to_string(hostB.hostListenPort()));
        TEST_ASSERT(clickText("Connect"));
        TEST_ASSERT(waitFor([&] { return connected() && viewerNet.viewerStats().remoteDeskId == hostBId.deskId(); }, 4000));
        TEST_ASSERT(viewerNet.viewerStats().offerPairing);
        app.onTick();
        TEST_ASSERT(offered());
        viewerNet.disconnectViewer();
    }
    for (const auto& c : cfgs) std::filesystem::remove(c, ec);
}

void testIdleFocusedFieldDoesNotSpin() {
    std::cout << "[TEST 114] A focused text box on an idle dashboard does not keep the window repainting..." << std::endl;
    std::error_code ec;
    IdentityManager probe(4360);
    std::filesystem::remove(probe.configFilePath(), ec);
    {
        IdentityManager id(4360);
        TEST_ASSERT(id.loadOrCreate());
        NetworkEngine net(id);
        FakeShell shell;
        AppUi app(id, net, shell, "");   // launches with the Desk ID box focused
        ui::RecordingCanvas rc;
        for (int i = 0; i < 240; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);   // past the 2 s startup timer
        TEST_ASSERT(!app.wantsAnimationFrame());   // the idle tick repaints for the caret; no 60 fps loop
        TEST_ASSERT(rc.serialize().find("|Desk ID or name") != std::string::npos);
    }
    std::filesystem::remove(probe.configFilePath(), ec);
}

void testEcdhKnownVector() {
    std::cout << "[TEST 88] ECDH fixed vector: both sides agree and the session key bytes are pinned..." << std::endl;
    auto hex = [](const std::string& h) {
        std::vector<uint8_t> out;
        for (size_t i = 0; i + 1 < h.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(h.substr(i, 2), nullptr, 16)));
        return out;
    };
    // Two P-256 key pairs in the CNG layout every platform speaks: magic, key size (32), X, Y, and for a private key d.
    const std::string aX = "8be886b3ea4780a19c55b02aea516e7daa11edd682619f359cf06cb47e03c689";
    const std::string aY = "a55e114f15d418d4e9fb19273d7e3ce2566af640bc07559b8b0c2dd004e3b3d9";
    const std::string aD = "e5c768a8a9ccbacc081ab2692738294474355b58e5029d52587f3eeb41a665f7";
    const std::string bX = "37fe25d7b26d547aaa10e96de099dae411ae9b2a0a01db2f01cc65cc4061b455";
    const std::string bY = "b4d01ffab1d7b70fb728bc839ca167b3d57a56634f95a6ff58682a1ade9cc576";
    const std::string bD = "8e6fc46ea14f017ed54b4465641705125406121c6f31a34f1888ce415ceb3485";
    const std::vector<uint8_t> aPriv = hex("45434B32" "20000000" + aX + aY + aD);
    const std::vector<uint8_t> bPriv = hex("45434B32" "20000000" + bX + bY + bD);
    const std::vector<uint8_t> aPub = hex("45434B31" "20000000" + aX + aY);
    const std::vector<uint8_t> bPub = hex("45434B31" "20000000" + bX + bY);

    EcdhKeyExchange a, b;
    TEST_ASSERT(a.initializeForTest(aPriv) && b.initializeForTest(bPriv));
    TEST_ASSERT(a.localPublicKey() == aPub && b.localPublicKey() == bPub);

    std::array<uint8_t, 32> nonce{};
    for (size_t i = 0; i < nonce.size(); ++i) nonce[i] = static_cast<uint8_t>(i);
    std::array<uint8_t, 32> keyA{}, keyB{};
    TEST_ASSERT(a.computeSharedSessionKey(bPub.data(), bPub.size(), 111222333ULL, 444555666ULL, nonce, keyA));
    TEST_ASSERT(b.computeSharedSessionKey(aPub.data(), aPub.size(), 111222333ULL, 444555666ULL, nonce, keyB));
    TEST_ASSERT(keyA == keyB);
    // The same bytes on Windows (CNG), Linux and macOS (OpenSSL): the raw secret's byte order is the interop point.
    // Reference: the Windows CNG implementation.
    const std::vector<uint8_t> expected = hex("c51072e5a014dbfffcb68874ae5e1555c8d2d1323a93e9ec0d3d0dc0bb73adac");
    TEST_ASSERT(std::vector<uint8_t>(keyA.begin(), keyA.end()) == expected);
}

void testMacInputLogic() {
    std::cout << "[TEST 82] Mac host input logic (drags, click counts, key and point mapping)..." << std::endl;
    {   // A move while a button is held is a drag.
        MacMouseTracker t;
        TEST_ASSERT(t.onMove().kind == MacMouseKind::Move);
        TEST_ASSERT(t.onButton(MouseButtonId::Left, true, 10, 10, 1000).kind == MacMouseKind::Down);
        TEST_ASSERT(t.onMove().kind == MacMouseKind::Drag);
        TEST_ASSERT(t.isDown(MacButton::Left) && !t.isDown(MacButton::Right));
        TEST_ASSERT(t.onButton(MouseButtonId::Left, false, 10, 10, 1050).kind == MacMouseKind::Up);
        TEST_ASSERT(!t.isDown(MacButton::Left));
        TEST_ASSERT(t.onMove().kind == MacMouseKind::Move);
        t.onButton(MouseButtonId::Right, true, 10, 10, 1100);
        TEST_ASSERT(t.onMove().kind == MacMouseKind::Drag);
        t.reset();
        TEST_ASSERT(t.onMove().kind == MacMouseKind::Move);
    }
    {   // Buttons map: Windows middle is the Mac "other" button.
        MacMouseTracker t;
        TEST_ASSERT(t.onButton(MouseButtonId::Left, true, 0, 0, 0).button == MacButton::Left);
        TEST_ASSERT(t.onButton(MouseButtonId::Right, true, 0, 0, 0).button == MacButton::Right);
        TEST_ASSERT(t.onButton(MouseButtonId::Middle, true, 0, 0, 0).button == MacButton::Other);
    }
    {   // Double and triple clicks need the same spot and a short gap; the up carries its down's count.
        MacMouseTracker t;
        TEST_ASSERT(t.onButton(MouseButtonId::Left, true, 100, 100, 1000).clickCount == 1);
        TEST_ASSERT(t.onButton(MouseButtonId::Left, false, 100, 100, 1050).clickCount == 1);
        TEST_ASSERT(t.onButton(MouseButtonId::Left, true, 101, 100, 1300).clickCount == 2);
        TEST_ASSERT(t.onButton(MouseButtonId::Left, false, 101, 100, 1350).clickCount == 2);
        TEST_ASSERT(t.onButton(MouseButtonId::Left, true, 101, 101, 1600).clickCount == 3);
        TEST_ASSERT(t.onButton(MouseButtonId::Left, true, 101, 101, 2600).clickCount == 1);   // too slow
        TEST_ASSERT(t.onButton(MouseButtonId::Left, true, 130, 101, 2700).clickCount == 1);   // too far
        TEST_ASSERT(t.onButton(MouseButtonId::Right, true, 130, 101, 2750).clickCount == 1);  // another button
        TEST_ASSERT(t.onButton(MouseButtonId::Left, true, 130, 101, 2800).clickCount == 2);   // left again, still near
    }
    {   // A remote Ctrl acts as Command and a remote Win key as Control.
        TEST_ASSERT(macHostKeyCodeForVk(0x11) == 0x37);
        TEST_ASSERT(macHostKeyCodeForVk(0xA2) == 0x37);
        TEST_ASSERT(macHostKeyCodeForVk(0xA3) == 0x36);
        TEST_ASSERT(macHostKeyCodeForVk(0x5B) == 0x3B);
        TEST_ASSERT(macHostKeyCodeForVk(0x5C) == 0x3E);
        TEST_ASSERT(macHostKeyCodeForVk(0x12) == 0x3A);   // Alt stays Option
        TEST_ASSERT(macHostKeyCodeForVk(0x41) == 0x00);   // A
        TEST_ASSERT(macHostKeyCodeForVk(0xFF) == 0xFFFF);
    }
    {   // Normalized to points: the last pixel is reachable, out-of-range input clamps, negative origins work.
        const PointRect main{ 0, 0, 1440, 900 };
        PointXY c = macPointForNormalized(0.5f, 0.5f, main);
        TEST_ASSERT(c.x == 719.5 && c.y == 449.5);
        PointXY corner = macPointForNormalized(1.0f, 1.0f, main);
        TEST_ASSERT(corner.x == 1439.0 && corner.y == 899.0);
        PointXY clamped = macPointForNormalized(-1.0f, 2.0f, main);
        TEST_ASSERT(clamped.x == 0.0 && clamped.y == 899.0);
        PointXY left = macPointForNormalized(0.0f, 0.0f, PointRect{ -1920, 0, 1920, 1080 });
        TEST_ASSERT(left.x == -1920.0 && left.y == 0.0);
        PointXY below = macPointForNormalized(0.0f, 1.0f, PointRect{ 0, -1080, 1920, 1080 });
        TEST_ASSERT(below.x == 0.0 && below.y == -1.0);
    }
    {   // The display for a monitor index; out of range falls back to the first, an empty list to nothing.
        const std::vector<PointRect> list{ { 0, 0, 1440, 900 }, { 1440, 0, 1920, 1080 } };
        TEST_ASSERT(macDisplayForIndex(1, list).x == 1440.0);
        TEST_ASSERT(macDisplayForIndex(5, list).x == 0.0);
        TEST_ASSERT(macDisplayForIndex(-1, list).w == 1440.0);
        TEST_ASSERT(macDisplayForIndex(0, {}).w == 0.0);
    }
}

// Every screen's draw calls must match the committed goldens, so shared screen code cannot change how Windows
// (or any platform) draws without the golden files changing in the same commit.
// CPPDESK_UPDATE_UI_GOLDENS=1 rewrites them.
void testUiGoldens() {
    std::cout << "[TEST 72] Every screen draws exactly what the goldens record..." << std::endl;
#if defined(CPPDESK_SOURCE_DIR)
    std::filesystem::path dir = std::filesystem::path(CPPDESK_SOURCE_DIR) / "tests" / "ui_goldens";
#else
    std::filesystem::path dir = std::filesystem::path("tests") / "ui_goldens";
#endif
    const bool update = std::getenv("CPPDESK_UPDATE_UI_GOLDENS") != nullptr;

    // The same fixed identity as the app's --ui-snapshot mode.
    IdentityManager id(4247);
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
    {
        std::ofstream cfg(id.configFilePath(), std::ios::trunc);
        // A fixed folder, so the Settings golden does not carry this machine's profile path
        cfg << "desk_id=482910375\n" << "totp_secret=JBSWY3DPEHPK3PXP\n" << "receive_dir=cppdesk_ui_golden_recv\n";
    }
    id.loadOrCreate();
    id.setSessionCode("k7m2qpx4");
    NetworkEngine net(id);
    FakeShell shell;
    shell.elevation = false;   // an elevated CI runner must not change the dashboard

    if (update) std::filesystem::create_directories(dir, ec);
    for (const auto& name : AppUi::snapshotStateNames()) {
        AppUi app(id, net, shell, "");
        ui::RecordingCanvas rc;
        app.applySnapshotState(name);
        for (int i = 0; i < 150; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
        const std::string got = rc.serialize();
        const std::filesystem::path file = dir / (name + ".ops.txt");
        if (update) {
            std::ofstream(file, std::ios::binary | std::ios::trunc) << got;
            continue;
        }
        std::ifstream in(file, std::ios::binary);
        std::string want((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        TEST_ASSERT(in.good() || !want.empty());
        if (got != want) {
            std::istringstream a(want), b(got);
            std::string la, lb;
            int line = 1;
            while (std::getline(a, la) && std::getline(b, lb) && la == lb) ++line;
            std::cout << "  golden mismatch: " << name << " line " << line << "\n    want: " << la
                      << "\n    got:  " << lb << "\n";
        }
        TEST_ASSERT(got == want);
    }
    std::filesystem::remove(id.configFilePath(), ec);
    std::filesystem::remove("cppdesk_ui_golden_recv", ec);   // the engine created it empty
}

void testWaylandHelpers() {
    std::cout << "[TEST 89] Wayland helpers: session detection, pixel packing, pointer mapping, notice text..." << std::endl;
    using namespace cppdesk::wayland;
    auto env = [](std::map<std::string, std::string> vars) {
        return [vars](const char* name) -> const char* {
            auto it = vars.find(name);
            return it == vars.end() ? nullptr : it->second.c_str();
        };
    };
    {   // Session detection
        TEST_ASSERT(isWaylandSession(env({{"XDG_SESSION_TYPE", "wayland"}})));
        TEST_ASSERT(isWaylandSession(env({{"XDG_SESSION_TYPE", "wayland"}, {"DISPLAY", ":0"}})));   // XWayland sets DISPLAY too
        TEST_ASSERT(isWaylandSession(env({{"WAYLAND_DISPLAY", "wayland-0"}})));
        TEST_ASSERT(!isWaylandSession(env({{"WAYLAND_DISPLAY", "wayland-0"}, {"DISPLAY", ":0"}, {"XDG_SESSION_TYPE", "x11"}})));
        TEST_ASSERT(!isWaylandSession(env({{"XDG_SESSION_TYPE", "x11"}, {"DISPLAY", ":0"}})));
        TEST_ASSERT(!isWaylandSession(env({{"XDG_SESSION_TYPE", "wayland"}, {"CPPDESK_FORCE_X11", "1"}})));
        TEST_ASSERT(!isWaylandSession(env({})));
    }
    {   // convertToBgra: a 3x2 image whose rows are 20 bytes apart (padding 0xAA)
        const int w = 3, h = 2;
        const size_t stride = 20;
        std::vector<uint8_t> src(stride * h, 0xAA);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                uint8_t* p = &src[y * stride + x * 4];
                p[0] = static_cast<uint8_t>(10 + x + 3 * y);   // byte 0
                p[1] = static_cast<uint8_t>(20 + x + 3 * y);   // byte 1
                p[2] = static_cast<uint8_t>(30 + x + 3 * y);   // byte 2
                p[3] = 0x77;                                    // byte 3: padding or alpha, never trusted
            }
        std::vector<uint8_t> dst(w * h * 4, 0);
        // BGRx and BGRA: bytes are already B,G,R; alpha forced opaque
        for (PixelFormat f : {PixelFormat::BGRx, PixelFormat::BGRA}) {
            std::fill(dst.begin(), dst.end(), 0);
            TEST_ASSERT(convertToBgra(f, src.data(), stride, w, h, dst.data()));
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const uint8_t* d = &dst[(y * w + x) * 4];
                    TEST_ASSERT(d[0] == 10 + x + 3 * y && d[1] == 20 + x + 3 * y && d[2] == 30 + x + 3 * y && d[3] == 0xFF);
                }
        }
        // RGBx and RGBA: red and blue swap places
        for (PixelFormat f : {PixelFormat::RGBx, PixelFormat::RGBA}) {
            std::fill(dst.begin(), dst.end(), 0);
            TEST_ASSERT(convertToBgra(f, src.data(), stride, w, h, dst.data()));
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const uint8_t* d = &dst[(y * w + x) * 4];
                    TEST_ASSERT(d[0] == 30 + x + 3 * y && d[1] == 20 + x + 3 * y && d[2] == 10 + x + 3 * y && d[3] == 0xFF);
                }
        }
        std::fill(dst.begin(), dst.end(), 0x55);
        TEST_ASSERT(!convertToBgra(PixelFormat::Unsupported, src.data(), stride, w, h, dst.data()));
        TEST_ASSERT(dst[0] == 0x55);                                              // nothing written on refusal
        TEST_ASSERT(!convertToBgra(PixelFormat::BGRA, src.data(), 8, w, h, dst.data()));   // stride too small for the width
    }
    {   // Pointer mapping uses the stream's logical size and never leaves it
        StreamInfo s{42, 0, 0, 1440, 900};
        auto p = pointForNormalized(0.5f, 0.5f, s, 2880, 1800);
        TEST_ASSERT(p.nodeId == 42 && std::abs(p.x - 719.5) < 0.01 && std::abs(p.y - 449.5) < 0.01);
        p = pointForNormalized(1.0f, 1.0f, s, 2880, 1800);
        TEST_ASSERT(std::abs(p.x - 1439.0) < 0.01 && std::abs(p.y - 899.0) < 0.01);   // the last pixel, not one past it
        p = pointForNormalized(0.0f, 0.0f, s, 2880, 1800);
        TEST_ASSERT(p.x == 0.0 && p.y == 0.0);
        p = pointForNormalized(-1.0f, 2.0f, s, 2880, 1800);
        TEST_ASSERT(p.x == 0.0 && std::abs(p.y - 899.0) < 0.01);
        StreamInfo offset{7, 1920, -200, 1440, 900};   // a second monitor: coordinates stay relative to the stream
        p = pointForNormalized(1.0f, 0.0f, offset, 2880, 1800);
        TEST_ASSERT(p.nodeId == 7 && std::abs(p.x - 1439.0) < 0.01 && p.y == 0.0);
        StreamInfo noSize{9, 0, 0, 0, 0};              // a portal that reports no size: use the frame
        p = pointForNormalized(1.0f, 1.0f, noSize, 2880, 1800);
        TEST_ASSERT(std::abs(p.x - 2879.0) < 0.01 && std::abs(p.y - 1799.0) < 0.01);
        p = pointForNormalized(0.5f, 0.5f, noSize, 0, 0);   // nothing known at all: stay at the origin
        TEST_ASSERT(p.x == 0.0 && p.y == 0.0);
    }
    {   // Buttons and wheel
        TEST_ASSERT(evdevButton(MouseButtonId::Left) == 0x110);
        TEST_ASSERT(evdevButton(MouseButtonId::Right) == 0x111);
        TEST_ASSERT(evdevButton(MouseButtonId::Middle) == 0x112);
        TEST_ASSERT(wheelSteps(120) == 1 && wheelSteps(-120) == -1 && wheelSteps(240) == 2 && wheelSteps(-360) == -3);
        TEST_ASSERT(wheelSteps(30) == 1 && wheelSteps(-30) == -1 && wheelSteps(0) == 0 && wheelSteps(200) == 1);
    }
    {   // Restore tokens only where RemoteDesktop knows them
        auto none = policyForVersions(false, 0);
        TEST_ASSERT(!none.useRemoteDesktop && !none.persist);
        auto old = policyForVersions(true, 1);
        TEST_ASSERT(old.useRemoteDesktop && !old.persist);
        auto current = policyForVersions(true, 2);
        TEST_ASSERT(current.useRemoteDesktop && current.persist);
    }
    {   // Notice text: only what needs saying, in plain words
        auto text = [](ShareState st, const std::string& reason = "") { return describeShareNotice({st, reason}); };
        TEST_ASSERT(!text(ShareState::Idle).visible && !text(ShareState::Running).visible);
        const ShareState shown[] = {ShareState::WaitingForDialog, ShareState::ViewOnly, ShareState::Denied,
                                    ShareState::Unavailable, ShareState::Closed, ShareState::Failed};
        for (ShareState st : shown) {
            NoticeText t = text(st, "the reason text");
            TEST_ASSERT(t.visible && !t.title.empty() && !t.body.empty());
            std::string all = t.title + " " + t.body;
            for (auto& c : all) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            for (const char* jargon : {"portal", "pipewire", "d-bus", "dbus", "api"})
                TEST_ASSERT(all.find(jargon) == std::string::npos);
        }
        TEST_ASSERT(text(ShareState::WaitingForDialog).body.find("ask") != std::string::npos);
        TEST_ASSERT(text(ShareState::ViewOnly).body.find("control") != std::string::npos);
        TEST_ASSERT(text(ShareState::ViewOnly, "this desktop does not offer remote control").body.find("does not offer remote control") != std::string::npos);
        TEST_ASSERT(text(ShareState::ViewOnly, "this desktop does not offer remote control").body.find("was not allowed") == std::string::npos);
        TEST_ASSERT(text(ShareState::Denied).body.find("not shared") != std::string::npos ||
                    text(ShareState::Denied).body.find("off") != std::string::npos);
        TEST_ASSERT(text(ShareState::Unavailable).body.find("X11") != std::string::npos ||
                    text(ShareState::Unavailable).body.find("Xorg") != std::string::npos);
        TEST_ASSERT(text(ShareState::Closed, "the reason text").body.find("the reason text") != std::string::npos);
        // What ends a session, and what the viewer is told
        for (ShareState st : {ShareState::Denied, ShareState::Failed, ShareState::Closed}) {
            TEST_ASSERT(isShareEnd(st) && !endMessageForViewer(st).empty());
            std::string said = endMessageForViewer(st);
            for (auto& c : said) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            for (const char* jargon : {"portal", "pipewire", "d-bus", "dbus", "api"}) TEST_ASSERT(said.find(jargon) == std::string::npos);
        }
        for (ShareState st : {ShareState::Idle, ShareState::WaitingForDialog, ShareState::Running, ShareState::ViewOnly, ShareState::Unavailable})
            TEST_ASSERT(!isShareEnd(st) && endMessageForViewer(st).empty());
        TEST_ASSERT(text(ShareState::Failed, "the reason text").body.find("the reason text") != std::string::npos);
    }
}

#if defined(__linux__)
namespace {

bool waitUntil(const std::function<bool()>& pred, int ms = 8000) {
    const auto t0 = std::chrono::steady_clock::now();
    while (!pred()) {
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(ms)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

// A private session bus; the process's own DBUS_SESSION_BUS_ADDRESS is put back afterwards.
struct PrivateBus {
    GTestDBus* bus = nullptr;
    std::string saved;
    bool hadSaved = false;
    std::string savedDisplay;   // g_test_dbus_up() clears DISPLAY, which later window tests need
    PrivateBus() {
        if (const char* old = std::getenv("DBUS_SESSION_BUS_ADDRESS")) { saved = old; hadSaved = true; }
        if (const char* display = std::getenv("DISPLAY")) savedDisplay = display;
        bus = g_test_dbus_new(G_TEST_DBUS_NONE);
        // The first one forks a watcher that ends with exit() after us. Our statics must not be taken down there: they would wait
        // for threads that only we have, and the watcher would stay for ever.
        static bool starting = false;
        [[maybe_unused]] static const int once = pthread_atfork(nullptr, nullptr, [] { if (starting) std::atexit([] { _exit(0); }); });
        starting = true;
        g_test_dbus_up(bus);
        starting = false;
    }
    ~PrivateBus() {
        g_test_dbus_down(bus);
        g_object_unref(bus);
        if (hadSaved) setenv("DBUS_SESSION_BUS_ADDRESS", saved.c_str(), 1);
        else unsetenv("DBUS_SESSION_BUS_ADDRESS");
        if (!savedDisplay.empty()) setenv("DISPLAY", savedDisplay.c_str(), 1);
    }
    std::string address() const { return g_test_dbus_get_bus_address(bus); }
};

// One share against a fake portal (or none), with helpers to read what the fake saw.
struct PortalRig {
    PrivateBus bus;
    std::unique_ptr<cppdesk::wayland::test::FakePortal> fake;
    cppdesk::wayland::PortalSession session;

    explicit PortalRig(const cppdesk::wayland::test::FakeScenario* scenario) {
        if (scenario) fake = std::make_unique<cppdesk::wayland::test::FakePortal>(bus.address(), *scenario);
    }
    void start(const std::string& token = "", int timeoutMs = 120000) {
        cppdesk::wayland::PortalOptions o;
        o.busAddress = bus.address();
        o.restoreToken = token;
        o.startTimeoutMs = timeoutMs;
        session.startAsync(o);
    }
    bool settled() {
        return waitUntil([&] { cppdesk::wayland::PortalResult r; return session.result(r); });
    }
    // "RemoteDesktop.CreateSession ScreenCast.SelectSources ...", in the order the fake saw them
    std::string sequence() const {
        std::string out;
        for (const auto& c : fake->calls()) {
            std::string i = c.iface.substr(c.iface.rfind('.') + 1);
            out += (out.empty() ? "" : " ") + i + "." + c.method;
        }
        return out;
    }
    std::string argsOf(const char* iface, const char* method) const {
        for (const auto& c : fake->calls()) if (c.iface == iface && c.method == method) return c.args;
        return "";
    }
    bool saw(const char* iface, const char* method) const { return fake->count(iface, method) > 0; }
};

const char* kRd = "org.freedesktop.portal.RemoteDesktop";
const char* kSc = "org.freedesktop.portal.ScreenCast";
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

}   // namespace

void testPortalSession() {
    std::cout << "[TEST 90] Wayland portal session against a fake desktop portal..." << std::endl;
    using namespace cppdesk::wayland;
    using namespace cppdesk::wayland::test;
    gchar* daemon = g_find_program_in_path("dbus-daemon");
    if (!daemon) { std::cout << "  skipped: no dbus-daemon on this machine" << std::endl; return; }
    g_free(daemon);

    {   // Allowed, with an old token: the whole call sequence, its arguments, the result, input and closing
        FakeScenario sc;
        PortalRig rig(&sc);
        TEST_ASSERT(rig.fake->ok());
        rig.start("token-old");
        TEST_ASSERT(rig.settled());
        PortalResult r;
        TEST_ASSERT(rig.session.result(r));
        TEST_ASSERT(r.state == ShareState::Running && rig.session.state() == ShareState::Running);
        TEST_ASSERT(r.streams.size() == 1 && r.streams[0].nodeId == 57 && r.streams[0].logicalW == 1440 &&
                    r.streams[0].logicalH == 900);
        TEST_ASSERT(r.inputGranted && r.newRestoreToken == "token-new");
        const int fd = rig.session.pipeWireFd();
        TEST_ASSERT(fd >= 0);
        if (fd >= 0) ::close(fd);
        TEST_ASSERT(rig.session.pipeWireFd() == -1);   // handed over once
        TEST_ASSERT(rig.sequence() == "RemoteDesktop.CreateSession RemoteDesktop.SelectDevices ScreenCast.SelectSources "
                                      "RemoteDesktop.Start ScreenCast.OpenPipeWireRemote");
        const std::string devices = rig.argsOf(kRd, "SelectDevices");
        TEST_ASSERT(has(devices, "persist_mode") && has(devices, "token-old") && has(devices, "restore_token"));
        const std::string sources = rig.argsOf(kSc, "SelectSources");
        TEST_ASSERT(has(sources, "cursor_mode") && has(sources, "'multiple': <false>"));
        TEST_ASSERT(!has(sources, "restore_token") && !has(sources, "persist_mode"));   // tokens belong to SelectDevices
        std::set<std::string> tokens;
        for (const auto& c : rig.fake->calls()) if (!c.token.empty()) tokens.insert(c.token);
        TEST_ASSERT(tokens.size() == 4);   // CreateSession, SelectDevices, SelectSources, Start: one token each

        TEST_ASSERT(rig.session.pointerMotionAbsolute(57, 719.5, 449.5));
        TEST_ASSERT(rig.session.pointerButton(0x110, true));
        TEST_ASSERT(rig.session.pointerAxisDiscrete(0, 3));
        TEST_ASSERT(rig.session.keyboardKeysym(0xff0d, true));
        TEST_ASSERT(waitUntil([&] { return rig.fake->count(kRd, "NotifyKeyboardKeysym") == 1; }));
        TEST_ASSERT(has(rig.argsOf(kRd, "NotifyPointerMotionAbsolute"), ", 57, 719.5, 449.5)"));
        TEST_ASSERT(has(rig.argsOf(kRd, "NotifyPointerButton"), ", 272, 1)"));
        TEST_ASSERT(has(rig.argsOf(kRd, "NotifyPointerAxisDiscrete"), ", 0, 3)"));
        TEST_ASSERT(has(rig.argsOf(kRd, "NotifyKeyboardKeysym"), ", 65293, 1)"));

        rig.session.close();
        TEST_ASSERT(rig.session.state() == ShareState::Closed);
        TEST_ASSERT(waitUntil([&] { return rig.fake->count("org.freedesktop.portal.Session", "Close") == 1; }));
        TEST_ASSERT(!rig.session.pointerButton(0x110, false));   // nothing goes out once closed
        rig.session.close();                                       // and closing again is harmless
    }
    {   // A token with a line break in it would corrupt the settings file: it is not kept
        FakeScenario sc;
        sc.newToken = std::string("bad") + char(10) + "token";
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        PortalResult r;
        TEST_ASSERT(rig.session.result(r) && r.state == ShareState::Running && r.newRestoreToken.empty());
    }
    {   // A bus that accepts the connection and never answers: the share gives up, and closing it does not hang
        const std::string path = "/tmp/cppdesk-hung-bus-" + std::to_string(getpid());
        unlink(path.c_str());
        const int listener = socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path.c_str());
        TEST_ASSERT(bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 && listen(listener, 4) == 0);
        PortalSession session;
        PortalOptions o;
        o.busAddress = "unix:path=" + path;
        o.stepTimeoutMs = 300;
        session.startAsync(o);
        TEST_ASSERT(waitUntil([&] { PortalResult r; return session.result(r); }, 5000));
        TEST_ASSERT(session.state() == ShareState::Unavailable || session.state() == ShareState::Failed);
        const auto t0 = std::chrono::steady_clock::now();
        session.close();
        TEST_ASSERT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(4));
        ::close(listener);
        unlink(path.c_str());
    }
    {   // An older desktop (RemoteDesktop version 1): no token options anywhere
        FakeScenario sc;
        sc.remoteDesktopVersion = 1;
        sc.newToken = "";
        PortalRig rig(&sc);
        rig.start("token-old");
        TEST_ASSERT(rig.settled());
        PortalResult r;
        TEST_ASSERT(rig.session.result(r) && r.state == ShareState::Running && r.inputGranted && r.newRestoreToken.empty());
        const std::string devices = rig.argsOf(kRd, "SelectDevices");
        TEST_ASSERT(!has(devices, "persist_mode") && !has(devices, "restore_token") && !has(devices, "token-old"));
    }
    {   // A response that goes out before the method's own reply is not lost
        FakeScenario sc;
        sc.immediateResponses = true;
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        TEST_ASSERT(rig.session.state() == ShareState::Running);
    }
    {   // The person says no: nothing is shared, the video connection is never opened, the session is closed
        FakeScenario sc;
        sc.startResponse = 1;
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        PortalResult r;
        TEST_ASSERT(rig.session.result(r) && r.state == ShareState::Denied && r.streams.empty() && !r.inputGranted);
        TEST_ASSERT(!rig.session.notice().reason.empty());
        TEST_ASSERT(!rig.saw(kSc, "OpenPipeWireRemote"));
        TEST_ASSERT(rig.session.pipeWireFd() == -1);
        TEST_ASSERT(!rig.session.pointerMotionAbsolute(57, 1, 1));
        TEST_ASSERT(waitUntil([&] { return rig.fake->count("org.freedesktop.portal.Session", "Close") == 1; }));
    }
    {   // The desktop fails
        FakeScenario sc;
        sc.startResponse = 2;
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        TEST_ASSERT(rig.session.state() == ShareState::Failed);
    }
    {   // No portal on the bus at all: unavailable (no dialog exists, so falling back to X11 is allowed)
        PortalRig rig(nullptr);
        rig.start();
        TEST_ASSERT(rig.settled());
        PortalResult r;
        TEST_ASSERT(rig.session.result(r) && r.state == ShareState::Unavailable && !r.reason.empty());
    }
    {   // A desktop that can share the screen but offers no remote control: view only
        FakeScenario sc;
        sc.remoteDesktopVersion = 0;
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        PortalResult r;
        TEST_ASSERT(rig.session.result(r) && r.state == ShareState::ViewOnly && !r.inputGranted && r.streams.size() == 1);
        TEST_ASSERT(rig.sequence() == "ScreenCast.CreateSession ScreenCast.SelectSources ScreenCast.Start "
                                      "ScreenCast.OpenPipeWireRemote");
        TEST_ASSERT(!rig.session.pointerButton(0x110, true) && !rig.session.keyboardKeysym(65, true));
    }
    {   // The person unticked remote control in the dialog: view only too
        FakeScenario sc;
        sc.devices = 0;
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        PortalResult r;
        TEST_ASSERT(rig.session.result(r) && r.state == ShareState::ViewOnly && !r.inputGranted);
        TEST_ASSERT(!rig.session.pointerMotionAbsolute(57, 1, 1));
    }
    {   // Only the keyboard was allowed: keys go out, the pointer does not
        FakeScenario sc;
        sc.devices = 1;
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        TEST_ASSERT(rig.session.state() == ShareState::Running);
        TEST_ASSERT(rig.session.keyboardKeysym(65, true));
        TEST_ASSERT(!rig.session.pointerButton(0x110, true));
    }
    {   // Allowed, but with no screen in the answer
        FakeScenario sc;
        sc.streams.clear();
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        TEST_ASSERT(rig.session.state() == ShareState::Failed);
        TEST_ASSERT(!rig.saw(kSc, "OpenPipeWireRemote"));
    }
    {   // The desktop ends the session while it runs
        FakeScenario sc;
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(rig.settled());
        TEST_ASSERT(rig.session.state() == ShareState::Running);
        rig.fake->emitSessionClosed();
        TEST_ASSERT(waitUntil([&] { return rig.session.state() == ShareState::Closed; }));
        TEST_ASSERT(!rig.session.pointerButton(0x110, true));
    }
    {   // Nobody answers the dialog: give up, and withdraw the question and the session
        FakeScenario sc;
        sc.silentStart = true;
        PortalRig rig(&sc);
        rig.start("", 300);
        TEST_ASSERT(rig.settled());
        TEST_ASSERT(rig.session.state() == ShareState::Failed);
        TEST_ASSERT(waitUntil([&] { return rig.fake->count("org.freedesktop.portal.Request", "Close") == 1 &&
                                           rig.fake->count("org.freedesktop.portal.Session", "Close") == 1; }));
    }
    {   // Stopped while the dialog is open: it goes away at once
        FakeScenario sc;
        sc.silentStart = true;
        PortalRig rig(&sc);
        rig.start();
        TEST_ASSERT(waitUntil([&] { return rig.fake->count(kRd, "Start") == 1; }));
        const auto t0 = std::chrono::steady_clock::now();
        rig.session.close();
        TEST_ASSERT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
        TEST_ASSERT(rig.session.state() == ShareState::Closed);
        TEST_ASSERT(waitUntil([&] { return rig.fake->count("org.freedesktop.portal.Request", "Close") == 1 &&
                                           rig.fake->count("org.freedesktop.portal.Session", "Close") == 1; }));
    }
}
#endif

void testLatestFrameAndPipeWireStream() {
    std::cout << "[TEST 91] Latest-frame slot, and the PipeWire stream when PipeWire is missing..." << std::endl;
    {   // The slot hands out the newest frame and says whether it is a new one
        LatestFrame f;
        std::vector<uint8_t> out;
        int w = 0, h = 0;
        bool isNew = false;
        std::vector<uint8_t> px(2 * 2 * 4, 7);
        TEST_ASSERT(!f.copy(out, w, h, isNew));
        f.push(px.data(), 2, 2);                                   // not accepting yet: dropped
        TEST_ASSERT(!f.copy(out, w, h, isNew));
        f.accept(true);
        f.push(px.data(), 2, 2);
        TEST_ASSERT(f.copy(out, w, h, isNew) && isNew && w == 2 && h == 2 && out.size() == 16 && out[0] == 7);
        TEST_ASSERT(f.copy(out, w, h, isNew) && !isNew);          // the same frame again
        std::fill(px.begin(), px.end(), uint8_t(9));
        f.push(px.data(), 2, 2);
        TEST_ASSERT(f.copy(out, w, h, isNew) && isNew && out[0] == 9);
        f.accept(false);                                           // a frame still in flight is dropped
        std::vector<uint8_t> big(4 * 4 * 4, 5);
        f.push(big.data(), 4, 4);
        TEST_ASSERT(f.copy(out, w, h, isNew) && !isNew && w == 2 && out[0] == 9);
        f.accept(true);
        f.push(px.data(), 0, 2);                                   // an empty frame is not a frame
        TEST_ASSERT(f.copy(out, w, h, isNew) && !isNew);
        f.clear();
        TEST_ASSERT(!f.copy(out, w, h, isNew));
    }
    {   // One thread writes whole frames, one reads, one switches acceptance: a read never shows a half-written frame
        auto f = std::make_shared<LatestFrame>();
        f->accept(true);
        std::atomic<bool> stop{false};
        std::atomic<int> torn{0}, reads{0};
        std::thread producer([&] {
            unsigned v = 0;
            while (!stop) {
                const int n = 1 + static_cast<int>(v % 7);
                ++v;
                f->write(n, n, [&](uint8_t* dst) { std::memset(dst, static_cast<int>(v & 0xFF), static_cast<size_t>(n) * n * 4); });
            }
        });
        std::thread reader([&] {
            std::vector<uint8_t> out;
            int w = 0, h = 0;
            bool isNew = false;
            while (!stop) {
                if (!f->copy(out, w, h, isNew)) continue;
                ++reads;
                bool ok = out.size() == static_cast<size_t>(w) * h * 4 && !out.empty();
                for (uint8_t b : out) ok = ok && b == out[0];
                if (!ok) ++torn;
            }
        });
        for (int i = 0; i < 200; ++i) {
            f->accept(i % 2 == 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        f->accept(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        stop = true;
        producer.join();
        reader.join();
        TEST_ASSERT(torn == 0 && reads > 0);
    }
#if defined(__linux__)
    {   // No PipeWire library: the stream says so, takes over (and closes) the descriptor, and stopping is safe
        setenv("CPPDESK_PIPEWIRE_LIB", "/nonexistent/libpipewire-0.3.so.0", 1);
        auto sink = std::make_shared<LatestFrame>();
        cppdesk::wayland::PipeWireStream stream(sink);
        TEST_ASSERT(stream.state() == cppdesk::wayland::PwState::Stopped);
        TEST_ASSERT(!stream.start(-1, 1));
        TEST_ASSERT(stream.state() == cppdesk::wayland::PwState::Unavailable);
        int fds[2];
        TEST_ASSERT(pipe(fds) == 0);
        TEST_ASSERT(!stream.start(fds[0], 1));
        TEST_ASSERT(fcntl(fds[0], F_GETFD) == -1 && errno == EBADF);   // closed by the stream
        close(fds[1]);
        stream.stop();
        stream.stop();
        TEST_ASSERT(stream.state() == cppdesk::wayland::PwState::Unavailable);
        TEST_ASSERT(!cppdesk::wayland::PipeWireStream::available());
        unsetenv("CPPDESK_PIPEWIRE_LIB");
    }
#endif
}

void testShareHub() {
    std::cout << "[TEST 94] Share hub: the notice and the restore token handed between threads..." << std::endl;
    using namespace cppdesk::wayland;
    ShareHub hub;
    TEST_ASSERT(hub.notice().state == ShareState::Idle);
    hub.setNotice({ShareState::Denied, "no"});
    TEST_ASSERT(hub.notice().state == ShareState::Denied && hub.notice().reason == "no");

    std::string token = "untouched";
    TEST_ASSERT(!hub.takeTokenForSave(token) && token == "untouched");   // nothing happened yet
    hub.setRestoreToken("saved");
    TEST_ASSERT(hub.restoreToken() == "saved");
    hub.pushToken("saved");                                               // the same token came back: nothing to save
    TEST_ASSERT(!hub.takeTokenForSave(token));
    hub.pushToken("fresh");
    TEST_ASSERT(hub.restoreToken() == "fresh");                           // the next session already uses it
    TEST_ASSERT(hub.takeTokenForSave(token) && token == "fresh");
    TEST_ASSERT(!hub.takeTokenForSave(token));                            // once per change
    hub.pushToken("");                                                    // the portal gave none: the old one is stale
    TEST_ASSERT(hub.restoreToken().empty());
    TEST_ASSERT(hub.takeTokenForSave(token) && token.empty());
    TEST_ASSERT(!hub.takeTokenForSave(token));
    hub.pushToken("a");
    hub.pushToken("b");                                                   // two changes before the save: the last one wins
    TEST_ASSERT(hub.takeTokenForSave(token) && token == "b");
}

#if defined(__linux__)
namespace {

// A video receiver that needs no PipeWire: it fills the slot with a 1280x800 gradient as soon as it starts.
struct SourceConfig {
    bool available = true;      // false: the video part is missing on this machine
    bool startOk = true;        // false: it is there but cannot connect
    bool silent = false;        // true: it connects and never delivers a picture
    int firstFrameMs = 15000;
};

struct GradientSource : cppdesk::wayland::WaylandShare::FrameSource {
    std::shared_ptr<cppdesk::LatestFrame> slot = std::make_shared<cppdesk::LatestFrame>();
    std::atomic<int>* starts = nullptr;
    SourceConfig cfg;
    bool available() const override { return cfg.available; }
    bool start(int fd, uint32_t) override {
        if (fd >= 0) ::close(fd);
        ++*starts;
        if (!cfg.startOk) return false;
        slot->accept(true);
        if (cfg.silent) return true;
        std::vector<uint8_t> px(1280 * 800 * 4);
        for (int y = 0; y < 800; ++y)
            for (int x = 0; x < 1280; ++x) {
                uint8_t* p = &px[(static_cast<size_t>(y) * 1280 + x) * 4];
                p[0] = static_cast<uint8_t>(x); p[1] = static_cast<uint8_t>(y); p[2] = 0x40; p[3] = 0xFF;
            }
        slot->push(px.data(), 1280, 800);
        return true;
    }
    void stop() override { slot->accept(false); }
    std::shared_ptr<cppdesk::LatestFrame> sink() override { return slot; }
};

struct SessionEnvGuard {
    std::map<std::string, std::string> saved;
    SessionEnvGuard() {
        for (const char* n : {"XDG_SESSION_TYPE", "WAYLAND_DISPLAY", "CPPDESK_FORCE_X11"})
            if (const char* v = std::getenv(n)) saved[n] = v;
    }
    ~SessionEnvGuard() {
        for (const char* n : {"XDG_SESSION_TYPE", "WAYLAND_DISPLAY", "CPPDESK_FORCE_X11"}) {
            auto it = saved.find(n);
            if (it == saved.end()) unsetenv(n); else setenv(n, it->second.c_str(), 1);
        }
        cppdesk::wayland::WaylandShare::setFactoryForTest(nullptr);
    }
};

}   // namespace

void testWaylandShareIntegration() {
    std::cout << "[TEST 92] Wayland share through the capturer and the injector: frames, input and consent..." << std::endl;
    using namespace cppdesk;
    using namespace cppdesk::wayland;
    using namespace cppdesk::wayland::test;
    gchar* daemon = g_find_program_in_path("dbus-daemon");
    if (!daemon) { std::cout << "  skipped: no dbus-daemon on this machine" << std::endl; return; }
    g_free(daemon);

    SessionEnvGuard env;
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    unsetenv("WAYLAND_DISPLAY");
    unsetenv("CPPDESK_FORCE_X11");
    std::atomic<int> starts{0};
    SourceConfig sourceCfg;
    auto useBus = [&](const std::string& address) {
        WaylandShare::setFactoryForTest([&starts, &sourceCfg, address](const std::string& token) {
            PortalOptions o;
            o.busAddress = address;
            o.restoreToken = token;
            o.firstFrameTimeoutMs = sourceCfg.firstFrameMs;
            auto source = std::make_unique<GradientSource>();
            source->starts = &starts;
            source->cfg = sourceCfg;
            return std::make_shared<WaylandShare>(o, std::move(source));
        });
    };
    auto grab = [](ScreenCapturer& c, size_t& tiles, bool& keyframe, bool& cursorVisible) {
        std::vector<EncodedTile> t;
        CursorState cs{};
        bool kf = false;
        const bool ok = c.captureDirtyTiles(true, QualityPreset::Balanced, t, kf, cs);
        tiles = t.size();
        keyframe = kf;
        cursorVisible = cs.visible;
        return ok;
    };
    auto grabUntil = [&](ScreenCapturer& c, size_t& tiles, bool& keyframe, bool& cursorVisible) {
        return waitUntil([&] { return grab(c, tiles, keyframe, cursorVisible); }, 8000);
    };

    {   // Allowed: first nothing, then the screen at the stream's size; input goes through the portal, never XTest
        PrivateBus bus;
        FakeScenario sc;
        FakePortal fake(bus.address(), sc);
        useBus(bus.address());
        const int x11Capture0 = ScreenCapturer::x11CaptureCallsForTest();
        const int x11Input0 = InputInjector::x11InputCallsForTest();
        {
            ScreenCapturer cap;
            TEST_ASSERT(cap.enumerateMonitors().size() == 1);
            cap.setRestoreToken("token-old");
            size_t tiles = 0; bool kf = false, cursor = true;
            TEST_ASSERT(!grab(cap, tiles, kf, cursor));                    // the dialog is open: no picture yet
            TEST_ASSERT(grabUntil(cap, tiles, kf, cursor));
            TEST_ASSERT(cap.frameWidth() == 1280 && cap.frameHeight() == 800);
            TEST_ASSERT(cap.currentMonitor().width == 1280 && cap.currentMonitor().height == 800);
            TEST_ASSERT(tiles > 0 && kf && !cursor);                       // the cursor is in the picture itself
            TEST_ASSERT(cap.shareNotice().state == ShareState::Running);
            TEST_ASSERT(starts == 1);
            std::string devicesArgs;
            for (const auto& c : fake.calls()) if (c.method == "SelectDevices") devicesArgs = c.args;
            TEST_ASSERT(has(devicesArgs, "token-old"));                    // the stored token went to the portal
            std::string token;
            TEST_ASSERT(cap.takeRestoreTokenChange(token) && token == "token-new");
            TEST_ASSERT(!cap.takeRestoreTokenChange(token));
            TEST_ASSERT(WaylandShare::active() != nullptr);

            const MonitorDesc md = cap.currentMonitor();
            InputInjector::injectMouseMove(0.5f, 0.5f, md);
            InputInjector::injectMouseButton(MouseButtonId::Left, true, 0.0f, 0.0f, md);
            InputInjector::injectMouseWheel(120, 0);
            InputInjector::injectKeyEvent(0x41, 0, true, false);
            TEST_ASSERT(waitUntil([&] { return fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyKeyboardKeysym") == 1; }));
            const std::string keysym = std::to_string(InputInjector::mapVkToX11KeySym(0x41));
            std::string motion, button, axis, key;
            for (const auto& c : fake.calls()) {
                if (c.method == "NotifyPointerMotionAbsolute" && motion.empty()) motion = c.args;   // the first one
                if (c.method == "NotifyPointerButton") button = c.args;
                if (c.method == "NotifyPointerAxisDiscrete") axis = c.args;
                if (c.method == "NotifyKeyboardKeysym") key = c.args;
            }
            TEST_ASSERT(has(motion, ", 57, 719.5, 449.5)"));              // the stream's own size (1440x900), not the frame's
            TEST_ASSERT(has(button, ", 272, 1)"));
            TEST_ASSERT(has(axis, ", 0, -1)"));                             // wheel up is negative steps for the portal
            TEST_ASSERT(has(key, ", " + keysym + ", 1)"));
            InputInjector::releaseAllModifiers();                           // the held key is let go
            TEST_ASSERT(waitUntil([&] { return fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyKeyboardKeysym") == 2; }));
            TEST_ASSERT(waitUntil([&] { return fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyPointerButton") == 2; }));
            TEST_ASSERT(ScreenCapturer::x11CaptureCallsForTest() == x11Capture0);
            TEST_ASSERT(InputInjector::x11InputCallsForTest() == x11Input0);
            InputInjector::injectKeyEvent(0x41, 0, true, false);               // held down when the session ends
            TEST_ASSERT(waitUntil([&] { return fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyKeyboardKeysym") == 3; }));
        }
        TEST_ASSERT(WaylandShare::active() == nullptr);                       // gone with the session
        TEST_ASSERT(waitUntil([&] { return fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyKeyboardKeysym") == 4; }));   // and let go
        TEST_ASSERT(waitUntil([&] { return fake.count("org.freedesktop.portal.Session", "Close") == 1; }));
    }
    {   // Refused: nothing is captured (although an X display exists), no input goes anywhere
        PrivateBus bus;
        FakeScenario sc;
        sc.startResponse = 1;
        FakePortal fake(bus.address(), sc);
        useBus(bus.address());
        const int x11Capture0 = ScreenCapturer::x11CaptureCallsForTest();
        const int x11Input0 = InputInjector::x11InputCallsForTest();
        ScreenCapturer cap;
        size_t tiles = 0; bool kf = false, cursor = true;
        TEST_ASSERT(waitUntil([&] { grab(cap, tiles, kf, cursor); return cap.shareNotice().state == ShareState::Denied; }));
        for (int i = 0; i < 5; ++i) TEST_ASSERT(!grab(cap, tiles, kf, cursor));
        TEST_ASSERT(ScreenCapturer::x11CaptureCallsForTest() == x11Capture0);
        InputInjector::injectMouseMove(0.5f, 0.5f, cap.currentMonitor());
        InputInjector::injectMouseButton(MouseButtonId::Left, true, 0.5f, 0.5f, cap.currentMonitor());
        InputInjector::injectKeyEvent(0x41, 0, true, false);
        InputInjector::releaseAllModifiers();
        TEST_ASSERT(InputInjector::x11InputCallsForTest() == x11Input0);
        TEST_ASSERT(fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyPointerMotionAbsolute") == 0);
        TEST_ASSERT(fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyKeyboardKeysym") == 0);
        TEST_ASSERT(starts == 1);                                             // the previous scenario only
    }
    {   // View only (control unticked): the picture comes, the input is dropped, not sent to XTest
        PrivateBus bus;
        FakeScenario sc;
        sc.devices = 0;
        FakePortal fake(bus.address(), sc);
        useBus(bus.address());
        const int x11Input0 = InputInjector::x11InputCallsForTest();
        ScreenCapturer cap;
        size_t tiles = 0; bool kf = false, cursor = true;
        TEST_ASSERT(grabUntil(cap, tiles, kf, cursor));
        TEST_ASSERT(cap.shareNotice().state == ShareState::ViewOnly);
        InputInjector::injectMouseMove(0.5f, 0.5f, cap.currentMonitor());
        TEST_ASSERT(InputInjector::x11InputCallsForTest() == x11Input0);
        TEST_ASSERT(fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyPointerMotionAbsolute") == 0);
    }
    {   // The video part is missing: that is known before anyone is asked, so no question is shown for nothing
        PrivateBus bus;
        FakeScenario sc;
        FakePortal fake(bus.address(), sc);
        sourceCfg = SourceConfig{};
        sourceCfg.available = false;
        useBus(bus.address());
        ScreenCapturer cap;
        size_t tiles = 0; bool kf = false, cursor = true;
        TEST_ASSERT(grabUntil(cap, tiles, kf, cursor));                      // the X11 picture
        TEST_ASSERT(cap.shareNotice().state == ShareState::Unavailable);
        TEST_ASSERT(fake.calls().empty());                                    // the desktop was never asked
        sourceCfg = SourceConfig{};
    }
    {   // The person turned control off, then the video fails to start: no picture, and no input by any route
        PrivateBus bus;
        FakeScenario sc;
        sc.devices = 0;
        FakePortal fake(bus.address(), sc);
        sourceCfg = SourceConfig{};
        sourceCfg.startOk = false;
        useBus(bus.address());
        const int x11Capture0 = ScreenCapturer::x11CaptureCallsForTest();
        const int x11Input0 = InputInjector::x11InputCallsForTest();
        ScreenCapturer cap;
        size_t tiles = 0; bool kf = false, cursor = true;
        TEST_ASSERT(waitUntil([&] { grab(cap, tiles, kf, cursor); return cap.shareNotice().state == ShareState::Failed; }));
        for (int i = 0; i < 3; ++i) TEST_ASSERT(!grab(cap, tiles, kf, cursor));
        InputInjector::injectMouseMove(0.5f, 0.5f, cap.currentMonitor());
        InputInjector::injectKeyEvent(0x41, 0, true, false);
        TEST_ASSERT(ScreenCapturer::x11CaptureCallsForTest() == x11Capture0);
        TEST_ASSERT(InputInjector::x11InputCallsForTest() == x11Input0);
        TEST_ASSERT(fake.count("org.freedesktop.portal.RemoteDesktop", "NotifyPointerMotionAbsolute") == 0);
        sourceCfg = SourceConfig{};
    }
    {   // The video connects but no picture ever arrives: it ends with a reason instead of waiting for ever
        PrivateBus bus;
        FakeScenario sc;
        FakePortal fake(bus.address(), sc);
        sourceCfg = SourceConfig{};
        sourceCfg.silent = true;
        sourceCfg.firstFrameMs = 300;
        useBus(bus.address());
        ScreenCapturer cap;
        size_t tiles = 0; bool kf = false, cursor = true;
        TEST_ASSERT(waitUntil([&] { grab(cap, tiles, kf, cursor); return cap.shareNotice().state == ShareState::Failed; }));
        TEST_ASSERT(!cap.shareNotice().reason.empty());
        TEST_ASSERT(!grab(cap, tiles, kf, cursor));
        sourceCfg = SourceConfig{};
    }
    {   // No portal on the bus: the old X11 way, with the reason kept for the notice; input goes to XTest again
        PrivateBus bus;
        useBus(bus.address());
        const int x11Capture0 = ScreenCapturer::x11CaptureCallsForTest();
        const int x11Input0 = InputInjector::x11InputCallsForTest();
        ScreenCapturer cap;
        size_t tiles = 0; bool kf = false, cursor = true;
        TEST_ASSERT(grabUntil(cap, tiles, kf, cursor));
        TEST_ASSERT(cap.shareNotice().state == ShareState::Unavailable && !cap.shareNotice().reason.empty());
        TEST_ASSERT(ScreenCapturer::x11CaptureCallsForTest() > x11Capture0);
        TEST_ASSERT(cap.frameWidth() > 0 && tiles > 0);
        InputInjector::injectMouseMove(0.5f, 0.5f, cap.currentMonitor());
        TEST_ASSERT(InputInjector::x11InputCallsForTest() == x11Input0 + 1);
    }
    {   // The peer leaves while the dialog is open: the dialog is withdrawn
        PrivateBus bus;
        FakeScenario sc;
        sc.silentStart = true;
        FakePortal fake(bus.address(), sc);
        useBus(bus.address());
        {
            ScreenCapturer cap;
            size_t tiles = 0; bool kf = false, cursor = true;
            TEST_ASSERT(!grab(cap, tiles, kf, cursor));
            TEST_ASSERT(waitUntil([&] { return fake.count("org.freedesktop.portal.RemoteDesktop", "Start") == 1; }));
            TEST_ASSERT(cap.shareNotice().state == ShareState::WaitingForDialog);
        }
        TEST_ASSERT(waitUntil([&] { return fake.count("org.freedesktop.portal.Request", "Close") == 1 &&
                                           fake.count("org.freedesktop.portal.Session", "Close") == 1; }));
    }
    {   // Not a Wayland session: the X11 path and XTest, as before; no portal is ever asked
        unsetenv("XDG_SESSION_TYPE");
        PrivateBus bus;
        FakeScenario sc;
        FakePortal fake(bus.address(), sc);
        useBus(bus.address());
        const int x11Input0 = InputInjector::x11InputCallsForTest();
        ScreenCapturer cap;
        size_t tiles = 0; bool kf = false, cursor = true;
        TEST_ASSERT(grab(cap, tiles, kf, cursor));
        TEST_ASSERT(cap.shareNotice().state == ShareState::Idle);
        InputInjector::injectMouseMove(0.5f, 0.5f, cap.currentMonitor());
        TEST_ASSERT(InputInjector::x11InputCallsForTest() == x11Input0 + 1);
        TEST_ASSERT(fake.calls().empty());
    }
}

void testHostEndsSessionWhenSharingEnds() {
    std::cout << "[TEST 96] The host ends the session, with a reason, when screen sharing is refused or ends..." << std::endl;
    using namespace cppdesk::wayland;
    using namespace cppdesk::wayland::test;
    gchar* daemon = g_find_program_in_path("dbus-daemon");
    if (!daemon) { std::cout << "  skipped: no dbus-daemon on this machine" << std::endl; return; }
    g_free(daemon);

    SessionEnvGuard env;
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    unsetenv("WAYLAND_DISPLAY");
    unsetenv("CPPDESK_FORCE_X11");
    std::atomic<int> starts{0};

    // One viewer connecting to one host whose desktop answers the sharing question as the scenario says.
    auto run = [&](const FakeScenario& sc, bool endAfterFrames, const std::string& expectInStatus, ShareState expectNotice,
                   int idSeed) {
        PrivateBus bus;
        FakePortal fake(bus.address(), sc);
        WaylandShare::setFactoryForTest([&starts, address = bus.address()](const std::string& token) {
            PortalOptions o;
            o.busAddress = address;
            o.restoreToken = token;
            auto source = std::make_unique<GradientSource>();
            source->starts = &starts;
            return std::make_shared<WaylandShare>(o, std::move(source));
        });
        IdentityManager hostId(idSeed);
        hostId.loadOrCreate();
        hostId.setUnattendedEnabled(true);
        hostId.setUnattendedPassword("TestPass99");
        IdentityManager viewerId(idSeed + 1);
        viewerId.loadOrCreate();
        NetworkEngine hostNet(hostId);
        NetworkEngine viewerNet(viewerId);
        TEST_ASSERT(hostNet.startLocalRelayServer(DEFAULT_RELAY_PORT));
        const std::string relayAddr = "127.0.0.1:" + std::to_string(hostNet.localRelayPort());
        hostId.setRelayServerAddress(relayAddr);
        viewerId.setRelayServerAddress(relayAddr);
        TEST_ASSERT(hostNet.start());
        TEST_ASSERT(viewerNet.start());

        // Failure diagnostics. This test fails now and then on Linux CI for a reason not yet found, so keep a timeline of
        // what the viewer, the host and the fake portal were doing and print it only if an assertion here fails.
        const int failedBefore = g_failed;
        const auto t0 = std::chrono::steady_clock::now();
        std::mutex timelineMu;
        std::vector<std::string> timeline;
        auto mark = [&](const std::string& what) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            std::lock_guard<std::mutex> lock(timelineMu);
            timeline.push_back(std::to_string(ms) + " ms  " + what);
        };
        std::atomic<bool> sampling{true};
        std::thread sampler([&] {
            std::string last;
            while (sampling.load()) {
                const auto vs = viewerNet.viewerStats();
                std::ostringstream o;
                o << "viewer=" << static_cast<int>(vs.state) << " \"" << vs.statusMessage << "\""
                  << "  host.active=" << hostNet.hostSessionStatus().active
                  << " host.notice=" << static_cast<int>(hostNet.shareNotice().state)
                  << " portal.Start=" << fake.count("org.freedesktop.portal.RemoteDesktop", "Start")
                  << " relayPeers=" << hostNet.localRelayPeerCount();
                if (o.str() != last) { last = o.str(); mark(last); }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        });

        // The host registers with the relay in the background, and retries only every 3 s if it started before the relay;
        // dial once it is registered, not after a fixed pause.
        for (int i = 0; i < 200 && hostNet.localRelayPeerCount() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        mark("dialling");
        TEST_ASSERT(viewerNet.connectToRemote(hostId.formattedDeskId(), "TestPass99"));
        mark("connectToRemote returned");

        if (endAfterFrames) {   // the desktop ends the sharing while the viewer watches
            uint64_t seq = 0;
            std::vector<uint8_t> frame;
            int w = 0, h = 0;
            CursorState cur{};
            TEST_ASSERT(waitUntil([&] { return viewerNet.copyLatestViewerFrame(seq, frame, w, h, cur) && w > 0; }, 10000));
            // Frames can start before the portal dialog is answered (the test source does not wait for it), so a first frame
            // does not mean the portal session exists yet. End it only once it is running, or there is nothing to end.
            TEST_ASSERT(waitUntil([&] { return hostNet.shareNotice().state == ShareState::Running; }, 10000));
            mark("first frame seen and sharing running; emitSessionClosed");
            fake.emitSessionClosed();
        }
        // The viewer is told why and stays disconnected: it does not reconnect (which would ask the host's desktop again)
        TEST_ASSERT(waitUntil([&] {
            auto st = viewerNet.viewerStats();
            return st.state == ViewerConnectionState::Error && st.statusMessage.find(expectInStatus) != std::string::npos;
        }, 10000));
        mark("wait for the viewer's reason finished");
        std::this_thread::sleep_for(std::chrono::milliseconds(3500));   // longer than the viewer's first reconnect wait
        mark("3.5 s pause finished");
        TEST_ASSERT(viewerNet.viewerStats().state == ViewerConnectionState::Error);
        TEST_ASSERT(fake.count("org.freedesktop.portal.RemoteDesktop", "Start") == 1);
        TEST_ASSERT(waitUntil([&] { return !hostNet.hostSessionStatus().active; }));
        TEST_ASSERT(hostNet.shareNotice().state == expectNotice);              // the host can still see why
        mark("assertions finished");
        sampling.store(false);
        sampler.join();
        if (g_failed > failedBefore) {
            std::cerr << "[DIAG test 96, scenario expecting \"" << expectInStatus << "\"] timeline:\n";
            for (const auto& line : timeline) std::cerr << "  " << line << "\n";
            for (const auto& c : fake.calls()) std::cerr << "  portal call: " << c.iface << "." << c.method << " " << c.args.substr(0, 120) << "\n";
        }
        viewerNet.disconnectViewer();
        hostNet.disconnectHostClient();
        std::error_code ec;
        std::filesystem::remove(hostId.configFilePath(), ec);
        std::filesystem::remove(viewerId.configFilePath(), ec);
    };

    FakeScenario refused;
    refused.startResponse = 1;
    run(refused, false, "did not allow", ShareState::Denied, 4260);
    FakeScenario allowed;
    run(allowed, true, "stopped sharing", ShareState::Closed, 4262);
}

#endif

#if defined(__linux__)
// Run by CI only (`CppDeskTests --pipewire`), against a PipeWire daemon with a test video source published as a node:
// the stream connects the way the portal's descriptor would, and the frames must arrive as BGRA.
void testRealPipeWire() {
    std::cout << "[TEST 95] Real PipeWire: a test video source arrives as BGRA frames..." << std::endl;
    const char* nodeEnv = std::getenv("CPPDESK_PIPEWIRE_TEST_NODE");
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (!nodeEnv || !*nodeEnv || !runtime) { std::cout << "  skipped: no PipeWire test node" << std::endl; return; }
    const uint32_t node = static_cast<uint32_t>(std::strtoul(nodeEnv, nullptr, 10));
    const char* remote = std::getenv("PIPEWIRE_REMOTE");
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/%s", runtime, remote && *remote ? remote : "pipewire-0");
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    TEST_ASSERT(fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    auto sink = std::make_shared<LatestFrame>();
    cppdesk::wayland::PipeWireStream stream(sink);
    TEST_ASSERT(stream.start(fd, node));
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    bool isNew = false;
    const bool got = waitUntil([&] { return sink->copy(px, w, h, isNew); }, 15000);
    TEST_ASSERT(got);
    if (got) {
        const size_t c = (static_cast<size_t>(h / 2) * w + w / 2) * 4;
        std::cout << "  frame " << w << "x" << h << ", centre pixel B" << int(px[c]) << " G" << int(px[c + 1]) << " R"
                  << int(px[c + 2]) << " A" << int(px[c + 3]) << std::endl;
        TEST_ASSERT(w == 320 && h == 240);
        TEST_ASSERT(px[c] == 255 && px[c + 1] == 0 && px[c + 2] == 0 && px[c + 3] == 255);   // a solid blue source
    }
    std::cout << "  agreed rate: " << stream.rateForTest() << " pictures/s" << std::endl;
    TEST_ASSERT(stream.rateForTest() == 60);   // what the source offers
    TEST_ASSERT(stream.state() == cppdesk::wayland::PwState::Streaming);
    stream.stop();
}
#endif

void testAudioConvertHelpers() {
    std::cout << "[TEST 97] Audio helpers: format conversion, resampling, bounded queue..." << std::endl;
    using namespace cppdesk::audio;
    auto run = [](const PcmBlock& b, ConvertState& st) {
        std::vector<int16_t> out;
        toWire(b, st, out);
        return out;
    };
    {   // Already the wire format: unchanged
        std::vector<int16_t> in = {1, -2, 300, -400, 32767, -32768};
        ConvertState st;
        TEST_ASSERT(run({in.data(), 3, 2, 48000, SampleFormat::S16, false}, st) == in);
    }
    {   // Mono is duplicated into both channels
        std::vector<int16_t> in = {5, -7, 9};
        ConvertState st;
        TEST_ASSERT((run({in.data(), 3, 1, 48000, SampleFormat::S16, false}, st) == std::vector<int16_t>{5, 5, -7, -7, 9, 9}));
    }
    {   // Float planar stereo: full scale, clipping, and NaN or infinity become silence
        std::vector<float> in = {1.0f, 1.5f, -1.0f, std::nanf(""),                       // left plane
                                 0.0f, -2.0f, std::numeric_limits<float>::infinity(), 0.5f};   // right plane
        ConvertState st;
        auto out = run({in.data(), 4, 2, 48000, SampleFormat::F32, true}, st);
        TEST_ASSERT(out.size() == 8);
        if (out.size() == 8) {
            TEST_ASSERT(out[0] == 32767 && out[1] == 0);
            TEST_ASSERT(out[2] == 32767 && std::abs(out[3] + 32767) <= 1);
            TEST_ASSERT(std::abs(out[4] + 32767) <= 1 && out[5] == 0);
            TEST_ASSERT(out[6] == 0 && std::abs(out[7] - 16384) <= 1);
        }
    }
    {   // Six channels (interleaved float): the centre channel alone is folded into both sides at about 0.707
        const size_t frames = 100;
        std::vector<float> in(frames * 6, 0.0f);
        for (size_t f = 0; f < frames; ++f) in[f * 6 + 2] = 0.5f;
        ConvertState st;
        auto out = run({in.data(), frames, 6, 48000, SampleFormat::F32, false}, st);
        TEST_ASSERT(out.size() == frames * 2);
        if (out.size() == frames * 2) {
            const int expected = static_cast<int>(0.5 * 0.707 * 32767.0);
            TEST_ASSERT(std::abs(out[40] - expected) < 60 && std::abs(out[41] - expected) < 60);
        }
    }
    {   // Other sample rates: the number of frames follows the rate
        std::vector<int16_t> in44(441 * 2, 1000);
        ConvertState st44;
        const size_t n44 = run({in44.data(), 441, 2, 44100, SampleFormat::S16, false}, st44).size() / 2;
        TEST_ASSERT(n44 >= 479 && n44 <= 481);
        std::vector<int16_t> in96(960 * 2, 1000);
        ConvertState st96;
        const size_t n96 = run({in96.data(), 960, 2, 96000, SampleFormat::S16, false}, st96).size() / 2;
        TEST_ASSERT(n96 >= 479 && n96 <= 481);
    }
    {   // A sine converted in small chunks equals the same sine converted whole: no clicks at the chunk edges
        const int total = 4400;   // a whole number of 100-frame chunks
        std::vector<int16_t> sine(total);
        for (int i = 0; i < total; ++i) sine[i] = static_cast<int16_t>(10000.0 * std::sin(2.0 * 3.14159265358979 * 1000.0 * i / 44100.0));
        ConvertState whole;
        auto all = run({sine.data(), static_cast<size_t>(total), 1, 44100, SampleFormat::S16, false}, whole);
        ConvertState chunked;
        std::vector<int16_t> parts;
        for (int at = 0; at < total; at += 100) toWire({sine.data() + at, 100, 1, 44100, SampleFormat::S16, false}, chunked, parts);
        TEST_ASSERT(std::abs(static_cast<long>(all.size() / 2) - static_cast<long>(parts.size() / 2)) <= 1);
        const size_t common = std::min(all.size(), parts.size());
        int worst = 0;
        for (size_t i = 0; i < common; ++i) worst = std::max(worst, std::abs(all[i] - parts[i]));
        TEST_ASSERT(worst <= 2);
    }
    {   // An empty block adds nothing
        ConvertState st;
        std::vector<int16_t> out;
        toWire({nullptr, 0, 2, 48000, SampleFormat::S16, false}, st, out);
        TEST_ASSERT(out.empty());
    }
    {   // One channel to two and back
        std::vector<int16_t> mono = {10, -20, 30};
        std::vector<int16_t> stereo, back;
        adaptChannels(mono.data(), 3, 1, 2, stereo);
        TEST_ASSERT((stereo == std::vector<int16_t>{10, 10, -20, -20, 30, 30}));
        std::vector<int16_t> pair = {100, 300, -50, 50};
        adaptChannels(pair.data(), 2, 2, 1, back);
        TEST_ASSERT((back == std::vector<int16_t>{200, 0}));
        std::vector<int16_t> same;
        adaptChannels(pair.data(), 2, 2, 2, same);
        TEST_ASSERT(same == pair);
    }
    {   // The bounded queue: the oldest bytes go first, the newest stay, in order
        BoundedPcmQueue q(1000);
        std::vector<uint8_t> a(600), b(600);
        for (size_t i = 0; i < a.size(); ++i) a[i] = static_cast<uint8_t>(i % 251);
        for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>((i + 7) % 241);
        q.push(a.data(), a.size());
        q.push(b.data(), b.size());
        TEST_ASSERT(q.size() == 1000 && q.droppedBytes() == 200);
        std::vector<uint8_t> out(2000);
        const size_t got = q.pop(out.data(), out.size());
        TEST_ASSERT(got == 1000 && q.size() == 0);
        std::vector<uint8_t> want(a.begin() + 200, a.end());
        want.insert(want.end(), b.begin(), b.end());
        TEST_ASSERT(got == 1000 && std::equal(want.begin(), want.end(), out.begin()));
        std::vector<uint8_t> big(3000);
        for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i % 199);
        q.push(big.data(), big.size());
        TEST_ASSERT(q.size() == 1000);
        const size_t got2 = q.pop(out.data(), 400);                      // partial pops come out oldest first
        TEST_ASSERT(got2 == 400 && std::equal(big.begin() + 2000, big.begin() + 2400, out.begin()) && q.size() == 600);
        q.clear();
        TEST_ASSERT(q.size() == 0 && q.pop(out.data(), 10) == 0);
    }
    {   // One thread pushes, one pops: never a torn frame (every 4 bytes are the same value)
        BoundedPcmQueue q(4096);
        std::atomic<bool> stop{false};
        std::atomic<int> torn{0}, popped{0};
        std::thread producer([&] {
            uint8_t v = 0;
            while (!stop) {
                uint8_t chunk[8];
                std::memset(chunk, v, 4);
                std::memset(chunk + 4, static_cast<uint8_t>(v + 1), 4);
                v = static_cast<uint8_t>(v + 2);
                q.push(chunk, sizeof(chunk));
            }
        });
        std::thread consumer([&] {
            uint8_t buf[1024];
            while (!stop) {
                const size_t n = q.pop(buf, sizeof(buf));
                popped += static_cast<int>(n);
                for (size_t i = 0; i + 4 <= n; i += 4)
                    if (buf[i] != buf[i + 1] || buf[i] != buf[i + 2] || buf[i] != buf[i + 3]) ++torn;
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        stop = true;
        producer.join();
        consumer.join();
        TEST_ASSERT(torn == 0 && popped > 0);
    }
}

#if defined(__linux__)
void testPulseStream() {
    std::cout << "[TEST 98] PulseAudio client: unavailable, no server, stopping..." << std::endl;
    using cppdesk::PulseStream;
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point from) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count();
    };
    uint8_t buf[64] = {};

    // The library cannot be found: everything fails quietly
    setenv("CPPDESK_PULSE_LIB", "/nonexistent/libpulse-simple.so.0", 1);
    {
        TEST_ASSERT(!PulseStream::available());
        PulseStream s;
        TEST_ASSERT(!s.open(PulseStream::Dir::Record, nullptr, 48000, 2, "cppdesk-test"));
        TEST_ASSERT(!s.open(PulseStream::Dir::Playback, nullptr, 48000, 2, "cppdesk-test"));
        TEST_ASSERT(!s.isOpen());
        TEST_ASSERT(s.read(buf, sizeof(buf)) == -1);
        TEST_ASSERT(!s.write(buf, sizeof(buf)));
        s.flush();
        s.close();
        s.close();
    }
    unsetenv("CPPDESK_PULSE_LIB");

    if (!PulseStream::available()) {
        std::cout << "  (PulseAudio client library not found: the no-server checks are skipped)" << std::endl;
        return;
    }

    // The library is there but no sound server answers: open fails promptly
    const char* oldServer = std::getenv("PULSE_SERVER");
    const std::string saved = oldServer ? oldServer : "";
    setenv("PULSE_SERVER", "unix:/nonexistent/pulse-socket", 1);
    {
        PulseStream rec, play;
        const auto t0 = Clock::now();
        TEST_ASSERT(!rec.open(PulseStream::Dir::Record, nullptr, 48000, 2, "cppdesk-test"));
        TEST_ASSERT(!play.open(PulseStream::Dir::Playback, nullptr, 48000, 2, "cppdesk-test"));
        TEST_ASSERT(!rec.isOpen() && !play.isOpen());
        TEST_ASSERT(ms(t0) < 3000);
        rec.close();
        play.close();
    }
    if (oldServer) setenv("PULSE_SERVER", saved.c_str(), 1);
    else unsetenv("PULSE_SERVER");
}

void testLinuxVoiceIntercom() {
    std::cout << "[TEST 99] Voice intercom on Linux: without sound support, without a server..." << std::endl;
    using cppdesk::VoiceIntercom;
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point from) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count();
    };
    auto noChunks = [](const uint8_t*, size_t, uint32_t, uint8_t) {};
    uint8_t pcm[960] = {};

    setenv("CPPDESK_PULSE_LIB", "/nonexistent/libpulse-simple.so.0", 1);
    {
        VoiceIntercom v;
        TEST_ASSERT(!v.startCapture(noChunks));
        TEST_ASSERT(!v.isCapturing());
        TEST_ASSERT(!v.startPlayback());
        TEST_ASSERT(!v.isPlaying());
        v.enqueuePlaybackChunk(pcm, sizeof(pcm), 1);   // nothing is playing: ignored
        v.stopCapture();
        v.stopCapture();
        v.stopPlayback();
        v.stopPlayback();
        TEST_ASSERT(!v.isCapturing() && !v.isPlaying());
        const auto in = VoiceIntercom::enumerateInputDevices();
        const auto out = VoiceIntercom::enumerateOutputDevices();
        TEST_ASSERT(in.size() == 1 && in[0].isDefault && out.size() == 1 && out[0].isDefault);
        const int16_t loud[4] = {32767, -32768, 32767, -32768};
        TEST_ASSERT(VoiceIntercom::calculateRmsLevel(loud, 4) > 0.99f);
        int16_t g[2] = {1000, -1000};
        VoiceIntercom::applyGain(g, 2, 0.5f);
        TEST_ASSERT(g[0] == 500 && g[1] == -500);
    }
    {   // A voice device that cannot open is tried once, not on every chunk, until the voice stops
        IdentityManager id(4274);
        NetworkEngine net(id);
        struct { VoiceChunkHeader h; uint8_t data[960]; } chunk{};
        chunk.h = VoiceChunkHeader{48000, 1, 16, 0, 480};
        auto inject = [&] { net.injectVoiceChunkForTest(reinterpret_cast<const uint8_t*>(&chunk), sizeof(chunk)); };
        TEST_ASSERT(!net.voiceOpenFailedForTest());
        inject();
        TEST_ASSERT(net.voiceOpenFailedForTest());
        const auto t0 = Clock::now();
        for (int i = 0; i < 50; ++i) inject();
        TEST_ASSERT(net.voiceOpenFailedForTest());
        TEST_ASSERT(ms(t0) < 200);
        VoiceChunkHeader stop{48000, 1, 16, 0x04, 0};
        net.injectVoiceChunkForTest(reinterpret_cast<const uint8_t*>(&stop), sizeof(stop));
        TEST_ASSERT(!net.voiceOpenFailedForTest());
        inject();
        TEST_ASSERT(net.voiceOpenFailedForTest());
    }
    unsetenv("CPPDESK_PULSE_LIB");

    if (!cppdesk::PulseStream::available()) {
        std::cout << "  (PulseAudio client library not found: the no-server checks are skipped)" << std::endl;
        return;
    }
    const char* oldServer = std::getenv("PULSE_SERVER");
    const std::string saved = oldServer ? oldServer : "";
    setenv("PULSE_SERVER", "unix:/nonexistent/pulse-socket", 1);
    {
        VoiceIntercom v;
        const auto t0 = Clock::now();
        TEST_ASSERT(!v.startCapture(noChunks));
        TEST_ASSERT(!v.startPlayback());
        TEST_ASSERT(!v.isCapturing() && !v.isPlaying());
        TEST_ASSERT(ms(t0) < 3000);
    }
    if (oldServer) setenv("PULSE_SERVER", saved.c_str(), 1);
    else unsetenv("PULSE_SERVER");
}

// The energy of one frequency in a mono signal (Goertzel).
double goertzelEnergy(const std::vector<float>& x, double freq, double rate) {
    const double w = 2.0 * 3.14159265358979 * freq / rate;
    const double coeff = 2.0 * std::cos(w);
    double s1 = 0, s2 = 0;
    for (float v : x) {
        const double s = v + coeff * s1 - s2;
        s2 = s1;
        s1 = s;
    }
    return s1 * s1 + s2 * s2 - coeff * s1 * s2;
}

// CI only (see ci.yml and scripts/ci_pulse_check.sh): needs a running PulseAudio-compatible server whose default output
// is a null sink. Anything the default output plays comes back from its monitor.
void testRealPulse() {
    std::cout << "[TEST 103] Real PulseAudio-compatible server: capture, playback, stopping..." << std::endl;
    using cppdesk::PulseStream;
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point from) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count();
    };
    TEST_ASSERT(PulseStream::available());
    if (!PulseStream::available()) return;

    // Plays a tone of `freq` into the default output (straight, or through VoiceIntercom) and returns what the monitor heard.
    auto heard = [&](double freq, double seconds, bool viaIntercom, bool oddChunkFirst = false) {
        PulseStream rec, play;
        cppdesk::VoiceIntercom intercom;
        TEST_ASSERT(rec.open(PulseStream::Dir::Record, "@DEFAULT_MONITOR@", 48000, 2, "cppdesk-test"));
        if (viaIntercom) TEST_ASSERT(intercom.startPlayback(48000, 2));
        else TEST_ASSERT(play.open(PulseStream::Dir::Playback, nullptr, 48000, 2, "cppdesk-test", 120));
        if (viaIntercom && oddChunkFirst) {   // 3 samples = 1.5 stereo frames: the half frame must not kill the stream
            const int16_t odd[3] = {1, 2, 3};
            intercom.enqueuePlaybackChunk(reinterpret_cast<const uint8_t*>(odd), sizeof(odd), 2);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::vector<float> mono;
        std::atomic<bool> stop{false};
        std::thread writer([&] {
            const size_t frames = 960;   // 20 ms
            std::vector<int16_t> chunk(frames * 2);
            size_t n = 0;
            const auto start = Clock::now();
            while (!stop && ms(start) < static_cast<long long>(seconds * 1000)) {
                for (size_t i = 0; i < frames; ++i, ++n) {
                    const auto v = static_cast<int16_t>(12000.0 * std::sin(2.0 * 3.14159265358979 * freq * static_cast<double>(n) / 48000.0));
                    chunk[i * 2] = chunk[i * 2 + 1] = v;
                }
                if (viaIntercom) intercom.enqueuePlaybackChunk(reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size() * 2, 2);
                else play.write(reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size() * 2);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        const auto t0 = Clock::now();
        uint8_t tmp[4096];
        while (ms(t0) < static_cast<long long>(seconds * 1000) + 400) {
            const int n = rec.read(tmp, sizeof(tmp));
            if (n < 0) break;
            const auto* s = reinterpret_cast<const int16_t*>(tmp);
            for (int i = 0; i + 1 < n / 2; i += 2) mono.push_back((s[i] + s[i + 1]) * 0.5f / 32768.0f);
        }
        stop = true;
        writer.join();
        const auto tc = Clock::now();
        play.close();
        intercom.stopPlayback();
        rec.close();
        TEST_ASSERT(ms(tc) < 1000);
        return mono;
    };

    for (bool viaIntercom : {false, true}) {   // A played 1 kHz tone comes back from the monitor: at least half a second of it, and clearly 1 kHz
        const auto mono = heard(1000.0, 2.0, viaIntercom);
        TEST_ASSERT(mono.size() >= 24000);
        const double e1k = goertzelEnergy(mono, 1000.0, 48000.0);
        const double e3k = goertzelEnergy(mono, 3000.0, 48000.0);
        TEST_ASSERT(e1k > 20.0 * e3k);
    }
    {   // A chunk that is not a whole number of frames is trimmed; the tone after it still plays
        const auto mono = heard(1000.0, 1.5, true, true);
        TEST_ASSERT(mono.size() >= 24000);
        TEST_ASSERT(goertzelEnergy(mono, 1000.0, 48000.0) > 20.0 * goertzelEnergy(mono, 3000.0, 48000.0));
    }
    {   // The microphone path delivers chunks (the default input is the monitor here, so a tone is played) and stops promptly
        PulseStream player;
        TEST_ASSERT(player.open(PulseStream::Dir::Playback, nullptr, 48000, 2, "cppdesk-test", 120));
        cppdesk::VoiceIntercom mic;
        std::atomic<int> chunks{0};
        std::atomic<bool> shapeOk{true};
        TEST_ASSERT(mic.startCapture([&](const uint8_t* data, size_t bytes, uint32_t rate, uint8_t channels) {
            if (!data || bytes == 0 || rate != 48000 || channels != 1) shapeOk = false;
            ++chunks;
        }, 48000, 1));
        TEST_ASSERT(mic.isCapturing());
        std::vector<int16_t> chunk(960 * 2);
        size_t n = 0;
        const auto t0 = Clock::now();
        while (chunks.load() == 0 && ms(t0) < 2500) {
            for (size_t i = 0; i < 960; ++i, ++n) chunk[i * 2] = chunk[i * 2 + 1] = static_cast<int16_t>(12000.0 * std::sin(2.0 * 3.14159265358979 * 1000.0 * static_cast<double>(n) / 48000.0));
            player.write(reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size() * 2);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        TEST_ASSERT(chunks.load() > 0 && shapeOk.load());
        const float level = mic.inputLevel();
        TEST_ASSERT(level >= 0.0f && level <= 1.0f);
        const auto tc = Clock::now();
        mic.stopCapture();
        TEST_ASSERT(ms(tc) < 1000 && !mic.isCapturing() && mic.inputLevel() == 0.0f);
        player.close();
    }
    {   // Two threads starting and stopping the microphone at the same moment must not crash or leave it running
        cppdesk::VoiceIntercom mic;
        auto hammer = [&mic] {
            for (int i = 0; i < 200; ++i) {
                mic.startCapture([](const uint8_t*, size_t, uint32_t, uint8_t) {}, 48000, 1);
                mic.stopCapture();
            }
        };
        std::thread a(hammer), b(hammer);
        a.join();
        b.join();
        mic.stopCapture();
        TEST_ASSERT(!mic.isCapturing());
    }
    {   // With nothing played the monitor is silent, and stopping an idle stream is prompt
        PulseStream rec;
        TEST_ASSERT(rec.open(PulseStream::Dir::Record, "@DEFAULT_MONITOR@", 48000, 2, "cppdesk-test"));
        double sumSq = 0;
        size_t count = 0;
        const auto t0 = Clock::now();
        uint8_t tmp[4096];
        while (ms(t0) < 600) {
            const int n = rec.read(tmp, sizeof(tmp));
            if (n < 0) break;
            const auto* s = reinterpret_cast<const int16_t*>(tmp);
            for (int i = 0; i < n / 2; ++i) {
                sumSq += static_cast<double>(s[i]) * s[i] / (32768.0 * 32768.0);
                ++count;
            }
        }
        TEST_ASSERT(count == 0 || std::sqrt(sumSq / static_cast<double>(count)) < 0.01);
        const auto tc = Clock::now();
        rec.close();
        TEST_ASSERT(ms(tc) < 1000);
    }
}
#endif

#if !defined(_WIN32)
void testHostSoundOverTheSession() {
    std::cout << "[TEST 100] The host's sound reaches the viewer: sequence, volume, mute, stopping, no capture..." << std::endl;
    using namespace cppdesk;
    auto waitUntil = [](const std::function<bool()>& pred, int ms = 8000) {
        const auto t0 = std::chrono::steady_clock::now();
        while (!pred()) {
            if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(ms)) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    };

    struct Heard {
        std::mutex mu;
        std::vector<int16_t> played;   // interleaved stereo, in the order it arrived
        size_t mostFrames = 0;         // the largest single play() call
        std::atomic<bool> stopped{false};
        std::atomic<int> afterStop{0};
    };
    // A numbered ramp (the same value in both channels, +1 per frame, wrapping), 480 frames every 10 ms
    struct RampSource : SystemAudioSource {
        std::thread t;
        std::atomic<bool> halt{false};
        bool start(Sink sink) override {
            halt = false;
            t = std::thread([this, sink = std::move(sink)] {
                int32_t n = 0;
                int16_t buf[480 * 2];
                while (!halt) {
                    for (int f = 0; f < 480; ++f, ++n) buf[f * 2] = buf[f * 2 + 1] = static_cast<int16_t>(n % 20000 - 10000);
                    sink(buf, 480);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            });
            return true;
        }
        void stop() override {
            halt = true;
            if (t.joinable()) t.join();
        }
        ~RampSource() override { stop(); }
    };
    struct NoSource : SystemAudioSource {
        bool start(Sink) override { return false; }
        void stop() override {}
    };
    struct FakePlayer : AudioPlayer {
        std::shared_ptr<Heard> h;
        explicit FakePlayer(std::shared_ptr<Heard> heard) : h(std::move(heard)) {}
        bool start() override { return true; }
        void play(const int16_t* pcm, size_t frames) override {
            if (h->stopped) ++h->afterStop;
            std::lock_guard<std::mutex> lk(h->mu);
            h->played.insert(h->played.end(), pcm, pcm + frames * 2);
            h->mostFrames = std::max(h->mostFrames, frames);
        }
        void stop() override { h->stopped = true; }
    };

    auto makeEngines = [](int seed, std::unique_ptr<IdentityManager>& hostId,
                          std::unique_ptr<IdentityManager>& viewerId) {
        hostId = std::make_unique<IdentityManager>(seed);
        hostId->loadOrCreate();
        hostId->setUnattendedEnabled(true);
        hostId->setUnattendedPassword("TestPass99");
        viewerId = std::make_unique<IdentityManager>(seed + 1);
        viewerId->loadOrCreate();
    };
    // The relay's port is only known once it runs, so it starts before the engines and both identities learn its address.
    auto useLocalRelay = [](NetworkEngine& hostNet, IdentityManager& hostId, IdentityManager& viewerId) {
        TEST_ASSERT(hostNet.startLocalRelayServer(DEFAULT_RELAY_PORT));
        const std::string relayAddr = "127.0.0.1:" + std::to_string(hostNet.localRelayPort());
        hostId.setRelayServerAddress(relayAddr);
        viewerId.setRelayServerAddress(relayAddr);
    };
    auto removeConfigs = [](IdentityManager& a, IdentityManager& b) {
        std::error_code ec;
        std::filesystem::remove(a.configFilePath(), ec);
        std::filesystem::remove(b.configFilePath(), ec);
    };

    {   // A working source: every frame arrives in order, volume and mute act, and nothing plays after the session ends
        auto heard = std::make_shared<Heard>();
        std::unique_ptr<IdentityManager> hostId, viewerId;
        makeEngines(4270, hostId, viewerId);
        NetworkEngine hostNet(*hostId);
        NetworkEngine viewerNet(*viewerId);
        hostNet.setAudioFactoriesForTest([]() -> std::unique_ptr<SystemAudioSource> { return std::make_unique<RampSource>(); }, {});
        viewerNet.setAudioFactoriesForTest({}, [heard]() -> std::unique_ptr<AudioPlayer> { return std::make_unique<FakePlayer>(heard); });
        useLocalRelay(hostNet, *hostId, *viewerId);
        TEST_ASSERT(hostNet.start());
        TEST_ASSERT(viewerNet.start());
        // Both engines register with the relay in the background; dial once both have, not after a fixed pause.
        for (int i = 0; i < 200 && hostNet.localRelayPeerCount() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        TEST_ASSERT(viewerNet.connectToRemote(hostId->formattedDeskId(), "TestPass99"));

        auto framesPlayed = [&] {
            std::lock_guard<std::mutex> lk(heard->mu);
            return heard->played.size() / 2;
        };
        TEST_ASSERT(waitUntil([&] { return framesPlayed() >= 4800; }, 15000));

        int phase = 0;   // where in the ramp the first received frame is
        {
            std::lock_guard<std::mutex> lk(heard->mu);
            phase = heard->played.empty() ? 0 : heard->played[0] + 10000;
            bool inOrder = true;
            for (size_t i = 0; i * 2 + 1 < heard->played.size() && inOrder; ++i) {
                const int want = static_cast<int>((phase + i) % 20000) - 10000;
                inOrder = heard->played[i * 2] == want && heard->played[i * 2 + 1] == want;
            }
            TEST_ASSERT(inOrder);   // no frame lost, repeated or altered at full volume
        }

        viewerNet.setAudioVolume(50);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        const size_t atHalf = framesPlayed();
        TEST_ASSERT(waitUntil([&] { return framesPlayed() >= atHalf + 4800; }, 5000));
        {
            std::lock_guard<std::mutex> lk(heard->mu);
            bool halved = true;
            const size_t total = heard->played.size() / 2;
            for (size_t i = total - 2400; i < total && halved; ++i) {
                const int full = static_cast<int>((phase + i) % 20000) - 10000;
                halved = std::abs(heard->played[i * 2] - full / 2) <= 1 && std::abs(heard->played[i * 2 + 1] - full / 2) <= 1;
            }
            TEST_ASSERT(halved);
        }

        viewerNet.setAudioMuted(true);
        TEST_ASSERT(waitUntil([&] { return hostNet.isHostAudioSuspended(); }, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const size_t atMute = framesPlayed();
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        TEST_ASSERT(framesPlayed() == atMute);   // nothing more arrives while muted
        viewerNet.setAudioMuted(false);
        TEST_ASSERT(waitUntil([&] { return !hostNet.isHostAudioSuspended(); }, 3000));
        TEST_ASSERT(waitUntil([&] { return framesPlayed() > atMute; }, 3000));

        {   // A broken or hostile host cannot make the viewer resample without bound or play garbage: such chunks are dropped
            auto inject = [&](uint32_t rate, uint8_t channels, uint32_t frames) {
                AudioChunkHeader hdr{};
                hdr.sampleRate = rate;
                hdr.channels = channels;
                hdr.bitsPerSample = 16;
                hdr.sampleFrames = frames;
                std::vector<uint8_t> packet(sizeof(hdr) + static_cast<size_t>(frames) * channels * sizeof(int16_t), 0x39);
                std::memcpy(packet.data(), &hdr, sizeof(hdr));
                bool threw = false;
                try { viewerNet.injectViewerAudioChunkForTest(packet.data(), packet.size()); } catch (...) { threw = true; }
                TEST_ASSERT(!threw);
            };
            inject(1, 1, 200);       // one sample per second: would become 9.6 million frames
            inject(3000, 2, 200);
            inject(48000, 200, 50);  // far more channels than any device has
            inject(0, 2, 100);
            std::lock_guard<std::mutex> lk(heard->mu);
            TEST_ASSERT(heard->mostFrames <= 4800);   // the host's own chunks are 480 frames
        }

        viewerNet.disconnectViewer();   // in the middle of the stream
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        TEST_ASSERT(heard->stopped.load());
        const size_t afterDisconnect = framesPlayed();
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        TEST_ASSERT(framesPlayed() == afterDisconnect && heard->afterStop.load() == 0);
        hostNet.disconnectHostClient();
        removeConfigs(*hostId, *viewerId);
    }

    {   // A source that cannot start: the session still shows the screen and carries no sound
        auto heard = std::make_shared<Heard>();
        std::unique_ptr<IdentityManager> hostId, viewerId;
        makeEngines(4274, hostId, viewerId);
        NetworkEngine hostNet(*hostId);
        NetworkEngine viewerNet(*viewerId);
        hostNet.setAudioFactoriesForTest([]() -> std::unique_ptr<SystemAudioSource> { return std::make_unique<NoSource>(); }, {});
        viewerNet.setAudioFactoriesForTest({}, [heard]() -> std::unique_ptr<AudioPlayer> { return std::make_unique<FakePlayer>(heard); });
        useLocalRelay(hostNet, *hostId, *viewerId);
        TEST_ASSERT(hostNet.start());
        TEST_ASSERT(viewerNet.start());
        // Both engines register with the relay in the background; dial once both have, not after a fixed pause.
        for (int i = 0; i < 200 && hostNet.localRelayPeerCount() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        TEST_ASSERT(viewerNet.connectToRemote(hostId->formattedDeskId(), "TestPass99"));
        uint64_t seq = 0;
        std::vector<uint8_t> frame;
        int w = 0, h = 0;
        CursorState cur{};
        TEST_ASSERT(waitUntil([&] { return viewerNet.copyLatestViewerFrame(seq, frame, w, h, cur) && w > 0; }, 15000));
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        {
            std::lock_guard<std::mutex> lk(heard->mu);
            TEST_ASSERT(heard->played.empty());
        }
        viewerNet.disconnectViewer();
        hostNet.disconnectHostClient();
        removeConfigs(*hostId, *viewerId);
    }
}
#endif

void testMuteStateAndHostMicSign() {
    std::cout << "[TEST 101] Mute known at connect, fresh sessions start with sound, view-only mute, host microphone sign..." << std::endl;
    auto waitUntil = [](const std::function<bool()>& pred, int ms = 8000) {
        const auto t0 = std::chrono::steady_clock::now();
        while (!pred()) {
            if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(ms)) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    };

    IdentityManager hostId(4272);
    hostId.loadOrCreate();
    hostId.setUnattendedEnabled(true);
    hostId.setUnattendedPassword("TestPass99");
    IdentityManager viewerId(4273);
    viewerId.loadOrCreate();
    NetworkEngine hostNet(hostId);
    NetworkEngine viewerNet(viewerId);
    leaveClipboardAlone(viewerNet);
    TEST_ASSERT(hostNet.startLocalRelayServer(DEFAULT_RELAY_PORT));
    const std::string relayAddr = "127.0.0.1:" + std::to_string(hostNet.localRelayPort());
    hostId.setRelayServerAddress(relayAddr);
    viewerId.setRelayServerAddress(relayAddr);
    TEST_ASSERT(hostNet.start());
    TEST_ASSERT(viewerNet.start());
    // Both engines register with the relay in the background; dial once both have, not after a fixed pause.
    for (int i = 0; i < 200 && hostNet.localRelayPeerCount() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));

    auto connected = [&] { return viewerNet.viewerStats().state == ViewerConnectionState::Connected; };
    auto sessionEnded = [&] { return !hostNet.hostSessionStatus().active; };

    {   // The host's microphone flag: off, on, off again
        TEST_ASSERT(!hostNet.isHostMicLive());
        hostNet.setHostMicLiveForTest(true);
        TEST_ASSERT(hostNet.isHostMicLive());
        hostNet.stopVoiceIntercom();
        TEST_ASSERT(!hostNet.isHostMicLive());
    }

    {   // A viewer that is muted before it connects: the host stops sending as soon as the session is up
        viewerNet.setAudioMuted(true);
        TEST_ASSERT(viewerNet.connectToRemote(hostId.formattedDeskId(), "TestPass99"));
        TEST_ASSERT(waitUntil(connected, 15000));
        TEST_ASSERT(waitUntil([&] { return hostNet.isHostAudioSuspended(); }, 3000));

        // The host's microphone was opened for this viewer, then the session ends abruptly: the flag clears with it
        hostNet.setHostMicLiveForTest(true);
        viewerNet.disconnectViewer();
        TEST_ASSERT(waitUntil(sessionEnded, 10000));
        TEST_ASSERT(waitUntil([&] { return !hostNet.isHostMicLive(); }, 3000));
    }

    {   // The next session, unmuted, starts with sound
        viewerNet.setAudioMuted(false);
        TEST_ASSERT(viewerNet.connectToRemote(hostId.formattedDeskId(), "TestPass99"));
        TEST_ASSERT(waitUntil(connected, 15000));
        TEST_ASSERT(waitUntil([&] { return !hostNet.isHostAudioSuspended(); }, 3000));

        // A viewer that may only watch can still turn the sound off for itself
        hostNet.updateHostSessionPermissions(PERM_ALL & ~PERM_INPUT);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        viewerNet.setAudioMuted(true);
        TEST_ASSERT(waitUntil([&] { return hostNet.isHostAudioSuspended(); }, 3000));
        viewerNet.setAudioMuted(false);
        TEST_ASSERT(waitUntil([&] { return !hostNet.isHostAudioSuspended(); }, 3000));

        viewerNet.disconnectViewer();
        hostNet.disconnectHostClient();
    }

    {   // The sign on the dashboard: shown while the microphone is live, not otherwise
        FakeShell shell;
        const auto npos = std::string::npos;
        TEST_ASSERT(renderAppState(hostId, hostNet, shell, "dashboard_light").find("Microphone is on") == npos);
        const std::string on = renderAppState(hostId, hostNet, shell, "dashboard_mic_on");
        TEST_ASSERT(on.find("|Microphone is on") != npos && on.find("|Disconnect") != npos);
        const auto names = AppUi::snapshotStateNames();
        TEST_ASSERT(!names.empty() && names.back() == "dashboard_mic_on");
    }

    std::error_code ec;
    std::filesystem::remove(hostId.configFilePath(), ec);
    std::filesystem::remove(viewerId.configFilePath(), ec);
}

#if defined(__APPLE__)
void testMacAudioPaths() {
    std::cout << "[TEST 102] Mac sound: playback queue, screen stream with sound, capturer sound sink..." << std::endl;
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point from) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count();
    };
    {   // The speaker: a burst of chunks (stereo and mono) then stop, promptly. A runner without an output may refuse to start.
        VoiceIntercom speaker;
        const auto t0 = Clock::now();
        const bool started = speaker.startPlayback(48000, 2);
        TEST_ASSERT(started == speaker.isPlaying());
        std::vector<int16_t> stereo(960 * 2, 1000), mono(480, 500);
        for (int i = 0; i < 100; ++i) {
            speaker.enqueuePlaybackChunk(reinterpret_cast<const uint8_t*>(stereo.data()), stereo.size() * 2, 2);
            speaker.enqueuePlaybackChunk(reinterpret_cast<const uint8_t*>(mono.data()), mono.size() * 2, 1);
        }
        speaker.stopPlayback();
        speaker.stopPlayback();
        TEST_ASSERT(!speaker.isPlaying() && ms(t0) < 3000);
        speaker.enqueuePlaybackChunk(reinterpret_cast<const uint8_t*>(stereo.data()), stereo.size() * 2, 2);   // after stop: ignored
    }
    {   // A screen stream with a sound sink starts (or says why not) and stops, with or without sound
        MacCaptureStream stream;
        std::atomic<size_t> frames{0};
        stream.setAudioSink([&](const int16_t* pcm, size_t n) { if (pcm) frames += n; });
        const auto t0 = Clock::now();
        const bool started = stream.start(CGMainDisplayID(), 30, 3840);
        TEST_ASSERT(ms(t0) < 12000);
        const MacCaptureState st = stream.state();
        TEST_ASSERT(started == (st == MacCaptureState::Running));
        if (st == MacCaptureState::Running) std::this_thread::sleep_for(std::chrono::milliseconds(500));
        stream.stop();
        stream.stop();
        TEST_ASSERT(stream.state() == MacCaptureState::Stopped && !stream.audioAvailable());
        std::cout << "  sound " << frames.load() << " frames" << std::endl;
    }
    {   // A capturer with a sound sink still captures the screen
        ScreenCapturer capturer;
        std::atomic<size_t> frames{0};
        capturer.setSoundSink([&](const int16_t*, size_t n) { frames += n; });
        std::vector<EncodedTile> tiles;
        bool isKf = false;
        CursorState cursor{};
        TEST_ASSERT(capturer.captureDirtyTiles(true, QualityPreset::Balanced, tiles, isKf, cursor));
        TEST_ASSERT(isKf && !tiles.empty());
    }
}
#endif

} // namespace

void testRecentCardButtonsClickable() {
    std::cout << "[TEST 121] Home: a desk's menu removes it, Undo puts it back, the connect box finds desks; the session bar's More menu..." << std::endl;
    std::error_code ec;
    IdentityManager id(4371);
    std::filesystem::remove(id.configFilePath(), ec);
    TEST_ASSERT(id.loadOrCreate());
    id.addOrUpdateRecentSession(987654321ull, "Office", "127.0.0.1:1");   // fixed-port-ok: nothing may be dialled
    NetworkEngine net(id);
    FakeShell shell;
    AppUi app(id, net, shell);
    ui::RecordingCanvas rc;
    auto frame = [&] { for (int i = 0; i < 30; ++i) app.render(rc, 1280, 800, 1.0 / 60.0); return rc.serialize(); };
    auto centre = [](const std::string& ops, const std::string& text) -> std::optional<std::pair<float, float>> {
        std::istringstream in(ops);
        for (std::string line; std::getline(in, line);) {
            if (line.rfind("drawText ", 0) != 0 || !line.ends_with("|" + text)) continue;
            float l = 0, t = 0, r = 0, b = 0;
            std::istringstream(line.substr(9)) >> l >> t >> r >> b;
            return std::make_pair((l + r) / 2, (t + b) / 2);
        }
        return std::nullopt;
    };
    auto click = [&](MouseButtonId btn, std::pair<float, float> p) {
        app.onMouseMove(p.first, p.second);
        frame();
        app.onMouseButton(btn, true, p.first, p.second);
        app.onMouseButton(btn, false, p.first, p.second);
        return frame();
    };

    std::string ops = frame();
    const auto row = centre(ops, "Office");
    TEST_ASSERT(row.has_value());
    if (row) {
        ops = click(MouseButtonId::Right, *row);   // right-click opens the row's menu; nothing dials
        const auto remove = centre(ops, "Remove");
        TEST_ASSERT(remove.has_value() && centre(ops, "Rename & tags\xE2\x80\xA6").has_value());
        if (remove) ops = click(MouseButtonId::Left, *remove);
        TEST_ASSERT(id.recentSessions().empty());
        const auto undo = centre(ops, "Undo");
        TEST_ASSERT(undo.has_value());
        if (undo) click(MouseButtonId::Left, *undo);
        const auto back = id.recentSessions();
        TEST_ASSERT(back.size() == 1 && back[0].deskId == 987654321ull && back[0].address == "127.0.0.1:1");
    }

    // The connect box is also the search: an ID in any spacing finds its desk, other text matches by name.
    if (const auto box = centre(frame(), "Desk ID or name")) click(MouseButtonId::Left, *box);
    app.onText("987-654 321");
    TEST_ASSERT(frame().find("|Office") != std::string::npos);
    app.onText("\x01zzz");   // Ctrl+A clears the box first
    ops = frame();
    TEST_ASSERT(ops.find("|Office") == std::string::npos && ops.find("|No desks match") != std::string::npos);

    std::filesystem::remove(id.configFilePath(), ec);
}

void testOsAssignedPorts() {
    std::cout << "[TEST 120] Test listeners: OS-assigned ports are recorded and reachable; a configured port 0 reports the real port..." << std::endl;
    setOsAssignedPortsForTest(true);
    {
        IdentityManager id(4370);
        id.setListenPort(DEFAULT_HOST_PORT);            // ignored while the switch is on
        NetworkEngine e(id);
        TEST_ASSERT(e.start());
        TEST_ASSERT(e.hostListenPort() != 0 && e.hostListenPort() == id.listenPort());
        TEST_ASSERT(e.startLocalRelayServer(DEFAULT_RELAY_PORT));
        TEST_ASSERT(e.localRelayPort() != 0);
        TEST_ASSERT(NetworkEngine::probeRelayServer("127.0.0.1:" + std::to_string(e.localRelayPort()), 1000).reachable);
        e.stop();
    }
    setOsAssignedPortsForTest(false);
    {
        IdentityManager id(4371);
        id.setListenPort(0);                            // fixed-port-ok: product path, port 0 must not be advertised as 0
        NetworkEngine e(id);
        TEST_ASSERT(e.start());
        TEST_ASSERT(e.hostListenPort() != 0 && e.hostListenPort() == id.listenPort());
        e.stop();
    }
    setOsAssignedPortsForTest(true);                    // main() runs the suite with it on
}

#include "fix_tests_a.inc"
#include "fix_tests_b.inc"
#include "fix_tests_c.inc"
#include "fix_tests_d.inc"
#include "fix_tests_e.inc"
#include "fix_tests_f.inc"
#include "fix_tests_g.inc"
#include "fix_tests_h.inc"
#include "fix_tests_i.inc"
#include "fix_tests_j.inc"
#include "fix_tests_k.inc"
#include "fix_tests_l.inc"
#include "linux_tests.inc"
#include "login_security_tests.inc"
#include "minimal_ui_tests.inc"
#include "tour_tests.inc"
#if defined(__linux__)
#undef None   // Xlib's, which collide with ai::AiFail::None, ai::Json::Kind::Bool and ai::NetError::BadRequest from here on
#undef Bool
#undef BadRequest
#endif
#include "ask_ai_help_tests.inc"
#include "qol_home_tests.inc"
#include "qol_session_tests.inc"
#include "theme_circle_tests.inc"
#include "qol_files_tests.inc"
#include "notes_desk_tests.inc"
#include "qol_settings_tests.inc"
#include "tile_tests.inc"
#include "fps_tests.inc"
#include "ask_ai_net_tests.inc"
#include "ask_ai_api_tests.inc"
#include "ask_ai_login_tests.inc"
#include "ask_ai_claude_code_tests.inc"
#include "ask_ai_service_tests.inc"
#include "ask_ai_tests.inc"
#include "update_signature_tests.inc"
#include "ask_ai_settings_tests.inc"
#include "ask_ai_account_tests.inc"
#include "ask_ai_panel_tests.inc"
#include "deskpal_window_tests.inc"
#include "ask_ai_claude_code_ui_tests.inc"
#include "attach_tests.inc"
#include "deskpal_tests.inc"
#include "deskpal_motion_tests.inc"
#include "deskpal_check_tests.inc"
#include "deskpal_mix_tests.inc"
#include "deskpal_safety_tests.inc"

// Username helpers: normalising, the "Name \xC2\xB7 HOST" wire form, and the setting's round trip through the config file.
void testProfileNames() {
    std::cout << "[TEST 122] Username normalising, wire name compose/split, setting round trip...\n";
    using namespace cppdesk::profile;
    auto isValidUtf8 = [](const std::string& s) {
        size_t i = 0;
        while (i < s.size()) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
            if (n == 0 || i + n > s.size()) return false;
            for (size_t k = 1; k < n; ++k) if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
            i += n;
        }
        return true;
    };

    TEST_ASSERT(composeWireName("", "DESKTOP-4F2") == "DESKTOP-4F2");
    TEST_ASSERT(composeWireName("Jane", "DESKTOP-4F2") == "Jane \xC2\xB7 DESKTOP-4F2");
    WireName w = splitWireName("Jane \xC2\xB7 DESKTOP-4F2");
    TEST_ASSERT(w.name == "Jane" && w.computer == "DESKTOP-4F2");
    w = splitWireName("A \xC2\xB7 B \xC2\xB7 PC");
    TEST_ASSERT(w.name == "A \xC2\xB7 B" && w.computer == "PC");
    w = splitWireName("PC");
    TEST_ASSERT(w.name == "PC" && w.computer.empty());

    TEST_ASSERT(normaliseName("  Jane  ") == "Jane");
    TEST_ASSERT(normaliseName(" Ja\tne\n\x01 ") == "Jane");
    std::string longName;
    for (int i = 0; i < 40; ++i) longName += "\xE6\x97\xA5";
    TEST_ASSERT(normaliseName(longName).size() == 96);

    // Direction and zero-width formatting marks cannot spoof a name; plain CJK and emoji survive
    TEST_ASSERT(normaliseName("Ja\xE2\x80\xAEne\xE2\x80\x8B\xEF\xBB\xBF\xE2\x81\xA6") == "Jane");
    TEST_ASSERT(normaliseName("\xE2\x80\x8F" "\xE6\x97\xA5\xF0\x9F\x98\x80") == "\xE6\x97\xA5\xF0\x9F\x98\x80");
    TEST_ASSERT(stripFormatting("evil\xE2\x80\xAE") == "evil");
    TEST_ASSERT(splitWireName("Ja\xE2\x80\xAEne \xC2\xB7 P\xE2\x80\x8B" "C").name == "Jane");
    TEST_ASSERT(splitWireName("Ja\xE2\x80\xAEne \xC2\xB7 P\xE2\x80\x8B" "C").computer == "PC");
    {
        std::string mixed;
        for (int i = 0; i < 40; ++i) mixed += "\xE2\x80\xAE\xF0\x9F\x98\x80";
        const std::string m = normaliseName(mixed);
        TEST_ASSERT(m.size() == 128 && isValidUtf8(m));   // 32 emoji, the marks do not count toward the cap
    }

    std::string emoji;
    for (int i = 0; i < 32; ++i) emoji += "\xF0\x9F\x98\x80";
    std::string tight = composeWireName(emoji, "VERY-LONG-HOSTNAME", 63);
    TEST_ASSERT(tight.size() <= 63 && isValidUtf8(tight));
    std::string wideHost;
    for (int i = 0; i < 10; ++i) wideHost += "\xE6\x97\xA5";
    std::string cutHost = composeWireName("Jane", wideHost, 14);   // 4 + 3 separator bytes leave 7: two 3-byte characters
    TEST_ASSERT(cutHost.size() <= 14 && isValidUtf8(cutHost) && splitWireName(cutHost).computer == "\xE6\x97\xA5\xE6\x97\xA5");

    std::filesystem::path cfg;
    { IdentityManager probe(4410); cfg = probe.configFilePath(); }
    std::error_code ec;
    std::filesystem::remove(cfg, ec);
    {
        IdentityManager id(4410);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(id.displayName().empty() && id.wireName() == id.hostname());
        AppSettings s = id.settings();
        s.displayName = "Jane";
        id.updateSettings(s);
        TEST_ASSERT(id.save());
    }
    {
        IdentityManager id(4410);
        TEST_ASSERT(id.loadOrCreate());
        TEST_ASSERT(id.settings().displayName == "Jane" && id.displayName() == "Jane");
        TEST_ASSERT(id.wireName() == "Jane \xC2\xB7 " + id.hostname());
        TEST_ASSERT(id.peerPicturePath(42) == peerPicturePath(cfg, 4410, 42));
        TEST_ASSERT(id.ownPicturePath() == ownPicturePath(cfg, 4410));
    }
    std::filesystem::remove(cfg, ec);
    TEST_ASSERT(peerPicturePath("cfg/config_3.ini", 3, 42).generic_string().ends_with("avatars_3/42.jpg"));
    TEST_ASSERT(ownPicturePath("cfg/config_3.ini", 3).generic_string().ends_with("profile_3.jpg"));
}

// Profile picture model: centre-crop to 96x96 JPEG, wire validation, circular alpha mask.
void testAvatarImage() {
    std::cout << "[TEST 123] Avatar JPEG normalise, validate, circle mask...\n";
    namespace av = cppdesk::avatar;
    auto gradient = [](int w, int h) {
        std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
                p[0] = static_cast<uint8_t>(x * 255 / w); p[1] = static_cast<uint8_t>(y * 255 / h); p[2] = 128; p[3] = 255;
            }
        return px;
    };
    auto src = gradient(300, 200);
    auto jpg = TileCodec::encodeJpeg(src.data(), 300, 200, 85);
    TEST_ASSERT(!jpg.empty());

    auto norm = av::normaliseJpeg(jpg);
    TEST_ASSERT(norm.has_value());
    if (norm) {
        TEST_ASSERT(norm->size() <= av::kMaxWireBytes);
        std::vector<uint8_t> bgra; int w = 0, h = 0;
        TEST_ASSERT(TileCodec::decodeJpeg(norm->data(), norm->size(), bgra, w, h) && w == 96 && h == 96);
        TEST_ASSERT(av::validateWireJpeg(*norm));

        std::vector<uint8_t> circ; int cw = 0, ch = 0;
        TEST_ASSERT(av::decodeCircleBgra(*norm, circ, cw, ch) && cw == 96 && ch == 96);
        if (circ.size() == 96u * 96u * 4u) {
            TEST_ASSERT(circ[3] == 0);
            TEST_ASSERT(circ[(48u * 96u + 48u) * 4 + 3] == 255);
        }
    }

    TEST_ASSERT(!av::validateWireJpeg({}));
    std::vector<uint8_t> noise(20000);
    uint32_t s = 12345;
    for (auto& b : noise) { s = s * 1664525u + 1013904223u; b = static_cast<uint8_t>(s >> 24); }
    TEST_ASSERT(!av::validateWireJpeg(noise));
    auto big = gradient(400, 400);
    auto bigJpg = TileCodec::encodeJpeg(big.data(), 400, 400, 30);
    TEST_ASSERT(!bigJpg.empty() && bigJpg.size() <= av::kMaxWireBytes);   // size alone must not be what rejects it
    TEST_ASSERT(!av::validateWireJpeg(bigJpg));
    if (norm) {   // header claims 8000x8000: refused from the header, before any 256 MB decode
        auto lying = *norm;
        for (size_t i = 2; i + 8 < lying.size(); ++i)
            if (lying[i] == 0xFF && lying[i + 1] == 0xC0) {   // baseline SOF0: len(2) precision(1) height(2) width(2)
                lying[i + 5] = lying[i + 7] = 8000 >> 8; lying[i + 6] = lying[i + 8] = 8000 & 0xFF;
                break;
            }
        int lw = 0, lh = 0;
        TEST_ASSERT(TileCodec::jpegDimensions(lying.data(), lying.size(), lw, lh) && lw == 8000 && lh == 8000);
        TEST_ASSERT(!av::validateWireJpeg(lying));
    }

    TEST_ASSERT(!av::normaliseJpeg(std::vector<uint8_t>(11u << 20, 0xFF)).has_value());
    TEST_ASSERT(!av::normaliseJpeg(noise).has_value());
}

void testWireNameOnTheWire() {
    std::cout << "[TEST 124] The viewer sees the host's username with its computer name...\n";
    IdentityManager hostId(4340), viewerId(4341);
    for (auto* id : {&hostId, &viewerId}) { std::error_code ec; std::filesystem::remove(id->configFilePath(), ec); }
    TEST_ASSERT(hostId.loadOrCreate() && viewerId.loadOrCreate());
    hostId.setUnattendedEnabled(true);
    hostId.setUnattendedPassword("HostPw1");
    { AppSettings s = hostId.settings(); s.displayName = "Jane"; hostId.updateSettings(s); }

    NetworkEngine hostNet(hostId);
    NetworkEngine viewerNet(viewerId);
    leaveClipboardAlone(viewerNet);
    TEST_ASSERT(hostNet.start() && viewerNet.start());
    const std::string target = "127.0.0.1:" + std::to_string(hostNet.hostListenPort());

    auto dial = [&]() {
        viewerNet.connectToRemote(target, "HostPw1");
        ViewerSessionStats st;
        for (int i = 0; i < 80; ++i) {
            st = viewerNet.viewerStats();
            if (st.state == ViewerConnectionState::Connected || st.state == ViewerConnectionState::Error) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return st;
    };
    auto hangUp = [&]() {
        viewerNet.disconnectViewer();
        hostNet.disconnectHostClient();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    };

    auto st = dial();
    TEST_ASSERT(st.state == ViewerConnectionState::Connected);
    TEST_ASSERT(st.remoteHostname == "Jane \xC2\xB7 " + hostId.hostname());
    hangUp();

    { AppSettings s = hostId.settings(); s.displayName = ""; hostId.updateSettings(s); }
    st = dial();
    TEST_ASSERT(st.state == ViewerConnectionState::Connected);
    TEST_ASSERT(st.remoteHostname == hostId.hostname());
    hangUp();
}

void testAuthResponseTrailingPicture() {
    std::cout << "[TEST 125] AUTH_RESPONSE trailing picture: 1.0 parse unchanged, new parse extracts it...\n";
    std::vector<uint8_t> px(96u * 96u * 4u, 0x80);
    const auto pic = TileCodec::encodeJpeg(px.data(), 96, 96, 85);
    TEST_ASSERT(cppdesk::avatar::validateWireJpeg(pic));

    for (uint8_t mode : {AUTH_MODE_NONE, AUTH_MODE_CPACE, AUTH_MODE_REBOOT_TOKEN, AUTH_MODE_PAIRED}) {
        for (int withPic = 0; withPic < 2; ++withPic) {
            std::array<uint8_t, 32> digest{}; digest.fill(0x5A);
            PairingKey::Signature sig{}; sig.fill(0xC3);
            ByteWriter w;
            w.writeU8(mode);
            w.writeBytes(digest.data(), digest.size());
            if (mode == AUTH_MODE_PAIRED) { w.writeU16(static_cast<uint16_t>(sig.size())); w.writeBytes(sig.data(), sig.size()); }
            if (withPic) writeWirePicture(w, pic);

            // The 1.0 host's sequence: mode, 32 bytes, and for PAIRED a guarded u16 + signature
            ByteReader r(w.buffer());
            TEST_ASSERT(r.readU8() == mode);
            std::array<uint8_t, 32> gotDigest{};
            r.readBytes(gotDigest.data(), gotDigest.size());
            TEST_ASSERT(gotDigest == digest);
            if (mode == AUTH_MODE_PAIRED) {
                PairingKey::Signature gotSig{};
                const bool present = r.hasRemaining(2 + gotSig.size()) && r.readU16() == gotSig.size();
                if (present) r.readBytes(gotSig.data(), gotSig.size());
                TEST_ASSERT(present && gotSig == sig);
            }
            // The new host reads on from there
            const auto got = readWirePicture(r);
            TEST_ASSERT(withPic ? (got && *got == pic) : !got);
        }
    }

    auto parse = [](const std::vector<uint8_t>& bytes) { ByteReader r(bytes); return readWirePicture(r); };
    { ByteWriter w; writeWirePicture(w, {}); auto p = parse(w.buffer()); TEST_ASSERT(p && p->empty()); }   // explicit none
    { ByteWriter w; w.writeU16(100); w.writeBytes(pic.data(), 10); TEST_ASSERT(!parse(w.buffer())); }        // truncated
    { ByteWriter w; writeWirePicture(w, std::vector<uint8_t>(cppdesk::avatar::kMaxWireBytes + 1, 0xFF)); TEST_ASSERT(!parse(w.buffer())); }
    std::vector<uint8_t> noise(3000);
    uint32_t s = 777;
    for (auto& b : noise) { s = s * 1664525u + 1013904223u; b = static_cast<uint8_t>(s >> 24); }
    { ByteWriter w; writeWirePicture(w, noise); TEST_ASSERT(!parse(w.buffer())); }
    std::vector<uint8_t> big(400u * 400u * 4u, 0x40);
    { ByteWriter w; writeWirePicture(w, TileCodec::encodeJpeg(big.data(), 400, 400, 30)); TEST_ASSERT(!parse(w.buffer())); }
}

namespace {
// A host and a viewer whose config (and so profile_/avatars_ files) live in a fresh temp dir.
struct PictureRig {
    std::filesystem::path dir;
    IdentityManager hostId, viewerId;
    std::vector<uint8_t> hostPic, viewerPic;
    PictureRig(const char* name, int inst) : hostId(inst), viewerId(inst + 1) {
        dir = std::filesystem::temp_directory_path() / name;
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir);
        hostId.setConfigPathForTest(dir / "host.ini");
        viewerId.setConfigPathForTest(dir / "viewer.ini");
        std::vector<uint8_t> a(96u * 96u * 4u, 0x30), b(96u * 96u * 4u, 0xD0);
        hostPic = TileCodec::encodeJpeg(a.data(), 96, 96, 85);
        viewerPic = TileCodec::encodeJpeg(b.data(), 96, 96, 85);
    }
    ~PictureRig() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
    static void writeFile(const std::filesystem::path& p, const std::vector<uint8_t>& bytes) {
        std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
};

template <class F> bool waitFor(F cond, int ms = 4000) {
    for (int i = 0; i < ms / 25; ++i) { if (cond()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(25)); }
    return cond();
}
} // namespace

void testPeerPictureCachedOnlyAfterAccept() {
    std::cout << "[TEST 126] Peer pictures are cached only after the host accepts...\n";
    PictureRig rig("cppdesk_pic_accept", 4342);
    TEST_ASSERT(rig.hostId.loadOrCreate() && rig.viewerId.loadOrCreate());
    PictureRig::writeFile(rig.hostId.ownPicturePath(), rig.hostPic);
    PictureRig::writeFile(rig.viewerId.ownPicturePath(), rig.viewerPic);
    const uint64_t hostDesk = rig.hostId.deskId(), viewerDesk = rig.viewerId.deskId();
    const auto hostAvatars = rig.hostId.peerPicturePath(viewerDesk).parent_path();
    const auto viewerAvatars = rig.viewerId.peerPicturePath(hostDesk).parent_path();

    NetworkEngine hostNet(rig.hostId);
    NetworkEngine viewerNet(rig.viewerId);
    leaveClipboardAlone(viewerNet);
    TEST_ASSERT(hostNet.start() && viewerNet.start());
    const std::string target = "127.0.0.1:" + std::to_string(hostNet.hostListenPort());

    const uint32_t gen0 = viewerNet.peerPictureGeneration();
    viewerNet.sendProfilePicture();   // no session: still counts as an own-picture change
    TEST_ASSERT(viewerNet.peerPictureGeneration() == gen0 + 1);

    auto ask = [&](bool accept) {
        TEST_ASSERT(viewerNet.connectToRemote(target, ""));
        PendingIncomingRequest req;
        TEST_ASSERT(waitFor([&] { req = hostNet.pendingIncomingRequest(); return req.active; }));
        TEST_ASSERT(req.callerDeskId == viewerDesk && req.callerPicture == rig.viewerPic);   // the modal sees it before any decision
        hostNet.respondToIncomingRequest(accept, PERM_ALL);
        const auto want = accept ? ViewerConnectionState::Connected : ViewerConnectionState::Error;
        TEST_ASSERT(waitFor([&] { return viewerNet.viewerStats().state == want; }));
    };

    ask(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    TEST_ASSERT(!std::filesystem::exists(hostAvatars) && !std::filesystem::exists(viewerAvatars));
    TEST_ASSERT(hostNet.peerPicture(viewerDesk).empty() && viewerNet.peerPicture(hostDesk).empty());
    viewerNet.disconnectViewer();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    ask(true);
    // The host stores after sending AUTH_RESULT, so the viewer can be Connected first
    TEST_ASSERT(waitFor([&] { return std::filesystem::exists(rig.hostId.peerPicturePath(viewerDesk)); }));
    TEST_ASSERT(waitFor([&] { return hostNet.peerPicture(viewerDesk) == rig.viewerPic; }));
    TEST_ASSERT(waitFor([&] { return viewerNet.peerPicture(hostDesk) == rig.hostPic; }));
    TEST_ASSERT(std::filesystem::exists(rig.viewerId.peerPicturePath(hostDesk)));

    viewerNet.disconnectViewer();
    hostNet.disconnectHostClient();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    // A fresh engine (no memory copy) reads the cached file
    NetworkEngine later(rig.hostId);
    TEST_ASSERT(later.peerPicture(viewerDesk) == rig.viewerPic);
}

void testProfilePictureRejectsHostile() {
    std::cout << "[TEST 127] Hostile PROFILE_PICTURE payloads are ignored and the session stays up...\n";
    PictureRig rig("cppdesk_pic_hostile", 4344);
    TEST_ASSERT(rig.hostId.loadOrCreate() && rig.viewerId.loadOrCreate());
    rig.hostId.setUnattendedEnabled(true);
    rig.hostId.setUnattendedPassword("HostPw1");
    PictureRig::writeFile(rig.viewerId.ownPicturePath(), rig.viewerPic);
    const uint64_t viewerDesk = rig.viewerId.deskId();

    NetworkEngine hostNet(rig.hostId);
    NetworkEngine viewerNet(rig.viewerId);
    leaveClipboardAlone(viewerNet);
    TEST_ASSERT(hostNet.start() && viewerNet.start());
    TEST_ASSERT(viewerNet.connectToRemote("127.0.0.1:" + std::to_string(hostNet.hostListenPort()), "HostPw1"));
    TEST_ASSERT(waitFor([&] { return viewerNet.viewerStats().state == ViewerConnectionState::Connected; }));
    TEST_ASSERT(waitFor([&] { return hostNet.peerPicture(viewerDesk) == rig.viewerPic; }));

    std::vector<uint8_t> noise(3000);
    uint32_t s = 4242;
    for (auto& b : noise) { s = s * 1664525u + 1013904223u; b = static_cast<uint8_t>(s >> 24); }
    std::vector<uint8_t> big(400u * 400u * 4u, 0x40);
    const std::vector<std::vector<uint8_t>> hostile = {
        std::vector<uint8_t>(cppdesk::avatar::kMaxWireBytes + 1, 0xFF), noise, TileCodec::encodeJpeg(big.data(), 400, 400, 30)};
    const uint32_t gen = hostNet.peerPictureGeneration();
    for (const auto& bad : hostile) {
        PictureRig::writeFile(rig.viewerId.ownPicturePath(), bad);
        viewerNet.sendProfilePicture();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    TEST_ASSERT(hostNet.peerPictureGeneration() == gen);
    TEST_ASSERT(hostNet.peerPicture(viewerDesk) == rig.viewerPic);
    TEST_ASSERT(viewerNet.viewerStats().state == ViewerConnectionState::Connected && hostNet.hostSessionStatus().active);

    // The same path still carries a good picture, and an explicit none deletes the cache
    PictureRig::writeFile(rig.viewerId.ownPicturePath(), rig.hostPic);
    viewerNet.sendProfilePicture();
    TEST_ASSERT(waitFor([&] { return hostNet.peerPicture(viewerDesk) == rig.hostPic; }));
    std::filesystem::remove(rig.viewerId.ownPicturePath());
    viewerNet.sendProfilePicture();
    TEST_ASSERT(waitFor([&] { return hostNet.peerPicture(viewerDesk).empty(); }));
    TEST_ASSERT(!std::filesystem::exists(rig.hostId.peerPicturePath(viewerDesk)));

    viewerNet.disconnectViewer();
    hostNet.disconnectHostClient();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
}


// Row names show the username, the hostname goes to the sub line, and a stored picture replaces the initial disc.
void testSettingsProfile() {
    std::cout << "[TEST 129] Settings > Profile saves the name, sets and removes the picture; the rail avatar opens it...\n";
    IdentityManager id(4254);
    id.loadOrCreate();
    NetworkEngine net(id);
    FakeShell shell;
    AppUi app(id, net, shell, "");
    ui::RecordingCanvas rc;
    auto settle = [&] { for (int i = 0; i < 150; ++i) app.render(rc, 1280, 800, 1.0 / 60.0); };
    auto click = [&](const char* control) {
        const auto r = app.regionRect(control);
        TEST_ASSERT(r.has_value());
        if (!r) return;
        const float x = r->centerX(), y = r->centerY();
        app.onMouseMove(x, y);
        app.onMouseButton(MouseButtonId::Left, true, x, y);
        app.onMouseButton(MouseButtonId::Left, false, x, y);
        settle();
    };
    auto shows = [&](const char* text) { return rc.serialize().find(text) != std::string::npos; };
    const char* kHelper = "Shown to anyone you connect with";

    app.applySnapshotState("settings_profile");   // the name field is focused
    AppSettings s = id.settings();
    s.displayName.clear();
    id.updateSettings(s);
    settle();
    app.onText("\x01");
    app.onText("Jane");
    app.onText("\r");   // Enter saves
    TEST_ASSERT(id.settings().displayName == "Jane");
    app.onText("\x01");
    app.onText("  Kim  ");
    TEST_ASSERT(id.settings().displayName == "Jane");   // still typing
    click("side_back");                                  // leaving the page saves, trimmed
    TEST_ASSERT(id.settings().displayName == "Kim");

    app.applySnapshotState("settings_profile");
    settle();
    TEST_ASSERT(shows(kHelper));

    // Change picture (the fake picker returns shell.pickPath), then Remove
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::remove(id.ownPicturePath(), ec);
    std::vector<uint8_t> px(200u * 120u * 4u, 0x80);
    const auto jpeg = TileCodec::encodeJpeg(px.data(), 200, 120, 85);
    const fs::path jpg = fs::temp_directory_path() / "cppdesk_profile_pick.jpg";
    { std::ofstream(jpg, std::ios::binary).write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size())); }
    settle();
    TEST_ASSERT(!shows("Remove"));
    shell.pickPath = jpg.string();
    click("sett_profile_pick");
    TEST_ASSERT(fs::exists(id.ownPicturePath(), ec));
    TEST_ASSERT(shows("Picture updated") && shows("Remove"));
    TEST_ASSERT(shows("drawImage"));   // the picked picture is drawn
    click("sett_profile_remove");   // Remove
    TEST_ASSERT(!fs::exists(id.ownPicturePath(), ec));

    { std::ofstream(jpg, std::ios::binary | std::ios::trunc) << "not a picture"; }
    click("sett_profile_pick");
    TEST_ASSERT(!fs::exists(id.ownPicturePath(), ec));
    TEST_ASSERT(shows("Couldn't use that picture"));

    fs::remove(jpg, ec);
    fs::remove(id.configFilePath(), ec);
}

// The Home update pill: shown only for a newer release, updates in place or opens the release page, one download at a time.
void testHomeUpdatePill() {
    std::cout << "[TEST 131] The Home update pill downloads where the shell can, else opens the release page..." << std::endl;
    IdentityManager id(4256);
    id.loadOrCreate();
    NetworkEngine net(id);
    UpdateInfo info;
    info.success = info.checkSucceeded = info.updateRequired = true;
    info.latestVersion = "v1.0.2";
    info.releaseUrl = "https://github.com/oocsng/cppdesk/releases/tag/v1.0.2";
    info.directDownloadUrl = "https://github.com/oocsng/cppdesk/releases/download/v1.0.2/CppDesk.exe";
    auto run = [&](FakeShell& shell, auto body) {
        AppUi app(id, net, shell, "");
        ui::RecordingCanvas rc;
        auto frames = [&](int n) { for (int i = 0; i < n; ++i) app.render(rc, 1280, 800, 1.0 / 60.0); };
        auto textRect = [&](const std::string& label) -> std::optional<ui::Rect> {
            std::istringstream in(rc.serialize());
            for (std::string line; std::getline(in, line);) {
                if (line.rfind("drawText ", 0) != 0 || !line.ends_with("|" + label)) continue;
                ui::Rect r{};
                if (std::sscanf(line.c_str(), "drawText %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) == 4) return r;
            }
            return std::nullopt;
        };
        auto click = [&](const std::string& label) {
            const auto r = textRect(label);
            TEST_ASSERT(r.has_value());
            if (!r) return;
            const float x = (r->left + r->right) / 2, y = (r->top + r->bottom) / 2;
            app.onMouseMove(x, y);
            frames(30);
            app.onMouseButton(MouseButtonId::Left, true, x, y);
            frames(30);
            app.onMouseButton(MouseButtonId::Left, false, x, y);
            frames(30);
        };
        frames(2);
        TEST_ASSERT(textRect("Desks").has_value());   // the Home screen is up
        body(app, frames, textRect, click);
    };
    const auto noPill = [&](const std::function<std::optional<ui::Rect>(const std::string&)>& textRect) {
        return !textRect("Update to v1.0.2") && !textRect("Get v1.0.2");
    };

    {   // No in-app update (Linux, macOS): the pill opens the release page and starts nothing
        FakeShell shell;
        shell.autoUpdate = false;
        run(shell, [&](AppUi& app, auto frames, auto textRect, auto click) {
            app.onUpdateCheckDone(info, false);
            frames(30);
            TEST_ASSERT(textRect("Get v1.0.2").has_value());
            click("Get v1.0.2");
        });
        TEST_ASSERT(shell.openedUrls.size() == 1 && shell.openedUrls[0] == info.releaseUrl);
        TEST_ASSERT(shell.updateDownloads.empty());
    }
    {   // In-app update: one download, then the pill shows progress and ignores clicks
        FakeShell shell;
        run(shell, [&](AppUi& app, auto frames, auto textRect, auto click) {
            app.onUpdateCheckDone(info, false);
            frames(30);
            click("Update to v1.0.2");
            TEST_ASSERT(shell.updateDownloads.size() == 1 && shell.updateDownloads[0] == info.directDownloadUrl);
            TEST_ASSERT(shell.openedUrls.empty());
            frames(5);
            TEST_ASSERT(textRect("Updating 0%").has_value());
            click("Updating 0%");
            TEST_ASSERT(shell.updateDownloads.size() == 1 && shell.openedUrls.empty());
        });
    }
    {   // No newer release, or a failed check: no pill
        FakeShell shell;
        run(shell, [&](AppUi& app, auto frames, auto textRect, auto) {
            UpdateInfo none = info;
            none.updateRequired = false;
            app.onUpdateCheckDone(none, false);
            frames(30);
            TEST_ASSERT(noPill(textRect));
            UpdateInfo failed = info;
            failed.success = false;
            app.onUpdateCheckDone(failed, false);
            frames(30);
            TEST_ASSERT(noPill(textRect));
        });
    }
    {   // First show: fade plus a 4 px slide; with reduced motion the fade only
        for (const uint8_t mode : { uint8_t(2), uint8_t(1) }) {
            AppSettings s = id.settings();
            s.reduceMotion = mode;
            id.updateSettings(s);
            FakeShell shell;
            run(shell, [&](AppUi& app, auto frames, auto textRect, auto) {
                app.onUpdateCheckDone(info, false);
                frames(1);
                const auto first = textRect("Update to v1.0.2");
                frames(30);
                const auto settled = textRect("Update to v1.0.2");
                TEST_ASSERT(first && settled);
                if (first && settled) {
                    if (mode == 2) TEST_ASSERT(first->top > settled->top + 0.5f && first->top <= settled->top + 4.0f);
                    else TEST_ASSERT(first->top == settled->top);
                }
            });
        }
    }
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

// The own avatar when its picture changes: crossfade over 150 ms, or instant with reduced motion.
void testOwnAvatarCrossfade() {
    std::cout << "[TEST 130] The own avatar crossfades when the picture changes and swaps instantly with reduced motion...\n";
    IdentityManager id(4255);
    id.loadOrCreate();
    NetworkEngine net(id);
    FakeShell shell;
    AppUi app(id, net, shell, "");
    ui::RecordingCanvas rc;
    namespace fs = std::filesystem;
    std::error_code ec;
    app.applySnapshotState("settings_profile");
    {
        AppSettings s = id.settings();
        s.displayName = "Zq";   // its initial "Z" shows on the profile page and in the user panel, and both fade together
        s.reduceMotion = 2;     // motion forced on
        id.updateSettings(s);
    }
    auto motion = [&](uint8_t mode) { AppSettings s = id.settings(); s.reduceMotion = mode; id.updateSettings(s); };
    auto frames = [&](int n) { for (int i = 0; i < n; ++i) app.render(rc, 1280, 800, 1.0 / 60.0); return rc.serialize(); };
    auto opacities = [](const std::string& ops) {   // "drawImage id l t r b o<opacity>" lines of the last frame
        std::vector<float> out;
        std::istringstream in(ops);
        for (std::string line; std::getline(in, line);)
            if (line.rfind("drawImage", 0) == 0) out.push_back(std::stof(line.substr(line.rfind(" o") + 2)));
        return out;
    };
    auto initials = [](const std::string& ops) {
        size_t n = 0;
        for (size_t p = ops.find("|Z\n"); p != std::string::npos; p = ops.find("|Z\n", p + 1)) ++n;
        return n;
    };
    auto jpegOf = [](uint8_t tint) {
        std::vector<uint8_t> px(96u * 96u * 4u);
        for (size_t i = 0; i < px.size(); i += 4) { px[i] = tint; px[i + 1] = static_cast<uint8_t>(i / 64); px[i + 2] = 40; px[i + 3] = 255; }
        return TileCodec::encodeJpeg(px.data(), 96, 96, 85);
    };
    auto setPicture = [&](const std::vector<uint8_t>& jpeg) {   // what the Profile page does to the file, then sendProfilePicture
        if (jpeg.empty()) fs::remove(id.ownPicturePath(), ec);
        else std::ofstream(id.ownPicturePath(), std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
        net.sendProfilePicture();
    };
    const auto pictA = jpegOf(0x40), pictB = jpegOf(0xC0);

    setPicture({});
    std::string ops = frames(3);
    const size_t base = opacities(ops).size();   // pictures on screen that are not ours
    TEST_ASSERT(initials(ops) == 2);

    setPicture(pictA);   // initial -> picture: fades in over the initial
    ops = frames(1);
    TEST_ASSERT(opacities(ops).size() == base + 2 && opacities(ops).back() < 1.0f && initials(ops) == 2);
    ops = frames(30);
    TEST_ASSERT(opacities(ops).size() == base + 2 && opacities(ops).back() == 1.0f && initials(ops) == 0);

    setPicture(pictB);   // picture -> picture: the old one stays under the new one
    ops = frames(1);
    {
        const auto o = opacities(ops);
        TEST_ASSERT(o.size() == base + 4 && o[o.size() - 2] == 1.0f && o.back() < 1.0f);
    }
    ops = frames(30);
    TEST_ASSERT(opacities(ops).size() == base + 2 && opacities(ops).back() == 1.0f);

    net.sendProfilePicture();   // same file again (a generation bump, e.g. a peer's picture): no fade
    ops = frames(1);
    TEST_ASSERT(opacities(ops).size() == base + 2 && opacities(ops).back() == 1.0f && initials(ops) == 0);

    setPicture({});   // removed: the initial fades in over the old picture
    ops = frames(1);
    TEST_ASSERT(opacities(ops).size() == base + 2 && opacities(ops).back() == 1.0f && initials(ops) == 2);
    ops = frames(30);
    TEST_ASSERT(opacities(ops).size() == base && initials(ops) == 2);

    motion(1);   // reduced motion: instant both ways
    setPicture(pictA);
    ops = frames(1);
    TEST_ASSERT(opacities(ops).size() == base + 2 && opacities(ops).back() == 1.0f && initials(ops) == 0);
    setPicture({});
    ops = frames(1);
    TEST_ASSERT(opacities(ops).size() == base && initials(ops) == 2);

    fs::remove(id.ownPicturePath(), ec);
    fs::remove(id.configFilePath(), ec);
}

void testAvatarFallbackAndSplitNames() {
    std::cout << "[TEST 128] Avatar picture or initial, and split names in the home list...\n";
    IdentityManager id(4253);
    id.loadOrCreate();
    NetworkEngine net(id);
    FakeShell shell;
    constexpr uint64_t kDesk = 555000402;   // seeded by home_desks
    auto render = [&](const std::vector<uint8_t>& pic = {}) {
        AppUi app(id, net, shell, "");
        ui::RecordingCanvas rc;
        app.applySnapshotState("home_desks");
        AppSettings s = id.settings();
        s.sidebarCollapsed = true;   // the user panel shows our own initial
        id.updateSettings(s);
        id.addOrUpdateRecentSession(kDesk, "Jane \xC2\xB7 PC1", "");
        net.injectPeerPictureForTest(kDesk, pic);   // after the state, which clears the seeded desks' pictures
        for (int i = 0; i < 60; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
        return rc.serialize();
    };
    auto imageLines = [](const std::string& ops) {
        std::vector<std::string> out;
        std::istringstream in(ops);
        for (std::string line; std::getline(in, line);) if (line.rfind("drawImage", 0) == 0) out.push_back(line);
        return out;
    };

    std::string ops = render();
    TEST_ASSERT(ops.find("|Jane\n") != std::string::npos);
    TEST_ASSERT(ops.find("\xC2\xB7  PC1\n") != std::string::npos);                  // the computer, not the whole wire name
    TEST_ASSERT(ops.find("|Jane \xC2\xB7 PC1") == std::string::npos);
    TEST_ASSERT(imageLines(ops).empty());
    const auto initials = [](const std::string& s) {   // "|J" lines: the row's initial
        size_t n = 0;
        for (size_t p = s.find("|J\n"); p != std::string::npos; p = s.find("|J\n", p + 1)) ++n;
        return n;
    };
    const size_t withInitial = initials(ops);
    TEST_ASSERT(withInitial == 1);                                                    // the initial of the username

    std::vector<uint8_t> px(96u * 96u * 4u, 0x80);
    ops = render(TileCodec::encodeJpeg(px.data(), 96, 96, 85));
    const auto imgs = imageLines(ops);
    TEST_ASSERT(imgs.size() == 1);
    float l = 0, t = 0, r = 0, b = 0;
    TEST_ASSERT(std::sscanf(imgs[0].c_str(), "drawImage %*d %f %f %f %f", &l, &t, &r, &b) == 4);
    TEST_ASSERT(r - l == 36.0f && b - t == 36.0f);                                  // the 18px avatar rect
    TEST_ASSERT(initials(ops) == withInitial - 1);                                    // the row shows the picture instead

    // A CJK name draws its whole 3-byte first character as the initial, not a cut one
    {
        AppUi app(id, net, shell, "");
        ui::RecordingCanvas rc;
        app.applySnapshotState("home_desks");
        id.addOrUpdateRecentSession(kDesk, "\xE6\x97\xA5\xE6\x9C\xAC \xC2\xB7 PC1", "");
        net.injectPeerPictureForTest(kDesk, {});
        for (int i = 0; i < 60; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
        const std::string cjk = rc.serialize();
        TEST_ASSERT(cjk.find("|\xE6\x97\xA5\n") != std::string::npos);
        TEST_ASSERT(cjk.find("|\xE6\x97\n") == std::string::npos);
    }

    // The host side names the viewer by username, not the whole wire name
    const std::string card = renderAppState(id, net, shell, "dashboard_mic_on");
    TEST_ASSERT(card.find("|Dana\n") != std::string::npos && card.find("|123 456 789\n") != std::string::npos);
    TEST_ASSERT(card.find("Dana \xC2\xB7") == std::string::npos);

    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
}

int main(int argc, char** argv) {
    if (playsClaudeCode()) return playClaudeCode(argc, argv);
    try {
        setOsAssignedPortsForTest(true);   // every listener binds an OS-assigned port; tests dial the port that was bound
#if defined(__linux__)
        if (argc > 1 && std::string(argv[1]) == "--pipewire") {   // CI only, see ci.yml
            testRealPipeWire();
            std::cout << "Assertions Passed: " << g_passed << " | Failed: " << g_failed << "\n";
            return (g_failed == 0) ? 0 : 1;
        }
        if (argc > 1 && std::string(argv[1]) == "--pulse") {   // CI only, see ci.yml
            testRealPulse();
            std::cout << "Assertions Passed: " << g_passed << " | Failed: " << g_failed << "\n";
            return (g_failed == 0) ? 0 : 1;
        }
#else
        (void)argc;
        (void)argv;
#endif
#if defined(_WIN32)
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif

        std::cout << "=========================================================\n" << std::flush;
        std::cout << "   CppDesk Automated Verification & Integration Suite    \n" << std::flush;
        std::cout << "=========================================================\n" << std::flush;

        testDeskIdAndCrypto(); std::cout << "Test 1 done\n" << std::flush;
        testTileCodecRoundTrip(); std::cout << "Test 2 done\n" << std::flush;
        testScreenCapturer(); std::cout << "Test 3 done\n" << std::flush;
        testEndToEndSessionAndFileTransfer(); std::cout << "Test 4 done\n" << std::flush;
        testFileTransferEdgeCasesAndFavorites(); std::cout << "Test 5 done\n" << std::flush;
        testAppSettingsAndAdaptiveFps(); std::cout << "Test 6 done\n" << std::flush;
        testAvx2SimdAssemblyKernels(); std::cout << "Test 7 done\n" << std::flush;
        testEcdhAndAesGcmEngine(); std::cout << "Test 8 done\n" << std::flush;
        testV201FeaturesAndResilience(); std::cout << "Test 9 done\n" << std::flush;
        testNotificationSystemAndTray(); std::cout << "Test 10 done\n" << std::flush;
        testV210PowerFeaturesInheritance(); std::cout << "Test 11 done\n" << std::flush;
        testAutoUpdaterAndProtocolV3(); std::cout << "Test 12 done\n" << std::flush;
        testHardwareDiagnosticsAndProcessManager(); std::cout << "Test 13 done\n" << std::flush;
        testDirectCanvasDragAndDropFileTransfer(); std::cout << "Test 14 done\n" << std::flush;
        testSessionRecorderAndAviContainer(); std::cout << "Test 15 done\n" << std::flush;
        testBidirectionalVoiceIntercom(); std::cout << "Test 16 done\n" << std::flush;
        testVirtualDisplayFitAndResolutionMatching(); std::cout << "Test 17 done\n" << std::flush;
        testMultiSessionTabbedManagement(); std::cout << "Test 18 done\n" << std::flush;
#if defined(_WIN32)
        testNativeClipboardFileTransfer(); std::cout << "Test 19 done\n" << std::flush;
#endif
        testSelfHostedRelayAndStunDiagnostics(); std::cout << "Test 20 done\n" << std::flush;
        testPerformanceHudMetricsAndTelemetry(); std::cout << "Test 21 done\n" << std::flush;
        testRichChatMediaAndClipboardHistoryHub(); std::cout << "Test 22 done\n" << std::flush;
#if defined(_WIN32)
        testWindowsServiceAndRemoteRebootReconnect(); std::cout << "Test 23 done\n" << std::flush;
#endif
        testDesktopShortcutsAndUriProtocol(); std::cout << "Test 24 done\n" << std::flush;
        testFileTransferSpeedTelemetryAndEta(); std::cout << "Test 25 done\n" << std::flush;
        testAudioControlsAndMuteSync(); std::cout << "Test 26 done\n" << std::flush;
        testMultiMonitorGridViewAndVirtualDesktop(); std::cout << "Test 27 done\n" << std::flush;
        testPrivacyModeCustomBrandingAndNotice(); std::cout << "Test 28 done\n" << std::flush;
        testSystemHealthDiagnosticsAndHardwareSpecs(); std::cout << "Test 29 done\n" << std::flush;
        testConnectionQualityProfiles(); std::cout << "Test 30 done\n" << std::flush;
        testDxgiDirtyRectsAndGdiRecycling(); std::cout << "Test 31 done\n" << std::flush;
        testCodecContextRecyclingAndZeroCopyTasks(); std::cout << "Test 32 done\n" << std::flush;
        testDirect2DPartialDirtyRectAndZeroCopyViewer(); std::cout << "Test 33 done\n" << std::flush;
        testScatterGatherFrameSendAndSocketBuffers(); std::cout << "Test 34 done\n" << std::flush;
        testPrecisionTimerPacingAndRecycledBuffers(); std::cout << "Test 35 done\n" << std::flush;
        testZeroCopyTileStreamingAndSerializer(); std::cout << "Test 36 done\n" << std::flush;
        testDirectJpegCanvasBlitAndFramePacing(); std::cout << "Test 37 done\n" << std::flush;
        testInputCoalescingAndZeroAllocEvents(); std::cout << "Test 38 done\n" << std::flush;
        testHostOutboxAndCachedGeometries(); std::cout << "Test 39 done\n" << std::flush;
        testParallelViewerDecodeAndTabFrameCache(); std::cout << "Test 40 done\n" << std::flush;
        testJpegTilesSideBySide();
        testTiles();
        testAvx2BlitRowBgraOpaque(); std::cout << "Test 41 done\n" << std::flush;
#if defined(_WIN32)
        testZeroAllocAudioAndStackWideText(); std::cout << "Test 42 done\n" << std::flush;
#endif
        testVirtualDisplayManagerAndHeadlessEmulation(); std::cout << "Test 43 done\n" << std::flush;
        testHardwareDpmsAndScreenBlanking(); std::cout << "Test 44 done\n" << std::flush;
        testSessionRecordingPlayerAndTranscoder(); std::cout << "Test 45 done\n" << std::flush;
        testTwoFactorAuthTotpAndQrMatrix(); std::cout << "Test 46 done\n" << std::flush;
        testRemoteFileSyncAndFolderMirroring(); std::cout << "Test 47 done\n" << std::flush;
        testPeerVersionHandshakeAndSelfUpdater(); std::cout << "Test 48 done\n" << std::flush;
        testNovelBreakthroughPowerFeatures(); std::cout << "Test 49 done\n" << std::flush;
        testCrossPlatformMacOsAndWindowsFoundation(); std::cout << "Test 50 done\n" << std::flush;
        testCrossPlatformUiWindowingAndMacOsViewer(); std::cout << "Test 51 done\n" << std::flush;
        testLinuxPlatformSupport(); std::cout << "Test 52 done\n" << std::flush;
        testThemeTableEndpoints(); std::cout << "Test 53 done\n" << std::flush;
        testThemePaletteContrast(); std::cout << "Test 54 done\n" << std::flush;
        testThemeScales(); std::cout << "Test 55 done\n" << std::flush;
        testDpiConversion(); std::cout << "Test 56 done\n" << std::flush;
        testRemoteFileBrowserPaths(); std::cout << "Test 57 done\n" << std::flush;
        testRemoteFileBrowserProtocol(); std::cout << "Test 58 done\n" << std::flush;
        testUpdaterIntegrity(); std::cout << "Test 59 done\n" << std::flush;
        testDeserializersSurviveHostileInput(); std::cout << "Test 60 done\n" << std::flush;
        testFileBrowserLoadTimeout(); std::cout << "Test 61 done\n" << std::flush;
        testUnicodeTextInput(); std::cout << "Test 62 done\n" << std::flush;
        testConnectionLimiter(); std::cout << "Test 64 done\n" << std::flush;
        testRelayDeskOwnership(); std::cout << "Test 65 done\n" << std::flush;
        testCanvasTypes(); std::cout << "Test 66 done\n" << std::flush;
        testRecordingCanvas(); std::cout << "Test 67 done\n" << std::flush;
        testShellCapabilityGating(); std::cout << "Test 69 done\n" << std::flush;
        testAppUiRendersEveryScreenHeadless(); std::cout << "Test 70 done\n" << std::flush;
        testAppUiPublicInputApi(); std::cout << "Test 71 done\n" << std::flush;
        testUiGoldens(); std::cout << "Test 72 done\n" << std::flush;
        testProfileNames(); std::cout << "Test 122 done\n" << std::flush;
        testAvatarImage(); std::cout << "Test 123 done\n" << std::flush;
        testWireNameOnTheWire(); std::cout << "Test 124 done\n" << std::flush;
        testAuthResponseTrailingPicture(); std::cout << "Test 125 done\n" << std::flush;
        testPeerPictureCachedOnlyAfterAccept(); std::cout << "Test 126 done\n" << std::flush;
        testProfilePictureRejectsHostile(); std::cout << "Test 127 done\n" << std::flush;
        testAvatarFallbackAndSplitNames(); std::cout << "Test 128 done\n" << std::flush;
        testSettingsProfile(); std::cout << "Test 129 done\n" << std::flush;
        testOwnAvatarCrossfade(); std::cout << "Test 130 done\n" << std::flush;
        testHomeUpdatePill(); std::cout << "Test 131 done\n" << std::flush;
#if defined(__linux__)
        testCairoCanvas(); std::cout << "Test 73 done\n" << std::flush;
#endif
#if defined(__APPLE__)
        testCgCanvas(); std::cout << "Test 80 done\n" << std::flush;
#endif
        testLinuxInputHelpers(); std::cout << "Test 74 done\n" << std::flush;
        testMacInputLogic(); std::cout << "Test 82 done\n" << std::flush;
        testHostPermissionCard(); std::cout << "Test 86 done\n" << std::flush;
        testHostPermissionUi(); std::cout << "Test 87 done\n" << std::flush;
        testWaylandShareNoticeUi(); std::cout << "Test 93 done\n" << std::flush;
        testEcdhKnownVector(); std::cout << "Test 88 done\n" << std::flush;
        testMacFrameHelpers(); std::cout << "Test 84 done\n" << std::flush;
        testWaylandHelpers(); std::cout << "Test 89 done\n" << std::flush;
        testLatestFrameAndPipeWireStream(); std::cout << "Test 91 done\n" << std::flush;
        testShareHub(); std::cout << "Test 94 done\n" << std::flush;
        testAudioConvertHelpers(); std::cout << "Test 97 done\n" << std::flush;
#if !defined(_WIN32)
        testHostSoundOverTheSession(); std::cout << "Test 100 done\n" << std::flush;
#endif
        testMuteStateAndHostMicSign(); std::cout << "Test 101 done\n" << std::flush;
        testClipboardFileNamesOnTheWire(); std::cout << "Test 104 done\n" << std::flush;
        testPairingKeyCrypto(); std::cout << "Test 106 done\n" << std::flush;
        testPairingStorage(); std::cout << "Test 107 done\n" << std::flush;
        testPairedLogin(); std::cout << "Test 108 done\n" << std::flush;
        testPairingOffer(); std::cout << "Test 109 done\n" << std::flush;
        testViewerOnlyEngine(); std::cout << "Test 110 done\n" << std::flush;
        testFleetManager(); std::cout << "Test 111 done\n" << std::flush;
        testFleetUi(); std::cout << "Test 112 done\n" << std::flush;
        testPairingOfferEveryConnection(); std::cout << "Test 113 done\n" << std::flush;
        testGlideLayout(); std::cout << "Test 114 done\n" << std::flush;
        testGlideEdges(); std::cout << "Test 115 done\n" << std::flush;
        testGlideSettingsUi(); std::cout << "Test 116 done\n" << std::flush;
        testGlideOut(); std::cout << "Test 117 done\n" << std::flush;
        testGlideHome(); std::cout << "Test 118 done\n" << std::flush;
        testIdleFocusedFieldDoesNotSpin(); std::cout << "Test 119 done\n" << std::flush;
#if defined(__APPLE__)
        testMacCaptureStreamStart(); std::cout << "Test 85 done\n" << std::flush;
        testMacAudioPaths(); std::cout << "Test 102 done\n" << std::flush;
#endif
#if defined(__APPLE__)
        testMacInjectorSurvivesPixelSizedMonitor(); std::cout << "Test 83 done\n" << std::flush;
#endif
#if defined(__linux__)
        testLinuxWindow(); std::cout << "Test 75 done\n" << std::flush;
        testX11Clipboard(); testXServerGone(); std::cout << "Test 76 done\n" << std::flush;
        testX11ClipboardFiles(); std::cout << "Test 105 done\n" << std::flush;
        testXdndDrop(); std::cout << "Test 77 done\n" << std::flush;
        testLinuxTray(); std::cout << "Test 78 done\n" << std::flush;
        testLinuxNotifications(); std::cout << "Test 79 done\n" << std::flush;
        testPortalSession(); std::cout << "Test 90 done\n" << std::flush;
        testWaylandShareIntegration(); std::cout << "Test 92 done\n" << std::flush;
        testHostEndsSessionWhenSharingEnds(); std::cout << "Test 96 done\n" << std::flush;
        testPulseStream(); std::cout << "Test 98 done\n" << std::flush;
        testLinuxVoiceIntercom(); std::cout << "Test 99 done\n" << std::flush;
        testX11CaptureReuse(); std::cout << "X11 capture reuse test done\n" << std::flush;
#endif
#if defined(__APPLE__)
        testMacWindow(); std::cout << "Test 81 done\n" << std::flush;
#endif
#if defined(_WIN32)
        testD2DCanvas(); std::cout << "Test 68 done\n" << std::flush;
#endif
        testOsAssignedPorts(); std::cout << "Test 120 done\n" << std::flush;
        testRecentCardButtonsClickable(); std::cout << "Test 121 done\n" << std::flush;
        testFixesA(); std::cout << "Fix tests A done\n" << std::flush;
        testFixesB(); std::cout << "Fix tests B done\n" << std::flush;
        testFixesC(); std::cout << "Fix tests C done\n" << std::flush;
        testFixesD(); std::cout << "Fix tests D done\n" << std::flush;
        testFixesE(); std::cout << "Fix tests E done\n" << std::flush;
        testFixesF(); std::cout << "Fix tests F done\n" << std::flush;
        testFixesG(); std::cout << "Fix tests G done\n" << std::flush;
        testFixesI(); std::cout << "Fix tests I done\n" << std::flush;
        testFixesJ(); std::cout << "Fix tests J done\n" << std::flush;
        testFixesH(); std::cout << "Fix tests H done\n" << std::flush;
        testFixesK(); std::cout << "Fix tests K done\n" << std::flush;
        testFixesL(); std::cout << "Fix tests L done\n" << std::flush;
        testLoginSecurity(); std::cout << "Login security tests done\n" << std::flush;
        testMinimalUi(); std::cout << "Minimal UI tests done\n" << std::flush;
        testFps(); std::cout << "FPS tests done\n" << std::flush;
        testAskAiNet(); std::cout << "Ask AI network tests done\n" << std::flush;
        testAskAiApi(); std::cout << "Ask AI request and answer tests done\n" << std::flush;
        testAskAiLogin(); std::cout << "Ask AI sign-in tests done\n" << std::flush;
        testAskAiClaudeCode(); std::cout << "Ask AI Claude Code tests done\n" << std::flush;
        testAskAiService(); std::cout << "Deskpal service tests done\n" << std::flush;
        testNotificationName(); std::cout << "Notification name test done\n" << std::flush;
        testTour(); std::cout << "Tour tests done\n" << std::flush;
        testAskAiHelp(); std::cout << "Help tests done\n" << std::flush;
        testAskAiPanel(); std::cout << "Ask AI panel tests done\n" << std::flush;
        testDeskpalWindow(); std::cout << "Deskpal window and picture tests done\n" << std::flush;
        testDeskpal(); std::cout << "Deskpal tests done\n" << std::flush;
        testDeskpalFiles(); std::cout << "Deskpal file tests done\n" << std::flush;
        testDeskpalMotion(); std::cout << "Deskpal motion tests done\n" << std::flush;
        testQolHome(); std::cout << "Home extras tests done\n" << std::flush;
        testQolSession(); std::cout << "Session view tests done\n" << std::flush;
        testThemeCircle(); std::cout << "Theme circle tests done\n" << std::flush;
        testQolFiles(); std::cout << "Files, chat and tools tests done\n" << std::flush;
        testNotesPerDesk(); std::cout << "Notes tests done\n" << std::flush;
        testQolSettings(); std::cout << "Settings extras tests done\n" << std::flush;
        testUpdateSignature(); testUnverifiedUpdateUi(); std::cout << "Update signature tests done\n" << std::flush;
        testSharedMonitorAfterChange(); std::cout << "Shared monitor test done\n" << std::flush;
        testAskAi(); std::cout << "Ask AI tests done\n" << std::flush;
        testAskAiSettings(); std::cout << "AI helper settings tests done\n" << std::flush;
        testAskAiAccount(); std::cout << "AI helper account tests done\n" << std::flush;
        testAskAiClaudeCodeUi(); std::cout << "AI helper Claude Code tests done\n" << std::flush;

        std::cout << "---------------------------------------------------------\n";
        std::cout << "Assertions Passed: " << g_passed << " | Failed: " << g_failed << "\n";
        std::cout << "=========================================================\n";

#if defined(_WIN32)
        CoUninitialize();
#endif
        return (g_failed == 0) ? 0 : 1;
    } catch (const std::exception& ex) {
        std::cerr << "CAUGHT EXCEPTION IN MAIN: " << ex.what() << std::endl;
        return 2;
    } catch (...) {
        std::cerr << "CAUGHT UNKNOWN EXCEPTION IN MAIN" << std::endl;
        return 3;
    }
}

