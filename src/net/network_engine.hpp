#pragma once

#include "socket_compat.hpp"
#include "connection_limiter.hpp"
#include "relay_owner.hpp"
#include "../core/protocol.hpp"
#include "../core/crypto_identity.hpp"
#include "../capture/screen_capture.hpp"
#include "../capture/share_hub.hpp"
#include "../control/input_injector.hpp"
#include "../control/clipboard_file_manager.hpp"
#include "../control/whiteboard_manager.hpp"
#include "../media/voice_intercom.hpp"
#include "../media/system_audio.hpp"
#include "../media/audio_convert.hpp"
#include "../capture/display_manager.hpp"
#include "../control/file_sync_manager.hpp"
#include "../control/remote_file_browser.hpp"
#include "../control/scratchpad_manager.hpp"
#include "../control/command_palette.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#endif

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>
#include <map>
#include <unordered_map>
#include <deque>
#include <mutex>
#include <atomic>
#include <thread>
#include <memory>
#include <condition_variable>

namespace cppdesk {

struct DiscoveredPeer {
    uint64_t    deskId = 0;
    std::string hostname;
    std::string ip;
    uint16_t    port = DEFAULT_HOST_PORT;
    uint64_t    lastSeenTickMs = 0;
    bool        viaRelay = false;
};

struct PendingIncomingRequest {
    bool        active = false;
    uint64_t    callerDeskId = 0;
    std::string callerHostname;
    std::string callerIp;
    uint8_t     proposedPermissions = PERM_ALL;
    std::vector<uint8_t> callerPicture;   // empty = none
};

struct HostSessionStatus {
    bool        active = false;
    uint64_t    viewerDeskId = 0;
    std::string viewerHostname;
    std::string viewerIp;
    uint8_t     permissions = PERM_ALL;
    uint64_t    connectedSinceTickMs = 0;
    std::string securityFingerprint;
    std::string viewerAppVersion;
    bool        paired = false;   // the viewer logged in with its pinned pairing key
};

struct ChatMessageEntry {
    std::string senderName;
    std::string text;
    bool        fromLocal = false;
    uint64_t    timestampMs = 0;
    std::time_t at = std::time(nullptr);   // when it was sent or came in, by this PC's clock
    bool        hasImage = false;
    std::vector<uint8_t> imageJpegData;
    uint32_t    imgWidth = 0;
    uint32_t    imgHeight = 0;

    ChatMessageEntry() = default;
    ChatMessageEntry(std::string sender, std::string txt, bool local, uint64_t ts,
                     bool hasImg = false, std::vector<uint8_t> jpeg = {}, uint32_t w = 0, uint32_t h = 0)
        : senderName(std::move(sender)), text(std::move(txt)), fromLocal(local), timestampMs(ts),
          hasImage(hasImg), imageJpegData(std::move(jpeg)), imgWidth(w), imgHeight(h) {}
};

struct PortForwardRule {
    uint32_t    ruleId = 0;
    uint16_t    localPort = 0;
    uint16_t    targetPort = 0;
    std::string description;
    bool        active = false;
    uint64_t    bytesTransferredIn = 0;
    uint64_t    bytesTransferredOut = 0;
};

struct ViewerSessionStats {
    ViewerConnectionState state = ViewerConnectionState::Disconnected;
    std::string           statusMessage = "Ready";
    bool                  retryHelps = true;       // false: an error that the same dial would only meet again
    uint64_t              remoteDeskId = 0;
    std::string           remoteHostname;
    std::string           remoteAddress;
    std::string           securityFingerprint;
    uint64_t              connectedSinceTickMs = 0;
    uint8_t               grantedPermissions = PERM_ALL;
    QualityPreset         qualityPreset = QualityPreset::Balanced;
    ConnectionProfile     connectionProfile = ConnectionProfile::BalancedBandwidth;
    uint8_t               targetFps = 30;
    uint8_t               effectiveFpsCap = 30;
    bool                  adaptiveFps = true;
    bool                  networkThrottled = false;
    int                   activeMonitorIndex = 0;
    int                   monitorCount = 1;
    std::vector<MonitorDesc> monitors;
    int                   frameWidth = 0;
    int                   frameHeight = 0;
    float                 fps = 0.0f;
    uint32_t              rttMs = 0;
    float                 kbps = 0.0f;
    CursorState           remoteCursor;
    uint32_t              reconnectAttempt = 0;
    bool                  privacyModeEngaged = false;
    uint32_t              privacyAnswers = 0;    // how often the host answered about the privacy screen
    std::optional<bool>   hostControlsPc;        // lock, restart, privacy screen; empty: a 1.0.4 host, which does not say
    bool                  audioMuted = false;
    int                   audioVolume = 100;
    float                 captureLatencyMs = 0.0f;
    float                 encodeLatencyMs = 0.0f;
    float                 decodeLatencyMs = 0.0f;
    float                 compressionRatio = 1.0f;
    uint32_t              deltaTilesCount = 0;
    float                 packetLossPercent = 0.0f;
    std::vector<float>    rttHistory;
    VirtualDisplayStatusPayload lastVirtualDisplayStatus{};
    bool                  pairedSession = false;         // logged in with the pairing keys, no password
    bool                  hostAllowsNewPairing = false;  // the host advertised PAIR_FLAG_ALLOW_NEW
    bool                  offerPairing = false;          // hostAllowsNewPairing && !pairedSession && this host isn't pinned yet
};

enum class PairingRequestState { Idle, Pending, Paired, Refused };

enum class ViewerPairingDecision { Legacy, UsePaired, RefuseIdentityChanged, RefuseNoPairingSupport };

// A pinned host must prove it holds the pinned key; it is never silently re-paired or downgraded to a password.
inline ViewerPairingDecision decideViewerPairing(bool hostAdvertisesPairing, bool hostSignatureValid,
                                                 const std::optional<PairedPeer>& pinned,
                                                 const PairingKey::PublicKey& advertisedHostKey) {
    if (!pinned) return ViewerPairingDecision::Legacy;
    if (!hostAdvertisesPairing) return ViewerPairingDecision::RefuseNoPairingSupport;
    if (advertisedHostKey != pinned->publicKey || !hostSignatureValid) return ViewerPairingDecision::RefuseIdentityChanged;
    return ViewerPairingDecision::UsePaired;
}

// Profile picture field (AUTH_RESPONSE tail, PROFILE_PICTURE payload): u16 length + JPEG, 0 = none.
void writeWirePicture(ByteWriter& w, const std::vector<uint8_t>& jpeg);
// nullopt when absent, truncated or not a valid wire JPEG (hostile data is ignored); empty = an explicit none.
std::optional<std::vector<uint8_t>> readWirePicture(ByteReader& r);

#if defined(_WIN32)
// The host's answer to a reboot request. The token is left out when it could not be stored: no login with it would work.
RemoteRebootConfirmPayload makeRebootConfirm(uint64_t viewerId, uint32_t countdownSeconds, uint8_t permissions,
                                             const std::atomic<uint8_t>& livePermissions);
#endif

struct StunNatResult {
    bool        success = false;
    std::string publicIp;
    uint16_t    publicPort = 0;
    std::string natTypeDescription;
    int         rttMs = -1;
};

struct RelayProbeResult {
    bool        reachable = false;
    int         rttMs = -1;
    std::string message;
};

struct NetworkDiagnosticResult {
    bool             running = false;
    bool             completed = false;
    RelayProbeResult relay;
    StunNatResult    stun;
};

// Test switch: while on, NetworkEngine::start() and RelayServer::start() bind port 0 and report the port the OS gave.
void setOsAssignedPortsForTest(bool on);
// With the switch above on, a relay binds this port instead of a free one, so a test can take it first; 0 ends that.
void setRelayPortForTest(uint16_t port);

class RelayServer {
public:
    RelayServer();
    ~RelayServer();

