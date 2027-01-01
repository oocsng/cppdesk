#pragma once

// Platform-neutral app UI: every screen, its state and its input handling. It draws through ui::Canvas
// and asks the platform for services through ui::PlatformShell. No platform headers.

#include "ui_platform.hpp"
#include "dpi.hpp"
#include "text_input.hpp"
#include "../core/protocol.hpp"
#include "../core/crypto_identity.hpp"
#include "../net/network_engine.hpp"
#include "../net/fleet_manager.hpp"
#include "../media/session_recorder.hpp"
#include "../media/session_recording_player.hpp"
#include "../control/session_tab_manager.hpp"
#include "../control/shortcut_manager.hpp"
#include "../core/qr_matrix.hpp"
#include "../capture/session_rewind_buffer.hpp"
#include "../capture/privacy_cloak_manager.hpp"
#include "notification_manager.hpp"
#include "host_permissions.hpp"
#include "../net/updater.hpp"
#include "glide.hpp"
#include "../ai/ai_service.hpp"

#include <string>
#include <tuple>
#include <vector>
#include <deque>
#include <array>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <future>
#include <optional>
#include <memory>
#include <mutex>
#include <thread>

#include "canvas.hpp"
#include "platform_shell.hpp"

namespace cppdesk {

// One key press or release. vk is a Windows virtual-key code (see vk_codes.hpp); scan and extended are
// forwarded to the remote host. Modifier state is read through PlatformShell::isKeyDown.
struct KeyEvent {
    uint16_t vk;
    uint16_t scan;
    bool down;
    bool extended;
};

struct UpdateProgressData {
    uint64_t downloaded;
    uint64_t total;
    double speed;
};

enum class ActiveTab : uint8_t {
    Dashboard     = 0,
    RemoteSession = 1,
    Settings      = 2,
    Fleet         = 3     // "Group control": a grid of paired PCs
};

enum class SettingsPage : uint8_t { General, PictureSound, Access, Network, Glide, AiHelper };

enum class FocusedField : uint8_t {
    None            = 0,
    RemoteId        = 1,
    RemotePassword  = 2,
    LocalPassword   = 3,
    RelayServer     = 4,
    RemoteCanvas    = 5,
    ChatInput       = 6,
    TerminalInput   = 7,
    ForwardLocal    = 8,
    ForwardTarget   = 9,
    ForwardDesc     = 10,
    EditAlias       = 12,
    EditTag         = 13,
    EditNotes       = 14,
    RelayAuthKey    = 15,
    StunServer      = 16,
    ClipboardSearch = 17,
    PrivacyBrand    = 18,
    PrivacyNotice   = 19,
    TotpEnrollTestCode = 20,
    TotpModalCode      = 21,
    SyncLocalPath      = 22,
    SyncRemotePath     = 23,
    ScratchpadText     = 24,
    OmnibarInput       = 25,
    PrivacyKeywords    = 26,
    ProcessSearch      = 27,
    RunTaskCommand     = 28,
    RunTaskWorkingDir  = 29,
    FileBrowserLocalPath = 30,
    FileBrowserRemotePath = 31,
    FileBrowserNewDir  = 32,
    FileBrowserRename  = 33,
    DisplayName        = 34,
    HelpSearch         = 35,
    AiKey              = 36,   // has no text buffer: see aiKeyChar
    AiQuestion         = 37,
    AiMessage          = 38,
    AiNote             = 39,
    AiMark             = 40
};

enum class DrawerTab : uint8_t {
    FilesAndClip     = 0,
    LiveChat         = 1,
    RemoteTerminal   = 2,
    Diagnostics      = 3,
    ClipboardHistory = 4,
    Sync             = 5,
    Notes            = 6,
    FileManager      = 7
};

struct HelpPlace;   // help_places.hpp
ui::Path softShape(const std::vector<ui::Point>& pts, float radius);   // a shape with round corners

// UiRect is provided by ui_platform.hpp (using UiRect = UiPlatformRect;)

// The "Group control" grid: count 16:9 tiles in ceil(sqrt(count)) columns, centred in area.
std::vector<UiRect> fleetGridLayout(size_t count, const UiRect& area, float gap);
// The index of the tile under (x, y), or -1.
int fleetTileAt(const std::vector<UiRect>& tiles, float x, float y);

// Well under the chosen rate: below 25 of 30, 50 of 60
bool frameRateLow(float fps, uint8_t chosen);
// 0:42, 12:05, 1:03:20
std::string formatElapsed(uint64_t ms);

// Deskpal pointing: maps a sent-picture box through its part to the whole screen, then to the rendered canvas.
UiRect mapAiPointToWholeNorm(const ai::AiPoint& pt, int picW, int picH, const UiRect& part);
UiRect mapWholeNormToCanvas(const UiRect& wholeNorm, const UiRect& renderedCanvas);
bool rectsTouch(const UiRect& a, const UiRect& b);
std::vector<uint8_t> sampleBgraRect(const std::vector<uint8_t>& bgra, int w, int h, const UiRect& normRect);
bool sampleChanged(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b);
std::string formatPlanResetLocal(int64_t resetsAt, int64_t nowSec = 0);

struct ClickRegion {
    UiRect                rect;
    std::string           id;
    std::function<void()> onClick;
    bool                  isTextInput = false;
};

enum class UiIcon {
    Grid, Star, Nearby, Tag, Monitor, Folder, Gear, Sidebar, Plus, Back, Pointer, Sound, SoundOff, Chat, Fullscreen,
    Dots, Person, Lock, Globe, Glide, Mic, Check,
    Power, Pin, Play, Pause, StepBack, StepForward,
    Sun, Moon, UpDown, Recordings, Quality
};

struct WidgetAnimState {
    float hoverT    = 0.0f;
    float hoverVel  = 0.0f;
    float pressT    = 0.0f;
    float pressVel  = 0.0f;
    float focusT    = 0.0f;
    float focusVel  = 0.0f;
    float toggleT   = 0.0f;
    float toggleVel = 0.0f;
    bool  toggleInitialized = false;
};

class AppUi {
public:
    AppUi(IdentityManager& identity, NetworkEngine& network, ui::PlatformShell& shell,
          const std::string& autoConnectTarget = "");
    ~AppUi();

    AppUi(const AppUi&) = delete;
    AppUi& operator=(const AppUi&) = delete;

    // Advances animations by dtSec (0 keeps them still) and draws one frame at the given size in DIPs.
    void render(ui::Canvas& canvas, float widthDip, float heightDip, double dtSec);
    // True while something is still moving, so the shell should keep drawing frames.
    bool wantsAnimationFrame() const { return lastAnimMoving_ || inlineAnimActive_; }

    // Fixed UI states for snapshot and headless tests; applySnapshotState sets one up.
    static std::vector<std::string> snapshotStateNames();
    // At most maxBytes of UTF-8 text with "..." at the end when cut, never inside a letter.
    static std::string shorten(const std::string& s, size_t maxBytes);
    void applySnapshotState(const std::string& name);
    // Opens the "Group control" grid on these PCs: the picker's Open grid, and tests.
    void openFleetGrid(const std::vector<FleetMember>& members);

    // Input, already translated by the shell. Coordinates are DIPs.
    void onMouseMove(float x, float y);
    void onMouseButton(MouseButtonId btn, bool down, float x, float y);
    void onWheel(float dx, float dy, float x, float y);   // dy in wheel-delta units, 120 per notch
    void onKey(const KeyEvent& e);
    void onText(const std::string& utf8);                 // typed text, including control chars (\b, \r, Ctrl+A = \x01)
    void onFilesDropped(const std::vector<std::string>& paths, float x, float y);
    void onFocusChanged(bool focused);
    void onMouseLeave();
    void onCaptureLost();
    bool isTextInputFocused() const { return focusedField_ != FocusedField::None && focusedField_ != FocusedField::RemoteCanvas; }
    ui::CursorShape cursorShape() const;
    ui::WindowArea windowAreaAt(float x, float y) const;   // Capability::OwnFrame: where the window drags, and its three buttons

    // Window events.
    void onResized();
    void onTick();                    // every ~32 ms: connection state, notifications, idle repaint
    void onFrameReady();              // a decoded remote frame is waiting
    // Where a control was last drawn, if a click on its middle reaches it (tests click controls that carry no words)
    std::optional<UiRect> regionRect(const std::string& id) const {
        for (auto it = clickRegions_.rbegin(); it != clickRegions_.rend(); ++it) {
            if (it->id != id) continue;
            for (auto over = clickRegions_.rbegin(); over != it; ++over)
                if (over->rect.contains(it->rect.centerX(), it->rect.centerY())) return std::nullopt;
            return it->rect;
        }
        return std::nullopt;
    }
    bool claimFrameRedraw() { return !frameRedrawPending_.exchange(true); }   // any thread; true = post onFrameReady
    void onGraphicsLost();            // the canvas dropped every image
    void onCloseRequested();          // the window is about to close (not minimize to tray)
    void onWindowDestroyed();
    void startAutoConnect();          // once the window is up
    void connectTo(const std::string& deskId);
    // A link or shortcut opened while the app runs. The ID can come from any program or web page: check it, then ask.
    void askToConnect(const std::string& deskId);

    // The welcome card of the first launch, which offers the guided tour.
    void showWelcome();
    void startTour();
    void goToTourStep(int step);   // past the last one ends the tour
    void endTour();
    UiRect tourTarget() const;     // what the step lights up, as drawn in this frame; empty when it is not there
    UiRect tourOpeningForTest() const { return tourOpening(tourPos_); }
    UiRect tourBoxForTest() const { return tourBox(tourPos_); }

    // "Find in CppDesk": the search box, and one place framed with the tour's box.
    void openHelp();
    void showPlace(const std::string& id);   // a HelpPlace; an unknown id does nothing

    // The AI helper (app_ui_ai_settings.cpp). Without a service the app shows nothing of it.
    void setAiService(std::unique_ptr<ai::AiService> service);
    bool aiReady() const;                    // set up, and nobody is connected to this PC
    void openAiSettings();

    const std::string& askFocusForTest() const { return askTab_; }
    float askViewForTest() { return panelTalk().viewH; }
    float askScrollForTest() { return panelTalk().scroll; }
    bool askImageForTest() const { return !askImages_.empty(); }
    bool askMakingForTest() const {
        return std::any_of(askMakingJobs_.begin(), askMakingJobs_.end(), [](const AskMakingJob& j) { return !j.cancelled && j.done.valid(); });
    }
    size_t askMakingOldCountForTest() const {
        return static_cast<size_t>(std::count_if(askMakingJobs_.begin(), askMakingJobs_.end(), [](const AskMakingJob& j) { return j.cancelled && j.done.valid(); }));
    }
    void setAskMakingHookForTest(std::function<void()> fn) { askMakingHookForTest_ = std::move(fn); }
    bool askOwnReadingForTest() const { return !askOwnReading_.empty(); }
    uint32_t askPacksForTest() const { return askPacks_; }
    uint32_t askChipPixelForTest() const { return askChipPixel_; }   // 0xRRGGBB in the middle of the small picture; 0: the sign
    uint32_t askLiveMadeForTest() const { return askLiveMade_; }
    std::optional<UiRect> askPointRectForTest() const { return lastPointOutline_; }
    UiRect renderedCanvasRectForTest() const { return renderedCanvasRect_; }
    UiRect stageRectForTest() const { return stageRect_; }
    void setScaleModeForTest(ScaleMode m) { scaleMode_ = m; }
    void setShowTotpModalForTest(bool on) { showTotpModal_ = on; totpModalAnimT_ = on ? 1.0f : 0.0f; }
    void renameTabForTest(const std::string& title) { sessionTabs_.activeTab()->title = title; }

