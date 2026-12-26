#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreGraphics/CoreGraphics.h>
#include <ApplicationServices/ApplicationServices.h>
#endif

#include "../core/protocol.hpp"
#include "virtual_display_manager.hpp"
#include "privacy_cloak_manager.hpp"
#include "wayland_helpers.hpp"
#include "wgc_capture.hpp"

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>
#include <string>
#include <memory>
#if defined(__APPLE__)
#include "mac_screen_capture.hpp"
#endif
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>

namespace cppdesk {

namespace wayland { class WaylandShare; }

struct CursorState {
    float normX = 0.0f;
    float normY = 0.0f;
    bool  visible = true;
};

class TileCodec {
public:
    static void initGdiPlus();
    static void shutdownGdiPlus();

    // Encode a contiguous BGRA rectangle (width * height * 4 bytes) into an EncodedTile
    static EncodedTile encodeRect(
        uint16_t x,
        uint16_t y,
        uint16_t width,
        uint16_t height,
        const uint8_t* bgraRect,
        QualityPreset preset);

    // Decode an EncodedTile and blit it into a full-frame BGRA canvas (canvasW * canvasH * 4)
    static bool decodeTileIntoCanvas(
        const EncodedTile& tile,
        uint8_t* canvasBgra,
        int canvasW,
        int canvasH);

    // Raw-pointer zero-copy overload decoding directly from network stream without intermediate EncodedTile allocations
    static bool decodeTileIntoCanvas(
        uint16_t x, uint16_t y, uint16_t width, uint16_t height,
        TileEncoding encoding,
        const uint8_t* tileData, size_t dataSize,
        uint8_t* canvasBgra,
        int canvasW,
        int canvasH);

    // Compress/decompress helpers exposed for testing
    static std::vector<uint8_t> compressZstd(const void* src, size_t srcLen, int level = 1);
    static bool decompressZstd(const void* src, size_t srcLen, void* dst, size_t dstCapacity);
    static std::vector<uint8_t> encodeJpeg(const uint8_t* bgra, int width, int height, int quality);
    // whole: a picture that ends before all of its pixels is refused; otherwise the rest is grey
    static bool decodeJpeg(const uint8_t* jpegData, size_t jpegLen, std::vector<uint8_t>& outBgra, int& outW, int& outH, bool whole = false);
    // Reads the SOF dimensions from the header only, so untrusted size claims can be refused before decodeJpeg allocates.
    static bool jpegDimensions(const uint8_t* jpegData, size_t jpegLen, int& outW, int& outH);
    static bool decodeJpegIntoCanvas(
        const uint8_t* jpegData, size_t jpegLen,
        uint8_t* canvasBgra, int canvasW, int canvasH,
        uint16_t x, uint16_t y, uint16_t width, uint16_t height);
};

// ---------------- TileThreadPool (Option 2A) ----------------
// High-performance CPU worker thread pool for parallel tile compression
class TileThreadPool {
public:
    static TileThreadPool& instance();

    TileThreadPool();
    ~TileThreadPool();

    TileThreadPool(const TileThreadPool&) = delete;
    TileThreadPool& operator=(const TileThreadPool&) = delete;

    struct RectTask {
        uint16_t rx = 0;
        uint16_t ry = 0;
        uint16_t rw = 0;
        uint16_t rh = 0;
        std::vector<uint8_t> bgraPixels;
        const uint8_t* frameBase = nullptr;
        int frameStride = 0;
        QualityPreset preset = QualityPreset::Balanced;
        EncodedTile result;
    };

    struct DecodeTask {
        uint16_t rx = 0;
        uint16_t ry = 0;
        uint16_t rw = 0;
        uint16_t rh = 0;
        TileEncoding encoding = TileEncoding::RawBGRA;
        const uint8_t* data = nullptr;
        size_t dataSize = 0;
        uint8_t* canvasBgra = nullptr;
        int canvasW = 0;
        int canvasH = 0;
    };

    void parallelEncode(std::vector<RectTask>& tasks);
    void parallelDecode(std::vector<DecodeTask>& tasks);

private:
    void workerLoop();

    std::vector<std::thread> workers_;
    std::mutex               mutex_;
    std::mutex               dispatchMutex_;
    std::condition_variable  cvTask_;
    std::condition_variable  cvDone_;
    std::atomic<bool>        stop_{false};