    bool start(uint16_t port = DEFAULT_RELAY_PORT);
    void stop();
    bool isRunning() const { return running_.load(); }
    uint16_t port() const { return port_; }
    size_t registeredPeerCount() const;
    void setAuthKey(const std::string& authKey);
    std::string authKey() const;

private:
    void acceptLoop();
    void handleClientSocket(uintptr_t sock, std::string peerIp, bool& releaseLimiter);
    void reapFinishedWorkers();

    struct HostControl {
        uintptr_t  sock = ~uintptr_t(0);
        std::mutex writeMutex;
        bool       closed = false;
    };

    struct RegisteredHost {
        uint64_t                     deskId = 0;
        std::string                  hostname;
        std::string                  ip;
        uint16_t                     tcpPort = 0;
        std::shared_ptr<HostControl> ctrl;
        uint64_t                     lastSeenMs = 0;
    };

    struct PendingBridge {
        uint64_t    token = 0;
        uintptr_t   viewerSock = ~uintptr_t(0);
        uintptr_t   hostSock = ~uintptr_t(0);
        std::string hostPeerIp;
        bool        ready = false;
    };

    struct ActiveBridge {
        uintptr_t viewerSock = ~uintptr_t(0);
        uintptr_t hostSock = ~uintptr_t(0);
    };

    struct WorkerEntry {
        std::thread                     thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    std::atomic<bool>           running_{false};
    uint16_t                    port_ = DEFAULT_RELAY_PORT;
    std::atomic<uintptr_t>      listenSock_{~uintptr_t(0)};
    std::thread                 acceptThread_;

    std::mutex                  workersMutex_;
    std::vector<WorkerEntry>    workerThreads_;

    mutable std::mutex          mutex_;
    std::condition_variable     bridgeCv_;
    std::vector<RegisteredHost> hosts_;
    std::vector<PendingBridge>  bridges_;
    std::vector<ActiveBridge>   activeBridges_;
    relayowner::OwnerRegistry   owners_;   // desk IDs whose owner key this relay holds
    std::string                 authKey_;

    // One thread per connection: cap them so a single address cannot exhaust the host.
    // Each registered host holds one connection and each bridged session two.
    std::shared_ptr<ConnectionLimiter> connLimiter_ = std::make_shared<ConnectionLimiter>(512, 64);
};

class NetworkEngine {
public:
    explicit NetworkEngine(IdentityManager& identity);
    ~NetworkEngine();

    bool start();
    // Runs only the viewer half: no host listener, UDP discovery or relay; clipboard auto-sync off, host audio dropped.
    // Several can share one IdentityManager.
    bool startViewerOnly();
    bool isViewerOnly() const { return viewerOnly_.load(); }
    bool isRunning() const { return running_.load(); }
    void stop();

    // Local IP & listening status
    std::string localIpAddress() const { return localIp_; }
    uint16_t hostListenPort() const { return identity_.listenPort(); }
    bool hostListening() const { return hostListenSock_.load() != ~uintptr_t(0); }

    // Discovery
    std::vector<DiscoveredPeer> discoveredPeers() const;
    void sendDiscoveryQuery(uint64_t targetDeskId = 0);

    // Built-in Relay Server control
    bool startLocalRelayServer(uint16_t port = DEFAULT_RELAY_PORT);
    void stopLocalRelayServer();
    bool isLocalRelayRunning() const { return localRelay_.isRunning(); }
    uint16_t localRelayPort() const { return localRelay_.port(); }
    size_t localRelayPeerCount() const { return localRelay_.registeredPeerCount(); }

    // Host: Incoming connection approval & active host session control
    PendingIncomingRequest pendingIncomingRequest() const;
    void respondToIncomingRequest(bool accept, uint8_t permissions);
    void setAutoAcceptIncoming(bool autoAccept, uint8_t defaultPerms = PERM_ALL);

    HostSessionStatus hostSessionStatus() const;
    bool isCallerWaiting() const { return activeHostClientSock_.load() != ~uintptr_t(0) && !hostLetIn_.load(); }
    void updateHostSessionPermissions(uint8_t newPermissions);
    void disconnectHostClient();
    void endHostSession();   // the host user ends it: unlike a restart, this also ends the viewer's right to come back
    void clearRateLimitRecords();

    // Profile pictures (peers' are cached per desk ID only after a session is accepted)
    std::vector<uint8_t> peerPicture(uint64_t deskId) const;   // memory, else cache file, else empty
    void storePeerPicture(uint64_t deskId, const std::vector<uint8_t>& jpeg);   // empty = none: deletes the cache file
    uint32_t peerPictureGeneration() const { return peerPictureGeneration_.load(); }   // bumps on every peer or own picture change
    void sendProfilePicture();   // re-reads the own picture file and sends it on any accepted session