    // Tray and notifications.
    void setNotificationManager(std::unique_ptr<NotificationManager> mgr) { notificationMgr_ = std::move(mgr); }
    NotificationManager* notifications() const { return notificationMgr_.get(); }
    void restoreFromTray(NotificationType contextType = NotificationType::GeneralInfo);
    void toggleNotificationsMuted();
    std::string trayStatusText() const;
    void copyDeskId() { copyText(identity_.formattedDeskId(), "Desk ID copied"); }

    // Results from background work, delivered on the UI thread.
    void onUpdateCheckDone(const UpdateInfo& info, bool manual);
    void onScratchpadUpdate(const ScratchpadUpdatePayload& p);
    void onCommandPaletteOutput(const CommandPaletteOutputPayload& p);
    void onUpdateProgress(const UpdateProgressData& p);
    // From network threads (as before the split).
    void onPeerVersionMismatch(const std::string& hostVer, const std::string& viewerVer);
    void onVersionUpgradeNotice(const std::string& senderVersion);

    // Tests.
    const SessionTabManager& sessionTabsForTest() const { return sessionTabs_; }
    const std::string& terminalTextForTest() const { return terminalInputText_; }
    bool isGlidingForTest() const { return glide_ && glide_->inside; }
    ActiveTab activeTabForTest() const { return activeTab_; }
    // Deskpal: the panel right of everything else, the same at home and in a session
    void togglePanel();
    bool panelOpen() const { return panelOpen_; }
    void openPanelWith(const std::string& words);        // in its box, added to what is there; nothing is sent
    float contentWidth() const;   // what is left of the window beside the panel
    float drawerShown(float width) const;   // the drawer's width in a content area that wide
    float besideWidth() const;    // the same once the panel has arrived or gone
    void settlePanel();           // before the window is closed, minimized, maximized or dragged: the motion ends now

    const std::vector<ClickRegion>& regionsForTest() const { return clickRegions_; }
    size_t tooltipsForTest() const { return activeTooltips_.size(); }
    size_t rewindPicturesForTest() const { return rewindBuffer_.size(); }
    void switchTabForTest(ActiveTab t) { switchTab(t); }
    // What the Deskpal of the computer in use shows, and every word it still holds
    struct AskPeek {
        bool on = false, part = false, grey = false, spot = false, view = false, running = false, anyRunning = false, pending = false, now = false;
        int queue = 0;
        uint8_t frame = 0;                                // the red of the box's frozen frame
        UiRect shown{ 0.0f, 0.0f, 1.0f, 1.0f };           // of the whole screen, 0..1
        std::vector<UiRect> hidden;
        std::string box, waiting, mine, firstCard, all;   // mine: every word of this talk that is not in the box
        std::string oldest;                               // the questions of a full talk that the history limit drops next
    };
    AskPeek askPeekForTest() const {
        AskPeek p;
        for (const auto& [key, t] : askTalks_) {
            p.anyRunning |= t.running;
            p.all += t.question + ";";
            for (const AskQueued& q : t.queue) p.all += q.question + ";";
            if (t.sendNow) p.all += t.sendNow->question + ";";
            if (t.pendingSend) p.all += t.pendingSend->question + ";";
            for (const AskTurn& a : t.turns) p.all += a.question + ";";
            for (size_t i = 0; i < 2 && t.turns.size() >= 9; ++i) p.oldest += t.turns[i].question + " ";   // one step adds two at most; a talk holds ten
        }
        const auto at = askTalks_.find(panelKey());
        if (at == askTalks_.end()) return p;
        const AskTalk& t = at->second;
        p.on = t.screenOn;
        p.part = t.shot.what == AskWhat::Part;
        p.grey = !t.shot.hidden.empty();
        p.spot = t.shot.mark.has_value();
        p.view = t.picViewOpen;
        p.running = t.running;
        p.pending = t.pendingSend.has_value();
        p.now = t.sendNow.has_value();
        p.queue = static_cast<int>(t.queue.size());
        if (p.spot && t.shot.sourceBgra) p.frame = (*t.shot.sourceBgra)[2];
        if (p.part) p.shown = t.shot.part;
        p.hidden = t.shot.hidden;
        p.box = t.question;
        for (const AskQueued& q : t.queue) p.waiting += q.question + " ";
        if (t.sendNow) p.waiting += t.sendNow->question;
        p.mine = p.waiting + " ";
        if (t.pendingSend) p.mine += t.pendingSend->question + " ";
        for (const AskTurn& a : t.turns) p.mine += a.question + " ";
        if (!t.queue.empty()) p.firstCard = t.queue.front().question;
        return p;
    }
    bool clipboardHeldForTest() const { return aiClipHold_.has_value(); }
    const std::string& keyOffClipboardForTest() const { return aiKeyHash_; }
    static bool takeOffClipboardForTest(const std::string& text) { return takeOffClipboard(text); }
    void showViewerStateForTest(ViewerConnectionState state) { snapshotViewerState_ = state; }
    void showGuestForTest(const std::string& name, uint8_t permissions = PERM_ALL, bool paired = false) {   // no name: they left
        snapshotHostStatus_.emplace();
        snapshotHostStatus_->active = !name.empty();
        snapshotHostStatus_->permissions = permissions;
        snapshotHostStatus_->paired = paired;
        snapshotHostStatus_->viewerHostname = name;
    }

private:
    // WinShell implements services that need the UI state (update download, service actions).
    friend class WinShell;

    void drawFrame(float frameWidth, float height);   // twice while a theme spreads: see render
    struct DipSize { float width; float height; };
    // Size of the frame being drawn, in DIPs, without the panel.
    DipSize clientSizeDips() const { return { contentWidth(), frameHeight_ }; }
    // Physical DPI the shell reports, for converting remote pixels to DIPs.
    unsigned uiDpi() const;

    bool                    lastAnimMoving_ = false;
    uint64_t                restDrawnMs_ = 0;          // when onTick last asked for a frame
    float                   frameWidth_ = 1280.0f;      // size of the last rendered frame, in DIPs
    float                   frameHeight_ = 800.0f;
    bool                    panelOpen_ = false;
    bool                    panelWide_ = false;         // the window got wider for the panel, and has not given it back
    bool                    panelCloseDeferred_ = false; // close happened while maximized/snapped; wait for normal size
    float                   panelT_ = 0.0f, panelVel_ = 0.0f;   // how far the panel has come out, 0 to 1
    bool                    panelGlides_ = false;        // the window's edge moves with it
    float                   panelStretched_ = 0.0f;      // what that edge has added so far
    void placeStretch();
    float buttonsBeside() const;                         // room the window's own buttons take from the content's top right
    float panelShown() const;                            // how much of the panel is in view
    bool stepPanel(float dt);                            // true while it moves
    float                   panelWideW_ = 0.0f;         // normal widened width observed after opening the panel
    float                   panelGivenW_ = 384.0f;      // exact width the window gave on open, returned on close even after dragging
    bool                    draggingPanelEdge_ = false;
    float                   panelDragW_ = 384.0f;
    float desiredPanelWidth() const;
    float panelWidth() const;
    void commitPanelDrag();
    void closePanel();
    bool giveBackPanelWidth();                           // at once, or later from a maximized window
    void givePanelWidth();
    void drawPanel(const UiRect& r);
    float panelTop() const;                             // under the window's own buttons, where the app draws them
    bool panelField() const;                            // one of its boxes has the keyboard
    bool panelFocus() const;                            // the keyboard is in it, in a box or with Tab
    void focusPanel();
    void leavePanel();                                  // the page has the keyboard again
    void drawPointerTag(float x, float y, const std::string& tag, float scale);
    void drawDeskpalButton(const std::string& id, const UiRect& r, bool words);
    static constexpr float kGreetingH = 100.0f, kPanelRowH = 40.0f;
    static constexpr float kSettingsBeside = 800.0f;   // what Settings needs beside the panel, else the panel closes
    float drawGreeting(float x, float rx, float y);
    void drawPanelRow(const std::string& id, const UiRect& r, const std::string& words, bool first, const char* does, std::function<void()> act);
    float drawStartRows(float x, float rx, float y, float bottom, bool measure);   // returns where they end
    void drawAskChoice(const UiRect& area);
    bool                    snapshotFrozen_ = false;    // a snapshot state holds animation time still
    std::function<void(AppUi&)> snapshotPerFrame_;      // a snapshot state's per-frame override

    // Host permissions (macOS): the shell's state, refreshed once a second and when the window regains focus.
    ui::HostPermissionStatus hostPerms_;
    bool                    hostPermsOpenedSettings_ = false;   // the user went to a Screen Recording settings page
    bool                    hostPermsReturned_ = false;         // ... and came back to the app
    uint64_t                hostPermsPolledMs_ = 0;
    std::optional<ui::HostPermissionStatus> snapshotHostPerms_; // a snapshot state's stand-in for the shell's
    bool                    snapshotHostPermsReturned_ = false;
    bool hostPermissionsActive() const { return snapshotHostPerms_.has_value() || shell_->has(ui::Capability::HostPermissions); }
    ui::HostPermissionCard hostPermissionCard() const {
        return ui::describeHostPermissions(hostPerms_, hostPermsReturned_ || snapshotHostPermsReturned_);
    }
    void refreshHostPermissions();
    void openHostPermission(ui::HostPermission which);
    // Draws the card between x and rx from y down; returns its height (draw = false only measures)
    float drawHostPermissionCard(float x, float rx, float y, const ui::HostPermissionCard& card, bool draw);

    // Screen sharing on a Wayland desktop: the notice the host session publishes, redrawn when it changes.
    wayland::ShareNotice    shareNoticeSeen_;
    std::optional<wayland::ShareNotice> snapshotShareNotice_;   // a snapshot state's stand-in for the engine's
    std::optional<HostSessionStatus>    snapshotHostStatus_;    // ... and for a viewer being connected
    wayland::ShareNotice currentShareNotice() const {
        return snapshotShareNotice_ ? *snapshotShareNotice_ : network_.shareNotice();
    }
    // Whether the host's microphone is open for a viewer, redrawn when it changes.
    bool                    hostMicLiveSeen_ = false;
    std::optional<bool>     snapshotHostMicLive_;
    std::optional<ViewerConnectionState> snapshotViewerState_;
    bool                    snapshotSessionBusy_ = false;   // a recording and the intercom, without starting either
    bool currentHostMicLive() const {
        return snapshotHostMicLive_ ? *snapshotHostMicLive_ : network_.isHostMicLive();
    }


private:

    // Windows-specific wording only where the Windows-only service capability exists.
    bool onWindowsShell() const { return shell_->has(ui::Capability::UrlProtocol); }
    void applyWindowThemeAttribute();
    void copyText(const std::string& text, const std::string& done);   // `done` is shown when it worked
    void switchTab(ActiveTab newTab);

    // Advances every spring by dt (returns true if any is still moving)
    bool stepAnimations(float dt);
    // Reduced motion: the Appearance setting, or the OS when the setting follows it.
    bool reduceMotionActive() const;
    bool                    systemReducedMotion_ = false;   // the OS preference, read at startup and on focus