    std::vector<RectTask*>   activeBatch_;
    std::vector<DecodeTask*> activeDecodeBatch_;
    std::atomic<size_t>      nextTaskIdx_{0};
    std::atomic<size_t>      remainingTasks_{0};
};

class ScreenCapturer {
public:
    ScreenCapturer();
    ~ScreenCapturer();

    // Enumerate all connected displays
    std::vector<MonitorDesc> enumerateMonitors();

    const std::vector<MonitorDesc>& monitors() const { return monitors_; }   // as last enumerated

    // Which monitor to share now: the one last picked, else the one that was shared, else the nearest place, as on Windows
    static int findMonitorAgain(const std::vector<MonitorDesc>& monitors, const MonitorDesc& was, const std::string& picked);

    // Select active monitor index (0-based)
    bool selectMonitor(int monitorIndex);
    int currentMonitorIndex() const { return activeMonitorIdx_; }
    MonitorDesc currentMonitor() const { return activeMonitor_; }
    bool takeMonitorsChange() { return std::exchange(monitorsChanged_, false); }   // X11: other monitors than last listed

    // Capture current screen and produce dirty tiles since previous frame
    bool captureDirtyTiles(
        bool forceKeyframe,
        QualityPreset preset,
        std::vector<EncodedTile>& outTiles,
        bool& outIsKeyframe,
        CursorState& outCursor);

    enum class DxgiRecoveryState { Active, FallbackGdi, Disabled };
    DxgiRecoveryState dxgiRecoveryState() const { return dxgiRecoveryState_; }
    void triggerDxgiAccessLostForTest();
#if defined(_WIN32)
    void refuseDuplicationForTest(bool wgcStarts);   // as on a PC that refuses duplication, or where WGC just failed too
    void holdWgcPictureForTest() { wgc_.withholdPicturesForTest(true); }   // the picture that waits now is the last one
    void gdiFailsForTest(bool fails) { gdiFails_ = fails; }                // as on a locked desktop
    void dropPictureForTest(int w, int h) {                                // as when a picture of a new size was dropped
        frameW_ = activeMonitor_.width = w;
        frameH_ = activeMonitor_.height = h;
        retake_ = true;
    }
#endif
    void misplaceMonitorForTest() { activeMonitor_.x -= 640; }   // as when the monitor has moved since the last picture

    // Raw frame access for tests
    int frameWidth() const { return frameW_; }
    int frameHeight() const { return frameH_; }
    const std::vector<uint8_t>& currentFrameBgra() const { return currentFrame_; }
    bool usingDxgi() const { return dxgiInitialized_ && dxgiRecoveryState_ == DxgiRecoveryState::Active; }
    bool usingWgc() const;

    // Telemetry latency metrics
    float lastCaptureLatencyMs() const { return lastCaptureLatencyMs_; }
    float lastEncodeLatencyMs() const { return lastEncodeLatencyMs_; }
    bool hasGdiCachedResources() const { return gdiMemDC_ != nullptr && gdiSection_ != nullptr; }

    // Headless auto-provisioning toggle
    void setAutoHeadless(bool enable) { autoHeadless_ = enable; }
    bool autoHeadless() const { return autoHeadless_; }

    // Screen sharing on a Wayland desktop (Linux): what to tell the person, and the restore token to keep for next
    // time. The token is set before the first capture; a change is handed out once.
    wayland::ShareNotice shareNotice() const;
    void setRestoreToken(const std::string& token) { restoreToken_ = token; }

    // What the host's computer is playing, when the screen stream carries it (macOS 13 and later). Set before the
    // first capture; interleaved 48 kHz 16-bit stereo.
    void setSoundSink(std::function<void(const int16_t* interleavedStereo, size_t frames)> sink) { soundSink_ = std::move(sink); }
    bool takeRestoreTokenChange(std::string& token);
    static int x11CaptureCallsForTest();   // how often the X11 capture path was entered (tests)
    static int x11ConnectionsForTest();    // how many display connections capturing has opened (tests)