    // Viewer: Outgoing connection & remote session control
    // requirePairedDeskId != 0: the host must prove it is that paired PC (pairing keys only, never a password or an
    // unpaired login), else the connection is refused before any credential is sent. Used by the grid.
    // expectedHostKey (a tab dialling its PC again): that PC must prove this key, else nothing is sent to it.
    bool connectToRemote(const std::string& targetIdOrAddr, const std::string& password, uint64_t requirePairedDeskId = 0,
                         const std::optional<PairingKey::PublicKey>& expectedHostKey = {});
    // What the PC of the last session proved to be (none for a PC from before pairing); kept after a disconnect.
    std::optional<PairingKey::PublicKey> viewerHostKey() const;
    void disconnectViewer();
    bool isViewerActive() const { return viewerActive_.load(); }

    // Viewer 2FA synchronization
    void submitViewerTotpCode(const std::string& code);
    void cancelViewerTotp();
    bool isWaitingForTotp() const;

    ViewerSessionStats viewerStats() const;

    // Viewer: ask the connected host to pair with this PC. False unless connected and the host is offering it.
    bool requestPairing();
    PairingRequestState pairingRequestState() const { return pairingState_.load(); }

    // Screen sharing on a Wayland desktop. The notice says what the person should know (nothing unless something
    // needs saying); the restore token is the desktop's remembered answer: set it from the settings at start, and
    // save whatever takeRestoreTokenForSave hands out (once per change; empty clears it).
    wayland::ShareNotice shareNotice() const { return shareHub_.notice(); }
    void setWaylandRestoreToken(const std::string& token) { shareHub_.setRestoreToken(token); }
    bool takeRestoreTokenForSave(std::string& token) { return shareHub_.takeTokenForSave(token); }
    std::string waylandRestoreToken() const { return shareHub_.restoreToken(); }
    // Stand-ins for what a host session publishes (tests).
    void setShareNoticeForTest(const wayland::ShareNotice& n) { shareHub_.setNotice(n); }
    void pushRestoreTokenForTest(const std::string& token) { shareHub_.pushToken(token); }
    // Adds or replaces a peer as if discovery had just heard it (tests).
    void injectDiscoveredPeerForTest(const DiscoveredPeer& p);
    void injectPeerPictureForTest(uint64_t deskId, const std::vector<uint8_t>& jpeg);   // memory only; empty = remove

    // Copy latest decoded remote frame if frameSeq > lastSeenSeq
    bool copyLatestViewerFrame(
        uint64_t& inOutSeq,
        std::vector<uint8_t>& outBgra,
        int& outW,
        int& outH,
        CursorState& outCursor,
        RECT* outDirtyBounds = nullptr) const;
    void markViewerCanvasFullDirty();
    // Replaces the viewer canvas with this frame as if it had just been decoded; an empty frame clears it.
    // Used by the UI snapshot harness.
    void injectViewerFrameForTest(const std::vector<uint8_t>& bgra, int width, int height);

    // Frame notification callback for event-driven 60 FPS viewer rendering
    void setOnFrameDecodedCallback(std::function<void()> cb);

    // Viewer input & session actions
    void sendMouseMove(float normX, float normY);
    void sendMouseButton(MouseButtonId button, bool isDown, float normX, float normY);
    void sendMouseWheel(int32_t verticalDelta, int32_t horizontalDelta = 0);
    void sendKeyEvent(uint16_t vkCode, uint16_t scanCode, bool isDown, bool isExtended);
    void sendReleaseAllModifiers();
    void sendSystemAction(SystemActionType action);
    bool requestRemoteReboot(bool safeMode = false, uint32_t countdownSeconds = 5);
    bool isRebootPending() const { return rebootPending_.load(); }
    uint32_t rebootCountdown() const { return rebootCountdown_.load(); }
    bool isAutoReconnectingWithToken() const { return autoReconnectingWithToken_.load(); }
    std::string rebootResumeToken() const;
    void cancelAutoReconnection();
    void requestVideoSettings(QualityPreset preset, int monitorIndex, bool forceKeyframe, uint8_t targetFps = 0, int adaptiveFps = -1);
    void setSessionFpsConfig(uint8_t targetFps, bool adaptiveFps);
    void selectRemoteMonitor(int monitorIndex);
    void updateQualitySettings(QualityPreset preset, uint8_t targetFps, bool adaptiveFps);
    void applyConnectionProfile(ConnectionProfile profile);

    // Virtual Multi-Display Control APIs
    bool requestCreateVirtualDisplay(uint32_t width = 1920, uint32_t height = 1080, uint32_t refreshRate = 60, bool preferIddCx = true);
    bool requestDestroyVirtualDisplay(uint32_t displayId);
    bool requestSetVirtualDisplayMode(uint32_t displayId, uint32_t width, uint32_t height, uint32_t refreshRate);

    bool isClipboardSyncEnabled() const { return clipboardSyncEnabled_.load(); }
    void setClipboardSyncEnabled(bool enabled) {
        if (enabled && !clipboardSyncEnabled_.load()) startOfClipboardSession();   // what was copied while it was off stays here
        clipboardSyncEnabled_.store(enabled);
    }
    // The last session tab was closed, or the person ended the session. While someone views this PC the history stays, and
    // goes with that session.
    void forgetClipboardHistory() {
        if (!hostSessionStatus().active) clipboardManager_.history().clear();
    }
    ClipboardHistoryManager& clipboardHistory() { return clipboardManager_.history(); }
    const ClipboardHistoryManager& clipboardHistory() const { return clipboardManager_.history(); }

    // File transfer, clipboard & live encrypted chat
    uint32_t sendFile(const std::string& filePath,
                      FileOfferTarget targetHint = FileOfferTarget::DefaultDownloads,
                      float dropNx = 0.0f, float dropNy = 0.0f,
                      SessionTarget target = SessionTarget::Auto);
    // Same as sendFile for a path already decoded from UTF-8 (a std::string path is read as the ANSI code page).
    uint32_t sendFilePath(const std::filesystem::path& filePath,
                          FileOfferTarget targetHint = FileOfferTarget::DefaultDownloads,
                          float dropNx = 0.0f, float dropNy = 0.0f,
                          SessionTarget target = SessionTarget::Auto);
    int sendDropPath(const std::string& path,
                     FileOfferTarget targetHint = FileOfferTarget::DefaultDownloads,
                     float dropNx = 0.0f, float dropNy = 0.0f,
                     SessionTarget target = SessionTarget::Auto);
    bool cancelFileTransfer(uint32_t transferId, SessionTarget target);   // target: the item's session
    // False when the text is a key, or too long for some connected desk. isPassword: for a caller that has looked already
    bool pushLocalClipboardNow(std::string txt = ClipboardManager::getClipboardUtf8(), std::optional<bool> isPassword = std::nullopt);
    bool offerClipboardFilesNow();   // false when there are no copied files, or the other side could not fetch them
    bool sendChatMessage(const std::string& text);
    bool sendChatImage(const std::vector<uint8_t>& jpegData, uint32_t w, uint32_t h, const std::string& caption = "");
    std::vector<ChatMessageEntry> chatMessages() const;
    uint32_t unreadChatCount() const { return unreadChatCount_.load(); }
    void markChatRead() { unreadChatCount_.store(0); }