    // Rendering views
    // Home (ActiveTab::Dashboard): one row per desk as last drawn; keys, right-click and the menu act on these
    struct HomeRow {
        uint64_t    deskId = 0;
        std::string target, name, sub, hostname, endpoint, alias, tag, notes;
        bool        live = false, favorite = false, saved = false, paired = false;
    };
    // Slides the value kept under key to target, from wherever it is now; the first call starts at target
    float glideTo(const std::string& key, float target);
    void drawSidebar(float height);
    float drawDeskBlock(float height);
    void drawDeskPopover(float winW, float winH);
    void drawUserRow(float height);
    void drawUserMenu(float winW, float winH);
    void drawThemeButton(float width);
    void drawWindowButtons(float width);
    float windowButtonsWidth() const { return shell_->has(ui::Capability::OwnFrame) && !isFullscreen_ ? 3.0f * 46.0f : 0.0f; }
    void drawBadge(const UiRect& button, ui::Color ground);   // something new or live behind this button
    bool someoneOnThisDesk() const { return snapshotHostStatus_ ? snapshotHostStatus_->active : network_.hostSessionStatus().active; }
    void setDarkTheme(bool dark, const std::string& control);   // the new theme spreads from the control that was clicked
    void closeDeskPopover();
    void endPasswordEdit();
    void selectRailItem(int index);                                        // 0 Home, 1 Sessions, 2 Files, 3 Settings
    void pickGroup();
    void drawSessionsEmptyView(const UiRect& bounds, float alpha);
    void drawDashboardView(const UiRect& bounds, float alpha = 1.0f);
    void startUpdate();   // download and install where the shell can, else open the release page
    std::vector<HomeRow> collectDesks(size_t& savedCount) const;
    std::vector<HomeRow> buildHomeRows(size_t& nearbyStart) const;
    static std::string sessionTabTitle(const SessionTab& tab);
    void connectHomeRow(const HomeRow& row, bool keepPassword);
    void connectFromHomeBar();
    void removeHomeDesk(const HomeRow& row);
    void undoHomeRemove(const RecentSessionEntry& e);
    void openHomeMenu(const HomeRow& row, float x, float y);
    void openDeskEdit(const HomeRow& row);   // "Rename & tags"
    void closeDeskEdit();
    void saveDeskEdit();
    void refreshNearby();
    void drawHomeMenu(float winW, float winH);
    struct MenuEntry { std::string id, label; bool danger = false; std::function<void()> act; std::string group = {}; bool checked = false; std::string groupTip = {}; };
    static std::string roundTokens(uint64_t n);   // as a person reads it: "46,000"
    static constexpr const char* kTokensTip = "Tokens are pieces of words. The maker counts them for the bill.";
    void drawSegmented(const UiRect& r, const std::vector<MenuEntry>& segs, int active);
    void drawPopoverMenu(const std::vector<MenuEntry>& items, float anchorX, float anchorY, bool alignRight,
                         bool& open, float animT, float winW, float winH, const std::string& idPrefix, float above = -1.0f);
    void drawSessionBar(const UiRect& bar, const ViewerSessionStats& stats);
    void buildSessionMenu(const ViewerSessionStats& stats);
    void sendSystemAction(SystemActionType action, const char* sent);   // refused where the host cannot do it
    void togglePrivacyScreen();
    void drawSessionState(const UiRect& stage, const ViewerSessionStats& stats, float t, float overPicture, bool active);
    void endSession();
    void sendClipboard();
    void drawRemoteSessionView(const UiRect& bounds, float alpha = 1.0f);
    void drawSettingsView(const UiRect& bounds, float alpha = 1.0f);
    void drawGlideSettings(float cx, float crx, float& cy);
    // One row of a settings group. "opening": its height is animated, so its content is clipped to it.
    struct SettingRow { float height; std::function<void(const UiRect&)> draw; bool opening = false; };
    void drawGroup(const std::string& title, const std::vector<SettingRow>& rows, float x, float rx, float& y);
    SettingRow switchRow(std::string id, std::string label, bool on, std::function<void()> act, std::string help, bool showHelp = false);
    SettingRow controlRow(std::string label, float controlW, std::function<void(const UiRect&)> control, std::string help = {});
    // A name, a line about the current value, and a button that opens a menu of values
    SettingRow pickRow(std::string label, std::string detail, std::string id, std::vector<MenuEntry> values);
    void drawMenuButton(const std::string& id, const UiRect& r, const std::string& name, std::function<void()> act);
    SettingRow actionRow(std::string label, std::string detail, std::vector<MenuEntry> buttons, std::optional<ui::Color> dot = std::nullopt, bool isPath = false);
    SettingRow askFirst(std::string label, std::string detail, MenuEntry button, std::string question, std::string loss, std::string yes);
    template <class F> void changeSettings(F change) {
        AppSettings s = identity_.settings();
        change(s);
        identity_.updateSettings(s);
    }
    void openSettingsPage(SettingsPage page);
    void drawSettingsGeneral(float x, float rx, float& y);
    void drawSettingsPictureSound(float x, float rx, float& y);
    void drawSettingsAccess(float x, float rx, float& y);
    void drawSettingsNetwork(float x, float rx, float& y);
    void drawSettingsAi(float x, float rx, float& y);
    void saveNetworkSettings();
    void saveWindowTitles();
    void commitDisplayName();                       // normalises displayNameEdit_ and saves it when it changed
    void setOwnPicture(const std::string& path);    // picks, normalises and stores the own picture, then tells peers
    std::string ownAvatarName() const;              // the username, else the computer name
    void drawFileTransferDrawer(const UiRect& bounds, float slideProgress);
    std::vector<std::string_view> wrapTerminalLine(std::string_view line, float room);
    void drawFileManagerDrawer(const UiRect& contentRect);
    void drawSyncDrawer(const UiRect& contentRect);
    void drawIncomingApprovalModal(float width, float height, float modalProgress);
    void drawRunTaskModal(float width, float height, float modalProgress);
    void drawFileBrowserActionModal(float width, float height, float modalProgress);
    void navigateFilePane(int pane, const std::string& path);
    void activateFilePaneEntry(int pane, int index);
    void openFilePaneEntry(int pane, int index);       // a folder opens, a file goes to the other desk
    void sendPaneFile(int pane);                       // 0 = upload, 1 = download: the selected file
    void refreshFilePane(int pane);
    void loadOpenPage();                               // asks the other desk for what the open panel page shows
    void focusFilePane(int pane);
    void forgetRemoteSide();                           // what the Explorer and the Task Manager show of the other desk
    uint64_t connectedDesk() const;                    // the one controlled from here, else the one controlling this one; 0 = none
    void followNotesDesk();
    void setNotes(const std::string& text);            // on screen, kept, and sent if that desk is connected
    void filePaneUp(int pane);
    bool explorerKey(uint16_t vk);                     // true: it was for the Explorer
    void openFileBrowserModal(int pane, int action);   // action: 0 = new folder, 1 = rename, 2 = delete
    void submitFileBrowserModal();
    void closeFileBrowserModal();
    void submitRunTask();
    void drawDynamicIslandToolbar(float width, float height);
    void drawClipboardTransferPill(float width, float height);
    void drawShortcutsModal(float width, float height, float modalProgress);
    void drawPortForwardModal(float width, float height, float modalProgress);
    void addForwardRule();
    void drawAddressBookModal(float width, float height, float modalProgress);
    void drawPairOfferModal(float width, float height, float modalProgress);
    void drawLinkConnectModal(float width, float height, float modalProgress);
    void drawFleetView(const UiRect& bounds, float alpha);
    void closeFleetGrid();   // disconnects every grid PC and drops the tile images
    void drawWhiteboardOverlay(const UiRect& canvasRect);
    void drawPerformanceHud(const UiRect& stageRect, float alpha);
    void drawUpdateRequiredModal(float width, float height, float modalProgress);
    void drawRebootConfirmModal(float width, float height, float modalProgress);
    void drawHwAccelRestartModal(float width, float height, float modalProgress);
    void drawAppIcon(const UiRect& r);
    void drawWelcomeCard(float width, float height, float progress);
    void answerWelcome(bool tour);
    // The lit opening and the box beside it: left, top, right and bottom of the one, left, top and height of the other
    using TourPlace = std::array<float, 7>;
    static UiRect tourOpening(const TourPlace& p) { return { p[0], p[1], p[2], p[3] }; }
    static UiRect tourBox(const TourPlace& p) { return { p[4], p[5], p[4] + kTourBoxW, p[5] + p[6] }; }
    static constexpr float kTourBoxW = 312.0f;
    void drawTour(float width, float height);
    void drawTourSample(const UiRect& bounds);
    void drawTourBox(const UiRect& box, int step, float alpha, float wordsAlpha, bool live);
    void closeHelp();
    void openGuide();
    void helpKey(uint16_t vk);
    void drawHelp(float width, float height, float progress);
    bool liveSession() const { return network_.viewerStats().state != ViewerConnectionState::Disconnected || sessionTabs_.tabCount() > 0; }
    bool offered(const HelpPlace& p) const;              // false: what it shows is not there on this system
    std::vector<const HelpPlace*> placesFor(const std::string& words) const;
    ActiveTab tabOf(const HelpPlace& p) const;            // the page "Show me" goes to
    const char* wouldEnd(const HelpPlace& p) const;       // what going there would cost, or null
    bool placeOpen() const { return tourStep_ >= 0 && helpPlace_ && !tourSample_; }   // a place whose control can be used
    void leavePlace();
    bool guiding() const { return showWelcome_ || tourStep_ >= 0; }   // the welcome card or the tour has the window to itself
    bool sessionRunning() const;                    // in either direction
    bool answerNeeded() const;
    bool guideMustWait() const;                     // a session, or something that needs an answer
    bool homeFree() const;   // Home, with no dialog, menu or panel open
    bool homeIdle() const;
    void drawAudioVolumePopup(float anchorX, float anchorY);
    int sliderPercent(const UiRect& track) const;
    void startVolumeDrag(std::function<void()> follow);
    void endVolumeDrag();
    void drawRecordingPlayerModal(float width, float height, float modalProgress);
    void drawToastBanner(float width, float height, float toastProgress);
    void drawRewindScrubberBar(const UiRect& stage);
    void drawOmnibarModal(float width, float height, float modalProgress);
    void triggerUpdateCheck(bool manual);