    // Privacy Cloak manager
    PrivacyCloakManager& privacyCloak() { return privacyCloak_; }
    const PrivacyCloakManager& privacyCloak() const { return privacyCloak_; }

private:
    bool initDxgiForMonitor(int monitorIndex);
    void releaseDxgi();
    void releaseGdiResources();
    bool captureViaDxgi(bool& outFrameUpdated, std::vector<RECT>& outDirtyRects, bool& outHasExplicitDirtyRects);
    bool captureViaWgc();
    bool captureViaGdi();
    bool captureViaCoreGraphics();
    bool captureViaX11();
    void followMonitorLayout();
    bool captureViaWayland();
    void addMovedTiles(uint8_t* dirtyMask, int cols, int rows, size_t dirtyCount, std::vector<EncodedTile>& outTiles);
    CursorState captureCursorState() const;

    struct DxgiImpl;
    std::unique_ptr<DxgiImpl> dxgi_;
    bool                      dxgiInitialized_ = false;
    DxgiRecoveryState         dxgiRecoveryState_ = DxgiRecoveryState::Active;
    uint64_t                  lastDxgiAttemptTick_ = 0;
#if defined(_WIN32)
    WgcCapture                wgc_;                         // used while duplicationRefused_
    bool                      duplicationRefused_ = false;  // Windows never allows it here, or it cannot do this monitor or its format
    uint64_t                  lastWgcAttemptTick_ = 0;
    HMONITOR                  sharedMonitor_ = nullptr;     // null for all displays and for a virtual one
    bool                      gdiFails_ = false;            // tests only
    void followMonitor();   // reads where the shared monitor is now; in another place it asks for a retake
#endif
    bool                      hasValidFrame_ = false;
#if defined(__APPLE__)
    std::unique_ptr<MacCaptureStream> macStream_;
    uint32_t                  macStreamDisplay_ = 0xFFFFFFFFu;
    uint64_t                  macLastStartMs_ = 0;
    int                       macLogicalW_ = 0;
    int                       macLogicalH_ = 0;
#endif
#if defined(__linux__) || defined(__unix__)
    struct X11State;
    std::unique_ptr<X11State> x11_;   // released when a capture fails and at the end
#endif

    // GDI handle recycling cache
    bool                      waylandMode_ = false;   // a Wayland session: the desktop is asked, X11 is not read
    std::shared_ptr<wayland::WaylandShare> wayland_;
    std::string               restoreToken_;
    std::function<void(const int16_t*, size_t)> soundSink_;

#if defined(_WIN32)
    HDC                       gdiMemDC_ = nullptr;
    HBITMAP                   gdiSection_ = nullptr;
#else
    void*                     gdiMemDC_ = nullptr;
    void*                     gdiSection_ = nullptr;
#endif
    void*                     gdiBits_ = nullptr;
    int                       gdiWidth_ = 0;
    int                       gdiHeight_ = 0;

    std::vector<MonitorDesc>  monitors_;
    int                       activeMonitorIdx_ = 0;
    MonitorDesc               activeMonitor_;
    std::string               pickedMonitor_;             // the name of the one last picked; another may stand in for it
    bool                      monitorsChanged_ = false;

    int                       frameW_ = 0;
    int                       frameH_ = 0;
    std::vector<uint8_t>      currentFrame_;
    std::vector<uint64_t>     prevTileHashes_;
    std::vector<uint8_t>      prevFrame_;   // when frameWritten_: the frame before, which the viewer has (as a JPEG in places)
    int                       prevW_ = 0;
    int                       prevH_ = 0;
    bool                      frameWritten_ = false;   // the last capture brought a new frame
    bool                      wasRedacted_ = false;    // the privacy cloak covered something in it
    bool                      coverLingers_ = false;   // some of that for a window that was gone by then
    bool                      retake_ = false;         // WGC and duplication give each picture once: GDI takes the next one
    float                     lastCaptureLatencyMs_ = 0.0f;
    float                     lastEncodeLatencyMs_ = 0.0f;

    // Reusable working vectors avoiding per-frame heap churn
    std::vector<uint8_t>                  reusableDirtyMask_;
    std::vector<uint8_t>                  reusableCandidateTiles_;
    std::vector<TileThreadPool::RectTask> reusableTasks_;
    bool                                  autoHeadless_ = true;
    PrivacyCloakManager                   privacyCloak_;
};

} // namespace cppdesk