    // Points the file manager at settings().receiveDir (or the built-in default when empty)
    void applyReceiveDirectory();
    FileTransferManager& fileTransferManager() { return fileManager_; }
    const FileTransferManager& fileTransferManager() const { return fileManager_; }
    ClipboardFileTransferManager& clipboardFileTransferManager() { return clipFileMgr_; }
    const ClipboardFileTransferManager& clipboardFileTransferManager() const { return clipFileMgr_; }
    ClipboardManager& clipboardManager() { return clipboardManager_; }
    const ClipboardManager& clipboardManager() const { return clipboardManager_; }
    FileSyncManager& fileSyncManager() { return fileSyncMgr_; }
    const FileSyncManager& fileSyncManager() const { return fileSyncMgr_; }

    // Real-Time Collaborative Dual-Peer Scratchpad
    ScratchpadManager& scratchpadManager(uint64_t deskId = 0);   // the notes shared with that desk; 0 = written with nobody connected
    void setOnScratchpadUpdateCallback(std::function<void(const ScratchpadUpdatePayload&)> cb);
    bool sendScratchpadText(uint64_t deskId, const std::string& text);   // false: kept, but no session with that desk

    // Spotlight Omnibar Command Palette
    CommandPaletteManager& commandPaletteManager() { return commandPaletteMgr_; }
    const CommandPaletteManager& commandPaletteManager() const { return commandPaletteMgr_; }
    void setOnCommandPaletteOutputCallback(std::function<void(const CommandPaletteOutputPayload&)> cb);
    bool sendCommandPaletteExec(const std::string& commandLine, uint32_t execId = 0);

    bool requestRemoteScan(const std::string& remotePath, SessionTarget target = SessionTarget::Viewer);
    bool requestRemoteBlockHashes(const std::string& relativePath, SessionTarget target = SessionTarget::Auto);
    // Scans both folders and builds the plan that startFolderSync runs. False (state Failed) when it cannot begin.
    bool previewFolderSync(const std::string& localPath, const std::string& remotePath, SyncMode mode, bool purge);
    bool startFolderSync(const std::string& localPath, const std::string& remotePath, SyncMode mode, bool purge = false);
    void cancelFolderSync(SessionTarget target = SessionTarget::Viewer);

    // Audio streaming controls (v2.1.0)
    void setAudioVolume(int percent);
    int audioVolume() const;
    void setAudioMuted(bool muted);
    bool isAudioMuted() const;
    void syncAudioControl();
    bool isHostAudioSuspended() const;
    // True while the host's microphone is open because a viewer's voice arrived: the dashboard says so.
    bool isHostMicLive() const { return hostMicLive_.load(); }
    // Test-only, host side: key events go to the sink instead of InputInjector; INPUT_RELEASE_ALL arrives as (0, false).
    // True once no session holds the host: the status flag clears first, but a viewer that leaves mid-handshake keeps the
    // slot until its session thread has unwound, and a dial in that gap is answered "host busy".
    bool hostSessionSlotFreeForTest() const { return activeHostClientSock_.load() == ~uintptr_t(0); }
    void setHostIdleTimeoutForTest(uint32_t ms) { hostIdleTimeoutMs_.store(ms); }
    void setHostSendTimeoutForTest(uint32_t ms) { hostSendTimeoutMs_.store(ms); }
    void setViewerSendTimeoutForTest(uint32_t ms) { viewerSendTimeoutMs_.store(ms); }   // before connecting
    void setClipboardLookForTest(uint32_t ms) { hostClipboardLookMs_.store(ms); viewerClipboardLookMs_.store(ms); }
    void setLoginTimeoutForTest(uint32_t ms) { loginTimeoutMs_.store(ms); }
    void setHostLoopHookForTest(std::function<void()> hook) { hostLoopHook_ = std::move(hook); }   // before start()
    void setTunnelFlushTimeoutForTest(uint32_t ms) { tunnelFlushTimeoutMs_.store(ms); }
    size_t hostTunnelCountForTest() const {
        std::lock_guard<std::mutex> lk(tunnelMutex_);
        return hostTunnels_.size();
    }
    void setHostKeySinkForTest(std::function<void(uint16_t vk, bool isDown)> sink) {
        std::lock_guard<std::mutex> lk(hostKeySinkMutex_);
        hostKeySink_ = std::move(sink);
    }
    void setHostMicLiveForTest(bool live) { hostMicLive_.store(live); }
    bool sendViewerPacketForTest(PacketType type, const std::vector<uint8_t>& p) { return sendViewerEncryptedPacket(type, 0, p.data(), p.size()); }
    void injectVoiceChunkForTest(const uint8_t* payload, size_t len) { handleIncomingVoiceChunk(payload, len); }
    bool voiceOpenFailedForTest() const { return voiceOpenFailed_.load(); }
    // Hands the viewer a received AUDIO_STREAM_CHUNK payload as if the host had sent it (malformed ones included).
    void injectViewerAudioChunkForTest(const uint8_t* payload, size_t len) { enqueueViewerAudioChunk(payload, len); }
#if !defined(_WIN32)
    // Tests stand in for the sound hardware: what the host captures and what the viewer plays through. A null factory
    // keeps the real one. Set before a session starts.
    using SystemAudioSourceFactory = std::function<std::unique_ptr<SystemAudioSource>()>;
    using AudioPlayerFactory = std::function<std::unique_ptr<AudioPlayer>()>;
    void setAudioFactoriesForTest(SystemAudioSourceFactory source, AudioPlayerFactory player) {
        sourceFactory_ = std::move(source);
        playerFactory_ = std::move(player);
    }
#endif

    // Privacy screen controls (v2.1.0, v3.2.0 & DPMS power management)
    void requestTogglePrivacyMode(ScreenBlankMode blankMode = ScreenBlankMode::Unified);
    bool isPrivacyModeEngaged() const;
    bool isHostPrivacyModeActive() const;
    void setHostPrivacyMode(bool enable, const std::string& notice = "", const std::string& brand = "", bool showId = true, ScreenBlankMode blankMode = ScreenBlankMode::Unified);
    void configurePrivacyCurtain(const std::string& notice, const std::string& brand, bool showId);
    void configurePrivacyCloak(bool enabled, uint8_t style, const std::string& keywords);
    void applyPrivacyCloakConfig(PrivacyCloakManager& cloak) const;