    // Primitive drawing & vector icon helpers
    void drawCardShadow(const UiRect& r, float radius, float intensity = 1.0f);
    void drawCardSurface(const UiRect& r, float radius, float alpha);
    void drawPulseDot(float cx, float cy, float baseRadius, ui::Color color, float alpha = 1.0f);
    void drawSparkline(const UiRect& r, const float* values, size_t count, float maxVal, ui::Color color, float alpha = 1.0f);
    void drawIconStar(float cx, float cy, float radius, ui::Color fill, ui::Color color, float strokeWidth = 1.5f);
    void drawIconClose(float cx, float cy, float halfSize, ui::Color color, float strokeWidth = 1.6f);
    void fillRoundRect(const UiRect& r, float radius, ui::Color color);
    void strokeRoundRect(const UiRect& r, float radius, ui::Color color, float strokeWidth = 1.0f);
    void drawText(const std::string& utf8, const UiRect& r, ui::FontRole font, ui::Color color,
                  ui::HAlign hAlign = ui::HAlign::Leading,
                  ui::VAlign vAlign = ui::VAlign::Center);
    void drawButton(const std::string& id, const UiRect& r, const std::string& label,
                    ui::Color bgColor, ui::Color hoverColor, ui::Color textColor,
                    float radius, std::function<void()> onClick, ui::FontRole font = ui::FontRole::BodyBold,
                    ui::Color hoverTextColor = ui::Color{0, 0, 0, -1.0f});
    // One icon, 16 DIPs across at scale 1, in two layers: a soft tint of the colour, and a thin line with round ends on it. strong: more tint, for what is chosen.
    void drawIcon(UiIcon icon, float cx, float cy, ui::Color color, float scale = 1.0f, bool strong = false);
    // A button that is only an icon; its name shows when the pointer rests on it. on = the feature is switched on
    void drawIconButton(const std::string& id, const UiRect& r, UiIcon icon, const std::string& name, bool on,
                        std::function<void()> onClick);
    UiRect getWidgetAnimRect(const std::string& id, const UiRect& r) const;
    void drawTextField(const std::string& id, FocusedField fieldType, const UiRect& r,
                       const std::string& value, const std::string& placeholder, bool maskPassword);
    void drawToggleSwitch(const std::string& id, const UiRect& r, bool checked,
                          const std::string& label, std::function<void()> onToggle,
                          const std::string& tooltip = "");
    // Loads the app icon from the shell into a canvas image once.
    void ensureAppIconImage();
    // Destroys the canvas image (if any) and clears the handle.
    void releaseImage(ui::ImageId& id);
    // A peer's picture in a circle, or its initial on the desk's colour. jpeg overrides the lookup (approval: the caller's
    // picture is not stored yet). Images are cached per desk and dropped when the engine's picture generation changes.
    void drawAvatar(float cx, float cy, float r, uint64_t deskId, const std::string& name, float alpha,
                    const std::vector<uint8_t>* jpeg = nullptr);
    std::unordered_map<uint64_t, ui::ImageId> avatarImages_;   // invalid id = no picture
    uint32_t                avatarGen_ = ~0u;
    // Own-picture swap: the old image stays under the new one for 150 ms
    ui::ImageId             ownPrevImg_;
    float                   ownFadeT_ = 1.0f;                  // 0..1; 1 = settled
    std::vector<uint8_t>    ownBytes_;                         // what the own avatar was last built from
    bool                    ownBytesKnown_ = false;
    std::vector<uint8_t>    avatarApprovalBytes_;              // what avatarImages_[kApprovalKey] was built from
    std::vector<uint8_t>    snapshotCallerPicture_;            // a snapshot's stand-in for the pending caller's picture

    // Two-Factor Authentication (TOTP) rendering
    void renderQrCodeDirect2D(
        const UiRect& rect,
        const std::vector<uint8_t>& matrix,
        int matrixSize,
        float alpha = 1.0f);
    void updateTotpQrMatrix();
    void drawTotpChallengeModal(float clientW, float clientH);
    void submitTotpCode();

    // Input & interaction handlers
    void onMouseWheel(int delta);
    void onCharInput(char16_t ch);
    void onKeyEvent(uint16_t vk, uint16_t scan, bool isDown, bool isExtended);

    // Actions
    void initiateConnection();
    void openSendFileDialog();
    void openPickFolderDialog(std::string& outPath);
    std::string keepTail(std::string path, float maxW);
    bool saveBgraSnapshotToBmp(const uint8_t* bgra, size_t bgraSize, int w, int h, const std::string& prefix, std::string& outFileName);
    void saveRemoteScreenshot();
    std::string fileTimeStamp() const;
    std::filesystem::path newReceivedFile(const std::string& prefix, const std::string& ext) const;
    float toastActionWidth() const;
    void refreshSystemServiceCache();
    void toggleScreenRecording();
    void sendChatFromInput();
    void showChatNotSent();
    void sendTerminalFromInput();
    void runTerminalCommand(const std::string& cmd);
    void stepTerminalHistory(bool older);
    void toggleChat();
    void toggleFullscreen();
    void toggleShortcutsModal();
    void openRecordingPlayer(const std::string& filePath = "");
    void closeRecordingPlayer();
    void switchToSessionTab(uint32_t tabId, bool force = false, bool silent = false);
    void retryTab(uint32_t tabId);
    void stepSessionTab(bool back);
    bool controllingRemote() const;
    void closeSessionTab(uint32_t tabId, bool quiet = false);   // quiet: no view switch or toast
    void hardResetViewerUiState();
    void showToast(const std::string& message, bool isError = false, uint32_t durationMs = 0);   // 0: 3 s, an error 5 s
    bool anyModalActive(bool besidesPlayer = false) const;
    bool mapCanvasPointToNormalized(float x, float y, float& outNormX, float& outNormY) const;
    std::string* activeFocusedTextBuffer();


    IdentityManager&        identity_;
    NetworkEngine&          network_;
    std::unique_ptr<NotificationManager> notificationMgr_;

    ui::ImageId            remoteBitmap_{};
    ui::ImageId            appIconBitmap_{};
    ui::Path                unitStar_;                 // unit-radius star, drawn scaled
    ui::Canvas*             canvas_ = nullptr;         // every screen draws through this (d2dCanvas_, or a recorder)
    ui::PlatformShell*      shell_ = nullptr;          // platform services the screens use
    ui::Color               brushColor_{};             // color for the next raw shape call
    int                     bitmapW_ = 0;
    int                     bitmapH_ = 0;


    // Interactive UI state
    ActiveTab               activeTab_ = ActiveTab::Dashboard;
    DrawerTab               drawerTab_ = DrawerTab::FilesAndClip;
    ScaleMode               scaleMode_ = ScaleMode::FitAspect;
    FocusedField            focusedField_ = FocusedField::RemoteId;
    bool                    showFileDrawer_ = false;
    bool                    remoteInputEnabled_ = true;
    bool                    showLocalPassword_ = false;
    bool                    isFullscreen_ = false;

    std::string             autoConnectTarget_;
    std::string             remoteIdInput_;
    std::string             remotePasswordInput_;
    std::string             localPasswordEdit_;
    std::string             relayServerEdit_;
    std::string             relayAuthKeyEdit_;
    std::string             stunServerEdit_;
    uint8_t                 relayModeEdit_ = 0;
    std::string             displayNameEdit_;
    bool                    displayNameWasFocused_ = false;   // blur detector: commit when focus leaves the field
    std::string             privacyBrandEdit_;
    std::string             privacyNoticeEdit_;
    std::string             chatInput_;
    int32_t                 chatScrollOffset_ = 0;
    std::string             clipSearchQuery_;
    int32_t                 clipHistoryScrollOffset_ = 0;

    // Interactive Remote Process Manager State
    std::string             processSearchQuery_;
    enum class ProcessSortColumn : uint8_t { Name = 0, Pid = 1, Memory = 2 };
    ProcessSortColumn       processSortColumn_ = ProcessSortColumn::Memory;
    bool                    processSortAsc_ = false;
    uint32_t                selectedProcessPid_ = 0;
    std::pair<uint32_t, std::string> endAsk_;   // the program whose "End ...?" is showing; its name too, as a PID is used again
    bool                    showRunTaskModal_ = false;
    float                   runTaskModalAnimT_ = 0.0f;
    float                   runTaskModalAnimVel_ = 0.0f;
    std::string             runTaskCommandInput_;
    std::string             runTaskWorkingDirInput_;

    // Dual-Pane Remote File Manager State
    FileBrowserPaneState    localFilePane_;
    FileBrowserPaneState    remoteFilePane_;
    int                     activeFilePane_ = 0; // 0 = local, 1 = remote
    std::string             fileBrowserInputLocalPath_;
    std::string             fileBrowserInputRemotePath_;
    std::string             fileBrowserNewDirName_;
    std::string             fileBrowserRenameName_;
    bool                    showFileBrowserNewDirModal_ = false;
    bool                    showFileBrowserRenameModal_ = false;
    bool                    showFileBrowserDeleteModal_ = false;
    float                   fileBrowserModalAnimT_ = 0.0f;
    float                   fileBrowserModalAnimVel_ = 0.0f;
    textinput::Utf16Assembler charAssembler_; // joins WM_CHAR surrogate pairs
    int                     fileBrowserModalPane_ = 0;        // pane the open action modal applies to
    int                     fileBrowserModalKind_ = 0;        // 0 = new folder, 1 = rename, 2 = delete; kept while the modal fades out
    std::string             fileBrowserModalTargetPath_;      // item being renamed or deleted
    std::string             fileBrowserModalTargetName_;
    int                     filePaneRows_ = 1;                // rows a pane has room for, as last drawn
    float                   filePaneSplitX_ = 0.0f;           // x between the two panes; routes the mouse wheel

    // Pending incoming request local permission checkboxes
    uint8_t                 modalPermissions_ = PERM_ALL;
    uint32_t                lastSeenUnreadChat_ = 0;

    // Remote video canvas cache
    uint64_t                displayedFrameSeq_ = 0;
    std::vector<uint8_t>    frameBufferBgra_;
    int                     frameBufferW_ = 0;
    int                     frameBufferH_ = 0;
    CursorState             remoteCursor_{};
    UiRect                  renderedCanvasRect_{};
    UiRect                  stageRect_{};

    // Hit-test regions & macOS Spring Physics Animation Engine state
    std::vector<ClickRegion>                        clickRegions_;
    std::unordered_map<std::string, WidgetAnimState> widgetAnims_;
    std::string             hoveredWidgetId_;
    std::string             pressedWidgetId_;
    bool                    hoveredIsTextInput_ = false;
    float                   mouseX_ = -1000.0f;
    float                   mouseY_ = -1000.0f;
    bool                    mouseInsideClient_ = false;
    bool                    trackingMouseLeave_ = false;
    bool                    mouseLeftDown_ = false;
    uint8_t                 remoteCanvasPressedMask_ = 0;
    bool                    whiteboardStrokeActive_ = false;
    uint64_t                lastMouseSendTick_ = 0;

    // High-precision timing & second-order spring states (pos + velocity)
    float                   lastDt_ = 0.016f;
    bool                    inlineAnimActive_ = false;
    float                   animTimeSec_ = 0.0f;

    float                   tabEnterStaggerT_ = 1.0f;
    float                   tabEnterStaggerVel_ = 0.0f;

    // Rail page indicator (its top edge springs between items)
    UiRect                  sideListRect_{};
    float                   sideScroll_ = 0.0f;
    float                   sideMaxScroll_ = 0.0f;
    float                   sideShown_ = 0.0f;   // how much of the sidebar is on screen
    bool                    sideOpen_ = false;                  // opened over a session
    float                   sessTabScroll_ = 0.0f;
    bool                    deskPopover_ = false;      // the This desk panel: copy, new code, password
    float                   deskPopoverT_ = 0.0f;
    float                   deskPopoverVel_ = 0.0f;
    bool                    userMenu_ = false;         // the menu of the user panel, bottom left
    float                   userMenuT_ = 0.0f;
    float                   userMenuVel_ = 0.0f;
    bool                    guestSeen_ = false;        // someone was on this desk in the last frame

    float                   themeAnimT_ = 0.0f;
    float                   themeAnimVel_ = 0.0f;
    // While light spreads or is sucked in, themeAnimT_ rests at dark, the theme outside the circle
    bool                    themeSpread_ = false;
    float                   themeSpreadT_ = 0.0f;      // the radius: 0 at the control, 1 at the farthest corner
    float                   themeSpreadVel_ = 0.0f;
    ui::Point               themeSpreadFrom_{};
    bool                    drawingAgain_ = false;     // the second drawing of a frame, inside the circle: takes no new pictures
    float                   drawerAnimT_ = 0.0f;
    float                   drawerAnimVel_ = 0.0f;
    float                   drawerWidth_ = 395.0f;
    float                   drawerWidthVel_ = 0.0f;
    float                   modalAnimT_ = 0.0f;
    float                   modalAnimVel_ = 0.0f;
    float                   toastAnimT_ = 0.0f;
    float                   toastAnimVel_ = 0.0f;
    float                   toastWidth_ = 280.0f;
    float                   toastWidthVel_ = 0.0f;
    std::vector<float>      transferProgSmooth_;      // one per row of the list
    int                     transferScroll_ = 0;      // rows above the first one shown

    // Toast notification
    std::string             toastText_;
    bool                    toastIsError_ = false;
    uint64_t                toastExpireTick_ = 0;
    struct ToastAction { std::string label; std::function<void()> run; };
    std::optional<ToastAction> toastAction_;          // the toast's button; set after showToast, which drops the last one

    // Fullscreen Dynamic Island Toolbar state
    float                   floatingToolbarY_ = -64.0f;
    float                   floatingToolbarVel_ = 0.0f;
    bool                    floatingToolbarPinned_ = false;
    float                   islandHalfW_ = 230.0f;             // half the full-screen bar's width, as last drawn
    bool                    showDisplayMenu_ = false;
    bool                    showAdminMenu_ = false;
    bool                    showQualityMenu_ = false;
    float                   displayMenuAnimT_ = 0.0f;
    float                   displayMenuAnimVel_ = 0.0f;
    float                   adminMenuAnimT_ = 0.0f;
    float                   adminMenuAnimVel_ = 0.0f;
    float                   qualityMenuAnimT_ = 0.0f;
    float                   qualityMenuAnimVel_ = 0.0f;
    float                   audioPopAnimT_ = 0.0f;
    float                   audioPopAnimVel_ = 0.0f;
    bool                    lastClipTransferActive_ = false;
    uint64_t                lastClipTransferBytes_ = 0;

    // Keyboard Shortcuts Sheet Modal state
    bool                    showShortcutsModal_ = false;
    float                   shortcutsModalAnimT_ = 0.0f;
    float                   shortcutsModalAnimVel_ = 0.0f;

    // Real-Time Performance & Diagnostics HUD Overlay state
    bool                    showPerformanceHud_ = false;
    float                   hudAnimT_ = 0.0f;
    float                   hudAnimVel_ = 0.0f;

    // Master Volume Popup state
    bool                    showAudioVolumePopup_ = false;

    // Remote Terminal UI state (v2.1.0)
    std::string             terminalInputText_;
    float                   terminalScrollOffset_ = 0.0f;   // in rows, from the newest
    float                   terminalCharW_ = 0.0f;
    std::unordered_map<uint32_t, float> terminalWideW_;      // widths of the characters that are not plain ASCII, by their bytes

    // Remote Hardware Diagnostics & Process Telemetry UI state (Feature 1)
    float                   diagnosticsScrollOffset_ = 0.0f;

    // Settings Tab vertical scroll & section state
    SettingsPage                 settingsPage_ = SettingsPage::General;
    std::string                  settingsAsk_;   // the button whose question is showing
    ActiveTab                    settingsBack_ = ActiveTab::Dashboard;   // where Settings was opened from
    std::string                  settingsJump_;                          // a block to scroll to once it is drawn
    std::optional<float>         settingsJumpY_;
    bool                         totpSetupOpen_ = false;
    std::vector<AudioDeviceDesc> cachedInputDevices_;
    std::vector<AudioDeviceDesc> cachedOutputDevices_;
    bool                         showAudioInputMenu_ = false;
    bool                         showAudioOutputMenu_ = false;
    float                        audioInputMenuAnimT_ = 0.0f;
    float                        audioInputMenuAnimVel_ = 0.0f;
    float                        audioOutputMenuAnimT_ = 0.0f;
    float                        audioOutputMenuAnimVel_ = 0.0f;
    bool                         pickOpen_ = false;   // the menu of a pickRow
    float                        pickAnimT_ = 0.0f;
    float                        pickAnimVel_ = 0.0f;
    std::string                  pickId_;
    UiRect                       pickAt_{};
    std::vector<MenuEntry>       pickValues_;
    float                        vuSmoothLevel_ = 0.0f;
    UiRect                       audioInputBtnRect_{};
    UiRect                       audioOutputBtnRect_{};
    float                   settingsScrollOffset_ = 0.0f;
    float                   settingsScrollTarget_ = 0.0f;
    float                   settingsScrollVel_ = 0.0f;
    float                   settingsMaxScroll_ = 0.0f;
    bool                    draggingSettingsScrollbar_ = false;
    float                   settingsScrollbarGrabOffset_ = 0.0f;
    UiRect                  settingsScrollTrackRect_{};
    UiRect                  settingsScrollThumbRect_{};

    // Horizontal HUD and Drawer Tabs smooth scroll state
    std::vector<MenuEntry>  sessMoreItems_;            // the session bar's More menu, as last drawn
    UiRect                  sessMoreBtnRect_{};
    UiRect                  sessAudioBtnRect_{};
    bool                    sessMore_ = false;
    float                   sessMoreAnimT_ = 0.0f;
    float                   sessMoreAnimVel_ = 0.0f;

    // Direct Canvas Drag-and-Drop File Drop UI state (Feature 2)
    bool                    canvasDropEffectActive_ = false;
    ui::Point               canvasDropPos_{ 0.0f, 0.0f };
    uint64_t                canvasDropTick_ = 0;
    int                     canvasDropCount_ = 0;

    // In-Session Screen Recording Subsystem (Feature 3)
    SessionRecorder         sessionRecorder_;

    // In-Session Session Recording Player & Transcoder
    bool                                    showRecordingPlayer_ = false;
    float                                   recordingPlayerModalAnimT_ = 0.0f;
    float                                   recordingPlayerModalAnimVel_ = 0.0f;
    std::unique_ptr<SessionRecordingPlayer> recordingPlayer_;
    ui::ImageId                            recordingPlayerBitmap_{};
    int                                     recordingPlayerBitmapW_ = 0;
    int                                     recordingPlayerBitmapH_ = 0;
    bool                                    draggingPlayerScrubber_ = false;
    uint32_t                                trimInFrame_ = 0;
    uint32_t                                trimOutFrame_ = 0;
    bool                                    hasTrimIn_ = false;
    bool                                    hasTrimOut_ = false;
    UiRect                                  playerScrubberTrackRect_{};

    // TCP Port Forwarding modal state (v2.1.0)
    bool                    showPortForwardModal_ = false;
    float                   portForwardModalAnimT_ = 0.0f;
    float                   portForwardModalAnimVel_ = 0.0f;
    std::string             forwardLocalPortEdit_ = "33890";
    std::string             forwardTargetPortEdit_ = "3389";
    std::string             forwardDescEdit_ = "Remote Desktop (RDP)";

    // Dashboard Address Book search & tag filtering (v2.1.0)
    std::string             dashboardFilterTag_ = "All";   // All, Favorites, Nearby or a tag
    std::vector<HomeRow>    homeRows_;
    std::vector<UiRect>     homeRowRects_;             // on screen, clipped to the list
    std::vector<float>      homeRowTops_;              // in list space, for keeping the selection in view
    UiRect                  homeListRect_{};
    int                     homeSel_ = -1;
    int                     homeLastClickRow_ = -1;
    uint64_t                homeLastClickTick_ = 0;
    float                   homeScroll_ = 0.0f;
    float                   homeMaxScroll_ = 0.0f;
    float                   homeIntroT_ = 0.0f;        // seconds since Home first showed, capped at 1
    bool                    homeGridSelect_ = false;   // the list picks paired desks for a "Group control" grid
    bool                    homeMenu_ = false;
    HomeRow                 homeMenuRow_;
    float                   homeMenuX_ = 0.0f;
    float                   homeMenuY_ = 0.0f;
    float                   homeMenuAnimT_ = 0.0f;
    float                   homeMenuAnimVel_ = 0.0f;
    bool                    homeMore_ = false;         // the "..." by the title
    UiRect                  homeMoreRect_{};
    float                   homeMoreAnimT_ = 0.0f;
    float                   homeMoreAnimVel_ = 0.0f;
    bool                    editingLocalPass_ = false;
    bool                    showAddressBookEditModal_ = false;
    float                   addressBookModalAnimT_ = 0.0f;
    float                   addressBookModalAnimVel_ = 0.0f;
    HomeRow                 editingDesk_;              // as it was when the dialog opened
    std::string             editAliasInput_;
    std::string             editTagInput_;
    std::string             editNotesInput_;

    // Asks before a link or shortcut opened while the app runs connects anywhere
    bool                    showLinkConnectModal_ = false;
    float                   linkConnectModalAnimT_ = 0.0f;
    float                   linkConnectModalAnimVel_ = 0.0f;
    std::string             linkConnectId_;
    uint64_t                linkConnectShownMs_ = 0;   // 0 until the question is first drawn

    // Pairing offer: asked once per connection (pairOfferShown_), "Not now" closes it until the next connection
    bool                    showPairOfferModal_ = false;
    float                   pairOfferModalAnimT_ = 0.0f;
    float                   pairOfferModalAnimVel_ = 0.0f;
    bool                    pairOfferShown_ = false;
    std::string             pairOfferName_;
    PairingRequestState     prevPairingState_ = PairingRequestState::Idle;

    // The privacy screen: what was last said about it, and a request the host has not answered yet
    bool                    privacyShown_ = false;
    uint64_t                privacyAskedMs_ = 0;   // 0: nothing asked
    uint32_t                privacyAnswersAtAsk_ = 0;

    // "Group control": Home's grid select, then the grid (ActiveTab::Fleet). Keys go to every PC while
    // fleetTypeAll_, else to fleetFocused_; the mouse only ever goes to the tile it is over.
    FleetManager            fleet_;
    uint64_t                glidePickedDesk_ = 0;      // paired PC picked in Settings > Glide, waiting for an edge click
    // Glide: the paired PC whose session tab this window shows full screen after a push off a screen edge.
    struct GlideState { uint64_t deskId = 0; GlideEdge edge = GlideEdge::Off; uint32_t tabId = 0;
                        bool inside = false; uint64_t homeSinceMs = 0; ui::WindowPresence prevPresence{}; float along = 0.5f;
                        bool seenShown = false;   // the shell has reported the glide window shown at least once
                        ui::Rect monitor{}; };     // the monitor the glide window fills: its home edge is where the cursor goes home
    std::optional<GlideState> glide_;
    GlideDwell              glideDwell_;
    GlideHome               glideHome_;
    std::map<uint64_t, uint64_t> glideOfflineNotifiedMs_;   // desk ID -> when "offline" was last said
    float                   glideSlideT_ = 1.0f;       // 0 -> 1: the session view slides in from the pushed edge
    float                   glideSlideVel_ = 0.0f;
    void glideTick(uint64_t nowMs, const ViewerSessionStats& viewer, bool hosting);   // called from onTick()
    void glideHomeNow(uint64_t nowMs, const std::string& toast = "");
    void glideOut(GlideEdge edge, ui::Point cursor, uint64_t nowMs);
    std::vector<uint64_t>   fleetPicked_;              // desk IDs ticked in grid select
    bool                    fleetTypeAll_ = false;
    uint64_t                fleetFocused_ = 0;
    uint64_t                fleetPressedDesk_ = 0;     // the tile a mouse button went down on, for its release
    uint64_t                fleetOpenDesk_ = 0;        // a tile's Open waiting for its host to free the session
    uint64_t                fleetOpenAtMs_ = 0;
    bool                    fleetKeepOnLeave_ = false; // leaving Fleet through Open keeps the other PCs connected
    struct FleetTileImage {
        ui::ImageId image{};
        int imageW = 0, imageH = 0;            // size of image
        uint64_t seq = 0;                      // the last frame copied from the PC
        std::vector<uint8_t> bgra;
        int w = 0, h = 0;
        CursorState cursor{};
    };
    std::unordered_map<uint64_t, FleetTileImage> fleetImages_;
    std::vector<uint64_t>   fleetTileIds_;             // the grid as last drawn, for mouse and drop hit tests
    std::vector<UiRect>     fleetTileRects_;
    std::vector<UiRect>     fleetFrameRects_;          // where each tile's screen is drawn; clicks map to it
    std::function<void(std::vector<FleetTileStatus>&)> snapshotFleetTiles_;   // a snapshot state's stand-in details