    // TCP Port Forwarding & Tunneling Manager (v2.1.0)
    uint32_t addPortForwardRule(uint16_t localPort, uint16_t targetPort, const std::string& desc, bool startActive = true);
    void removePortForwardRule(uint32_t ruleId);
    void setPortForwardRuleActive(uint32_t ruleId, bool active);
    std::vector<PortForwardRule> portForwardRules() const;
    void startPortForwarding();
    void stopPortForwarding();

    // Interactive Remote Terminal Console (v2.1.0)
    void sendTerminalCommand(const std::string& cmd);
    void resetRemoteTerminal(bool usePowerShell = false);
    std::vector<std::string> getTerminalScrollback() const;
    void clearTerminalScrollback();

    // Whiteboard & Screen Annotation (v2.1.0)
    WhiteboardManager& whiteboardManager() { return whiteboardMgr_; }
    const WhiteboardManager& whiteboardManager() const { return whiteboardMgr_; }
    void sendWhiteboardStroke(const AnnotationStroke& stroke, SessionTarget target = SessionTarget::Auto);
    void sendWhiteboardClear(SessionTarget target = SessionTarget::Auto);
    void sendWhiteboardLaser(float normX, float normY, SessionTarget target = SessionTarget::Auto);

    // Remote Hardware Diagnostics & Live Process Telemetry (Feature 1)
    static SystemDiagnosticsPayload sampleHostDiagnostics();
    bool executeProcessKill(uint32_t pid, uint8_t callerPermissions);
    void setDiagnosticsActive(bool active);
    bool isDiagnosticsActive() const { return viewerDiagnosticsActive_.load(); }
    void sendProcessKill(uint32_t pid);
    SystemDiagnosticsPayload latestDiagnostics() const;
    void clearDiagnostics() { std::lock_guard<std::mutex> lk(diagnosticsMutex_); latestDiagnostics_ = {}; }
    void injectDiagnosticsForTest(const SystemDiagnosticsPayload& d) { std::lock_guard<std::mutex> lk(diagnosticsMutex_); latestDiagnostics_ = d; }

    // Interactive Remote Process Launching
    bool executeProcessLaunch(const std::string& commandLine, const std::string& workingDir, uint8_t callerPermissions, uint32_t& outPid, std::string& outError);
    void sendProcessLaunch(const std::string& commandLine, const std::string& workingDir);
    ProcessLaunchRespPayload latestProcessLaunchResp() const;
    bool hasNewProcessLaunchResp();

    // Remote File Browser & Directory Management
    void requestRemoteFileList(const std::string& path);
    void sendRemoteFileAction(uint8_t actionType, const std::string& targetPath, const std::string& newOrDestName);
    void sendRemoteFileDownload(const std::string& remoteFilePath, const std::string& destFileName);
    FileBrowserListRespPayload latestRemoteFileList() const;
    bool hasNewRemoteFileList();
    FileBrowserActionRespPayload latestRemoteFileAction() const;
    bool hasNewRemoteFileAction();

    // Bidirectional Voice Intercom (VoIP Microphone & Playback - Feature 4)
    bool startVoiceIntercom(SessionTarget target = SessionTarget::Auto);
    void stopVoiceIntercom(SessionTarget target = SessionTarget::Auto);
    bool isVoiceIntercomActive() const;
    void setVoiceIntercomMicMuted(bool muted);
    bool isVoiceIntercomMicMuted() const;
    float voiceIntercomInputLevel() const;
    void setVoiceInputDevice(int id);
    void setVoiceOutputDevice(int id);
    void handleIncomingVoiceChunk(const uint8_t* payload, size_t len, SessionTarget source = SessionTarget::Auto);
    bool startVoiceMonitor();
    void stopVoiceMonitor();
    bool isVoiceMonitoring() const;

    // Virtual Display Fit & Dynamic Resolution Matching (Feature 5)
    bool requestHostResolution(uint32_t width, uint32_t height, uint8_t mode = 2);
    bool restoreHostResolution();
    bool isHostResolutionChanged() const;
    void handleIncomingResolutionChangeReq(const uint8_t* payload, size_t len, uint8_t callerPermissions);

    // Relay & STUN Network Diagnostics (v3.2.0)
    static StunNatResult queryStunServer(const std::string& hostPort, uint32_t timeoutMs = 2000);
    static RelayProbeResult probeRelayServer(const std::string& hostPort, uint32_t timeoutMs = 2000);
    void setRelayAddressAndReconnect(const std::string& newAddr);
    void startNetworkDiagnostics(const std::string& relayAddr, const std::string& stunAddr);
    bool isNetworkDiagnosticRunning() const;
    bool getNetworkDiagnosticResult(RelayProbeResult& outRelay, StunNatResult& outStun) const;

    // Peer Version Tracking & Compatibility
    std::string remotePeerAppVersion() const;
    bool isLocalVersionOutdated() const;
    bool isRemoteVersionOutdated() const;

    void setOnVersionUpgradeNoticeCallback(std::function<void(const VersionUpgradeNoticePayload&)> cb);
    void setOnVersionMismatchCallback(std::function<void(const std::string& hostVer, const std::string& viewerVer)> cb);

    // Socket options and scatter-gather transmission helpers
    static void setTcpNoDelay(socket_t s);
    static bool sendScatterGather(
        socket_t s,
        const void* hdrBuf,
        size_t hdrLen,
        const void* payloadBuf = nullptr,
        size_t payloadLen = 0);

    // Socket framing helpers (AES-256-GCM AEAD encryption + tamper verification)
    static bool sendFrame(
        uintptr_t sock,
        PacketType type,
        uint8_t flags,
        const void* payload,
        size_t payloadLen,
        std::mutex& sendMutex,
        AesGcmSessionCipher* cipher = nullptr,
        uint64_t* sendSeq = nullptr);

    static bool recvFrame(
        uintptr_t sock,
        FrameHeader& outHeader,
        std::vector<uint8_t>& outPayload,
        AesGcmSessionCipher* cipher = nullptr,
        uint64_t* recvSeq = nullptr,   // the lowest number the next frame may carry: 0 with a new key, then kept
        size_t maxPayload = MAX_PACKET_PAYLOAD_SIZE,
        uint64_t deadlineMs = 0);   // the whole packet by then; 0: no deadline

private:
    // Background worker loops
    void discoveryLoop();
    void relayRegistrationLoop();
    void hostAcceptLoop();
    bool tryStartHostSession(uintptr_t clientSock, std::string clientIp);
    void runHostSession(uintptr_t clientSock, std::string clientIp);
    void runViewerSession(std::string targetInput, std::string password, uint64_t requirePairedDeskId);

    // Brute-force protection helpers
    bool isIpRateLimited(const std::string& ip);
    void recordAuthResultForIp(const std::string& ip, bool success);

    // Encrypted send helpers for active sessions
    bool sendHostEncryptedPacket(PacketType type, uint8_t flags, const void* payload, size_t payloadLen);
    void tellViewerPrivacyOff();   // hold hostPrivacyMutex_
    bool sendViewerEncryptedPacket(PacketType type, uint8_t flags, const void* payload, size_t payloadLen);
    void sendSyncAbort(SessionTarget target);
    bool sendToSessionTarget(SessionTarget target, PacketType type, uint8_t flags, const void* payload, size_t payloadLen);
    void appendChatMessageLocked(ChatMessageEntry&& entry);

    IdentityManager&            identity_;
    std::string                 localIp_ = "127.0.0.1";
    std::atomic<bool>           running_{false};
    std::atomic<bool>           viewerOnly_{false};
    std::mutex                  hostKeySinkMutex_;
    std::function<void(uint16_t, bool)> hostKeySink_;   // test-only, see setHostKeySinkForTest
    std::function<void()>       hostLoopHook_;          // test-only, runs once per frame of the host loop
    std::atomic<uint32_t>       tunnelFlushTimeoutMs_{30000};

    // Discovery
    std::atomic<uintptr_t>      udpSock_{~uintptr_t(0)};
    std::thread                 discoveryThread_;
    mutable std::mutex          peersMutex_;
    std::vector<DiscoveredPeer> peers_;

    // Relay registration & built-in server
    RelayServer                 localRelay_;
    std::mutex                  localRelayMutex_;   // the switch, the retry and stop() start and stop it from their own threads
    std::thread                 relayRegThread_;
    std::atomic<uintptr_t>      relayControlSock_{~uintptr_t(0)};
    std::atomic<bool>           relayReconnectRequested_{false};

    // Host server & session
    std::atomic<uintptr_t>      hostListenSock_{~uintptr_t(0)};
    std::thread                 hostAcceptThread_;
    mutable std::mutex          hostSessionThreadMutex_;
    std::thread                 hostSessionThread_;
    std::atomic<uintptr_t>      activeHostClientSock_{~uintptr_t(0)};
    std::mutex                  hostSendMutex_;
    mutable std::mutex          hostCipherMutex_;
    AesGcmSessionCipher         hostCipher_;
    AesGcmSessionCipher         hostRecvCipher_;
    std::array<uint8_t, 32>     hostSessionKey_{};
    uint64_t                    hostSendSeq_ = 0;
    std::atomic<bool>           hostEncrypted_{false};
    std::atomic<bool>           hostLetIn_{false};   // this caller's login was accepted

    struct BruteForceRecord {
        int      failedCount = 0;
        uint64_t windowStartMs = 0;
        uint64_t lockedUntilMs = 0;
    };
    mutable std::mutex                              authRateMutex_;
    std::unordered_map<std::string, BruteForceRecord> authRateMap_;

    mutable std::mutex          approvalMutex_;
    std::condition_variable     approvalCv_;
    PendingIncomingRequest      pendingReq_;
    bool                        approvalDecided_ = false;
    bool                        approvalAccepted_ = false;
    uint8_t                     approvalPermissions_ = PERM_ALL;
    std::atomic<bool>           autoAcceptIncoming_{false};
    std::atomic<uint8_t>        autoAcceptPerms_{PERM_ALL};

    wayland::ShareHub           shareHub_;
    mutable std::mutex          hostStatusMutex_;
    HostSessionStatus           hostStatus_;
    std::atomic<uint8_t>        hostLivePermissions_{PERM_ALL};
    std::atomic<uint32_t>       hostIdleTimeoutMs_{120000};
    std::atomic<uint32_t>       hostSendTimeoutMs_{10000};
    std::atomic<uint32_t>       viewerSendTimeoutMs_{10000};
    std::atomic<uint32_t>       hostClipboardLookMs_{400};      // how often a session looks for something new to send
    std::atomic<uint32_t>       viewerClipboardLookMs_{1000};
    std::atomic<uint32_t>       loginTimeoutMs_{8000};   // for each packet before the login is through

    // Viewer session
    mutable std::mutex          viewerThreadMutex_;
    std::thread                 viewerThread_;
    std::atomic<bool>           viewerActive_{false};
    std::atomic<uintptr_t>      viewerSock_{~uintptr_t(0)};
    std::mutex                  viewerSendMutex_;
    mutable std::mutex          viewerCipherMutex_;
    AesGcmSessionCipher         viewerCipher_;
    AesGcmSessionCipher         viewerRecvCipher_;
    std::array<uint8_t, 32>     viewerSessionKey_{};
    PairingKey::PublicKey       viewerHostPairingKey_{};         // the key the host advertised in this handshake
    bool                        viewerHostKeyVerified_ = false;  // ...and it signed this session's transcript with it
    std::optional<PairingKey::PublicKey> viewerSessionHostKey_;   // viewerHostKey(); written under viewerStatsMutex_
    std::atomic<PairingRequestState> pairingState_{PairingRequestState::Idle};
    uint64_t                    viewerSendSeq_ = 0;
    std::atomic<bool>           viewerEncrypted_{false};
    std::atomic<bool>           viewerLetIn_{false};   // the host accepted this session's login

    mutable std::mutex          viewerStatsMutex_;
    ViewerSessionStats          viewerStats_;

    // Viewer 2FA synchronization
    mutable std::mutex          viewerTotpMutex_;
    std::condition_variable     viewerTotpCv_;
    std::string                 viewerTotpCode_;
    bool                        viewerTotpSubmitted_ = false;
    bool                        viewerTotpCancelled_ = false;

    mutable std::mutex          viewerFrameMutex_;
    std::vector<uint8_t>        viewerCanvasBgra_;
    int                         viewerCanvasW_ = 0;
    int                         viewerCanvasH_ = 0;
    uint64_t                    viewerFrameSeq_ = 0;
    mutable uint64_t            viewerLastConsumedSeq_ = 0;
    CursorState                 viewerCursor_;
    mutable RECT                viewerDirtyBounds_{0, 0, 0, 0};
    mutable bool                viewerFullCanvasDirty_ = true;
    mutable std::mutex          onFrameDecodedMutex_;
    std::function<void()>       onFrameDecoded_;