    // Whiteboard & Screen Annotation UI state (v2.1.0)
    bool                    whiteboardActive_ = false;
    WhiteboardTool          whiteboardTool_ = WhiteboardTool::Pen;
    uint32_t                whiteboardColor_ = 0xFFFF3B30; // Red
    float                   whiteboardThickness_ = 3.5f;

    ViewerConnectionState   prevViewerState_ = ViewerConnectionState::Disconnected;
    bool                    prevHostActive_ = false;
    std::string             prevViewerHostname_;
    std::string             prevHostClientName_;
    std::unordered_set<uint32_t> notifiedCompletedTransferIds_;
    bool                    prevHasPendingIncoming_ = false;

    // The welcome card
    bool                    showWelcome_ = false;
    float                   welcomeAnimT_ = 0.0f;
    float                   welcomeAnimVel_ = 0.0f;
    uint16_t                shortcutHeld_ = 0;         // Ctrl+Alt+S or C, until the letter goes up
    uint16_t                guideKeyHeld_ = 0;         // the Enter or Esc that answered it must not reach the page under it

    // The tour
    int                     tourStep_ = -1;            // -1: not running
    bool                    tourSample_ = false;       // a made-up session is drawn; activeTab_ stays off RemoteSession, so nothing is sent
    int                     tourDrawn_ = 0;            // the step on screen, also while the tour fades away
    int                     tourBefore_ = 0;           // the step it came from, fading out with reduced motion
    float                   tourAnimT_ = 0.0f;
    float                   tourAnimVel_ = 0.0f;
    float                   tourStepT_ = 1.0f;         // the words of the new step fading in
    float                   tourStepVel_ = 0.0f;
    TourPlace               tourPos_{}, tourVel_{}, tourPosBefore_{};
    float                   tourW_ = 0.0f, tourH_ = 0.0f;   // the window it was placed in; 0: not placed yet
    struct {                                           // where the user was
        ActiveTab tab = ActiveTab::Dashboard, settingsBack = ActiveTab::Dashboard;
        SettingsPage page = SettingsPage::General;
        FocusedField focus = FocusedField::None;
        float settingsScroll = 0.0f, sideScroll = 0.0f;
        bool drawer = false, gridSelect = false, panelOpen = false;
    } tourReturn_;

    // The AI helper
    std::unique_ptr<ai::AiService> ai_;
    void tickAi();                                       // from onTick
    void onAiUpdate(const ai::AiUpdate& u);              // a piece of an answer, for the talk it names
    bool aiPageOpen() const { return ai_ && activeTab_ == ActiveTab::Settings && settingsPage_ == SettingsPage::AiHelper; }
    void holdClipboard(bool hold);
    void keepOffClipboard(const std::string& text);      // this text is never sent
    static bool takeOffClipboard(const std::string& text);   // false: it may still be there
    void aiKeyChar(char16_t ch);                         // the key box: only a paste gets in, and nothing out
    void pasteAiKey();
    void testAiKey();
    void forgetAiKey();                                  // the one in the box, and what was said about it
    void showAiMaker(ai::Maker maker);
    bool askBeforeReplaceAi(ai::Maker targetMaker, std::optional<ai::Way> targetWay, std::function<void()> go);
    void drawAiSwitchModal(float width, float height);
    void drawAiVisitCard(float width, float height);
    SettingRow aiModelRow(std::string ai::AiChoice::* mine);
    void startChatGpt(bool another);                     // app_ui_ai_account.cpp
    void openPlanUsage();
    SettingRow aiLinesRow(std::vector<std::pair<std::string, ui::Color>> lines, float width);
    void drawChatGptAccount(float x, float rx, float& y);
    void drawClaudeCode(float x, float rx, float& y);
    bool planWindowOpen() const;                         // "You're using your ChatGPT plan", once
    void closePlanWindow();
    void drawPlanWindow(float width, float height);
    ai::Secret              aiKey_;                      // pasted; stays until it was accepted, because a maker shows a key once
    ai::Maker               aiShown_ = ai::Maker::OpenAI;   // the maker on the page; the one in use once it has a key
    bool                    aiEurope_ = false;           // for the key in the box, else for the one that is saved
    bool                    aiTesting_ = false;          // the key in the box is being tested
    bool                    aiWorking_ = false;          // the service was at work for this maker at the last tick
    bool                    aiPasted_ = false;           // and was not tested yet: what is said about its paste stays
    bool                    aiAccepted_ = false;         // it was, since the page or its maker was opened
    bool                    aiListed_ = false;           // the models were asked for since their menu was opened
    bool                    aiListSaid_[2] = {};         // by maker: what the service says is about that, not about a key
    std::string             aiKeyNote_;                  // about the last paste
    bool                    aiKeyNoteBad_ = false;
    std::string             aiKeyHash_;                  // SHA-256 of the last key that was on the clipboard
    bool                    aiPageWasOpen_ = false;
    std::optional<ClipboardManager::Pause> aiClipHold_;  // while there is one, no copied text goes to or comes from any session
    uint64_t                aiClipLookMs_ = 0;
    int                     aiClipUnread_ = 0;           // looks in a row that found it busy
    bool                    aiVisitorHadInput_ = false;  // this visit: not paired, and may use mouse and keyboard
    bool                    aiVisitorHadFiles_ = false;  // this visit: not paired, and may send and get files
    bool                    aiVisitCard_ = false;
    bool                    aiVisitFilesOnly_ = false;   // what the card is about: nobody had mouse and keyboard
    struct AiSwitchAsk {
        std::string           words;
        std::function<void()> go;
        bool                  focusGo = false;   // Cancel has focus at first; Tab / Shift+Tab switch between Cancel and Go on
    };
    std::optional<AiSwitchAsk> aiSwitchAsk_;
    std::optional<std::pair<ai::Maker, std::optional<ai::Way>>> aiReplaceOk_;   // already confirmed for this target

    // Asking (app_ui_ask.cpp): a talk for each session tab, and one for Help. A talk is only ever found by its tab, so an
    // answer cannot show up in another session.
    enum class AskWhat : uint8_t { Part, Screen, Text };
    struct AskMark {
        UiRect               box{};                      // 0..1 of the WHOLE source picture
        std::string          note;                       // up to 200 bytes
        uint32_t             on = 0;                     // no of the picture it stood on when it went with a question
    };
    struct AskShot {                                     // a picture that goes, or went, with a question
        AskWhat              what = AskWhat::Text;       // Text: there is none
        UiRect               part{};                     // of the whole picture, 0..1
        ai::AiPicture        pic;
        std::vector<uint8_t> small;                      // BGRA, to show which picture it is; stays when pic is gone
        int                  smallW = 0, smallH = 0;
        std::vector<uint8_t> sample;                     // what the screen looked like there
        uint32_t             no = 0;
        bool                 black = false, changed = false;
        std::vector<UiRect>  hidden;                     // 0..1 of the WHOLE source picture, painted over in makePicture
        std::optional<AskMark> mark;                     // at most one marked spot; goes with the next question only
        std::shared_ptr<const std::vector<uint8_t>> sourceBgra;   // frozen whole frame to paint from; waiting questions share it
        int                  sourceW = 0, sourceH = 0;
        std::vector<uint8_t> large;                      // BGRA for the large view
        int                  largeW = 0, largeH = 0;
        bool chosen() const { return what == AskWhat::Part || !hidden.empty() || mark.has_value(); }   // by the person
        AskShot forTurn() const {
            AskShot s;
            s.what = what; s.part = part; s.pic = pic; s.small = small;
            s.smallW = smallW; s.smallH = smallH; s.sample = sample;
            s.no = no; s.black = black; s.changed = changed; s.hidden = hidden;
            return s;
        }
    };
    struct AskOwnPic {
        uint32_t             no = 0;
        bool                 reading = false;
        ai::AiPicture        pic;
        std::vector<uint8_t> small;
        int                  smallW = 0, smallH = 0;
        ai::AiFile           file{ ai::FileKind::Picture };   // not a picture: its name and what goes to the AI
        size_t               size = 0, chars = 0;             // of the file; of its text
        bool                 cut = false, keyOut = false;     // only the beginning of its text goes; a key was taken out
        bool picture() const { return file.kind == ai::FileKind::Picture; }
    };
    struct AskOwnRead {
        uint64_t talk = 0;
        uint32_t no = 0;
        bool     fromClipboard = false;
        std::shared_ptr<std::atomic<bool>> stop;         // the chip was taken away, the talk ended, or CppDesk closes
        std::future<std::pair<AskOwnPic, std::string>> done;
    };
    struct AskPoint {
        ai::AiPoint          point;
        UiRect               wholeNorm{};
        std::vector<uint8_t> sample;                     // askSample of wholeNorm at send time
        bool                 changed = false;
    };
    struct AskTurn {
        std::string question, message, details, answer;
        AskShot     shot;                                // the picture itself only of the newest one
        int         picW = 0, picH = 0;
        std::optional<std::pair<int, int>> mouse;        // in pixels of shot.pic
        std::vector<AskOwnPic> own;
        bool        unfinished = false;
        uint32_t    no = 0;                              // in its talk, from 1
        std::optional<AskPoint> point;                   // one place named by the AI, on this side only
        std::optional<ai::AiPoint> mark;                 // in pixels of shot.pic; next question only
        AskShot     back;                                // a marked picture, whole, until it is answered: it returns with the question
        ai::Maker   maker{};                             // who it was sent to
    };
    struct AskPending {                                  // a question waiting for its screen picture to be packed
        std::string question, message, details;
        bool        again = false;
        bool        keyOut = false;
        std::optional<ui::Point> mouseNorm;
        std::optional<AskMark> mark;
        AskShot     back;                                // the marked picture, for a question that comes back into the box
        std::vector<AskOwnPic> own;
        std::vector<uint8_t> frameBgra;                  // whole remote frame at send time, for point change check
        int         frameW = 0, frameH = 0;
        std::optional<ui::Point> from;                   // where its words stood: the bubble comes from there
    };
    struct AskQueued {                                   // a question waiting in the queue above the box
        std::string question, message, detailsText;
        bool        messageOpen = false, details = false, screenOn = false;
        AskShot     shot;                                // what was chosen or hidden when it was asked; else the whole screen is taken when it goes
        std::optional<AskMark> mark;
        std::vector<AskOwnPic> own;
        uint32_t    no = 0;                              // of its card, once it was drawn
        std::optional<ui::Point> from;                   // where the card's words stood
    };
    enum class AskFix : uint8_t { None, Settings, SignIn, Usage };
    struct AskTalk {
        uint64_t             number = 0;                 // for the service; never used twice
        std::vector<AskTurn> turns;
        bool                 running = false, stopping = false, summingUp = false;
        bool                 screenOn = true;            // in a session: the other screen goes along by itself until crossed off
        std::string          question, message;          // in the boxes
        AskShot              shot;                       // a chosen part or prepared picture
        AskShot              lastShot;                   // the last packed whole screen, for the small preview
        std::vector<AskOwnPic> own;                      // pictures from this PC attached to the draft
        std::string          ownSay;                     // why a picture or file was refused, or "At most 4 pictures."
        int                  ownTop = 0, ownRows = 0, ownShown = 0;   // the rows of attachments in the box, when they scroll
        UiRect               ownArea{};
        std::deque<AskQueued> queue;                     // up to 5 questions queued while an answer runs
        std::optional<AskQueued> sendNow;                // waiting for the running answer to stop, then goes at once
        bool                 queueFull = false;          // "The queue is full."
        bool                 held = false;               // the next question waits for the large picture to close
        std::vector<std::string> next;                   // up to 2 suggested next questions under the newest answer
        std::optional<ui::Point> lastMouseNorm;          // last place of the mouse over the remote picture (0..1)
        std::optional<AskPending> pendingSend;           // being packed off the UI thread before ask()
        bool                 picViewOpen = false;        // large view of the screen picture is open in the panel
        bool                 picHideMode = true;
        bool                 picMarkMode = false;
        std::vector<bool>    picUndoMark;                // true = Mark, false = Hide, in undo order
        bool                 picNewConfirm = false;      // asking before taking a new picture when something is hidden
        bool                 picDrag = false;
        UiRect               picViewRect{};
        ui::Point            picDragFrom{}, picDragTo{};
        bool                 messageOpen = false;        // its box is there
        bool                 details = false;
        std::string          detailsText;
        bool                 keyOut = false;             // a key was taken out of the text
        bool                 cut = false;                // what was pasted was too long
        bool                 joinCut = false;            // words put back into a box did not all fit
        bool                 saidReading = false;        // a send waited for a file that is still being read
        int                  dragSend = 0;               // Enter (1) or Ctrl+Enter (2) while a part was dragged: goes when that is let go
        bool                 noDetails = false;          // the other computer does not tell them
        std::string          say;                        // what went wrong last
        bool                 sayPlain = false;           // it is no fault: not in the colour of one
        AskFix               fix = AskFix::None;         // and what puts it right
        bool                 noteOpen = false;
        std::string          speechSay;                  // why it did not start; gone with the next key or click
        std::map<uint32_t, std::string> drafts;          // the session notes, by the number of their question
        uint32_t             noteOf = 0, asked = 0;
        uint64_t             sentMs = 0, sendFromMs = 0;  // when it was sent; before sendFromMs a press was meant for Stop
        float                scroll = 0.0f, maxScroll = 0.0f, viewTop = 0.0f, viewH = 0.0f;
        bool                 follow = true;              // keep the newest question at the top
        bool                 toEnd = false;              // the person went to the end: it stays in view while the answer grows
        uint32_t             shownPointTurn = 0;         // turn.no whose point is drawn over the remote screen; 0 = none
        std::vector<uint8_t> runningFrameBgra;           // whole remote frame while answering; cleared when done
        int                  runningFrameW = 0, runningFrameH = 0;
    };
    static bool askHeld(const AskTalk& t, const AskQueued& q);
    void closeAskPictureOnSend(AskTalk& t);
    static constexpr uint32_t kHelpTalk = UINT32_MAX;
    std::map<uint32_t, AskTalk> askTalks_;               // by session tab
    uint64_t                askNumbers_ = 0;
    uint32_t                askShots_ = 0;
    uint32_t                askPacks_ = 0;
    struct AskPrepared {
        AskShot shot;
        std::vector<ai::AiPicture> ownPics;              // shrunk own pictures, when fitPictures ran
    };
    struct AskMakingJob {
        uint64_t talk = 0;                               // the number of the talk it is for
        bool     forSend = false;                        // true: send pendingSend when done
        bool     cancelled = false;                      // superseded or stopped; kept until ready so nothing waits on the UI thread
        std::future<AskPrepared> done;
    };
    std::vector<AskMakingJob> askMakingJobs_;            // pictures being cut, packed, or shrunk
    std::function<void()>   askMakingHookForTest_;
    std::vector<AskOwnRead> askOwnReading_;              // own pictures being read off the UI thread
    std::map<uint32_t, std::pair<ui::ImageId, bool>> askImages_;   // the small pictures, by the number of their shot; bool: drawn in this frame
    ui::ImageId             askLargeImage_{};
    uint32_t                askLargeNo_ = 0;
    bool                    askLargeUsed_ = false;
    uint64_t                askLeftTalk_ = 0;          // whose large picture a send has just closed, and where it stood
    UiRect                  askLeftRect_{};
    enum class AskMenu : uint8_t { Maker, Disconnect, Plus, Model };
    AskMenu                 askMenu_ = AskMenu::Maker;
    UiRect                  askMenuAt_{};                // the button it belongs to
    bool                    askMenuOpen_ = false;
    float                   askMenuT_ = 0.0f, askMenuVel_ = 0.0f;
    uint64_t                askDownOf_ = 0;              // the talk the box is placed for; 0: none yet
    float                   askDownT_ = 0.0f, askDownVel_ = 0.0f, askMidTop_ = 0.0f;   // 0 in the middle, 1 at the bottom
    std::string             askTab_;                     // the control of the page that Tab has reached, when it is not a text box
    // Its motion is that of the talk on screen; another talk is simply there
    struct AskEase { float pos = 0.0f, vel = 0.0f; uint32_t frame = 0; };
    std::map<std::string, AskEase> askEases_;            // by what moves; dropped with the first frame that no longer asks for it
    uint32_t                askEaseFrame_ = 0;
    bool                    askFresh_ = true;            // this frame shows another talk than the last one
    // Steps the value towards to. One that was not there last frame comes from from, or is at to when the talk is fresh
    float askEase(const std::string& key, float to, float from, float omega, float eps = 0.004f);
    uint64_t                askMoving_ = 0;              // the talk whose newest question and answer are on their way
    uint32_t                askFlyNo_ = 0, askRevealNo_ = 0, askAfterNo_ = 0;   // turns: rising, being written out, getting its buttons
    ui::Point               askFlyFrom_{}, askWordsAt_{};   // where the rising words come from; where those in the box stand
    size_t                  askRevealOld_ = 0, askRevealNew_ = 0;   // bytes of the answer: there in full, fading in
    float                   askRevealT_ = 1.0f, askRevealRate_ = 0.0f;   // of the fade; bytes a second
    float                   askAfter_ = 0.0f;            // seconds since the answer was all there
    float                   askShift_ = 0.0f, askShiftVel_ = 0.0f;   // how far the talk is still drawn from where it belongs
    float                   askGreetTop_ = 0.0f, askRowsTop_ = 0.0f, askRowsH_ = 0.0f;   // the greeting, for while it fades
    // What comes and goes softly. fn draws at a fixed place and keeps what it needs, so that it can fade out when it is no more.
    // Never a picture: what was taken away is not drawn any more
    struct AskSoft { std::function<void()> draw; float a = 0.0f, vel = 0.0f; uint32_t frame = 0; };
    std::map<std::string, AskSoft> askSoft_;
    float askSoft(const std::string& key, std::function<void()> fn);   // how far it has come
    void  drawSoftGone();
    void  drawFaded(float a, bool pressable, const std::function<void()>& fn);
    uint32_t                askCards_ = 0;
    UiRect                  askThumb_{}, askPicArea_{};  // the small picture in the chip, and where the large view was
    std::string             askPageSig_;                 // which page is shown: another one fades in
    float                   askPageT_ = 1.0f;
    std::function<void()>   askOnTop_;                   // what is on its way over the box
    float drawAskQuestion(const AskTurn& a, const UiRect& view, float y, bool draw, ui::Point* words = nullptr);
    // fn draws; at p < 1 it is faded in and risen so far, and below half of it nothing in it acts
    void drawRising(float p, const std::function<void()>& fn);
    bool                    askDiag_ = false;            // the other computer was asked for its details
    bool                    askManager_ = false;         // the task manager was open at the last look
    uint64_t                askLookMs_ = 0;
    bool                    askChoosing_ = false;        // a part of the picture is being chosen: no input leaves this PC
    bool                    askDrag_ = false;
    bool                    askSwallowUp_ = false;       // the button was still down when choosing ended
    ui::Point               askFrom_{}, askTo_{};        // 0..1 on the picture
    AskTalk& askTalk(uint32_t key);
    AskTalk* sessionTalk();                              // of the tab in use; null without one
    uint32_t panelKey() const;
    AskTalk& panelTalk() { return askTalk(panelKey()); }
    bool askSet() const;                                 // there is somebody to ask
    bool askOver() const;                                // the panel is about a session that is over
    std::string askName() const;                         // of the computer in the tab in use
    void askIntoBox(std::string words);
    void askDetails(bool on);
    bool askTyping() const;
    bool askLocked() const;                              // somebody is connected to this PC: nothing of the talks is shown
    bool askEnded() const;                               // the session is over
    void sendAsk(uint32_t key, bool again = false);      // again: the last question once more, whatever is in the box
    void sumUpAsk(uint32_t key);
    void sendQueuedItem(uint32_t key, AskQueued q);
    void enqueueAsk(uint32_t key);
    void sendNowFromQueue(uint32_t key, size_t index);
    void sendNowFromBox(uint32_t key);
    void editQueuedItem(uint32_t key, size_t index);
    void drainQueueToBox(AskTalk& t);
    void finishSendAsk(uint32_t key, AskPending p, AskShot shot);
    void cancelPendingSend(AskTalk& t);
    void partBack(AskTalk& t, AskShot&& shot, bool marked = false);
    void askTakeShot(AskTalk& t, AskQueued& q);
    void hideInWaiting(AskTalk& t, const UiRect& box);
    void alsoHide(AskShot& shot, const std::vector<UiRect>& boxes);
    void paintAskShot(AskShot& shot);
    void markBack(AskTalk& t, AskShot&& shot, const std::optional<AskMark>& mark);
    void drawAskSpot(const UiRect& pic, const AskShot& s);
    bool askHasFrame() const;
    void sendTyped(uint32_t key);                        // Send, or Enter in the box
    void speakIntoBox();                                 // the microphone beside Send
    void startSpeaking();
    std::optional<UiRect> askCaret_;                // the text caret of the panel's focused box, in this frame
    bool speakDue_ = false;                         // the dictation starts after the next frame
    void stopAsk(uint32_t key);
    void dropTalk(uint32_t key);
    void takeBack(AskTalk& t);
    void askTick();
    void askPaste(std::string& into, const std::string& clip, size_t maxLen);
    bool askScroll(AskTalk& t, uint16_t vk);             // Page Up, Page Down, Home, End
    bool askKey(uint16_t vk);
    void askWheel(int delta);
    void takeAskPicture(AskWhat what, const UiRect& part);
    bool askMakingFor(uint64_t talk, bool forSend) const;
    void cancelAskMaking(uint64_t talk, bool forSend);
    void startAskMaking(uint64_t talk, bool forSend, std::future<AskPrepared> next);
    void openAskPicture();
    void rebuildAskShot(AskTalk& t);
    void refreshAskPicture(AskTalk& t);
    void drawAskPictureView(AskTalk& t, const UiRect& area, float open, bool leaving = false);
    bool askPictureMouse(MouseButtonId btn, bool down, float x, float y);
    bool askPictureMove(float x, float y);
    void askPictureMade();
    void openOwnPictureDialog();
    void addOwnPictureFile(uint32_t key, const std::string& path);
    void addOwnPictureClipboard(uint32_t key);
    static std::pair<AskOwnPic, std::string> readOwnFile(const std::string& path, uint32_t no, size_t maxPdf);
    void startOwnRead(AskTalk& t, AskOwnPic slot, bool fromClipboard, std::function<std::pair<AskOwnPic, std::string>()> read);
    void askOwnPictureRead();
    void drawAskFile(const AskOwnPic& o, const UiRect& r, bool cut, bool tip, bool crossed = false);
    const ui::ImageId* askSmallOwn(const AskOwnPic& o);
    void askTextOnly();
    std::vector<uint8_t> askSample(const UiRect& part) const;
    void startChoosing();
    void endChoosing();
    bool askMouse(MouseButtonId btn, bool down, float x, float y);   // true: taken
    void askMove(float x, float y);
    bool                    planCardOpen_ = false;       // clicked open on the Claude plan ring
    bool                    planCardDismissedHover_ = false; // dismissed via Esc or toggle while still hovering ring
    UiRect                  planRingRect_{};             // last drawn ring rect
    float                   planBoxTop_ = 0.0f;          // top of the message box, for card placement
    void drawProgressRing(float cx, float cy, float radius, float thickness, float percent, ui::Color arcColor);
    void drawPlanCard(const UiRect& panelRect, const ai::AiPlanUsage& plan);
    std::optional<UiRect>   lastPointOutline_;           // where the pointing outline was last drawn, for tests
    bool askPointTouchesHidden(const AskTalk& t, const AskTurn& turn, const UiRect& wholeNorm) const;
    bool askPointBlockedByUi() const;
    void acceptAskPoint(uint32_t key, AskTalk& t, AskTurn& last, const ai::AiPoint& rawPoint);
    void checkAskPointsChanged(AskTalk& t);
    void clearShownAskPoints();
    bool dismissAskPointOnEsc();
    void onRemoteCanvasClickForPoint(float normX, float normY);
    void drawAskPointOverlay();
    void drawAskPage(const UiRect& area);
    const AskShot* askLiveShot(uint32_t key);   // the small picture of the screen as it is now; null: none to show
    AskShot                 askLive_;
    std::tuple<uint32_t, bool, uint64_t, int, int> askLiveOf_{};   // tab, rewound, which picture, its size
    uint64_t                askLiveMs_ = 0;
    uint32_t                askLiveMade_ = 0;
    bool                    askLiveDue_ = false;       // a newer picture came too soon after the last one
    uint32_t                askChipPixel_ = 0;
    uint32_t                rewindShown_ = 0;          // counts the pictures taken out of the rewind buffer
    const ui::ImageId* askSmall(const AskShot& s);
    std::string askShotName(const AskShot& s) const;
    void openAskMenu(AskMenu menu, const UiRect& at);
    std::vector<MenuEntry> askMenuItems();
    std::string ai::AiChoice::* askModelField() const;   // the model of the maker and way in use
    void drawAskTalk(AskTalk& t, uint32_t key, const UiRect& view);
    // "Good to know": the reminder that grows out of the button that was pressed, once ever for Send and once for the microphone
    struct SendCard {
        bool      speech = false;
        uint32_t  key = 0;                      // whose button it belongs to; anything else closes it
        uint64_t  talk = 0;
        ai::Maker maker{};
        ai::Way   way{};
        std::function<void()> go;               // what agreeing does next
        float     t = 0.0f;                     // 0: still in the button, 1: whole
        bool      closing = false;
        uint64_t  wholeMs = 0;                  // since when it is whole
    };
    std::optional<SendCard> sendCard_;
    UiRect askSendRect_{}, askMicRect_{};       // last drawn, for the card
    void openSendCard(bool speech, uint32_t key, std::function<void()> go);
    bool sendCardFits();                        // still about what is on the panel
    void agreeSendCard();
    bool sendCardPressed();                     // Send or Enter once more, while the card is there
    void drawSendCard(const UiRect& panel);
    void drawAskBox(const std::string& id, FocusedField field, const UiRect& r, const std::string& value, const std::string& placeholder, bool bare = false);
    void drawAskChoosing();
    static const char* sentTo(ai::Maker maker);        // said at the chosen maker, before a key is there
    MenuEntry askFixButton(AskFix fix);                  // its id without the start
    void applyAskSnapshot(const std::string& name);
    std::string askFacts() const;