    // Shared FileTransfer, Clipboard & Chat state
    FileTransferManager             fileManager_;
    ClipboardManager                clipboardManager_;
    ClipboardFileTransferManager    clipFileMgr_;
    std::atomic<bool>               clipboardSyncEnabled_{true};
    mutable std::mutex              chatMutex_;
    std::vector<ChatMessageEntry>   chatHistory_;
    std::atomic<uint32_t>           unreadChatCount_{0};

    // Host Audio Capture (WASAPI Loopback)
    void startHostAudioCapture();
    void stopHostAudioCapture();
    void hostAudioCaptureLoop();

    // Viewer Audio Playback (Win32 waveOut)
    void initViewerAudioPlayback();
    void shutdownViewerAudioPlayback();
    void enqueueViewerAudioChunk(const uint8_t* payload, size_t len);
    // The host's sound (48 kHz 16-bit stereo) as AUDIO_STREAM_CHUNK; sends nothing while the viewer has muted.
    void sendHostSoundChunk(const int16_t* stereo48k, size_t frames);

    // Audio Capture & Playback state
    std::thread             hostAudioThread_;
    std::mutex              hostAudioLifecycleMutex_;
    std::atomic<bool>       hostAudioActive_{false};
#if defined(_WIN32)
    HWAVEOUT                hWaveOut_ = nullptr;
    WAVEHDR                 waveHeaders_[3]{};
#else
    void*                   hWaveOut_ = nullptr;
    char                    waveHeaders_[3][64]{};
#endif
    std::vector<uint8_t>    waveBuffers_[3];
    size_t                  currentWaveIdx_ = 0;
    mutable std::mutex      audioPlaybackMutex_;
    std::atomic<int>        audioVolumePercent_{100};
    std::atomic<bool>       audioMuted_{false};
    std::atomic<bool>       hostAudioSuspended_{false};
    std::atomic<bool>       hostMicLive_{false};
    std::atomic<bool>       voiceOpenFailed_{false};   // a voice device that failed to open is not retried until the voice stops or the session ends
#if !defined(_WIN32)
    SystemAudioSourceFactory sourceFactory_;
    AudioPlayerFactory       playerFactory_;
    std::unique_ptr<AudioPlayer> viewerPlayer_;     // guarded by audioPlaybackMutex_
    bool                    viewerAudioOpen_ = false;    // between a session's start and its end
    bool                    viewerPlayerTried_ = false;  // one attempt per session
    audio::ConvertState     viewerConvert_;
#endif

    // Privacy Mode state
    std::mutex              hostPrivacyMutex_;   // one word at a time about the privacy screen, so "off" never passes "on"
    std::atomic<bool>       viewerPrivacyModeActive_{false};
    mutable std::mutex      privacyCurtainMutex_;
    std::string             privacyCurtainNotice_;
    std::string             privacyCurtainBrand_;
    bool                    privacyCurtainShowId_ = true;
    mutable std::mutex      privacyCloakMutex_;
    bool                    privacyCloakEnabled_ = false;
    uint8_t                 privacyCloakStyle_ = 0;
    std::string             privacyCloakKeywords_;
    std::atomic<uint64_t>   privacyCloakGen_{0};

    // Host Terminal Process & Anonymous Pipes
    void startHostTerminal(bool usePowerShell = false);
    void stopHostTerminal();
    void endHostTerminalLocked();   // caller holds hostTerminalMutex_
    void hostTerminalReaderLoop();
    void hostTerminalWriterLoop();
    void injectHostTerminalStdin(const std::string& input);

#if defined(_WIN32)
    HANDLE              hChildStdinWrite_ = nullptr;
    HANDLE              hChildStdoutRead_ = nullptr;
    HANDLE              hChildJob_ = nullptr;   // the shell and everything started from it
#else
    int                 childStdinFd_ = -1;
    int                 childStdoutFd_ = -1;
    int                 childPid_ = -1;
#endif
    std::mutex          hostTerminalMutex_;
    std::thread         hostTerminalThread_;
    std::atomic<bool>   hostTerminalActive_{false};

    // Input waits here for a writer thread of its own: a shell that does not read must not hold up the session.
    static constexpr size_t MAX_TERMINAL_INPUT_QUEUE = 1024 * 1024;
    std::thread             hostTerminalWriterThread_;
    std::mutex              hostTerminalInputMutex_;
    std::condition_variable hostTerminalInputCv_;
    std::deque<std::string> hostTerminalInput_;
    size_t                  hostTerminalInputBytes_ = 0;

    // Viewer Terminal State
    mutable std::mutex       terminalMutex_;
    std::vector<std::string> terminalLines_;
    std::vector<std::string> terminalHistory_;

    // TCP Tunneling State
    static constexpr size_t MAX_ACTIVE_TUNNELS = 64;
    static constexpr size_t MAX_TUNNEL_WRITE_QUEUE = 4 * 1024 * 1024;

    struct ActiveTunnel {
        uint32_t             tunnelId = 0;
        uint32_t             ruleId = 0;
        socket_t             sock = INVALID_SOCKET_VAL;
        uint16_t             targetPort = 0;
        bool                 connecting = false;
        uint64_t             connectStartMs = 0;
        bool                 closeRequested = false;    // broken or over the queue limit: drop it and tell the peer
        bool                 closeAfterFlush = false;   // one end closed it: hand over writeBuf first
        uint64_t             flushProgressMs = 0;       // when that began, or last got something through
        std::vector<uint8_t> writeBuf;
        size_t               writeOffset = 0;
    };

    struct ListenerState {
        uint32_t ruleId = 0;
        uint16_t localPort = 0;
        uint16_t targetPort = 0;
        socket_t listenSock = INVALID_SOCKET_VAL;
        bool     closeRequested = false;
    };

    static bool enqueueTunnelWriteLocked(ActiveTunnel& t, const uint8_t* data, size_t len, size_t& outImmediateSent);
    static void closeTunnelAfterFlushLocked(ActiveTunnel& t);
    bool flushTunnelLocked(ActiveTunnel& t);           // false: the socket is dead
    bool closeFinishedTunnelLocked(ActiveTunnel& t, size_t tunnelCount);   // true: the socket is closed, forget the tunnel

    void viewerTunnelMultiplexerLoop();
    void hostTunnelProxyLoop();
    void startViewerTunnelMultiplexer();
    void stopViewerTunnelMultiplexer();
    void startHostTunnelProxy();
    void stopHostTunnelProxy();

    mutable std::mutex                         tunnelMutex_;
    std::vector<PortForwardRule>               tunnelRules_;
    uint32_t                                   nextRuleId_ = 1;
    uint32_t                                   nextTunnelId_ = 1;
    std::vector<ListenerState>                 tunnelListeners_;
    std::unordered_map<uint32_t, ActiveTunnel> viewerTunnels_;
    std::unordered_map<uint32_t, ActiveTunnel> hostTunnels_;
    std::thread                                viewerTunnelThread_;
    std::mutex                                 viewerTunnelLifecycleMutex_;
    std::atomic<bool>                          viewerTunnelActive_{false};
    std::thread                                hostTunnelThread_;
    std::mutex                                 hostTunnelLifecycleMutex_;
    std::atomic<bool>                          hostTunnelActive_{false};

    // Whiteboard Manager (v2.1.0)
    WhiteboardManager                          whiteboardMgr_;

    // Diagnostics Telemetry State (Feature 1)
    std::atomic<bool>                          viewerDiagnosticsActive_{false};
    std::atomic<bool>                          hostDiagnosticsStreamActive_{false};
    mutable std::mutex                         diagnosticsMutex_;
    SystemDiagnosticsPayload                   latestDiagnostics_;

    // Process Launch State
    mutable std::mutex                         processLaunchMutex_;
    ProcessLaunchRespPayload                   latestProcessLaunchResp_;
    bool                                       hasNewProcessLaunchResp_ = false;

    // Remote File Browser State
    mutable std::mutex                         fileBrowserMutex_;
    FileBrowserListRespPayload                 latestRemoteFileList_;
    bool                                       hasNewRemoteFileList_ = false;
    FileBrowserActionRespPayload               latestRemoteFileAction_;
    bool                                       hasNewRemoteFileAction_ = false;

    // Voice Intercom State (Feature 4)
    VoiceIntercom                              voiceIntercom_;
    std::atomic<SessionTarget>                 voiceIntercomTarget_{SessionTarget::Auto};

    // Virtual Display & Dynamic Resolution Manager (Feature 5)
    DisplayResolutionManager                   displayManager_;

    // Relay & STUN diagnostic worker (v3.2.0)
    mutable std::mutex                         netDiagMutex_;
    std::thread                                netDiagThread_;
    NetworkDiagnosticResult                    netDiagResult_;

    // Remote Reboot with Auto-Reconnect (v3.2.0)
    std::atomic<bool>                          rebootPending_{false};
    std::atomic<bool>                          rebootRequested_{false};   // asked, not yet answered
    std::atomic<uint32_t>                      rebootCountdown_{0};
    std::atomic<bool>                          autoReconnectingWithToken_{false};
    mutable std::mutex                         rebootTokenMutex_;
    std::string                                rebootResumeToken_;
    uint64_t                                   rebootResumeDeskId_ = 0;
    std::string                                rebootResumeTargetInput_;

    // Remote File Synchronization & Folder Mirroring (viewer side; a host session has its own manager)
    FileSyncManager                            fileSyncMgr_;
    std::mutex                                 syncScanMutex_;
    std::thread                                syncScanThread_;

    // Peer Version Tracking & Compatibility
    mutable std::mutex                         peerVersionMutex_;
    std::string                                remotePeerAppVersion_;
    std::atomic<bool>                          hostTakesLongText_{false};     // the desk this PC views
    std::atomic<bool>                          viewerTakesLongText_{false};   // the desk viewing this PC
    bool peerCanTakeText(const std::string& text, const std::atomic<bool>& peerTakesLongText);   // else notes why not
    std::atomic<uint32_t>                      clipboardTextId_{0};
    // The next packet of a session's waiting text; drops the text once a newer copy exists or sending is turned off
    void startOfClipboardSession() {   // see ClipboardManager::startOfSession
        clipboardManager_.startOfSession();
        clipFileMgr_.startOfSession();
    }
    std::optional<std::vector<uint8_t>> nextClipboardPacket(ClipboardTextSender& waiting, uint8_t permissions);
    std::atomic<bool>                          localIsOutdated_{false};
    std::atomic<bool>                          remoteIsOutdated_{false};
    std::function<void(const VersionUpgradeNoticePayload&)> onVersionUpgradeNotice_;
    std::function<void(const std::string& hostVer, const std::string& viewerVer)> onVersionMismatch_;

    // Real-Time Collaborative Dual-Peer Scratchpad
    std::mutex                                              scratchpadsMutex_;
    std::map<uint64_t, ScratchpadManager>                   scratchpads_;   // by desk ID, for this run; nothing is taken out, so references stay good
    std::mutex                                              scratchpadSendMutex_;   // from the check of the desk until its packet is out
    std::atomic<uint64_t>                                   viewerNotesDesk_{0};    // the desk let in on that connection; 0 = nobody yet
    std::atomic<uint64_t>                                   hostNotesDesk_{0};
    // 0 as a login starts, the desk once it is let in: that sends it its notes. key: what it has proven to have. A host without
    // the key the notes were written with does not get them; a viewer was let in by this desk's user.
    void setNotesDesk(SessionTarget side, uint64_t deskId, const ScratchpadManager::DeskKey& key = {});
    void notesChanged(const ScratchpadUpdatePayload& pad);
    void handleScratchpadPacket(uint64_t deskId, const std::vector<uint8_t>& payload);
    mutable std::mutex                                      scratchpadCbMutex_;
    std::function<void(const ScratchpadUpdatePayload&)>     onScratchpadUpdate_;

    // Spotlight Omnibar Command Palette
    CommandPaletteManager                                   commandPaletteMgr_;
    mutable std::mutex                                      commandPaletteCbMutex_;
    std::function<void(const CommandPaletteOutputPayload&)> onCommandPaletteOutput_;
    std::atomic<uint32_t>                                   nextExecId_{1};
    std::atomic<uint64_t>                                   hostSessionGen_{0};

    std::vector<uint8_t> ownPicture() const;
    mutable std::mutex                                      peerPictureMutex_;
    std::unordered_map<uint64_t, std::vector<uint8_t>>      peerPictures_;
    std::atomic<uint32_t>                                   peerPictureGeneration_{0};
};

} // namespace cppdesk