    // The Help panel, and the place it shows: a tour of one step
    bool                    showHelp_ = false;
    float                   helpAnimT_ = 0.0f;
    float                   helpAnimVel_ = 0.0f;
    std::string             helpQuery_;
    int                     helpSel_ = -1;             // the result Enter shows; one past the last is the guide, -1 nothing
    FocusedField            helpFocus_ = FocusedField::None;   // where the keyboard was
    std::string             helpHow_;                  // the words in its box
    const HelpPlace*        helpPlace_ = nullptr;      // null: the box belongs to the tour; kept while it fades away

    // Mandatory Auto-Updater state (v3.0.0)
    bool                    showUpdateRequiredModal_ = false;
    float                   updateModalAnimT_ = 0.0f;
    float                   updateModalAnimVel_ = 0.0f;
    bool                    isCheckingUpdates_ = false;
    bool                    recordingFailureReported_ = false;
    std::string             updateStatusText_ = std::string("Version v") + CPP_DESK_VERSION + " (up to date)";
    UpdateInfo              latestUpdateInfo_{};
    bool                    updateLockLifted_ = false;         // the required update could not be verified: no lock in this run
    float                   startupUpdateCheckTimer_ = 2.0f;
    bool                    startupCheckTriggered_ = false;

    // In-App Self-Updater Download State
    bool                    isDownloadingUpdate_ = false;
    float                   updatePillT_ = 0.0f;               // Home update pill fade-in, 0..1
    float                   updateDownloadProgress_ = 0.0f;
    uint64_t                updateDownloadedBytes_ = 0;
    uint64_t                updateTotalBytes_ = 0;
    double                  updateSpeedBps_ = 0.0;
    std::string             updateStatusMsg_;
    std::string             peerMismatchHostVer_;
    std::string             peerMismatchViewerVer_;
    bool                    showPeerMismatchModal_ = false;

    // Cross-thread callback delivery (drained on the UI thread in onTick)
    struct DownloadDoneBox {
        std::mutex mtx;
        bool alive = true;
        bool ready = false;
        bool ok = false;
        std::string message;
    };
    std::shared_ptr<DownloadDoneBox> downloadDoneBox_ = std::make_shared<DownloadDoneBox>();

    struct PendingPeerMismatch {
        bool pending = false;
        std::string hostVer;
        std::string viewerVer;
    };
    std::mutex               pendingNetEventsMutex_;
    PendingPeerMismatch      pendingPeerMismatch_;
    std::vector<std::string> pendingUpgradeNotices_;

    // Remote Reboot & Reconnect Modal (v3.2.0)
    bool                    showRebootConfirmModal_ = false;
    bool                    rebootSafeModeChoice_ = false;
    bool                    rebootIsEmergency_ = false;
    float                   rebootModalAnimT_ = 0.0f;
    float                   rebootModalAnimVel_ = 0.0f;

    // Hardware Acceleration Restart Prompt Modal
    bool                    showHwAccelRestartModal_ = false;
    bool                    pendingHwAccelChoice_ = true;
    float                   hwAccelModalAnimT_ = 0.0f;
    float                   hwAccelModalAnimVel_ = 0.0f;

    // Multi-Session Tabbed Management (Feature 6)
    SessionTabManager       sessionTabs_;
    uint32_t                dialedTabId_ = 0;   // the tab whose session network_ holds, or held last

    // Event-driven 60 FPS viewer frame presentation
    std::atomic<bool>       frameRedrawPending_{false};

    // Mouse Motion Coalescing & Tail Preservation
    void                    flushPendingMouseMove();
    float                   coalescedMouseNormX_ = 0.0f;
    float                   coalescedMouseNormY_ = 0.0f;
    bool                    hasPendingMouseMove_ = false;

    // Two-Factor Authentication (TOTP) UI state
    std::string             totpEnrollCodeEdit_;
    std::string             totpEnrollFeedback_;
    bool                    totpEnrollSuccess_ = false;
    std::vector<uint8_t>    totpQrMatrix_;
    int                     totpQrMatrixSize_ = 0;

    // Viewer TOTP Challenge Modal state
    bool                    showTotpModal_ = false;
    float                   totpModalAnimT_ = 0.0f;
    float                   totpModalAnimVel_ = 0.0f;
    std::string             totpModalInput_;
    std::string             totpModalError_;
    bool                    totpSent_ = false;         // the code in the box is on its way

    // Remote File Synchronization UI State
    std::string             syncLocalPathEdit_;
    std::string             syncRemotePathEdit_;
    SyncMode                syncSelectedMode_ = SyncMode::PushMirror;
    float                   syncDiffScrollOffset_ = 0.0f;
    bool                    syncMirrorPurgeChoice_ = false;

    // 60-Second In-Memory Session Rewind Scrubber
    SessionRewindBuffer     rewindBuffer_;
    bool                    showRewindScrubber_ = false;
    float                   rewindScrubberAnimT_ = 0.0f;
    float                   rewindScrubberAnimVel_ = 0.0f;
    int64_t                 rewindOffsetMs_ = 0;
    bool                    rewindFrozen_ = false;
    bool                    draggingRewindScrubber_ = false;
    std::function<void()>   volumeDrag_;               // sets the volume to where the pointer is, while a slider is held
    std::optional<int>      defaultVolumeEdit_;        // the default volume while its slider is held
    uint64_t                retryClickUntilMs_ = 0;    // until then a click on Cancel is the second half of a double click on Try again
    int                     volumeWheel_ = 0;          // wheel travel that is not a whole step yet
    UiRect                  rewindScrubberTrackRect_{};
    std::vector<uint8_t>    rewindCachedFrameBgra_;
    int                     rewindCachedW_ = 0;
    int                     rewindCachedH_ = 0;
    uint64_t                lastRewindPushTickMs_ = 0;
    std::future<void>       rewindPush_;   // after rewindBuffer_: going away waits for it
    void clearRewind();

    // Dual-Peer Collaborative Scratchpad UI
    std::string             scratchpadTextEdit_;
    uint64_t                notesDesk_ = 0;            // whose notes the panel shows: the desk connected now, else the last one

    // Spotlight Omnibar Command Palette UI
    bool                    showOmnibarModal_ = false;
    float                   omnibarModalAnimT_ = 0.0f;
    float                   omnibarModalAnimVel_ = 0.0f;
    std::string             omnibarQuery_;
    int                     omnibarSelectedIndex_ = 0;
    std::vector<OmnibarCommand> omnibarFiltered_;
    std::string             omnibarLastOutput_;
    int32_t                 omnibarLastExitCode_ = 0;
    bool                    omnibarHasOutput_ = false;

    // Privacy Cloak Settings UI
    std::string             privacyKeywordsEdit_;

    // Settings Hover Tooltips
    struct TooltipHitRegion { UiRect rect; std::string text, id; };   // shown while the control with this id is hovered
    std::vector<TooltipHitRegion> activeTooltips_;
    std::string             activeTooltipText_;
    UiRect                  activeTooltipTargetRect_{};
    float                   tooltipAnimT_ = 0.0f;
    float                   tooltipRestSec_ = 0.0f;   // how long the pointer has rested on the control
    float                   tooltipAnimVel_ = 0.0f;

    // Cached SystemService section state (avoid per-frame SCM RPC / Registry queries)
    bool                    systemServiceCacheValid_ = false;
    ui::ServiceState        cachedServiceState_ = ui::ServiceState::NotInstalled;
    bool                    cachedUriProtocolReg_ = false;
    uint64_t                lastSystemServicePollMs_ = 0;
};

} // namespace cppdesk
