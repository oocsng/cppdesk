#include "app_ui.hpp"
#include "tour.hpp"
#include "help_places.hpp"
#include "theme.hpp"
#include "../core/win_compat.hpp"
#include "vk_codes.hpp"
#include "glide.hpp"
#include "../capture/avatar_image.hpp"
#include "../capture/screen_capture.hpp"
#include "../core/profile.hpp"

#include <algorithm>
#include <ctime>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <utility>

namespace cppdesk {

namespace {

// The username part of a peer's wire name ("Jane \xC2\xB7 PC1" -> "Jane"); a plain hostname comes back unchanged.
std::string peerName(const std::string& wire) {
    const std::string n = profile::splitWireName(wire).name;
    return n.empty() ? profile::stripFormatting(wire) : n;
}

#pragma pack(push, 2)
struct BmpFileHeader {
    uint16_t bfType;
    uint32_t bfSize;
    uint16_t bfReserved1;
    uint16_t bfReserved2;
    uint32_t bfOffBits;
};
#pragma pack(pop)
struct BmpInfoHeader {
    uint32_t biSize;
    int32_t  biWidth;
    int32_t  biHeight;
    uint16_t biPlanes;
    uint16_t biBitCount;
    uint32_t biCompression;
    uint32_t biSizeImage;
    int32_t  biXPelsPerMeter;
    int32_t  biYPelsPerMeter;
    uint32_t biClrUsed;
    uint32_t biClrImportant;
};

// Reduced motion for the frame being drawn: the setting, or the OS when the setting follows it.
bool g_reduceMotion = false;

// Every UI spring runs under the app's motion rules (no overshoot, faster exits, reduced motion).
bool stepSpring(float& pos, float& vel, float target, float omega, float zeta, float dt, float eps = 0.0012f) {
    return cppdesk::UiPlatform::stepMotion(pos, vel, target, omega, zeta, dt, eps, g_reduceMotion);
}

bool stepExp(float& current, float target, float speed, float dt) {
    float diff = target - current;
    if (std::fabs(diff) <= 0.003f) {
        if (current != target) {
            current = target;
            return true;
        }
        return false;
    }
    float factor = 1.0f - std::exp(-speed * dt);
    current += diff * factor;
    return true;
}

// Local time as strftime writes it; empty when it cannot be told
std::string localTime(std::time_t at, const char* format) {
    std::tm st{};
#if defined(_WIN32)
    const bool tmOk = (localtime_s(&st, &at) == 0);
#else
    const bool tmOk = (localtime_r(&at, &st) != nullptr);
#endif
    char buf[96];
    return tmOk ? std::string(buf, std::strftime(buf, sizeof(buf), format, &st)) : std::string();
}

float smoothStepEase(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

// A picture still being packed would otherwise land in the next session's rewind
void AppUi::clearRewind() {
    if (rewindPush_.valid()) rewindPush_.wait();
    rewindBuffer_.clear();
}

void AppUi::hardResetViewerUiState() {
    frameBufferBgra_.clear();
    frameBufferBgra_.shrink_to_fit();
    frameBufferW_ = 0;
    frameBufferH_ = 0;
    displayedFrameSeq_ = 0;

    releaseImage(remoteBitmap_);
    bitmapW_ = 0;
    bitmapH_ = 0;

    clearRewind();
    rewindCachedFrameBgra_.clear();
    rewindCachedFrameBgra_.shrink_to_fit();
    rewindCachedW_ = 0;
    rewindCachedH_ = 0;
    rewindFrozen_ = false;
    rewindOffsetMs_ = 0;
    showRewindScrubber_ = false;
    remoteCanvasPressedMask_ = 0;
    whiteboardStrokeActive_ = false;
    forgetRemoteSide();

    // Drain any stale remote file/process responses so they never bleed into the next session
    if (network_.hasNewRemoteFileList()) (void)network_.latestRemoteFileList();
    if (network_.hasNewRemoteFileAction()) (void)network_.latestRemoteFileAction();
    if (network_.hasNewProcessLaunchResp()) (void)network_.latestProcessLaunchResp();
}

void AppUi::forgetRemoteSide() {
    remoteFilePane_ = {};
    fileBrowserInputRemotePath_.clear();
    if (fileBrowserModalPane_ == 1 && (showFileBrowserNewDirModal_ || showFileBrowserRenameModal_ || showFileBrowserDeleteModal_)) closeFileBrowserModal();
    network_.clearDiagnostics();
    selectedProcessPid_ = 0;
    endAsk_ = {};
}

uint64_t AppUi::connectedDesk() const {
    const auto viewer = network_.viewerStats();
    if (viewer.state == ViewerConnectionState::Connected || viewer.state == ViewerConnectionState::Reconnecting) return viewer.remoteDeskId;
    const auto host = network_.hostSessionStatus();
    return host.active ? host.viewerDeskId : 0;
}

void AppUi::followNotesDesk() {
    const uint64_t desk = connectedDesk();
    if (desk == 0 || desk == notesDesk_) return;
    notesDesk_ = desk;
    scratchpadTextEdit_ = network_.scratchpadManager(desk).getText();
    if (focusedField_ == FocusedField::ScratchpadText) focusedField_ = FocusedField::None;   // what is typed next was meant for the desk before
    shell_->invalidate();
}

void AppUi::setNotes(const std::string& text) {
    scratchpadTextEdit_ = text;
    network_.sendScratchpadText(notesDesk_, text);
}

void AppUi::switchTab(ActiveTab newTab) {
    if (activeTab_ == newTab) return;
    clearShownAskPoints();
    settingsAsk_.clear();
    if (newTab == ActiveTab::Settings) {
        settingsBack_ = activeTab_;
        if (panelOpen_ && besideWidth() < kSettingsBeside) closePanel();
    }
    if (activeTab_ == ActiveTab::Fleet) {
        // The grid lives only while it is on screen, except when a tile's Open hands one PC to a session tab
        if (fleetKeepOnLeave_ && fleet_.size() > 0) {
            fleet_.releaseModifiers(0);
            fleetPressedDesk_ = 0;
        } else {
            closeFleetGrid();
        }
    }
    if (activeTab_ == ActiveTab::Settings && newTab != ActiveTab::Settings) {
        network_.stopVoiceMonitor();
        systemServiceCacheValid_ = false;
        showAudioInputMenu_ = false;
        showAudioOutputMenu_ = false;
        pickOpen_ = false;
    }
    if (activeTab_ == ActiveTab::RemoteSession && newTab != ActiveTab::RemoteSession) {
        if (sessionRecorder_.isRecording()) {
            sessionRecorder_.stopRecording();
        }
        if (network_.isVoiceIntercomActive()) {
            network_.stopVoiceIntercom();
        }
        network_.sendReleaseAllModifiers();

        // Multi-Session: Preserve active tab framebuffer & settings
        if (!frameBufferBgra_.empty()) {
            sessionTabs_.cacheActiveTabFrame(frameBufferBgra_.data(), frameBufferW_, frameBufferH_, displayedFrameSeq_, remoteCursor_);
        }
        SessionTab* curTab = sessionTabs_.activeTab();
        if (curTab) {
            curTab->scaleMode = scaleMode_;
            curTab->remoteInputEnabled = remoteInputEnabled_;
        }
    }
    activeTab_ = newTab;
    homeMenu_ = false;
    homeMore_ = false;
    if (deskPopover_) closeDeskPopover();
    sessMore_ = false;
    tabEnterStaggerT_ = 0.0f;
    tabEnterStaggerVel_ = 0.0f;
    tooltipAnimT_ = 0.0f;
    tooltipAnimVel_ = 0.0f;
    activeTooltipText_.clear();
    if (newTab == ActiveTab::RemoteSession &&
        (sessionTabs_.tabCount() > 0 || network_.viewerStats().state != ViewerConnectionState::Disconnected)) {
        focusedField_ = FocusedField::RemoteCanvas;
        displayedFrameSeq_ = 0;
        network_.markViewerCanvasFullDirty();
        shell_->setFrameIntervalMs(16);
    } else {
        if (newTab == ActiveTab::Settings) {
            cachedInputDevices_ = VoiceIntercom::enumerateInputDevices();
            cachedOutputDevices_ = VoiceIntercom::enumerateOutputDevices();
        }
        shell_->setFrameIntervalMs(32);
        if (newTab == ActiveTab::Dashboard && focusedField_ == FocusedField::RemoteCanvas) {
            focusedField_ = FocusedField::RemoteId;
        }
    }
    shell_->invalidate();
}

bool AppUi::reduceMotionActive() const {
    const uint8_t mode = identity_.settings().reduceMotion;
    return mode == 1 || (mode == 0 && systemReducedMotion_);
}

bool AppUi::stepAnimations(float dt) {
    bool active = false;
    g_reduceMotion = reduceMotionActive();
    animTimeSec_ += dt;

    // 1. macOS Spring Viewport & Stagger Choreography
    if (stepSpring(tabEnterStaggerT_, tabEnterStaggerVel_, 1.0f, 22.0f, 0.78f, dt)) active = true;
    if (stepSpring(glideSlideT_, glideSlideVel_, 1.0f, theme::motion::panel.omega, theme::motion::panel.zeta, dt)) active = true;

    // 2. The menus and the This desk panel, and Home's one-time row cascade
    if (stepSpring(userMenuT_, userMenuVel_, userMenu_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    if (stepSpring(deskPopoverT_, deskPopoverVel_, deskPopover_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    if (stepSpring(homeMoreAnimT_, homeMoreAnimVel_, homeMore_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    if (stepSpring(homeMenuAnimT_, homeMenuAnimVel_, homeMenu_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    if (stepSpring(sessMoreAnimT_, sessMoreAnimVel_, sessMore_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    if (stepSpring(askMenuT_, askMenuVel_, askMenuOpen_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    if (ownFadeT_ < 1.0f) {
        ownFadeT_ = std::min(1.0f, ownFadeT_ + dt / 0.15f);
        if (ownFadeT_ >= 1.0f) releaseImage(ownPrevImg_);
        active = true;
    }
    if (homeIntroT_ < 1.0f) {
        homeIntroT_ = g_reduceMotion ? 1.0f : std::min(1.0f, homeIntroT_ + dt);
        active = true;
    }
    if (!(latestUpdateInfo_.success && latestUpdateInfo_.updateRequired)) {
        updatePillT_ = 0.0f;
    } else if (updatePillT_ < 1.0f && activeTab_ == ActiveTab::Dashboard) {
        updatePillT_ = std::min(1.0f, updatePillT_ + dt / 0.2f);
        active = true;
    }

    // 3. Smooth Light <-> Dark Mode Transition
    float wantTheme = identity_.settings().darkTheme ? 1.0f : 0.0f;
    if (themeSpread_) {   // light spreads from the control, and is sucked back into it when dark is wanted
        const float to = 1.0f - wantTheme;
        if (to == 1.0f || themeSpreadVel_ > 0.0f || g_reduceMotion) {   // a circle that is still growing is first turned around
            stepSpring(themeSpreadT_, themeSpreadVel_, to, theme::motion::themeBlend.omega, theme::motion::themeBlend.zeta, dt, 0.005f);
        } else {   // an even pull: starts gently, and is fastest where it ends
            constexpr float pull = 2.0f / (0.38f * 0.38f);   // 0.38 s from the farthest corner
            themeSpreadT_ += (themeSpreadVel_ - 0.5f * pull * dt) * dt;
            themeSpreadVel_ -= pull * dt;
            if (themeSpreadT_ <= 0.0f) themeSpreadT_ = themeSpreadVel_ = 0.0f;
        }
        if (themeSpreadT_ == to && themeSpreadVel_ == 0.0f) {
            themeSpread_ = false;
            themeAnimT_ = wantTheme;
        }
        active = true;
    } else if (UiPlatform::stepMotion(themeAnimT_, themeAnimVel_, wantTheme, theme::motion::themeBlend.omega, theme::motion::themeBlend.zeta, dt, 0.0012f, false)) active = true;

    // 4. Floating Side Sheet Drawer Spring
    float targetDrawer = showFileDrawer_ && !askChoosing_ ? 1.0f : 0.0f;
    if (stepSpring(drawerAnimT_, drawerAnimVel_, targetDrawer, theme::motion::drawer.omega, theme::motion::drawer.zeta, dt)) active = true;
    float targetDrawerW = (drawerTab_ == DrawerTab::FileManager) ? 580.0f : ((drawerTab_ == DrawerTab::Sync) ? 440.0f : 395.0f);
    if (stepSpring(drawerWidth_, drawerWidthVel_, targetDrawerW, 26.0f, 0.82f, dt)) active = true;

    // 5. Sheet Modal Spring (with subtle macOS pop overshoot)
    bool modalNow = network_.pendingIncomingRequest().active;
    float targetModal = modalNow ? 1.0f : 0.0f;
    if (stepSpring(modalAnimT_, modalAnimVel_, targetModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // Window dimensions for dynamic springs
    float winW = clientSizeDips().width;

    // 6. Dynamic Island / Capsule Toast Spring
    bool toastVisible = (!toastText_.empty() && shell_->nowMs() <= toastExpireTick_);
    float targetToast = toastVisible ? 1.0f : 0.0f;
    if (stepSpring(toastAnimT_, toastAnimVel_, targetToast, 28.0f, 0.72f, dt)) active = true;
    float estTextW = static_cast<float>(toastText_.size()) * 7.6f + 64.0f + toastActionWidth();
    float hiToast = std::max(220.0f, std::min(640.0f + toastActionWidth(), winW - 40.0f));
    float targetToastW = std::min(std::max(estTextW, 220.0f), hiToast);
    if (stepSpring(toastWidth_, toastWidthVel_, targetToastW, 30.0f, 0.75f, dt)) active = true;

    // Floating Toolbar Dropdown Spring Menus
    float targetDisplayMenu = showDisplayMenu_ ? 1.0f : 0.0f;
    if (stepSpring(displayMenuAnimT_, displayMenuAnimVel_, targetDisplayMenu, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    float targetAdminMenu = showAdminMenu_ ? 1.0f : 0.0f;
    if (stepSpring(adminMenuAnimT_, adminMenuAnimVel_, targetAdminMenu, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    float targetQualityMenu = showQualityMenu_ ? 1.0f : 0.0f;
    if (stepSpring(qualityMenuAnimT_, qualityMenuAnimVel_, targetQualityMenu, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    float targetAudioPop = showAudioVolumePopup_ ? 1.0f : 0.0f;
    if (stepSpring(audioPopAnimT_, audioPopAnimVel_, targetAudioPop, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    float targetAudioInputMenu = showAudioInputMenu_ ? 1.0f : 0.0f;
    if (stepSpring(audioInputMenuAnimT_, audioInputMenuAnimVel_, targetAudioInputMenu, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    float targetAudioOutputMenu = showAudioOutputMenu_ ? 1.0f : 0.0f;
    if (stepSpring(audioOutputMenuAnimT_, audioOutputMenuAnimVel_, targetAudioOutputMenu, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    if (stepSpring(pickAnimT_, pickAnimVel_, pickOpen_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;

    // 7. Fullscreen macOS Dynamic Island Floating Top Bar Spring
    float centerX = winW * 0.5f;
    bool inIslandX = std::fabs(mouseX_ - centerX) <= islandHalfW_ + 16.0f;
    bool islandHovered = (mouseInsideClient_ && inIslandX && (mouseY_ <= (floatingToolbarY_ + 54.0f) || (floatingToolbarY_ <= -50.0f && mouseY_ <= 24.0f)));
    bool islandDropdownOpen = (sessMore_ || showDisplayMenu_ || showAdminMenu_ || showQualityMenu_ || showAudioVolumePopup_ ||
                               displayMenuAnimT_ > 0.005f || adminMenuAnimT_ > 0.005f || qualityMenuAnimT_ > 0.005f || audioPopAnimT_ > 0.005f);
    float targetToolbarY = (isFullscreen_ && activeTab_ == ActiveTab::RemoteSession)
        ? ((floatingToolbarPinned_ || islandHovered || islandDropdownOpen) ? 14.0f : -64.0f)
        : -64.0f;
    if (stepSpring(floatingToolbarY_, floatingToolbarVel_, targetToolbarY, theme::motion::panel.omega, theme::motion::panel.zeta, dt)) active = true;

    // Rewind Scrubber Bar Spring
    float targetRewind = showRewindScrubber_ ? 1.0f : 0.0f;
    if (stepSpring(rewindScrubberAnimT_, rewindScrubberAnimVel_, targetRewind, theme::motion::panel.omega, theme::motion::panel.zeta, dt)) active = true;

    // 8. Keyboard Shortcuts Modal Spring
    float targetShortcuts = showShortcutsModal_ ? 1.0f : 0.0f;
    if (stepSpring(shortcutsModalAnimT_, shortcutsModalAnimVel_, targetShortcuts, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    if (stepSpring(helpAnimT_, helpAnimVel_, showHelp_ ? 1.0f : 0.0f, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 9. TCP Port Forwarding Manager Modal Spring
    float targetPortModal = showPortForwardModal_ ? 1.0f : 0.0f;
    if (stepSpring(portForwardModalAnimT_, portForwardModalAnimVel_, targetPortModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 10. Address Book Edit Modal Spring
    float targetABModal = showAddressBookEditModal_ ? 1.0f : 0.0f;
    if (stepSpring(addressBookModalAnimT_, addressBookModalAnimVel_, targetABModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    float targetPairOfferModal = showPairOfferModal_ ? 1.0f : 0.0f;
    if (stepSpring(pairOfferModalAnimT_, pairOfferModalAnimVel_, targetPairOfferModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    float targetLinkConnectModal = showLinkConnectModal_ ? 1.0f : 0.0f;
    if (stepSpring(linkConnectModalAnimT_, linkConnectModalAnimVel_, targetLinkConnectModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 11. Mandatory Update Modal Spring (v3.0.0)
    float targetUpdateModal = showUpdateRequiredModal_ ? 1.0f : 0.0f;
    if (stepSpring(updateModalAnimT_, updateModalAnimVel_, targetUpdateModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 12. Real-Time Performance HUD Overlay Spring
    float targetHud = showPerformanceHud_ ? 1.0f : 0.0f;
    if (stepSpring(hudAnimT_, hudAnimVel_, targetHud, theme::motion::panel.omega, theme::motion::panel.zeta, dt)) active = true;

    // 13. Remote Reboot & Reconnect Modal Spring
    float targetRebootModal = showRebootConfirmModal_ ? 1.0f : 0.0f;
    if (stepSpring(rebootModalAnimT_, rebootModalAnimVel_, targetRebootModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 14. Hardware Acceleration Restart Modal Spring
    float targetHwAccelModal = showHwAccelRestartModal_ ? 1.0f : 0.0f;
    if (stepSpring(hwAccelModalAnimT_, hwAccelModalAnimVel_, targetHwAccelModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // The welcome card and the tour: with reduced motion they still fade
    if (UiPlatform::stepMotion(tourAnimT_, tourAnimVel_, tourStep_ >= 0 ? 1.0f : 0.0f, theme::motion::panel.omega, theme::motion::panel.zeta, dt, 0.0012f, false)) active = true;
    if (UiPlatform::stepMotion(tourStepT_, tourStepVel_, 1.0f, theme::motion::panel.omega, theme::motion::panel.zeta, dt, 0.0012f, false)) active = true;
    if (UiPlatform::stepMotion(welcomeAnimT_, welcomeAnimVel_, showWelcome_ ? 1.0f : 0.0f, theme::motion::standard.omega, theme::motion::standard.zeta, dt, 0.0012f, false)) active = true;

    // 15. Session Recording Player Modal Spring
    float targetPlayerModal = showRecordingPlayer_ ? 1.0f : 0.0f;
    if (stepSpring(recordingPlayerModalAnimT_, recordingPlayerModalAnimVel_, targetPlayerModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 16. Viewer TOTP Challenge Modal Spring
    bool waitingTotp = network_.isWaitingForTotp();
    if (waitingTotp && !showTotpModal_) {
        showTotpModal_ = true;
        totpModalInput_.clear();
        const std::string status = network_.viewerStats().statusMessage;
        totpModalError_ = status.starts_with("Incorrect") ? status : "";
        totpSent_ = false;
        focusedField_ = FocusedField::TotpModalCode;
    } else if (!waitingTotp && showTotpModal_) {
        showTotpModal_ = false;
    } else if (waitingTotp && showTotpModal_) {
        const auto& vs = network_.viewerStats();
        if (totpSent_ && !vs.statusMessage.starts_with("Checking")) {   // asked again: the next try starts with an empty box
            totpSent_ = false;
            totpModalInput_.clear();
            totpModalError_ = vs.statusMessage.starts_with("Incorrect") ? vs.statusMessage : "";
        }
    }
    float targetTotpModal = showTotpModal_ ? 1.0f : 0.0f;
    if (stepSpring(totpModalAnimT_, totpModalAnimVel_, targetTotpModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 17. Spotlight Omnibar Command Palette Modal Spring
    float targetOmniModal = showOmnibarModal_ ? 1.0f : 0.0f;
    if (stepSpring(omnibarModalAnimT_, omnibarModalAnimVel_, targetOmniModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 18. Run Task Modal Spring
    float targetRunTaskModal = showRunTaskModal_ ? 1.0f : 0.0f;
    if (stepSpring(runTaskModalAnimT_, runTaskModalAnimVel_, targetRunTaskModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 19. File Browser Action Modals Spring
    bool anyFileModal = (showFileBrowserNewDirModal_ || showFileBrowserRenameModal_ || showFileBrowserDeleteModal_);
    float targetFileModal = anyFileModal ? 1.0f : 0.0f;
    if (stepSpring(fileBrowserModalAnimT_, fileBrowserModalAnimVel_, targetFileModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 20. Settings Tab Smooth Scroll Spring
    if (!draggingSettingsScrollbar_) {
        settingsScrollTarget_ = std::clamp(settingsScrollTarget_, 0.0f, settingsMaxScroll_);
        if (stepSpring(settingsScrollOffset_, settingsScrollVel_, settingsScrollTarget_, theme::motion::scroll.omega, theme::motion::scroll.zeta, dt, 0.15f)) {
            settingsScrollOffset_ = std::clamp(settingsScrollOffset_, 0.0f, settingsMaxScroll_);
            active = true;
        }
    }



    // Startup auto-update check timer (queries GitHub 2.0s after launch)
    if (!startupCheckTriggered_) {
        startupUpdateCheckTimer_ -= dt;
        if (startupUpdateCheckTimer_ <= 0.0f) {
            startupCheckTriggered_ = true;
            triggerUpdateCheck(false);
        } else {
            active = true;
        }
    }

    // 7. Per-widget macOS tactile hover & press springs (evict settled non-toggle entries)
    for (auto it = widgetAnims_.begin(); it != widgetAnims_.end(); ) {
        const std::string& id = it->first;
        WidgetAnimState& st = it->second;

        float wantHover = (id == hoveredWidgetId_) ? 1.0f : 0.0f;
        float wantPress = (mouseLeftDown_ && id == pressedWidgetId_ && id == hoveredWidgetId_) ? 1.0f : 0.0f;

        bool stActive = false;
        if (stepSpring(st.hoverT, st.hoverVel, wantHover, theme::motion::hover.omega, theme::motion::hover.zeta, dt)) stActive = true;
        if (stepSpring(st.pressT, st.pressVel, wantPress, theme::motion::press.omega, theme::motion::press.zeta, dt)) stActive = true;

        if (stActive) active = true;

        if (!stActive && !st.toggleInitialized &&
            id != hoveredWidgetId_ && id != pressedWidgetId_ &&
            std::fabs(st.hoverT) <= 0.001f && std::fabs(st.pressT) <= 0.001f &&
            std::fabs(st.focusT) <= 0.001f) {
            it = widgetAnims_.erase(it);
        } else {
            ++it;
        }
    }

    // A focused text box does not ask for continuous frames: the idle tick repaints it for the caret blink.
    // 8. Hover tooltip
    // The pointer has to rest for a moment first; once one name shows, the next control's name follows at once
    const auto tip = std::find_if(activeTooltips_.begin(), activeTooltips_.end(),
                                  [&](const TooltipHitRegion& tr) {   // no id: words beside a control, not a control
                                      return tr.id == hoveredWidgetId_ && (!tr.id.empty() || tr.rect.contains(mouseX_, mouseY_));
                                  });
    const bool overTip = tip != activeTooltips_.end() && !mouseLeftDown_;
    tooltipRestSec_ = overTip ? tooltipRestSec_ + dt : 0.0f;
    const bool hasTooltipHover = overTip && (tooltipRestSec_ >= 0.5f || tooltipAnimT_ > 0.05f);
    if (hasTooltipHover) {
        activeTooltipText_ = tip->text;
        activeTooltipTargetRect_ = tip->rect;
    } else if (overTip) {
        active = true;   // keep counting
    }
    float targetTooltip = hasTooltipHover ? 1.0f : 0.0f;
    if (stepSpring(tooltipAnimT_, tooltipAnimVel_, targetTooltip, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;
    if (!hasTooltipHover && tooltipAnimT_ <= 0.005f) {
        activeTooltipText_.clear();
    }

    return active;
}

void AppUi::drawCardShadow(const UiRect& r, float radius, float intensity) {
    if (!canvas_ || intensity <= 0.01f) return;
    // Stacked soft layers stand in for a blur; only things that float over the page cast one
    const float a = (0.016f + 0.030f * std::clamp(themeAnimT_, 0.0f, 1.0f)) * intensity;
    for (float s : { 14.0f, 10.0f, 7.0f, 4.0f, 2.0f, 0.5f }) {
        fillRoundRect(r.offset(0.0f, 1.0f + s * 0.5f).inflate(s, s), radius + s, rgba(0, 0, 0, a));
    }
}

void AppUi::drawCardSurface(const UiRect& r, float radius, float alpha) {
    drawCardShadow(r, radius, alpha);
    fillRoundRect(r, radius, withAlpha(COL_BG_CARD, alpha));
    strokeRoundRect(r, radius, withAlpha(COL_BORDER, alpha), 1.0f);
}

void AppUi::drawPulseDot(float cx, float cy, float baseRadius, ui::Color color, float alpha) {
    if (!canvas_ || alpha <= 0.01f) return;
    float wave = g_reduceMotion ? 0.5f : 0.5f + 0.5f * std::sin(animTimeSec_ * 2.8f);
    float haloRadius = baseRadius + 1.2f + 3.0f * wave;
    float haloAlpha = (0.24f - 0.16f * wave) * alpha;

    // Dual-ring breathing glow
    brushColor_ = withAlpha(color, haloAlpha * 0.5f);
    canvas_->fillEllipse((ui::Point{cx, cy}).x, (ui::Point{cx, cy}).y, haloRadius + 2.0f, haloRadius + 2.0f, brushColor_);

    brushColor_ = withAlpha(color, haloAlpha);
    canvas_->fillEllipse((ui::Point{cx, cy}).x, (ui::Point{cx, cy}).y, haloRadius, haloRadius, brushColor_);

    brushColor_ = withAlpha(color, alpha);
    canvas_->fillEllipse((ui::Point{cx, cy}).x, (ui::Point{cx, cy}).y, baseRadius, baseRadius, brushColor_);
}

void AppUi::drawSparkline(const UiRect& r, const float* values, size_t count, float maxVal, ui::Color color, float alpha) {
    if (!canvas_ || count < 2 || maxVal <= 0.001f) return;
    fillRoundRect(r, 4.0f, withAlpha(COL_HUD_TEXT, alpha * 0.10f));   // it sits on the dark stats card in both themes

    brushColor_ = withAlpha(color, alpha);
    float stepX = (r.width() - 6.0f) / static_cast<float>(count - 1);
    float innerH = r.height() - 6.0f;

    for (size_t i = 0; i + 1 < count; ++i) {
        float n0 = std::clamp(values[i] / maxVal, 0.0f, 1.0f);
        float n1 = std::clamp(values[i + 1] / maxVal, 0.0f, 1.0f);
        ui::Point p0 = ui::Point{r.left + 3.0f + i * stepX, r.bottom - 3.0f - n0 * innerH};
        ui::Point p1 = ui::Point{r.left + 3.0f + (i + 1) * stepX, r.bottom - 3.0f - n1 * innerH};
        canvas_->drawLine((p0).x, (p0).y, (p1).x, (p1).y, brushColor_, 1.5f);
    }
}

// A closed shape of straight lines between the points, with every corner rounded
ui::Path softShape(const std::vector<ui::Point>& pts, float radius) {
    ui::Path p;
    const size_t n = pts.size();
    for (size_t i = 0; i < n; ++i) {
        const ui::Point a = pts[(i + n - 1) % n], at = pts[i], b = pts[(i + 1) % n];
        const float la = std::hypot(a.x - at.x, a.y - at.y), lb = std::hypot(b.x - at.x, b.y - at.y);
        const ui::Point ua = { (a.x - at.x) / la, (a.y - at.y) / la }, ub = { (b.x - at.x) / lb, (b.y - at.y) / lb };
        const float half = std::tan(0.5f * std::acos(std::clamp(ua.x * ub.x + ua.y * ub.y, -1.0f, 1.0f)));
        const float d = std::min({ radius / half, la * 0.5f, lb * 0.5f });   // from the corner to where the arc begins
        if (i == 0) p.moveTo(at.x + ua.x * d, at.y + ua.y * d);
        else p.lineTo(at.x + ua.x * d, at.y + ua.y * d);
        p.arcTo(at.x + ub.x * d, at.y + ub.y * d, d * half, ua.y * ub.x - ua.x * ub.y > 0.0f, false);
    }
    p.close();
    return p;
}

void AppUi::drawIconStar(float cx, float cy, float radius, ui::Color fill, ui::Color color, float strokeWidth) {
    if (!canvas_) return;
    ui::Transform2D oldXform = canvas_->transform();
    canvas_->setTransform(ui::Transform2D::scale(radius, radius, 0.0f, 0.0f) *
                          ui::Transform2D::translation(cx, cy) *
                          oldXform);
    canvas_->fillPath(unitStar_, fill);
    float strokeThick = (radius > 0.001f) ? (strokeWidth / radius) : strokeWidth;
    canvas_->strokePath(unitStar_, color, strokeThick);
    canvas_->setTransform(oldXform);
}

void AppUi::drawIconClose(float cx, float cy, float halfSize, ui::Color color, float strokeWidth) {
    if (!canvas_) return;
    ui::Path p;
    p.moveTo(cx - halfSize, cy - halfSize);
    p.lineTo(cx + halfSize, cy + halfSize);
    p.moveTo(cx + halfSize, cy - halfSize);
    p.lineTo(cx - halfSize, cy + halfSize);
    canvas_->strokePath(p, color, strokeWidth);
}

void AppUi::releaseImage(ui::ImageId& id) {
    if (id.valid() && canvas_) canvas_->destroyImage(id);
    id = {};
}

void AppUi::drawAvatar(float cx, float cy, float r, uint64_t deskId, const std::string& name, float alpha,
                       const std::vector<uint8_t>* jpeg) {
    constexpr uint64_t kApprovalKey = ~0ull;
    const uint32_t gen = network_.peerPictureGeneration();   // also bumps when our own picture changes
    const bool own = !jpeg && deskId == identity_.deskId();
    if (gen != avatarGen_) {
        releaseImage(ownPrevImg_);
        ownFadeT_ = 1.0f;
        for (auto& [k, img] : avatarImages_) {
            if (k == identity_.deskId()) ownPrevImg_ = img;   // kept until the rebuilt own avatar is compared with it
            else releaseImage(img);
        }
        avatarImages_.clear();
        avatarGen_ = gen;
    }
    const uint64_t key = jpeg ? kApprovalKey : deskId;
    auto it = avatarImages_.find(key);
    if (jpeg && it != avatarImages_.end() && avatarApprovalBytes_ != *jpeg) {
        releaseImage(it->second);
        avatarImages_.erase(it);
        it = avatarImages_.end();
    }
    if (it == avatarImages_.end()) {
        std::vector<uint8_t> bytes;
        if (jpeg) {
            bytes = *jpeg;
            avatarApprovalBytes_ = bytes;
        } else if (deskId == identity_.deskId()) {
            std::ifstream f(identity_.ownPicturePath(), std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        } else {
            bytes = network_.peerPicture(deskId);   // already validated; once per generation, not per frame
        }
        ui::ImageId img;
        std::vector<uint8_t> bgra;
        int w = 0, h = 0;
        // Own file and the caller's bytes are checked here: decodeCircleBgra has no size cap of its own
        if (canvas_ && avatar::validateWireJpeg(bytes) && avatar::decodeCircleBgra(bytes, bgra, w, h)) {
            img = canvas_->createImage(w, h, false);
            canvas_->updateImage(img, bgra.data(), w * 4, ui::Rect{ 0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h) });
        }
        it = avatarImages_.emplace(key, img).first;
        if (own) {   // a changed picture crossfades from the old one (instant with reduced motion)
            if (ownBytesKnown_ && bytes != ownBytes_ && !g_reduceMotion) ownFadeT_ = 0.0f;
            else releaseImage(ownPrevImg_);
            ownBytes_ = bytes;
            ownBytesKnown_ = true;
        }
    }
    const bool fading = own && ownFadeT_ < 1.0f;
    const float inT = fading ? 1.0f - std::pow(1.0f - ownFadeT_, 3.0f) : 1.0f;   // ease-out
    // An initial on a colour picked from the desk ID, so a desk keeps its colour
    auto drawInitial = [&](float a) {
        static const ui::Color kAvatar[] = { rgba(160, 82, 45), rgba(46, 110, 96), rgba(84, 94, 140),
                                             rgba(136, 80, 118), rgba(112, 100, 52), rgba(96, 88, 80) };
        canvas_->fillEllipse(cx, cy, r, r, withAlpha(kAvatar[deskId % 6], a));
        const char first = name.empty() ? '?' : name[0];
        const unsigned char lead = static_cast<unsigned char>(first);
        const size_t len = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;   // the whole first UTF-8 character
        const std::string initial = lead < 0x80 ? std::string(1, static_cast<char>(std::toupper(lead))) : name.substr(0, std::min(len, name.size()));
        drawText(initial, { cx - r, cy - r, cx + r, cy + r }, r < 14.0f ? ui::FontRole::Small : ui::FontRole::BodyBold,
                 withAlpha(rgba(255, 255, 255), a), ui::HAlign::Center, ui::VAlign::Center);
    };
    if (fading) {   // what the new look fades in over
        if (ownPrevImg_.valid()) canvas_->drawImage(ownPrevImg_, { cx - r, cy - r, cx + r, cy + r }, alpha);
        else if (it->second.valid()) drawInitial(alpha);
    }
    if (it->second.valid()) {
        canvas_->drawImage(it->second, { cx - r, cy - r, cx + r, cy + r }, alpha * inT);
        return;
    }
    drawInitial(alpha * inT);
}

std::string AppUi::ownAvatarName() const {
    const std::string n = identity_.displayName();
    return n.empty() ? identity_.hostname() : n;
}

void AppUi::fillRoundRect(const UiRect& r, float radius, ui::Color color) {
    if (canvas_) canvas_->fillRoundRect(r, radius, color);
}

void AppUi::strokeRoundRect(const UiRect& r, float radius, ui::Color color, float strokeWidth) {
    if (canvas_) canvas_->strokeRoundRect(r, radius, color, strokeWidth);
}

void AppUi::drawText(
    const std::string& utf8,
    const UiRect& r,
    ui::FontRole font,
    ui::Color color,
    ui::HAlign hAlign,
    ui::VAlign vAlign)
{
    if (canvas_) canvas_->drawText(utf8, r, font, color, hAlign, vAlign);
}

static constexpr float kUserRowH = 56.0f;   // the user panel at the foot of the sidebar
static const char* const kCross = "\xC3\x97";   // a button with this label draws the close icon

void AppUi::drawButton(
    const std::string& id,
    const UiRect& r,
    const std::string& label,
    ui::Color bgColor,
    ui::Color hoverColor,
    ui::Color textColor,
    float radius,
    std::function<void()> onClick,
    ui::FontRole font,
    ui::Color hoverTextColor)
{
    // Hover changes colour only; a press shrinks to 97% and darkens a little
    const WidgetAnimState& anim = widgetAnims_[id];
    const float hT = std::clamp(anim.hoverT, 0.0f, 1.0f);
    const float pT = std::clamp(anim.pressT, 0.0f, 1.0f);
    const UiRect animRect = cppdesk::UiPlatform::computeSpringRect(r, anim.pressT);

    // A see-through button takes the hover colour's hue at once, so it fades in clean instead of through grey
    const ui::Color rest = bgColor.a <= 0.005f ? withAlpha(hoverColor, 0.0f) : bgColor;
    ui::Color bg = lerpColor(rest, hoverColor, hT);
    if (pT > 0.01f) bg = lerpColor(bg, rgba(0, 0, 0, bg.a), 0.10f * pT);
    if (bg.a > 0.005f) fillRoundRect(animRect, radius, bg);

    if (label == kCross) {
        drawIconClose(animRect.centerX(), animRect.centerY(), 4.0f, lerpColor(textColor, hoverTextColor.a >= 0.0f ? hoverTextColor : textColor, hT), 1.5f);
    } else if (!label.empty()) {
        drawText(label, animRect, font, lerpColor(textColor, hoverTextColor.a >= 0.0f ? hoverTextColor : textColor, hT),
                 ui::HAlign::Center, ui::VAlign::Center);
    }
    if (onClick) clickRegions_.push_back({ r, id, std::move(onClick), false });
}

void AppUi::drawIconButton(const std::string& id, const UiRect& r, UiIcon icon, const std::string& name, bool on,
                           std::function<void()> onClick) {
    const float hT = std::clamp(widgetAnims_[id].hoverT, 0.0f, 1.0f);
    drawButton(id, r, "", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, std::move(onClick));
    const UiRect ar = getWidgetAnimRect(id, r);
    drawIcon(icon, ar.centerX(), ar.centerY(), on ? COL_TEXT_ACCENT : lerpColor(COL_TEXT_SECONDARY, COL_TEXT_PRIMARY, hT),
             ar.height() / r.height(), on);
    activeTooltips_.push_back({ r, name, id });
}

void AppUi::drawBadge(const UiRect& button, ui::Color ground) {
    canvas_->fillEllipse(button.centerX() + 9.0f, button.centerY() - 8.0f, 5.0f, 5.0f, ground);
    canvas_->fillEllipse(button.centerX() + 9.0f, button.centerY() - 8.0f, 3.5f, 3.5f, COL_PRIMARY_ACCENT);
}

void AppUi::setDarkTheme(bool dark, const std::string& control) {
    const auto from = regionRect(control);
    if (from && !themeSpread_ && !reduceMotionActive() && !(canvas_ && canvas_->circleIsSlow()) && themeAnimT_ == (dark ? 0.0f : 1.0f)) {
        themeSpread_ = true;
        themeAnimT_ = 1.0f;
        themeSpreadT_ = dark ? 1.0f : 0.0f;
        themeSpreadVel_ = dark ? 0.0f : 0.5f * theme::motion::themeBlend.omega;   // spreading is fastest at the start, then only slower
        themeSpreadFrom_ = { from->centerX(), from->centerY() };
    }
    changeSettings([&](AppSettings& s) { s.darkTheme = dark; });
    applyWindowThemeAttribute();
}

// Light or dark, one click away on every page: the icon is what the click brings
void AppUi::drawThemeButton(float width) {
    const float own = buttonsBeside(), right = width - (own > 0.0f ? own + 4.0f : 10.0f);
    const UiRect r = { right - 32.0f, 6.0f, right, theme::barHeight - 6.0f };
    const bool dark = identity_.settings().darkTheme;
    drawButton("btn_theme", r, "", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this, dark]() { setDarkTheme(!dark, "btn_theme"); });
    const UiRect ar = getWidgetAnimRect("btn_theme", r);
    const float t = std::clamp(themeAnimT_, 0.0f, 1.0f), s = ar.height() / r.height();
    const ui::Color c = lerpColor(COL_TEXT_SECONDARY, COL_TEXT_PRIMARY, std::clamp(widgetAnims_["btn_theme"].hoverT, 0.0f, 1.0f));
    if (t < 0.99f) drawIcon(UiIcon::Moon, ar.centerX(), ar.centerY(), withAlpha(c, 1.0f - t), s * (1.0f - 0.3f * t));
    if (t > 0.01f) drawIcon(UiIcon::Sun, ar.centerX(), ar.centerY(), withAlpha(c, t), s * (0.7f + 0.3f * t));
    activeTooltips_.push_back({ r, dark ? "Switch to light theme" : "Switch to dark theme", "btn_theme" });
}

// Minimize, maximize and close, where the window has no title bar. Last on top, so they work under a dialog too.
// The clicks are the window's: see windowAreaAt.
void AppUi::drawWindowButtons(float width) {
    const float w = windowButtonsWidth() / 3.0f;
    if (w <= 0.0f) return;
    float x = width - 3.0f * w;
    auto button = [&](const char* id, ui::Color hover, ui::Color glyphHover) {
        const UiRect r = { x, 0.0f, x + w, theme::barHeight };
        x += w;
        const float hT = std::clamp(widgetAnims_[id].hoverT, 0.0f, 1.0f), pT = std::clamp(widgetAnims_[id].pressT, 0.0f, 1.0f);
        if (hT > 0.01f) fillRoundRect(r, 0.0f, withAlpha(hover, hover.a * hT * (1.0f - 0.25f * pT)));
        clickRegions_.push_back({ r, id, []() {}, false });
        return std::tuple{ r.centerX(), r.centerY(), lerpColor(COL_TEXT_PRIMARY, glyphHover, hT) };
    };
    {
        const auto [cx, cy, c] = button("win_min", COL_SEC_BTN_HV, COL_TEXT_PRIMARY);
        fillRoundRect({ cx - 5.0f, cy - 0.5f, cx + 5.0f, cy + 0.5f }, 0.0f, c);
    }
    {
        const auto [cx, cy, c] = button("win_max", COL_SEC_BTN_HV, COL_TEXT_PRIMARY);
        if (shell_->windowMaximized()) {   // two sheets: back to a window
            strokeRoundRect({ cx - 5.0f, cy - 3.0f, cx + 3.0f, cy + 5.0f }, 1.5f, c, 1.0f);
            ui::Path back;
            back.moveTo(cx - 2.0f, cy - 5.0f);
            back.lineTo(cx + 3.0f, cy - 5.0f);
            back.arcTo(cx + 5.0f, cy - 3.0f, 2.0f, true, false);
            back.lineTo(cx + 5.0f, cy + 2.0f);
            canvas_->strokePath(back, c, 1.0f);
        } else {
            strokeRoundRect({ cx - 5.0f, cy - 5.0f, cx + 5.0f, cy + 5.0f }, 1.5f, c, 1.0f);
        }
    }
    const auto [cx, cy, c] = button("win_close", rgba(196, 43, 28), rgba(255, 255, 255));
    canvas_->drawLine(cx - 5.0f, cy - 5.0f, cx + 5.0f, cy + 5.0f, c, 1.0f);
    canvas_->drawLine(cx + 5.0f, cy - 5.0f, cx - 5.0f, cy + 5.0f, c, 1.0f);
}

ui::WindowArea AppUi::windowAreaAt(float x, float y) const {
    if (isFullscreen_ || y < 0.0f || y >= theme::barHeight) return ui::WindowArea::Client;
    for (auto it = clickRegions_.rbegin(); it != clickRegions_.rend(); ++it) {
        if (!it->rect.contains(x, y)) continue;
        if (it->id == "win_min") return ui::WindowArea::Minimize;
        if (it->id == "win_max") return ui::WindowArea::Maximize;
        if (it->id == "win_close") return ui::WindowArea::Close;
        // The shade behind a dialog still drags the window; behind a menu it is there to close the menu
        const bool shade = it->id == "tour_scrim" || (anyModalActive() && it->rect.width() >= contentWidth() && it->rect.height() >= frameHeight_);
        return shade ? ui::WindowArea::Caption : ui::WindowArea::Client;
    }
    return ui::WindowArea::Caption;
}

UiRect AppUi::getWidgetAnimRect(const std::string& id, const UiRect& r) const {
    auto it = widgetAnims_.find(id);
    if (it == widgetAnims_.end()) return r;
    return cppdesk::UiPlatform::computeSpringRect(r, it->second.pressT);
}

void AppUi::drawTextField(
    const std::string& id,
    FocusedField fieldType,
    const UiRect& r,
    const std::string& value,
    const std::string& placeholder,
    bool maskPassword)
{
    WidgetAnimState& anim = widgetAnims_[id];
    const bool focused = (focusedField_ == fieldType);
    if (stepSpring(anim.focusT, anim.focusVel, focused ? 1.0f : 0.0f, theme::motion::hover.omega, theme::motion::hover.zeta, lastDt_)) {
        inlineAnimActive_ = true;
    }
    const float fT = std::clamp(anim.focusT, 0.0f, 1.0f);
    const float hT = std::clamp(anim.hoverT, 0.0f, 1.0f);

    // Rest: a flat fill. Focus: a soft ring outside and a thin accent line
    if (fT > 0.01f) fillRoundRect(r.inflate(3.0f * fT, 3.0f * fT), 8.0f + 3.0f * fT, withAlpha(COL_PRIMARY_ACCENT, 0.22f * fT));
    const bool onGroup = fieldType != FocusedField::RemoteId && fieldType != FocusedField::RemotePassword;   // on a card a flat field would vanish
    fillRoundRect(r, 8.0f, lerpColor(lerpColor(onGroup ? COL_BG_INPUT_FOCUS : COL_BG_INPUT, COL_SEC_BTN_HV, hT * 0.4f), COL_BG_INPUT_FOCUS, fT));
    if (onGroup) strokeRoundRect(r, 8.0f, withAlpha(COL_BORDER_ALT, 1.0f - fT), 1.0f);
    if (fT > 0.01f) strokeRoundRect(r, 8.0f, withAlpha(COL_BORDER_FOCUS, fT), 1.0f);

    const UiRect textR = { r.left + 12.0f, r.top + 2.0f, r.right - 12.0f, r.bottom - 2.0f };
    if (value.empty()) drawText(placeholder, { textR.left + (focused ? 3.0f : 0.0f), textR.top, textR.right, textR.bottom }, ui::FontRole::Body, COL_TEXT_MUTED, ui::HAlign::Leading);   // 2 past the caret
    if (!value.empty() || focused) {
        std::string display = value;
        if (maskPassword) {
            display.clear();
            for (size_t i = 0; i < value.size(); ++i) display += "\xE2\x80\xA2";
        }
        // Text wider than the field shows its beginning, and while typing its end
        const float textW = canvas_->measureTextWidth(display, ui::FontRole::Body);
        const UiRect shown = textW > textR.width() - 2.0f && !focused ? UiRect{ textR.left, textR.top, textR.left + textW + 2.0f, textR.bottom } : textW > textR.width() - 2.0f ? UiRect{ textR.right - textW - 2.0f, textR.top, textR.right, textR.bottom } : textR;
        canvas_->pushClip(ui::Rect{ textR.left - 1.0f, textR.top, textR.right, textR.bottom });
        if (!display.empty()) drawText(display, shown, ui::FontRole::Body, COL_TEXT_PRIMARY, ui::HAlign::Leading);
        if (focused) {   // the caret fades in and out instead of blinking
            const float caretX = shown.left + textW + (value.empty() ? -1.0f : 0.5f);
            const float caretA = std::clamp(0.5f + 1.2f * std::sin(animTimeSec_ * 5.8f), 0.0f, 1.0f);
            fillRoundRect({ caretX, r.centerY() - 8.0f, caretX + 1.5f, r.centerY() + 8.0f }, 0.75f, withAlpha(COL_PRIMARY_ACCENT, caretA));
        }
        canvas_->popClip();
    }

    clickRegions_.push_back({ r, id, [this, fieldType]() {
        focusedField_ = fieldType;
    }, true });
}

// A path that fits maxW in the Small font: the end stays, since it says which folder it is
std::string AppUi::keepTail(std::string path, float maxW) {
    if (canvas_->measureTextWidth(path, ui::FontRole::Small) <= maxW) return path;
    size_t cut = 0;
    std::string tail;
    do {
        cut += 1;
        while (cut < path.size() && (static_cast<unsigned char>(path[cut]) & 0xC0) == 0x80) ++cut; // whole UTF-8 chars
        tail = "..." + path.substr(cut);
    } while (cut < path.size() && canvas_->measureTextWidth(tail, ui::FontRole::Small) > maxW);
    return tail;
}

void AppUi::drawToggleSwitch(
    const std::string& id,
    const UiRect& r,
    bool checked,
    const std::string& label,
    std::function<void()> onToggle,
    const std::string& tooltip)
{
    WidgetAnimState& anim = widgetAnims_[id];
    const float target = checked ? 1.0f : 0.0f;
    if (!anim.toggleInitialized) {
        anim.toggleT = target;
        anim.toggleVel = 0.0f;
        anim.toggleInitialized = true;
    } else if (stepSpring(anim.toggleT, anim.toggleVel, target, theme::motion::toggle.omega, theme::motion::toggle.zeta, lastDt_)) {
        inlineAnimActive_ = true;
    }
    const float t = std::clamp(anim.toggleT, 0.0f, 1.0f);
    const float pT = std::clamp(anim.pressT, 0.0f, 1.0f);

    // Label on the left, switch on the right; the whole row is the target
    const float swW = 38.0f, swH = 22.0f, pad = 2.0f;
    const float swTop = r.top + (r.height() - swH) * 0.5f;
    const UiRect pill = { r.right - swW, swTop, r.right, swTop + swH };
    drawText(label, { r.left, r.top, pill.left - 12.0f, r.bottom }, ui::FontRole::Body, COL_TEXT_PRIMARY, ui::HAlign::Leading);

    fillRoundRect(pill, swH * 0.5f, lerpColor(lerpColor(rgba(218, 218, 222), rgba(78, 78, 84), themeAnimT_), COL_PRIMARY_ACCENT, t));

    // The knob glides between its ends, longer while it is pressed or halfway, and never leaves the track
    const float knob = swH - 2.0f * pad;
    const float stretch = 3.0f * pT + 2.2f * 4.0f * t * (1.0f - t);
    const float left = pill.left + pad + (swW - 2.0f * pad - knob - stretch) * t;
    const UiRect k = { left, swTop + pad, left + knob + stretch, swTop + pad + knob };
    fillRoundRect(k.offset(0.0f, 1.0f), knob * 0.5f, rgba(0, 0, 0, 0.16f));
    fillRoundRect(k, knob * 0.5f, rgba(255, 255, 255));

    if (onToggle) clickRegions_.push_back({ r, id, std::move(onToggle), false });
    if (!tooltip.empty()) activeTooltips_.push_back({ r, tooltip, id });
}

void AppUi::drawFrame(float frameWidth, float height) {
    const float width = contentWidth();
    clickRegions_.clear();
    lastPointOutline_.reset();
    const bool placing = tourStep_ >= 0 && helpPlace_;   // a place may be in a session
    if (guiding() && (placing ? answerNeeded() : guideMustWait())) {   // off at once; the card comes back when Home is idle
        showWelcome_ = false;
        endTour();
        welcomeAnimT_ = welcomeAnimVel_ = tourAnimT_ = tourAnimVel_ = 0.0f;
    }
    if (showHelp_ && answerNeeded()) {
        closeHelp();
        helpAnimT_ = helpAnimVel_ = 0.0f;
    }
    // Blur saves the name: focus moved on, or the page was left with the field still focused
    const bool nameFocused = focusedField_ == FocusedField::DisplayName && activeTab_ == ActiveTab::Settings &&
                             settingsPage_ == SettingsPage::General;
    if (displayNameWasFocused_ && !nameFocused) {
        commitDisplayName();
        if (focusedField_ == FocusedField::DisplayName) focusedField_ = FocusedField::None;
    }
    displayNameWasFocused_ = nameFocused;

    // A session takes the whole window: the sidebar slides away, and comes back over the picture when asked
    const bool hasSession = network_.viewerStats().state != ViewerConnectionState::Disconnected || sessionTabs_.tabCount() > 0;
    const bool inSession = (hasSession && activeTab_ == ActiveTab::RemoteSession) || tourSample_;
    const float topOffset = inSession ? 0.0f : theme::barHeight;   // a session's own bar is the top of the window
    if (!inSession) sessMore_ = showDisplayMenu_ = showAdminMenu_ = showQualityMenu_ = showAudioVolumePopup_ = false;
    if (!inSession && sideOpen_) {   // the page under an open sidebar changed: it is simply there now
        sideOpen_ = false;
        widgetAnims_["side_page"].toggleT = theme::sidebarWidth;
        widgetAnims_["side_over"].toggleT = 0.0f;
    }
    // Who is on this desk, and the way to end it, must not start out hidden
    const bool guest = someoneOnThisDesk();
    if (guest && !guestSeen_ && identity_.settings().sidebarCollapsed) changeSettings([](AppSettings& s) { s.sidebarCollapsed = false; });
    guestSeen_ = guest;
    const bool tight = panelOpen_ && tourStep_ < 0 && besideWidth() < theme::sidebarWidth + 460.0f;   // the page needs the room more
    const bool folds = activeTab_ != ActiveTab::Settings;   // the pages of Settings are listed in the sidebar
    const bool docked = !inSession && ((tourStep_ >= 0 && !helpPlace_) || !(folds && (identity_.settings().sidebarCollapsed || tight)));   // the tour points at it
    if (!docked && !sideOpen_) {
        if (deskPopover_) closeDeskPopover();
        userMenu_ = false;
    }
    const float sidePage = glideTo("side_page", docked ? theme::sidebarWidth : 0.0f);
    const float sideOver = glideTo("side_over", sideOpen_ ? theme::sidebarWidth : 0.0f);
    const bool bare = isFullscreen_ && inSession;   // only a full-screen session goes without the sidebar
    const float railW = bare ? 0.0f : sidePage;
    UiRect contentBounds = { railW, topOffset, width, height };

    // Pages fade in where they stand: no slide, no scale
    float enterAlpha = std::clamp(0.30f + 0.70f * smoothStepEase(tabEnterStaggerT_), 0.0f, 1.0f);

    // A glide slides the remote screen in from the edge it was pushed through.
    float glideX = 0.0f, glideY = 0.0f;
    if (glide_ && activeTab_ == ActiveTab::RemoteSession) {
        const float o = 1.0f - glideSlideT_;
        switch (glide_->edge) {
            case GlideEdge::Right:  glideX = o * width;   break;
            case GlideEdge::Left:   glideX = -o * width;  break;
            case GlideEdge::Bottom: glideY = o * height;  break;
            case GlideEdge::Top:    glideY = -o * height; break;
            default: break;
        }
    }

    canvas_->pushClip(contentBounds);
    if (glideX != 0.0f || glideY != 0.0f) {
        canvas_->setTransform(ui::Transform2D::translation(glideX, glideY));
    }

    if (tourSample_) {
        drawTourSample(contentBounds);
    } else if (activeTab_ == ActiveTab::Dashboard) {
        drawDashboardView(contentBounds, enterAlpha);
    } else if (activeTab_ == ActiveTab::RemoteSession) {
        if (hasSession) drawRemoteSessionView(contentBounds, enterAlpha);
        else drawSessionsEmptyView(contentBounds, enterAlpha);
    } else if (activeTab_ == ActiveTab::Fleet) {
        drawFleetView(contentBounds, enterAlpha);
    } else {
        drawSettingsView(contentBounds, enterAlpha);
    }

    canvas_->setTransform(ui::Transform2D::identity());
    canvas_->popClip();
    if (!bare) drawThemeButton(width);

    // The sidebar draws after the page so its buttons win any overlap
    sideShown_ = bare ? 0.0f : std::max(sidePage, sideOver);
    if (sideShown_ > 0.5f) {
        const float w = theme::sidebarWidth, shift = sideShown_ - w;
        if (inSession && sideOver > 0.5f) {
            fillRoundRect(contentBounds, 0.0f, rgba(0, 0, 0, 0.18f * sideOver / w));
            if (sideOpen_) clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "side_scrim", [this]() { sideOpen_ = false; }, false });
        }
        const size_t firstRegion = clickRegions_.size();
        canvas_->setTransform(ui::Transform2D::translation(shift, 0.0f));
        if (inSession) drawCardShadow({ 0.0f, 0.0f, w, height }, 0.0f, 1.2f * sideShown_ / w);
        drawSidebar(height);
        canvas_->setTransform(ui::Transform2D::identity());
        for (size_t i = firstRegion; i < clickRegions_.size(); ++i) clickRegions_[i].rect = clickRegions_[i].rect.offset(shift, 0.0f);
    }
    if (sideOpen_ || (!inSession && folds)) {   // one place, open or folded, and the same as in the bar over a session
        const UiRect r = { 10.0f, 6.0f, 42.0f, theme::barHeight - 6.0f };
        drawIconButton("side_toggle", r, UiIcon::Sidebar, sideOpen_ || docked ? "Hide sidebar" : guest ? "Show sidebar: someone is connected to this desk" : "Show sidebar", false, [this, tight, inSession]() {
            if (sideOpen_) sideOpen_ = false;
            else if (tight && !inSession) {
                togglePanel();
                changeSettings([](AppSettings& s) { s.sidebarCollapsed = false; });
            }
            else changeSettings([](AppSettings& s) { s.sidebarCollapsed = !s.sidebarCollapsed; });
        });
        if (guest && !sideOpen_ && !docked) drawBadge(r, COL_BG_MAIN);
        if (!sideOpen_ && !docked) drawDeskpalButton("side_deskpal", { 50.0f, 6.0f, 82.0f, theme::barHeight - 6.0f }, false);
    }

    // Floating macOS Side Sheet Drawer
    if (askChoosing_ && inSession) drawAskChoosing();
    if (drawerAnimT_ > 0.004f) {
        float scrimAlpha = std::clamp(drawerAnimT_, 0.0f, 1.0f) * 0.18f;
        // In a session the panel starts under the bar: recording, microphone and End are never covered
        const float panelTop = inSession && !isFullscreen_ ? theme::barHeight : topOffset;
        fillRoundRect({ contentBounds.left, panelTop, contentBounds.right, contentBounds.bottom }, 0.0f, rgba(0, 0, 0, scrimAlpha));

        float drawerW = drawerShown(width);
        UiRect drawerBounds = { width - drawerW - 14.0f, panelTop + 12.0f, width - 14.0f, height - 14.0f };

        // Interactive scrim dismiss region outside the drawer
        if (drawerAnimT_ > 0.01f) {
            UiRect scrimRect = { railW, panelTop, std::max(railW, width - drawerW - 14.0f), height };
            clickRegions_.push_back({ scrimRect, "drawer_scrim_dismiss", [this]() {
                if (drawerTab_ == DrawerTab::Diagnostics) {
                    network_.setDiagnosticsActive(false);
                }
                endAsk_ = {};
                showFileDrawer_ = false;
            }, false });
        }

        drawFileTransferDrawer(drawerBounds, drawerAnimT_);
    }
    if (sideShown_ > 0.5f && (deskPopover_ || deskPopoverT_ > 0.004f)) drawDeskPopover(width, height);
    if (sideShown_ > 0.5f && (userMenu_ || userMenuT_ > 0.004f)) drawUserMenu(width, height);

    if (((activeTab_ == ActiveTab::RemoteSession && !isFullscreen_) || tourSample_) && (sessMore_ || sessMoreAnimT_ > 0.004f)) {
        drawPopoverMenu(sessMoreItems_, sessMoreBtnRect_.right, sessMoreBtnRect_.bottom + 4.0f, true,
                        sessMore_, sessMoreAnimT_, width, height, "sess_more_menu");
    }

    // Fullscreen Dynamic Island Floating Toolbar
    if (isFullscreen_ && activeTab_ == ActiveTab::RemoteSession) {
        drawDynamicIslandToolbar(width, height);
    }

    // macOS Sheet Modal with spring overshoot (drawn above Dynamic Island)
    if (modalAnimT_ > 0.004f) {
        drawIncomingApprovalModal(width, height, modalAnimT_);
    }

    // Dynamic Island Clipboard File Transfer Progress Pill
    if (activeTab_ == ActiveTab::RemoteSession) {
        drawClipboardTransferPill(width, height);
    }

    // Keyboard Shortcuts Sheet Modal
    if (shortcutsModalAnimT_ > 0.004f) {
        drawShortcutsModal(width, height, shortcutsModalAnimT_);
    }

    if (helpAnimT_ > 0.004f) drawHelp(width, height, helpAnimT_);

    // TCP Port Forwarding Manager Sheet Modal
    if (portForwardModalAnimT_ > 0.004f) {
        drawPortForwardModal(width, height, portForwardModalAnimT_);
    }

    // Address Book Edit Sheet Modal
    if (addressBookModalAnimT_ > 0.004f) {
        drawAddressBookModal(width, height, addressBookModalAnimT_);
    }

    if (pairOfferModalAnimT_ > 0.004f) {
        drawPairOfferModal(width, height, pairOfferModalAnimT_);
    }


    // Mandatory Update Required Modal (v3.0.0)
    if (updateModalAnimT_ > 0.004f) {
        drawUpdateRequiredModal(width, height, updateModalAnimT_);
    }

    // Remote Reboot & Reconnect Sheet Modal
    if (rebootModalAnimT_ > 0.004f) {
        drawRebootConfirmModal(width, height, rebootModalAnimT_);
    }

    // Hardware Acceleration Restart Sheet Modal
    if (hwAccelModalAnimT_ > 0.004f) {
        drawHwAccelRestartModal(width, height, hwAccelModalAnimT_);
    }
    if (ai_) drawPlanWindow(width, height);

    // Session Recording Player Sheet Modal
    if (recordingPlayerModalAnimT_ > 0.004f) {
        drawRecordingPlayerModal(width, height, recordingPlayerModalAnimT_);
    }

    // Viewer TOTP Challenge Modal
    if (totpModalAnimT_ > 0.004f) {
        drawTotpChallengeModal(width, height);
    }

    // Spotlight Omnibar Command Palette Modal
    if (omnibarModalAnimT_ > 0.004f) {
        drawOmnibarModal(width, height, omnibarModalAnimT_);
    }

    // Interactive Run Task Modal
    if (runTaskModalAnimT_ > 0.004f) {
        drawRunTaskModal(width, height, runTaskModalAnimT_);
    }

    // Dual-Pane File Browser Action Modal
    if (fileBrowserModalAnimT_ > 0.004f) {
        drawFileBrowserActionModal(width, height, fileBrowserModalAnimT_);
    }

    if (linkConnectModalAnimT_ > 0.004f) {
        drawLinkConnectModal(width, height, linkConnectModalAnimT_);
    }

    if (ai_) drawAiVisitCard(width, height);
    // A place that lights a control of the panel: the tour covers the whole window, not the panel a second time
    const bool placeInPanel = helpPlace_ && helpPlace_->group == ai::kDeskpal && (tourStep_ >= 0 || tourAnimT_ > 0.004f);
    if (panelOpen_ || panelT_ > 0.0f) {
        // At its place from the first frame: the window's edge, or else the content's, uncovers it
        const float left = panelGlides_ ? width : frameWidth - panelWidth();
        const UiRect panel = { left, 0.0f, left + panelWidth(), height };
        const size_t regions = clickRegions_.size(), tips = activeTooltips_.size();
        const bool covered = !panelGlides_ && width > left;
        if (covered) canvas_->pushClip({ width, 0.0f, frameWidth, height });
        drawPanel(panel);
        const float shade = glideTo("deskpal_shade", placeInPanel ? 0.0f : guiding() ? 55.0f : anyModalActive() ? 30.0f : 0.0f) * 0.01f;   // what covers the content covers it too
        if (shade > 0.001f) fillRoundRect(panel, 0.0f, rgba(0, 0, 0, shade));
        if (covered) canvas_->popClip();
        if (!panelOpen_) {   // on its way out: seen, but nothing in it acts
            clickRegions_.resize(regions);
            activeTooltips_.resize(tips);
            clickRegions_.push_back({ { width, 0.0f, frameWidth, height }, "deskpal_panel", []() {}, false });
        } else if (covered) {   // a click lands on what is seen
            for (size_t i = regions; i < clickRegions_.size(); ++i) clickRegions_[i].rect.left = std::max(clickRegions_[i].rect.left, width);
            for (size_t i = tips; i < activeTooltips_.size(); ++i) activeTooltips_[i].rect.left = std::max(activeTooltips_[i].rect.left, width);
        }
        if (panelOpen_ && !placeInPanel && (guiding() || anyModalActive())) clickRegions_.push_back({ { width, 0.0f, frameWidth, height }, "tour_scrim", []() {}, false });
    }
    if (aiSwitchAsk_) drawAiSwitchModal(frameWidth, height);
    // Floating Capsule Toast
    if (toastAnimT_ > 0.004f) {
        drawToastBanner(width, height, toastAnimT_);
    }
    if (tourAnimT_ > 0.004f) drawTour(placeInPanel ? frameWidth : width, height);
    if (welcomeAnimT_ > 0.004f) drawWelcomeCard(width, height, welcomeAnimT_);
    if (guiding()) activeTooltips_.clear();   // nothing under it says its name
    drawWindowButtons(frameWidth);

    // Live hover detection
    std::string newHoverId;
    bool newIsText = false;
    for (auto it = clickRegions_.rbegin(); mouseInsideClient_ && it != clickRegions_.rend(); ++it) {
        if (it->rect.contains(mouseX_, mouseY_)) {
            newHoverId = it->id;
            newIsText = it->isTextInput;
            break;
        }
    }
    hoveredWidgetId_ = newHoverId;
    hoveredIsTextInput_ = newIsText;

    // The hovered control's name or help, in a small card above it (below when there is no room)
    if (tooltipAnimT_ > 0.005f && !activeTooltipText_.empty()) {
        const float a = std::clamp(tooltipAnimT_, 0.0f, 1.0f);
        const ui::Point size = canvas_->measureTextBlock(activeTooltipText_, ui::FontRole::Tooltip, std::min(280.0f, width - 40.0f));
        const float cardW = std::ceil(size.x) + 18.0f, cardH = std::ceil(size.y) + 12.0f;
        const UiRect& at = activeTooltipTargetRect_;
        const float left = std::clamp(at.centerX() - cardW * 0.5f, 8.0f, std::max(8.0f, (at.left < width ? width : frameWidth) - cardW - 8.0f));
        const bool below = at.top - cardH - 6.0f < 8.0f || at.bottom <= theme::barHeight;
        const float top = below ? std::min(at.bottom + 6.0f, height - cardH - 8.0f) : at.top - cardH - 6.0f;
        const UiRect card = { left, top, left + cardW, top + cardH };
        const float s = 0.95f + 0.05f * a;
        canvas_->setTransform(ui::Transform2D::scale(s, s, at.centerX(), below ? card.top : card.bottom));
        canvas_->pushOpacity(a);
        drawCardShadow(card, 6.0f, 0.6f);
        fillRoundRect(card, 6.0f, COL_HUD_BG);
        canvas_->drawText(activeTooltipText_, { card.left + 9.0f, card.top + 6.0f, card.right - 9.0f, card.bottom + 4.0f },
                          ui::FontRole::Tooltip, COL_HUD_TEXT, ui::HAlign::Leading, ui::VAlign::Top);
        canvas_->popOpacity();
        canvas_->setTransform(ui::Transform2D::identity());
    }
}

void AppUi::drawIcon(UiIcon icon, float cx, float cy, ui::Color c, float s, bool strong) {
    const float w = 1.5f * s;
    // Any more, and a line on the deep one falls under a contrast of 3:1 in a chosen row
    const ui::Color deep = withAlpha(c, 0.27f), tint = strong ? deep : withAlpha(c, 0.17f);
    auto x = [&](float v) { return cx + v * s; };
    auto y = [&](float v) { return cy + v * s; };
    auto line = [&](std::initializer_list<ui::Point> pts) {
        ui::Path p;
        for (const ui::Point& q : pts) {
            if (p.segments().empty()) p.moveTo(x(q.x), y(q.y));
            else p.lineTo(x(q.x), y(q.y));
        }
        canvas_->strokePath(p, c, w);
    };
    auto shape = [&](std::initializer_list<ui::Point> pts, float radius) {
        std::vector<ui::Point> at;
        for (const ui::Point& q : pts) at.push_back({ x(q.x), y(q.y) });
        return softShape(at, radius * s);
    };
    auto arc = [&](ui::Point a, ui::Point b, float r, bool cw = true, bool large = false) {
        ui::Path p;
        p.moveTo(x(a.x), y(a.y));
        p.arcTo(x(b.x), y(b.y), r * s, cw, large);
        canvas_->strokePath(p, c, w);
    };
    auto body = [&](const ui::Path& p) {
        canvas_->fillPath(p, tint);
        canvas_->strokePath(p, c, w);
    };
    auto patch = [&](float l, float t, float r, float b, float radius, ui::Color fill) { fillRoundRect({ x(l), y(t), x(r), y(b) }, radius * s, fill); };
    auto box = [&](float l, float t, float r, float b, float radius) {
        patch(l, t, r, b, radius, tint);
        strokeRoundRect({ x(l), y(t), x(r), y(b) }, radius * s, c, w);
    };
    auto dot = [&](float dx, float dy, float r, ui::Color fill) { canvas_->fillEllipse(x(dx), y(dy), r * s, r * s, fill); };
    auto ring = [&](float dx, float dy, float r) {
        dot(dx, dy, r, tint);
        canvas_->strokeEllipse(x(dx), y(dy), r * s, r * s, c, w);
    };
    switch (icon) {
        case UiIcon::Grid:   // two of the four are only colour
            box(-7.25f, -7.25f, -1.75f, -1.75f, 1.8f);
            box(1.75f, 1.75f, 7.25f, 7.25f, 1.8f);
            patch(1.0f, -8.0f, 8.0f, -1.0f, 2.4f, deep);
            patch(-8.0f, 1.0f, -1.0f, 8.0f, 2.4f, deep);
            break;
        case UiIcon::Star: drawIconStar(cx, y(0.6f), 8.4f * s, tint, c); break;
        case UiIcon::Nearby:
            dot(0.0f, 0.0f, 4.5f, deep);
            dot(0.0f, 0.0f, 1.75f, c);
            for (float side : { -1.0f, 1.0f }) arc({ 4.9f * side, -5.34f }, { 4.9f * side, 5.34f }, 7.25f, side > 0.0f);
            break;
        case UiIcon::Tag:
            body(shape({ { -6.25f, -6.25f }, { 0.4f, -6.25f }, { 7.2f, 0.55f }, { 0.55f, 7.2f }, { -6.25f, 0.4f } }, 1.8f));
            dot(-2.8f, -2.8f, 1.25f, c);
            break;
        case UiIcon::Monitor:
            box(-7.25f, -6.25f, 7.25f, 3.25f, 2.6f);
            line({ { -2.75f, 6.25f }, { 2.75f, 6.25f } });
            break;
        case UiIcon::Folder:
            body(shape({ { -7.25f, 5.25f }, { -7.25f, -6.25f }, { -1.9f, -6.25f }, { 0.1f, -3.75f }, { 7.25f, -3.75f }, { 7.25f, 5.25f } }, 2.0f));
            break;
        case UiIcon::Recordings:
            box(-7.25f, -5.25f, 7.25f, 5.25f, 3.0f);
            canvas_->fillPath(shape({ { -2.0f, -3.3f }, { 3.6f, 0.0f }, { -2.0f, 3.3f } }, 0.9f), c);
            break;
        case UiIcon::Gear:
            for (float side : { -1.0f, 1.0f }) {   // two sliders
                const float ly = 3.75f * side, kx = 2.75f * side;
                line({ { -7.25f, ly }, { kx - 2.4f, ly } });
                line({ { kx + 2.4f, ly }, { 7.25f, ly } });
                ring(kx, ly, 2.4f);
            }
            break;
        case UiIcon::Quality:   // a gauge
            {
                ui::Path p;
                p.moveTo(x(-5.6f), y(5.25f));
                p.arcTo(x(5.6f), y(5.25f), 7.25f * s, true, true);
                body(p);
            }
            line({ { 0.0f, 0.9f }, { 2.9f, -2.4f } });
            dot(0.0f, 0.9f, 1.6f, c);
            break;
        case UiIcon::Sidebar:
            strokeRoundRect({ x(-8.25f), y(-6.25f), x(8.25f), y(6.25f) }, 2.2f * s, c, w);
            line({ { -2.75f, -6.25f }, { -2.75f, 6.25f } });
            patch(-8.25f, -6.25f, -2.75f, 6.25f, 2.2f, deep);
            break;
        case UiIcon::Sun:
            ring(0.0f, 0.0f, 3.25f);
            for (int i = 0; i < 8; ++i) {
                const float a = 0.7853982f * static_cast<float>(i), dx = std::cos(a), dy = std::sin(a);
                line({ { 6.1f * dx, 6.1f * dy }, { 7.25f * dx, 7.25f * dy } });
            }
            break;
        case UiIcon::Moon: {
            ui::Path p;
            p.moveTo(x(0.4f), y(-7.2f));
            p.arcTo(x(7.2f), y(-0.4f), 4.9f * s, false, false);
            p.arcTo(x(0.4f), y(-7.2f), 6.8f * s, true, true);
            body(p);
            break;
        }
        case UiIcon::UpDown: line({ { -3.25f, -2.5f }, { 0.0f, -5.75f }, { 3.25f, -2.5f } }); line({ { -3.25f, 2.5f }, { 0.0f, 5.75f }, { 3.25f, 2.5f } }); break;
        case UiIcon::Plus: line({ { -5.75f, 0.0f }, { 5.75f, 0.0f } }); line({ { 0.0f, -5.75f }, { 0.0f, 5.75f } }); break;
        case UiIcon::Back: line({ { 2.5f, -5.5f }, { -3.0f, 0.0f }, { 2.5f, 5.5f } }); break;
        case UiIcon::Pointer:
            body(shape({ { -7.0f, -7.0f }, { 7.6f, -1.6f }, { 1.1f, 1.1f }, { -1.6f, 7.6f } }, 1.2f));
            break;
        case UiIcon::Sound:
        case UiIcon::SoundOff:
            body(shape({ { -7.5f, -2.5f }, { -4.6f, -2.5f }, { -0.25f, -6.4f }, { -0.25f, 6.4f }, { -4.6f, 2.5f }, { -7.5f, 2.5f } }, 1.3f));
            if (icon == UiIcon::Sound) {
                arc({ 2.9f, -2.6f }, { 2.9f, 2.6f }, 3.7f);
                arc({ 5.3f, -5.1f }, { 5.3f, 5.1f }, 7.3f);
            } else {
                line({ { 3.2f, -2.2f }, { 7.6f, 2.2f } });
                line({ { 7.6f, -2.2f }, { 3.2f, 2.2f } });
            }
            break;
        case UiIcon::Chat: {   // round, with its tail at the bottom left
            ui::Path p;
            p.moveTo(x(-6.0f), y(2.1f));
            p.arcTo(x(-2.1f), y(6.0f), 6.75f * s, true, true);
            p.lineTo(x(-7.0f), y(7.0f));
            p.close();
            body(p);
            break;
        }
        case UiIcon::Fullscreen:
            patch(-6.25f, -6.25f, 6.25f, 6.25f, 3.0f, tint);
            for (float side : { -1.0f, 1.0f }) {
                line({ { 1.75f * side, -6.25f * side }, { 6.25f * side, -6.25f * side }, { 6.25f * side, -1.75f * side } });
                line({ { 6.25f * side, -6.25f * side }, { 1.75f * side, -1.75f * side } });
            }
            break;
        case UiIcon::Dots:
            for (float dx : { -5.5f, 0.0f, 5.5f }) dot(dx, 0.0f, 1.5f, c);
            break;
        case UiIcon::Person: {
            ring(0.0f, -3.75f, 3.25f);
            ui::Path p;
            p.moveTo(x(-6.5f), y(6.75f));
            p.arcTo(x(6.5f), y(6.75f), 6.9f * s, true, false);
            body(p);
            break;
        }
        case UiIcon::Lock:
            box(-5.25f, -1.25f, 5.25f, 7.25f, 2.6f);
            {
                ui::Path p;
                p.moveTo(x(-3.25f), y(-1.25f));
                p.lineTo(x(-3.25f), y(-4.0f));
                p.arcTo(x(3.25f), y(-4.0f), 3.25f * s, true, false);
                p.lineTo(x(3.25f), y(-1.25f));
                canvas_->strokePath(p, c, w);
            }
            break;
        case UiIcon::Globe:
            ring(0.0f, 0.0f, 7.25f);
            canvas_->strokeEllipse(cx, cy, 3.1f * s, 7.25f * s, c, w);
            line({ { -7.25f, 0.0f }, { 7.25f, 0.0f } });
            break;
        case UiIcon::Glide:   // over the edge between two screens
            for (float l : { -8.0f, 1.0f }) patch(l, -6.0f, l + 7.0f, 6.0f, 2.4f, deep);
            line({ { -5.0f, 0.0f }, { 5.0f, 0.0f } });
            line({ { 2.0f, -3.0f }, { 5.0f, 0.0f }, { 2.0f, 3.0f } });
            break;
        case UiIcon::Mic:
            box(-2.25f, -7.25f, 2.25f, 1.75f, 2.25f);
            arc({ -5.25f, -0.75f }, { 5.25f, -0.75f }, 5.25f, false);
            line({ { 0.0f, 4.5f }, { 0.0f, 7.25f } });
            break;
        case UiIcon::Check: line({ { -5.0f, 0.4f }, { -1.6f, 3.8f }, { 5.2f, -3.6f } }); break;
        case UiIcon::Power:
            dot(0.0f, 0.9f, 6.25f, tint);
            arc({ -3.9f, -4.0f }, { 3.9f, -4.0f }, 6.25f, false, true);
            line({ { 0.0f, -7.0f }, { 0.0f, -0.5f } });
            break;
        case UiIcon::Pin:
            body(shape({ { -3.4f, -7.25f }, { 3.4f, -7.25f }, { 2.4f, -2.0f }, { 5.4f, 1.75f }, { -5.4f, 1.75f }, { -2.4f, -2.0f } }, 1.1f));
            line({ { 0.0f, 1.75f }, { 0.0f, 7.25f } });
            break;
        case UiIcon::Play: body(shape({ { -4.0f, -6.6f }, { 7.1f, 0.0f }, { -4.0f, 6.6f } }, 1.5f)); break;
        case UiIcon::Pause: line({ { -2.75f, -5.0f }, { -2.75f, 5.0f } }); line({ { 2.75f, -5.0f }, { 2.75f, 5.0f } }); break;
        case UiIcon::StepBack: body(shape({ { 5.75f, -5.6f }, { -2.9f, 0.0f }, { 5.75f, 5.6f } }, 1.3f)); line({ { -5.25f, -4.75f }, { -5.25f, 4.75f } }); break;
        case UiIcon::StepForward: body(shape({ { -5.75f, -5.6f }, { 2.9f, 0.0f }, { -5.75f, 5.6f } }, 1.3f)); line({ { 5.25f, -4.75f }, { 5.25f, 4.75f } }); break;
    }
}

void AppUi::selectRailItem(int index) {
    homeMenu_ = false;
    if (index == 0) {
        switchTab(ActiveTab::Dashboard);
        focusedField_ = FocusedField::RemoteId;
    } else if (index == 1) {
        if (fleet_.size() > 0 && sessionTabs_.tabCount() == 0) {   // a live grid is the only session
            focusedField_ = FocusedField::None;
            switchTab(ActiveTab::Fleet);
        } else {
            switchTab(ActiveTab::RemoteSession);
        }
    } else if (index == 2) {
        if (showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics) {
            network_.setDiagnosticsActive(false);
        }
        if (!showFileDrawer_ && network_.unreadChatCount() > 0) {
            if (drawerTab_ == DrawerTab::Diagnostics) {
                network_.setDiagnosticsActive(false);
            }
            drawerTab_ = DrawerTab::LiveChat;
            network_.markChatRead();
        }
        showFileDrawer_ = !showFileDrawer_;
        if (network_.viewerStats().state == ViewerConnectionState::Connected &&
            (drawerTab_ == DrawerTab::Diagnostics || remoteFilePane_.entries.empty())) loadOpenPage();
    } else if (index == 3) {
        switchTab(ActiveTab::Settings);
    }
    shell_->invalidate();
}

// Home's list turns into the picker of desks to control together
void AppUi::pickGroup() {
    selectRailItem(0);
    homeGridSelect_ = true;
    fleetPicked_.clear();
    homeSel_ = -1;
    focusedField_ = FocusedField::None;
}

float AppUi::glideTo(const std::string& key, float target) {
    WidgetAnimState& a = widgetAnims_[key];
    if (!a.toggleInitialized) {
        a.toggleT = target;
        a.toggleInitialized = true;
    } else if (UiPlatform::stepMotion(a.toggleT, a.toggleVel, target, theme::motion::select.omega, theme::motion::select.zeta, lastDt_, 0.1f, g_reduceMotion)) {
        inlineAnimActive_ = true;
    }
    return a.toggleT;
}

// What a session that is not simply connected says next to its name
static const char* stateWord(ViewerConnectionState st) {
    switch (st) {
        case ViewerConnectionState::Connected:       return "";
        case ViewerConnectionState::Error:           return "Error";
        case ViewerConnectionState::Disconnected:    return "Ended";
        case ViewerConnectionState::WaitingApproval: return "Waiting";
        case ViewerConnectionState::WaitingTotp:     return "Code needed";
        case ViewerConnectionState::Reconnecting:    return "Reconnecting";
        default:                                     return "Connecting";
    }
}

void AppUi::drawSidebar(float height) {
    const float w = theme::sidebarWidth;
    fillRoundRect({ 0.0f, 0.0f, w, height }, 0.0f, COL_BG_NAV);
    fillRoundRect({ w - 1.0f, 0.0f, w, height }, 0.0f, COL_BORDER);

    struct Row {
        std::string id, label;   // no id: a section heading
        UiIcon icon = UiIcon::Grid;
        size_t count = 0;
        bool on = false;
        std::function<void()> act;
        std::string note;   // a word after the name, red when the session failed
        bool failed = false;
    };
    std::vector<Row> rows;

    size_t savedCount = 0;
    const std::vector<HomeRow> desks = collectDesks(savedCount);
    const bool picking = activeTab_ == ActiveTab::Dashboard && homeGridSelect_ && fleet_.size() == 0;
    auto deskFilter = [&](const std::string& tag, UiIcon icon, size_t count) {
        rows.push_back({ "side_desks_" + tag, tag, icon, count, activeTab_ == ActiveTab::Dashboard && !picking && dashboardFilterTag_ == tag, [this, tag]() {
            dashboardFilterTag_ = tag;
            homeSel_ = -1;
            homeScroll_ = 0.0f;
            homeGridSelect_ = false;
            fleetPicked_.clear();
            selectRailItem(0);
        } });
    };
    auto countIf = [&](auto pred) { return static_cast<size_t>(std::count_if(desks.begin(), desks.end(), pred)); };
    auto sameTag = [](const std::string& a, const std::string& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
            return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
        });
    };
    std::vector<std::string> tags;   // the tags people actually use, in the order of the list
    for (const HomeRow& d : desks) {
        if (!d.tag.empty() && std::none_of(tags.begin(), tags.end(), [&](const std::string& t) { return sameTag(t, d.tag); })) tags.push_back(d.tag);
    }
    if (dashboardFilterTag_ != "All" && dashboardFilterTag_ != "Favorites" && dashboardFilterTag_ != "Nearby" &&
        std::find(tags.begin(), tags.end(), dashboardFilterTag_) == tags.end()) dashboardFilterTag_ = "All";
    rows.push_back({ "", "Desks" });
    deskFilter("All", UiIcon::Monitor, desks.size());
    deskFilter("Favorites", UiIcon::Star, countIf([](const HomeRow& d) { return d.favorite; }));
    deskFilter("Nearby", UiIcon::Nearby, countIf([](const HomeRow& d) { return d.live; }));
    for (const std::string& t : tags) deskFilter(t, UiIcon::Tag, countIf([&](const HomeRow& d) { return sameTag(d.tag, t); }));

    if (sessionTabs_.tabCount() > 0 || fleet_.size() > 0) {
        rows.push_back({ "", "Open now" });
        for (const auto& tab : sessionTabs_.tabs()) {
            rows.push_back({ "side_open_" + std::to_string(tab.id), sessionTabTitle(tab), UiIcon::Monitor, 0,
                             activeTab_ == ActiveTab::RemoteSession && tab.id == sessionTabs_.activeTabId(), [this, id = tab.id]() {
                switchToSessionTab(id);
                switchTab(ActiveTab::RemoteSession);
                sideOpen_ = false;
            } });
            const ViewerConnectionState st = tab.id != sessionTabs_.activeTabId() ? tab.state
                                           : snapshotViewerState_ ? *snapshotViewerState_ : network_.viewerStats().state;
            rows.back().note = stateWord(st);
            rows.back().failed = st == ViewerConnectionState::Error;
        }
        if (fleet_.size() > 0) {
            rows.push_back({ "side_grid", "Grid (" + std::to_string(fleet_.size()) + ")", UiIcon::Grid, 0, activeTab_ == ActiveTab::Fleet, [this]() {
                focusedField_ = FocusedField::None;
                switchTab(ActiveTab::Fleet);
            } });
        }
    }

    const uint32_t unreadChat = network_.unreadChatCount();
    const size_t transfers = network_.fileTransferManager().snapshotTransfers().size();
    rows.push_back({ "", "Tools" });
    rows.push_back({ "side_files", "Files", UiIcon::Folder, unreadChat > 0 ? unreadChat : transfers, false, [this]() { selectRailItem(2); } });
    rows.push_back({ "side_recordings", "Recordings", UiIcon::Recordings, 0, false, [this]() { openRecordingPlayer(); } });
    if (fleet_.size() == 0) rows.push_back({ "side_group", "Group control", UiIcon::Grid, 0, picking, [this]() { pickGroup(); } });   // an open grid has its row above

    // Settings brings its own list: the five pages, with the way back on top
    const bool settings = activeTab_ == ActiveTab::Settings;
    if (settings) {
        rows.clear();
        rows.push_back({ "side_back", "Back", UiIcon::Back, 0, false, [this]() { switchTab(settingsBack_ == ActiveTab::Fleet && fleet_.size() == 0 ? ActiveTab::Dashboard : settingsBack_); } });
        rows.push_back({ "", "Settings" });
        const std::tuple<const char*, const char*, UiIcon, SettingsPage> pages[] = {
            { "sett_page_general", "General", UiIcon::Gear, SettingsPage::General },
            { "sett_page_picture", "Picture and sound", UiIcon::Monitor, SettingsPage::PictureSound },
            { "sett_page_access", "Access", UiIcon::Lock, SettingsPage::Access },
            { "sett_page_network", "Network", UiIcon::Globe, SettingsPage::Network },
            { "sett_page_glide", "Glide", UiIcon::Glide, SettingsPage::Glide } };
        for (const auto& [id, label, icon, page] : pages) {
            rows.push_back({ id, label, icon, 0, settingsPage_ == page, [this, p = page]() { openSettingsPage(p); } });
        }
        if (ai_) rows.push_back({ "sett_page_ai", ai::kDeskpal, UiIcon::Pointer, 0, settingsPage_ == SettingsPage::AiHelper, [this]() { openSettingsPage(SettingsPage::AiHelper); } });
    }

    drawUserRow(height);
    drawDeskpalButton("side_deskpal", { 10.0f, theme::barHeight + 2.0f, w - 10.0f, theme::barHeight + 36.0f }, true);
    const float listTop = theme::barHeight + 50.0f, listBottom = drawDeskBlock(height - kUserRowH);
    sideListRect_ = { 0.0f, listTop, w - 1.0f, listBottom };
    canvas_->pushClip(sideListRect_);
    // The two lists trade places: the new one fades in, coming from the side it lives on
    const float mode = glideTo("side_mode", settings ? 100.0f : 0.0f) * 0.01f, inT = settings ? mode : 1.0f - mode;
    const ui::Transform2D outer = canvas_->transform();
    if (inT < 0.999f) {
        canvas_->setTransform(ui::Transform2D::translation((settings ? 24.0f : -24.0f) * (1.0f - inT), 0.0f) * outer);
        canvas_->pushOpacity(inT);
    }

    const float rowH = 32.0f, headH = 24.0f, gap = 14.0f;
    float y = listTop + 4.0f;
    std::optional<float> selTop;
    std::vector<float> tops;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].id.empty() && i > 0) y += gap;
        tops.push_back(y);
        if (rows[i].on) selTop = y;
        y += rows[i].id.empty() ? headH : rowH;
    }
    sideMaxScroll_ = std::max(0.0f, y + 8.0f - listBottom);
    sideScroll_ = std::clamp(sideScroll_, 0.0f, sideMaxScroll_);

    if (selTop) {   // one highlight that slides to the chosen row
        const float top = glideTo(settings ? "sett_selection" : "side_selection", *selTop) - sideScroll_;
        fillRoundRect({ 10.0f, top, w - 10.0f, top + rowH }, 7.0f, COL_BG_SELECTED);
    } else {
        widgetAnims_.erase("side_selection");
        widgetAnims_.erase("sett_selection");
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        Row& r = rows[i];
        const float top = glideTo("side_y_" + (r.id.empty() ? r.label : r.id), tops[i]) - sideScroll_;
        if (r.id.empty()) {
            drawText(r.label, { 20.0f, top, w - 20.0f, top + headH }, ui::FontRole::Small, COL_TEXT_MUTED);
            continue;
        }
        const UiRect box = { 10.0f, top, w - 10.0f, top + rowH };
        const float hitTop = std::max(tops[i] - sideScroll_, listTop), hitBottom = std::min(tops[i] - sideScroll_ + rowH, listBottom);
        if (hitBottom - hitTop > 8.0f) clickRegions_.push_back({ { box.left, hitTop, box.right, hitBottom }, r.id, std::move(r.act), false });
        const float hT = std::clamp(widgetAnims_[r.id].hoverT, 0.0f, 1.0f);
        const bool lit = r.id == "side_files" && showFileDrawer_;   // Files opens a panel, so it lights on its own
        const UiRect ar = getWidgetAnimRect(r.id, box);
        if (lit || (!r.on && hT > 0.01f)) fillRoundRect(ar, 7.0f, withAlpha(COL_BG_SELECTED, lit ? 1.0f : 0.6f * hT));
        drawIcon(r.icon, ar.left + 19.0f, ar.centerY(), COL_TEXT_ACCENT, 1.0f, r.on || lit);
        const std::string count = !r.note.empty() ? r.note : r.count > 99 ? "99+" : r.count > 0 ? std::to_string(r.count) : "";
        const float countW = count.empty() ? 0.0f : canvas_->measureTextWidth(count, ui::FontRole::Small) + 8.0f;
        drawText(r.label, { ar.left + 38.0f, ar.top, ar.right - 10.0f - countW, ar.bottom }, r.on ? ui::FontRole::BodyBold : ui::FontRole::Body, COL_TEXT_PRIMARY);
        if (!count.empty()) drawText(count, { ar.right - 10.0f - countW, ar.top, ar.right - 10.0f, ar.bottom }, ui::FontRole::Small, r.failed ? COL_DANGER_TEXT : COL_TEXT_MUTED, ui::HAlign::Trailing);
    }
    if (inT < 0.999f) {
        canvas_->popOpacity();
        canvas_->setTransform(outer);
    }
    canvas_->popClip();
}

// This desk, fixed at the bottom of the sidebar: ready with its ID and code, or who is connected and what they may do.
// Returns its top edge.
float AppUi::drawDeskBlock(float height) {
    const float w = theme::sidebarWidth, lx = 20.0f, rx = w - 20.0f;
    const HostSessionStatus host = snapshotHostStatus_ ? *snapshotHostStatus_ : network_.hostSessionStatus();
    const ui::HostPermissionCard permCard = !host.active && hostPermissionsActive() ? hostPermissionCard() : ui::HostPermissionCard{};
    const std::string micText = "Microphone is on. The other person can hear this room.";
    const bool micLive = host.active && currentHostMicLive();
    const wayland::NoticeText share = host.active ? wayland::describeShareNotice(currentShareNotice()) : wayland::NoticeText{};
    auto wrapped = [&](const std::string& s) { return canvas_->measureTextBlock(s, ui::FontRole::Tooltip, rx - lx).y; };
    const float micH = micLive ? wrapped(micText) + 8.0f : 0.0f;
    const float shareH = share.visible ? 20.0f + wrapped(share.body) + 8.0f : 0.0f;

    const float idH = host.active || permCard.visible ? 58.0f : 78.0f;   // the status line gives way to what is above it
    float topH = 0.0f;
    if (host.active) topH = 10.0f + 20.0f + 20.0f + 20.0f + 4.0f + micH + shareH + 3.0f * 28.0f + 8.0f + 30.0f + 12.0f;
    else if (permCard.visible) topH = drawHostPermissionCard(lx, rx, 0.0f, permCard, false) + 10.0f;
    const float idTop = height - 12.0f - idH, top = idTop - topH;
    fillRoundRect({ 10.0f, top, w - 10.0f, top + 1.0f }, 0.0f, COL_BORDER);

    if (host.active) {
        float y = top + 10.0f;
        drawPulseDot(lx + 4.0f, y + 10.0f, 3.6f, COL_PRIMARY_ACCENT, 1.0f);
        drawText("Connected to this desk", { lx + 14.0f, y, rx, y + 20.0f }, ui::FontRole::Small, COL_TEXT_ACCENT);
        y += 20.0f;
        drawText(peerName(host.viewerHostname), { lx, y, rx, y + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        y += 20.0f;
        drawText(CryptoUtils::formatDeskId(host.viewerDeskId), { lx, y, rx, y + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        y += 24.0f;
        if (micLive) {   // the viewer's voice opened this computer's microphone
            drawText(micText, { lx, y, rx, y + micH - 8.0f }, ui::FontRole::Tooltip, COL_WARNING);
            y += micH;
        }
        if (share.visible) {   // screen sharing on Wayland: what the desktop said
            drawText(share.title, { lx, y, rx + 6.0f, y + 20.0f }, ui::FontRole::BodyBold, COL_WARNING);
            drawText(share.body, { lx, y + 20.0f, rx, y + shareH - 8.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
            y += shareH;
        }
        const uint8_t perms = host.permissions;
        const std::tuple<const char*, const char*, uint8_t> switches[] = {
            { "perm_host_input", "Mouse & keyboard", PERM_INPUT }, { "perm_host_clip", "Clipboard", PERM_CLIPBOARD },
            { "perm_host_file", "File transfer", PERM_FILE_TRANSFER } };
        for (const auto& [id, label, bit] : switches) {
            drawToggleSwitch(id, { lx, y, rx, y + 28.0f }, (perms & bit) != 0, label, [this, perms, bit]() {
                network_.updateHostSessionPermissions(perms ^ bit);
            });
            y += 28.0f;
        }
        y += 8.0f;
        drawButton("btn_disc_host", { lx, y, rx, y + 30.0f }, "Disconnect", COL_DANGER, COL_DANGER_HV, COL_TEXT_ON_ACCENT, 7.0f, [this]() {
            network_.endHostSession();
            showToast("Disconnected");
        }, ui::FontRole::Small);
    } else if (permCard.visible) {
        drawHostPermissionCard(lx, rx, top + 10.0f, permCard, true);
    }

    // The ID and code; a click opens the panel with copy, new code and password
    const UiRect box = { 10.0f, idTop + 6.0f, w - 10.0f, height - 8.0f };
    clickRegions_.push_back({ box, "desk_block", [this]() { deskPopover_ = true; }, false });
    const float hT = std::clamp(widgetAnims_["desk_block"].hoverT, 0.0f, 1.0f);
    if (deskPopover_ || hT > 0.01f) fillRoundRect(box, 8.0f, withAlpha(COL_BG_SELECTED, deskPopover_ ? 1.0f : 0.6f * hT));
    float y = idTop + 10.0f;
    if (!host.active && !permCard.visible) {
        drawPulseDot(lx + 4.0f, y + 10.0f, 3.2f, COL_SUCCESS, 1.0f);
        drawText("This desk is ready", { lx + 14.0f, y, rx, y + 20.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        y += 20.0f;
    }
    drawText(identity_.formattedDeskId(), { lx, y, rx - 20.0f, y + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    drawIcon(UiIcon::Dots, rx - 6.0f, y + 13.0f, COL_TEXT_MUTED, 0.7f);
    drawText("Code " + identity_.sessionCode(), { lx, y + 25.0f, rx, y + 43.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    return top;
}

// Who you are to others, at the foot of the sidebar; a click opens your menu
void AppUi::drawUserRow(float height) {
    const float w = theme::sidebarWidth, top = height - kUserRowH;
    fillRoundRect({ 10.0f, top, w - 10.0f, top + 1.0f }, 0.0f, COL_BORDER);
    const UiRect box = { 10.0f, top + 7.0f, w - 10.0f, height - 7.0f };
    clickRegions_.push_back({ box, "user_panel", [this]() { userMenu_ = true; }, false });
    const float hT = std::clamp(widgetAnims_["user_panel"].hoverT, 0.0f, 1.0f);
    if (userMenu_ || hT > 0.01f) fillRoundRect(box, 8.0f, withAlpha(COL_BG_SELECTED, userMenu_ ? 1.0f : 0.6f * hT));
    const std::string name = ownAvatarName(), pc = snapshotFrozen_ ? "Studio PC" : identity_.hostname();   // a still must not show this machine
    drawAvatar(box.left + 22.0f, box.centerY(), 13.0f, identity_.deskId(), name, 1.0f);
    const float lx = box.left + 44.0f, rx = box.right - 28.0f;
    const float nameW = std::ceil(canvas_->measureTextWidth(name, ui::FontRole::BodyBold)) + 2.0f;
    drawText(name, { lx, box.top, std::min(lx + nameW, rx), box.bottom }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    if (name != pc && lx + nameW + 40.0f < rx) {
        drawText("\xC2\xB7 " + pc, { lx + nameW + 3.0f, box.top, rx, box.bottom }, ui::FontRole::Small, COL_TEXT_MUTED);
    }
    drawIcon(UiIcon::UpDown, box.right - 15.0f, box.centerY(), COL_TEXT_MUTED, 0.7f);
}

void AppUi::drawUserMenu(float winW, float winH) {
    std::string ver = latestUpdateInfo_.latestVersion;
    if (!ver.empty() && (ver[0] == 'v' || ver[0] == 'V')) ver.erase(0, 1);
    const bool update = latestUpdateInfo_.success && latestUpdateInfo_.updateRequired;
    const std::vector<MenuEntry> items = {
        { "user_profile", "Edit profile", false, [this]() {
            switchTab(ActiveTab::Settings);
            openSettingsPage(SettingsPage::General);
            settingsScrollOffset_ = settingsScrollTarget_ = 0.0f;
            focusedField_ = FocusedField::DisplayName;
        } },
        { "user_settings", "Settings", false, [this]() { selectRailItem(3); } },
        { "user_shortcuts", "Keyboard shortcuts", false, [this]() { showShortcutsModal_ = true; } },
        { "user_updates", update ? "Update to v" + ver : "Check for updates", false, [this, update]() {
            if (update) startUpdate();
            else triggerUpdateCheck(true);
        } },
        { "user_help", "Help", false, [this]() { openHelp(); } } };
    drawPopoverMenu(items, 4.0f, winH - kUserRowH + 2.0f, false, userMenu_, userMenuT_, winW, winH, "user_menu");
}

void AppUi::closeDeskPopover() {
    deskPopover_ = false;
    endPasswordEdit();
}

// The box closes, so typing must not stay in it
void AppUi::endPasswordEdit() {
    editingLocalPass_ = false;
    localPasswordEdit_.clear();
    if (focusedField_ == FocusedField::LocalPassword) focusedField_ = activeTab_ == ActiveTab::Dashboard ? FocusedField::RemoteId : FocusedField::None;
}

void AppUi::drawDeskPopover(float winW, float winH) {
    const bool admin = !InputInjector::isElevated() && shell_->has(ui::Capability::Elevation);
    const float editT = std::clamp(glideTo("desk_popover_edit", editingLocalPass_ ? 100.0f : 0.0f) / 100.0f, 0.0f, 1.0f);
    const float h = 16.0f + 18.0f + 40.0f + 8.0f + 18.0f + 4.0f + 32.0f + 6.0f + 32.0f + 14.0f + 1.0f + 8.0f + 32.0f + 6.0f + 34.0f + 44.0f * editT + (admin ? 42.0f : 0.0f) + 16.0f;
    const float left = theme::sidebarWidth + 8.0f;
    const float foot = winH - kUserRowH - 4.0f;   // level with the block it opens from
    const UiRect card = { left, foot - h, left + 304.0f, foot };
    if (deskPopover_) {
        clickRegions_.push_back({ { 0.0f, 0.0f, winW, winH }, "desk_popover_scrim", [this]() { closeDeskPopover(); }, false });
        clickRegions_.push_back({ card, "desk_popover_absorb", []() {}, false });
    }
    const size_t firstRegion = clickRegions_.size();
    const float t = std::clamp(deskPopoverT_, 0.0f, 1.0f), s = 0.95f + 0.05f * t;
    canvas_->setTransform(ui::Transform2D::scale(s, s, card.left, card.bottom - 40.0f));   // grows out of the block
    canvas_->pushOpacity(t);
    drawCardShadow(card, 12.0f, 1.2f);
    fillRoundRect(card, 12.0f, COL_BG_CARD);
    strokeRoundRect(card, 12.0f, COL_BORDER, 1.0f);

    const float lx = card.left + 16.0f, rx = card.right - 16.0f;
    float y = card.top + 16.0f;
    drawText("Your desk ID", { lx, y, rx, y + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    y += 18.0f;
    drawText(identity_.formattedDeskId(), { lx, y, rx - 62.0f, y + 40.0f }, ui::FontRole::Title, COL_TEXT_PRIMARY);
    drawButton("btn_copy_id", { rx - 56.0f, y + 6.0f, rx, y + 34.0f }, "Copy", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
        copyDeskId();
    }, ui::FontRole::Small);
    y += 48.0f;
    drawText("Session code", { lx, y, rx, y + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    y += 22.0f;
    drawText(identity_.sessionCode(), { lx, y, rx - 124.0f, y + 32.0f }, ui::FontRole::Mono, COL_TEXT_PRIMARY);
    drawButton("btn_copy_code", { rx - 118.0f, y + 2.0f, rx - 62.0f, y + 30.0f }, "Copy", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
        copyText(identity_.sessionCode(), "Session code copied");
    }, ui::FontRole::Small);
    drawButton("btn_regen_code", { rx - 56.0f, y + 2.0f, rx, y + 30.0f }, "New", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
        identity_.regenerateSessionCode();
    }, ui::FontRole::Small);
    y += 38.0f;
    drawButton("btn_copy_both", { lx, y, rx, y + 32.0f }, "Copy both", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
        copyText("Desk ID: " + identity_.formattedDeskId() + "\nSession code: " + identity_.sessionCode(), "Desk ID and code copied");
    }, ui::FontRole::Small);
    y += 46.0f;
    fillRoundRect({ lx, y, rx, y + 1.0f }, 0.0f, COL_BORDER);
    y += 9.0f;
    drawToggleSwitch("toggle_unattended", { lx, y, rx, y + 32.0f }, identity_.unattendedEnabled(), "Allow unattended access", [this]() {
        identity_.setUnattendedEnabled(!identity_.unattendedEnabled());
    });
    y += 38.0f;
    if (editingLocalPass_) {
        canvas_->pushOpacity(editT);
        drawTextField("field_local_pass", FocusedField::LocalPassword, { lx, y, rx, y + 34.0f }, localPasswordEdit_, "New password", !showLocalPassword_);
        const float by = y + 44.0f;
        drawButton("btn_show_local_pass", { lx, by, lx + 60.0f, by + 32.0f }, showLocalPassword_ ? "Hide" : "Show",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() { showLocalPassword_ = !showLocalPassword_; }, ui::FontRole::Small);
        drawButton("btn_cancel_local_pass", { rx - 146.0f, by, rx - 76.0f, by + 32.0f }, "Cancel", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
            endPasswordEdit();
        }, ui::FontRole::Small);
        drawButton("btn_save_local_pass", { rx - 70.0f, by, rx, by + 32.0f }, "Save", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f, [this]() {
            if (!localPasswordEdit_.empty()) {
                identity_.setUnattendedPassword(localPasswordEdit_);
                showToast("Password saved");
                endPasswordEdit();
            } else {
                showToast("Enter a password first", true);
            }
        }, ui::FontRole::Small);
        canvas_->popOpacity();
    } else {
        drawButton("btn_set_local_pass", { lx, y, rx, y + 34.0f }, "Set unattended password\xE2\x80\xA6",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
                       editingLocalPass_ = true;
                       localPasswordEdit_.clear();
                       focusedField_ = FocusedField::LocalPassword;
                   }, ui::FontRole::Small);
    }
    y += 34.0f + 44.0f * editT;
    if (admin) {
        drawButton("btn_elevate_admin", { lx, y + 8.0f, rx, y + 42.0f }, "Run as administrator", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
            if (shell_->relaunchElevated()) shell_->quitApp();
        }, ui::FontRole::Small);
    }
    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
    if (!deskPopover_) clickRegions_.erase(clickRegions_.begin() + static_cast<std::ptrdiff_t>(firstRegion), clickRegions_.end());   // closing: nothing to click
}

void AppUi::drawSessionsEmptyView(const UiRect& bounds, float alpha) {
    const float cx = bounds.centerX(), cy = bounds.centerY();
    const ui::Transform2D prev = canvas_->transform();
    canvas_->setTransform(ui::Transform2D::scale(2.0f, 2.0f, cx, cy - 64.0f) * prev);
    drawIcon(UiIcon::Monitor, cx, cy - 64.0f, withAlpha(COL_TEXT_MUTED, alpha));
    canvas_->setTransform(prev);
    drawText("No sessions open", { bounds.left + 24.0f, cy - 34.0f, bounds.right - 24.0f, cy - 8.0f },
             ui::FontRole::Heading, withAlpha(COL_TEXT_PRIMARY, alpha), ui::HAlign::Center);
    drawText("Connect to a desk from Home to start a session.",
             { bounds.left + 24.0f, cy - 4.0f, bounds.right - 24.0f, cy + 18.0f },
             ui::FontRole::Body, withAlpha(COL_TEXT_SECONDARY, alpha), ui::HAlign::Center);
    drawButton("sessions_go_home", { cx - 72.0f, cy + 34.0f, cx + 72.0f, cy + 74.0f }, "Go to Home",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 9.0f, [this]() { selectRailItem(0); });
}

// Every desk the app knows: the saved ones, most recently used first, then those only seen on this network
std::vector<AppUi::HomeRow> AppUi::collectDesks(size_t& savedCount) const {
    const auto discovered = network_.discoveredPeers();
    std::vector<HomeRow> saved;
    for (const auto& r : identity_.recentSessions()) {
        HomeRow row;
        row.deskId = r.deskId;
        row.hostname = r.hostname;
        row.endpoint = r.address;
        row.alias = r.alias;
        row.tag = r.tag;
        row.notes = r.notes;
        row.favorite = r.isFavorite;
        row.saved = true;
        for (const auto& d : discovered) {
            if (d.deskId != 0 && d.deskId == r.deskId) {
                row.live = true;
                row.endpoint = d.ip + ":" + std::to_string(d.port);
                break;
            }
        }
        saved.push_back(std::move(row));
    }
    savedCount = saved.size();
    for (const auto& d : discovered) {
        if (std::any_of(saved.begin(), saved.begin() + static_cast<std::ptrdiff_t>(savedCount), [&](const HomeRow& s) { return d.deskId != 0 && s.deskId == d.deskId; })) continue;
        HomeRow row;
        row.deskId = d.deskId;
        row.hostname = d.hostname;
        row.endpoint = d.ip + ":" + std::to_string(d.port);
        row.live = true;
        saved.push_back(std::move(row));
    }
    return saved;
}

std::vector<AppUi::HomeRow> AppUi::buildHomeRows(size_t& nearbyStart) const {
    size_t savedCount = 0;
    std::vector<HomeRow> desks = collectDesks(savedCount);
    const auto paired = identity_.pairedHosts();
    auto isPaired = [&](uint64_t id) {
        return id > 0 && std::any_of(paired.begin(), paired.end(), [&](const PairedPeer& p) { return p.deskId == id; });
    };
    auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };

    // The connect box doubles as the search: an ID in any spacing matches that desk, anything else matches by text.
    std::string q = remoteIdInput_;
    q.erase(0, q.find_first_not_of(" \t"));
    q.erase(q.find_last_not_of(" \t") + 1);
    const uint64_t qId = CryptoUtils::parseDeskId(q);
    q = lower(q);
    const std::string tagFilter = lower(dashboardFilterTag_);
    auto keep = [&](HomeRow& row) {
        if (dashboardFilterTag_ == "Favorites" && !row.favorite) return false;
        if (dashboardFilterTag_ == "Nearby" && !row.live) return false;
        if (dashboardFilterTag_ != "All" && dashboardFilterTag_ != "Favorites" && dashboardFilterTag_ != "Nearby" &&
            lower(row.tag) != tagFilter) return false;
        if (qId != 0) {
            if (row.deskId != qId) return false;
        } else if (!q.empty()) {
            const std::string hay = lower(std::to_string(row.deskId) + " " + CryptoUtils::formatDeskId(row.deskId) + " " +
                                          row.hostname + " " + row.endpoint + " " + row.alias + " " + row.tag + " " + row.notes);
            if (hay.find(q) == std::string::npos) return false;
        }
        const std::string id = row.deskId > 0 ? CryptoUtils::formatDeskId(row.deskId) : row.endpoint;
        row.target = row.deskId > 0 ? id : row.endpoint;
        const profile::WireName wn = profile::splitWireName(row.hostname);
        row.name = !row.alias.empty() ? row.alias : !wn.name.empty() ? wn.name : id;
        row.sub = id;
        const std::string& shown = wn.computer.empty() ? wn.name : wn.computer;   // a 1.0 peer sent only the hostname
        if (!shown.empty() && shown != row.name && shown != id) row.sub += "  \xC2\xB7  " + shown;
        if (!row.saved && row.endpoint != id) row.sub += "  \xC2\xB7  " + row.endpoint.substr(0, row.endpoint.find(':'));
        row.paired = isPaired(row.deskId);
        return true;
    };

    std::vector<HomeRow> rows;
    nearbyStart = 0;
    for (size_t i = 0; i < desks.size(); ++i) {
        if (!keep(desks[i])) continue;
        if (i < savedCount) ++nearbyStart;
        rows.push_back(std::move(desks[i]));
    }
    if (dashboardFilterTag_ != "All") nearbyStart = rows.size();   // only All splits the list into two sections
    return rows;
}

void AppUi::connectHomeRow(const HomeRow& row, bool keepPassword) {
    homeMenu_ = false;
    remoteIdInput_ = row.target;
    if (!keepPassword) remotePasswordInput_.clear();
    initiateConnection();
}

void AppUi::connectFromHomeBar() {
    if (homeSel_ >= 0 && homeSel_ < static_cast<int>(homeRows_.size())) {
        connectHomeRow(homeRows_[static_cast<size_t>(homeSel_)], true);
        return;
    }
    // A name dials the best match; an ID, address or link dials as typed.
    std::string q = remoteIdInput_;
    q.erase(0, q.find_first_not_of(" \t"));
    if (!q.empty() && !homeRows_.empty() && CryptoUtils::parseDeskId(q) == 0 && q.find_first_of(".:") == std::string::npos &&
        std::any_of(q.begin(), q.end(), [](unsigned char c) { return std::isalpha(c) != 0; })) {
        connectHomeRow(homeRows_.front(), true);
        return;
    }
    initiateConnection();
}

void AppUi::removeHomeDesk(const HomeRow& row) {
    std::optional<RecentSessionEntry> removed;
    for (const auto& e : identity_.recentSessions()) {
        if (e.deskId == row.deskId) {
            removed = e;
            break;
        }
    }
    identity_.removeRecentSession(row.deskId);
    network_.storePeerPicture(row.deskId, {});   // drops the cached file; Undo gets the row back without a picture until the next connect
    homeSel_ = -1;
    showToast("Removed " + row.name, false, 6000);
    if (removed) toastAction_ = { "Undo", [this, e = *removed]() { undoHomeRemove(e); } };
}

void AppUi::undoHomeRemove(const RecentSessionEntry& e) {
    // shortcut: the desk comes back at the top of the list, not at its old place; keep an index if people mind
    identity_.addOrUpdateRecentSession(e.deskId, e.hostname, e.address, e.alias, e.tag, e.notes);
    if (e.isFavorite) identity_.toggleFavoriteSession(e.deskId);
}

void AppUi::openHomeMenu(const HomeRow& row, float x, float y) {
    homeMenuRow_ = row;
    homeMenuX_ = x;
    homeMenuY_ = y;
    if (!homeMenu_) {
        homeMenuAnimT_ = 0.0f;
        homeMenuAnimVel_ = 0.0f;
    }
    homeMenu_ = true;
    shell_->invalidate();
}

void AppUi::drawHomeMenu(float winW, float winH) {
    if (homeMenuAnimT_ <= 0.004f && !homeMenu_) return;
    const HomeRow row = homeMenuRow_;
    std::vector<MenuEntry> items;
    items.push_back({ "home_menu_connect", "Connect", false, [this, row]() { connectHomeRow(row, false); } });
    items.push_back({ "home_menu_files", "Send files\xE2\x80\xA6", false, [this, row]() {
        connectHomeRow(row, false);
        drawerTab_ = DrawerTab::FilesAndClip;
        showFileDrawer_ = true;
    } });
    if (row.deskId > 0) {
        items.push_back({ "home_menu_fav", row.favorite ? "Remove from favorites" : "Add to favorites", false, [this, row]() {
            if (!row.saved) identity_.addOrUpdateRecentSession(row.deskId, row.hostname, "");   // an address would push out the desk that had it before
            identity_.toggleFavoriteSession(row.deskId);
        } });
        items.push_back({ "home_menu_edit", "Rename & tags\xE2\x80\xA6", false, [this, row]() { openDeskEdit(row); } });
        items.push_back({ "home_menu_copy", "Copy desk ID", false, [this, row]() { copyText(CryptoUtils::formatDeskId(row.deskId), "Desk ID copied"); } });
        if (shell_->has(ui::Capability::DesktopShortcut)) {
            items.push_back({ "home_menu_lnk", "Create desktop shortcut", false, [this, row]() {
                if (ShortcutManager::createDesktopShortcut(std::to_string(row.deskId), row.alias)) {
                    showToast("Desktop shortcut created: " + row.name);
                } else {
                    showToast("Couldn't create the desktop shortcut", true);
                }
            } });
        }
        if (row.saved) items.push_back({ "home_menu_remove", "Remove", true, [this, row]() { removeHomeDesk(row); } });
    }

    drawPopoverMenu(items, homeMenuX_, homeMenuY_, false, homeMenu_, homeMenuAnimT_, winW, winH, "home_menu");
}

void AppUi::openDeskEdit(const HomeRow& row) {
    editingDesk_ = row;
    editAliasInput_ = row.alias;
    editTagInput_ = row.tag;
    editNotesInput_ = row.notes;
    showAddressBookEditModal_ = true;
    focusedField_ = FocusedField::EditAlias;
}

// The boxes go, so typing must not stay in them
void AppUi::closeDeskEdit() {
    showAddressBookEditModal_ = false;
    focusedField_ = activeTab_ == ActiveTab::Dashboard ? FocusedField::RemoteId : FocusedField::None;
}

void AppUi::saveDeskEdit() {
    const auto saved = identity_.recentSessions();
    if (std::none_of(saved.begin(), saved.end(), [this](const RecentSessionEntry& e) { return e.deskId == editingDesk_.deskId; })) {
        // Only seen on this network, or gone from the list since: keep it, or the name is lost. No address: it would push out the desk that had it before
        identity_.addOrUpdateRecentSession(editingDesk_.deskId, editingDesk_.hostname, "");
    }
    identity_.updateRecentSessionMetadata(editingDesk_.deskId, editAliasInput_, editTagInput_, editNotesInput_);
    closeDeskEdit();
    showToast("Desk saved");
}

static constexpr const char* kLookingForDesks = "Looking for desks on this network\xE2\x80\xA6";

void AppUi::refreshNearby() {
    network_.sendDiscoveryQuery(0);
    showToast(kLookingForDesks);
}

// Every context menu looks and moves the same: a card at the anchor (left edge, or right edge when alignRight) that flips
// above when it would run off the bottom, and grows 0.95 -> 1 from the anchor. A pick or a click outside closes it.
void AppUi::drawSegmented(const UiRect& r, const std::vector<MenuEntry>& segs, int active) {
    fillRoundRect(r, 8.0f, COL_SEC_BTN_BG);
    const float w = (r.width() - 4.0f) / static_cast<float>(segs.size());
    auto segRect = [&](float i) { return UiRect{ r.left + 2.0f + w * i, r.top + 2.0f, r.left + 2.0f + w * (i + 1.0f), r.bottom - 2.0f }; };
    if (active >= 0) {   // one raised pill that slides to the chosen segment
        WidgetAnimState& mark = widgetAnims_[segs.front().id + "_mark"];
        if (!mark.toggleInitialized) {
            mark.toggleT = static_cast<float>(active);
            mark.toggleInitialized = true;
        } else if (stepSpring(mark.toggleT, mark.toggleVel, static_cast<float>(active), theme::motion::select.omega, theme::motion::select.zeta, lastDt_)) {
            inlineAnimActive_ = true;
        }
        const UiRect pill = segRect(mark.toggleT);
        fillRoundRect(pill.offset(0.0f, 1.0f), 6.5f, rgba(0, 0, 0, 0.10f));
        fillRoundRect(pill, 6.5f, COL_BG_RAISED);
    }
    for (size_t i = 0; i < segs.size(); ++i) {
        const bool on = static_cast<int>(i) == active;
        drawButton(segs[i].id, segRect(static_cast<float>(i)), segs[i].label, ui::Color{ 0, 0, 0, 0 },
                   on ? ui::Color{ 0, 0, 0, 0 } : withAlpha(COL_SEC_BTN_HV, 0.7f), on ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY, 6.5f,
                   segs[i].act, ui::FontRole::Small, COL_TEXT_PRIMARY);
    }
}

void AppUi::drawPopoverMenu(const std::vector<MenuEntry>& items, float anchorX, float anchorY, bool alignRight,
                            bool& open, float animT, float winW, float winH, const std::string& idPrefix, float above) {
    if (items.empty()) return;
    const float pad = 6.0f, groupH = 27.0f;
    float w = 212.0f;
    for (const auto& e : items) w = std::max(w, std::min(360.0f, std::ceil(canvas_->measureTextWidth(e.label, ui::FontRole::Body)) + 2.0f * pad + 20.0f + (e.checked ? 24.0f : 0.0f)));
    for (const auto& e : items) w = std::max(w, std::min(360.0f, std::ceil(canvas_->measureTextWidth(e.group, ui::FontRole::Small)) + 2.0f * pad + 20.0f));
    const bool sep = items.back().danger;
    const float textW = w - 2.0f * pad - 20.0f;
    auto groupWraps = [&](const std::string& g) { return canvas_->measureTextWidth(g, ui::FontRole::Small) > textW; };
    auto groupHeight = [&](const std::string& g) {
        return groupWraps(g) ? std::max(groupH, std::ceil(canvas_->measureTextBlock(g, ui::FontRole::Tooltip, textW).y) + 12.0f) : groupH;
    };
    float groupsH = 0.0f;
    for (size_t i = 0; i < items.size(); ++i) if (!items[i].group.empty() && (i == 0 || items[i].group != items[i - 1].group)) groupsH += groupHeight(items[i].group);
    const float fixedH = pad * 2.0f + groupsH + (sep ? 9.0f : 0.0f);
    const float minTop = panelTop() > 0.0f ? panelTop() + 4.0f : 8.0f;
    const float itemH = std::clamp((winH - minTop - 8.0f - fixedH) / static_cast<float>(items.size()), 20.0f, 32.0f);   // closer rows on a small screen
    const float h = fixedH + itemH * static_cast<float>(items.size());
    const float left = std::clamp(alignRight ? anchorX - w : anchorX, 8.0f, std::max(8.0f, winW - w - 8.0f));
    const bool up = anchorY + h > winH - 8.0f;
    if (up && above >= 0.0f) anchorY = above;   // over the button it hangs from, not over the button itself
    const float top = up ? std::max(minTop, anchorY - h) : anchorY;
    const UiRect menu = { left, top, left + w, top + h };

    if (open) {
        clickRegions_.push_back({ { 0.0f, 0.0f, winW, winH }, idPrefix + "_scrim", [&open]() { open = false; }, false });
        clickRegions_.push_back({ menu, idPrefix + "_absorb", []() {}, false });
    }
    const float t = std::clamp(animT, 0.0f, 1.0f);
    const ui::Transform2D prev = canvas_->transform();
    const float s = 0.95f + 0.05f * t;
    canvas_->setTransform(ui::Transform2D::scale(s, s, anchorX, anchorY) * prev);
    canvas_->pushOpacity(t);
    drawCardShadow(menu, 10.0f, 1.2f);
    fillRoundRect(menu, 10.0f, COL_BG_CARD);
    strokeRoundRect(menu, 10.0f, COL_BORDER, 1.0f);
    float y = menu.top + pad;
    std::string group;
    const size_t regions = clickRegions_.size();
    for (const auto& e : items) {
        if (e.group != group) {
            group = e.group;
            const float gh = groupHeight(group);
            drawText(group, { menu.left + pad + 10.0f, y + 5.0f, menu.right - pad - 10.0f, y + gh },
                     groupWraps(group) ? ui::FontRole::Tooltip : ui::FontRole::Small, COL_TEXT_MUTED);
            if (open && !e.groupTip.empty()) {
                const UiRect head = { menu.left + pad, y, menu.right - pad, y + gh };
                clickRegions_.push_back({ head, idPrefix + "_head", []() {}, false });
                activeTooltips_.push_back({ head, e.groupTip, idPrefix + "_head" });
            }
            y += gh;
        }
        if (e.danger) {
            fillRoundRect({ menu.left + 10.0f, y + 4.0f, menu.right - 10.0f, y + 5.0f }, 0.0f, COL_BORDER);
            y += 9.0f;
        }
        const UiRect r = { menu.left + pad, y, menu.right - pad, y + itemH };
        drawButton(e.id, r, "", ui::Color{ 0, 0, 0, 0 }, e.danger ? withAlpha(COL_DANGER, 0.12f) : COL_SEC_BTN_HV,
                   COL_TEXT_PRIMARY, 6.0f, [&open, act = e.act]() {
                       open = false;
                       act();
                   }, ui::FontRole::Body);
        drawText(e.label, { r.left + 10.0f, r.top, r.right - (e.checked ? 30.0f : 10.0f), r.bottom }, ui::FontRole::Body,
                 e.danger ? COL_DANGER_TEXT : COL_TEXT_PRIMARY);
        if (e.checked) drawIcon(UiIcon::Check, r.right - 16.0f, r.centerY(), COL_TEXT_ACCENT, 0.9f);
        y += itemH;
    }
    if (!open) clickRegions_.erase(clickRegions_.begin() + static_cast<std::ptrdiff_t>(regions), clickRegions_.end());   // fading away
    canvas_->popOpacity();
    canvas_->setTransform(prev);
}

void AppUi::copyText(const std::string& text, const std::string& done) {
    if (ClipboardManager::setClipboardUtf8(text)) showToast(done);
    else showToast("Couldn't copy. Another app is using the clipboard. Try again.", true);
}

void AppUi::startUpdate() {
    if (isDownloadingUpdate_) return;
    if (isCheckingUpdates_ && !latestUpdateInfo_.updateRequired) {   // the window about the other desk's version, before GitHub answered
        showToast("Still checking for updates. Try again in a moment.");
        return;
    }

    const std::string dlUrl = latestUpdateInfo_.directDownloadUrl;
    if (!shell_->has(ui::Capability::AutoUpdate) || dlUrl.empty()) {
        shell_->openUrl(latestUpdateInfo_.releaseUrl.empty()
            ? "https://github.com/oocsng/cppdesk/releases/latest"
            : latestUpdateInfo_.releaseUrl);
        return;
    }

    isDownloadingUpdate_ = true;
    updateDownloadProgress_ = 0.0f;
    updateDownloadedBytes_ = 0;
    updateTotalBytes_ = latestUpdateInfo_.assetSizeBytes;
    updateSpeedBps_ = 0.0;
    updateStatusMsg_ = "Connecting to download server...";
    shell_->invalidate();

    auto doneBox = downloadDoneBox_;
    shell_->startUpdateDownload(dlUrl, latestUpdateInfo_.assetSizeBytes, latestUpdateInfo_.assetSha256,
        latestUpdateInfo_.latestVersion, [doneBox](bool ok, const std::string& message) {
            std::lock_guard<std::mutex> lk(doneBox->mtx);
            if (!doneBox->alive) return;
            doneBox->ok = ok;
            doneBox->message = message;
            doneBox->ready = true;
        });
}

void AppUi::drawDashboardView(const UiRect& bounds, float alpha) {
    if (alpha <= 0.01f) return;
    if (alpha < 0.995f) canvas_->pushOpacity(alpha);

    const float colW = std::min(656.0f, bounds.width() - 64.0f);
    const float mx = std::floor(bounds.left + (bounds.width() - colW) * 0.5f), mrx = mx + colW;
    const bool gridOn = homeGridSelect_ && fleet_.size() == 0;
    float y = bounds.top + std::min(20.0f, bounds.height() * 0.03f);

    // ========== TITLE, UPDATE BUTTON, "..." ==========
    float right = mrx;
    if (!gridOn) {
        homeMoreRect_ = { mrx - 24.0f, y + 3.0f, mrx + 8.0f, y + 35.0f };   // the dots line up with the column
        drawIconButton("home_more", homeMoreRect_, UiIcon::Dots, "More", false, [this]() { homeMore_ = true; });
        right = homeMoreRect_.left - 8.0f;
    }
    drawText(gridOn ? "Group control" : dashboardFilterTag_ == "All" ? "Desks" : dashboardFilterTag_, { mx, y, right - 150.0f, y + 38.0f },
             ui::FontRole::Title, COL_TEXT_PRIMARY);
    if (latestUpdateInfo_.success && latestUpdateInfo_.updateRequired) {   // beside the title
        std::string ver = latestUpdateInfo_.latestVersion;
        if (!ver.empty() && (ver[0] == 'v' || ver[0] == 'V')) ver.erase(0, 1);
        const float frac = std::clamp(updateDownloadProgress_, 0.0f, 1.0f);
        const std::string label = isDownloadingUpdate_ ? "Updating " + std::to_string(static_cast<int>(frac * 100.0f)) + "%"
                                                       : (shell_->has(ui::Capability::AutoUpdate) ? "Update to v" : "Get v") + ver;
        const float pillW = canvas_->measureTextWidth(isDownloadingUpdate_ ? "Updating 100%" : label, ui::FontRole::Small) + 28.0f;
        const float inT = 1.0f - std::pow(1.0f - std::clamp(updatePillT_, 0.0f, 1.0f), 3.0f);   // ease-out; fade, plus a 4 px slide unless motion is reduced
        const float slide = reduceMotionActive() ? 0.0f : 4.0f * (1.0f - inT);
        const float a = inT;
        const UiRect pill = { right - pillW, y + 5.0f + slide, right, y + 33.0f + slide };
        if (isDownloadingUpdate_) {   // the fill is the download progress
            fillRoundRect(pill, 14.0f, withAlpha(COL_PRIMARY_ACCENT, 0.16f * a));
            if (frac > 0.0f) fillRoundRect({ pill.left, pill.top, pill.left + pillW * frac, pill.bottom }, 14.0f, withAlpha(COL_PRIMARY_ACCENT, 0.35f * a));
            drawButton("home_update_pill", pill, label, withAlpha(COL_PRIMARY_ACCENT, 0.0f), withAlpha(COL_PRIMARY_ACCENT, 0.0f),
                       withAlpha(COL_TEXT_ACCENT, a), 14.0f, [this]() { startUpdate(); }, ui::FontRole::Small);
        } else {
            drawButton("home_update_pill", pill, label, withAlpha(COL_PRIMARY_ACCENT, a), withAlpha(COL_PRIMARY_ACCENT_HV, a),
                       withAlpha(COL_TEXT_ON_ACCENT, a), 14.0f, [this]() { startUpdate(); }, ui::FontRole::Small);
        }
    }
    y += 52.0f;

    // ========== CONNECT ROW ==========
    if (gridOn) {
        drawText("Select paired desks on this network to control them together.", { mx, y, mrx, y + 24.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY);
        y += 40.0f;
    } else {
        const float connectW = 92.0f, gap = 10.0f, pwFull = std::clamp(colW * 0.28f, 150.0f, 184.0f);
        // The password box opens once there is something to connect to
        const bool wantPw = !remoteIdInput_.empty() || homeSel_ >= 0 || !remotePasswordInput_.empty() || focusedField_ == FocusedField::RemotePassword;
        const float pwT = std::clamp(glideTo("home_pw", wantPw ? 100.0f : 0.0f) / 100.0f, 0.0f, 1.0f);
        const float idRight = mrx - connectW - gap - (pwFull + gap) * pwT;
        drawTextField("field_remote_id", FocusedField::RemoteId, { mx, y, idRight, y + 40.0f }, remoteIdInput_, "Desk ID or name", false);
        if (pwT > 0.01f) {
            const UiRect pwField = { idRight + gap, y, idRight + gap + pwFull * pwT, y + 40.0f };
            canvas_->pushOpacity(pwT);
            drawTextField("field_remote_pw", FocusedField::RemotePassword, pwField, remotePasswordInput_, "Password or code", true);
            canvas_->popOpacity();
            if (!wantPw) clickRegions_.pop_back();   // closing: nothing to click
        }
        drawButton("btn_connect", { mrx - connectW, y, mrx, y + 40.0f }, "Connect",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() { connectFromHomeBar(); });
        y += 60.0f;
    }

    // ========== DESK LIST ==========
    const float footH = gridOn ? 64.0f : 0.0f;
    const float rx0 = mx - 10.0f, rx1 = mrx + 10.0f;   // rows reach past the column so their contents line up with it
    const UiRect listR = { rx0, y, rx1 + 10.0f, bounds.bottom - footH };
    homeListRect_ = listR;
    homeRowRects_.clear();
    homeRowTops_.clear();
    const float rowH = 60.0f, headH = 40.0f;

    if (gridOn) {
        // Tickable: paired and seen directly on this network. Paired desks discovery does not see are listed as offline.
        homeRows_.clear();
        const auto eligible = FleetManager::eligibleMembers(identity_, network_.discoveredPeers());
        std::vector<PairedPeer> offline;
        for (const auto& p : identity_.pairedHosts())
            if (std::none_of(eligible.begin(), eligible.end(), [&](const FleetMember& m) { return m.deskId == p.deskId; }))
                offline.push_back(p);
        auto isPicked = [this](uint64_t id) { return std::find(fleetPicked_.begin(), fleetPicked_.end(), id) != fleetPicked_.end(); };
        const size_t picked = static_cast<size_t>(std::count_if(eligible.begin(), eligible.end(),
                                                                [&](const FleetMember& m) { return isPicked(m.deskId); }));
        canvas_->pushClip(listR);
        float ry = listR.top - homeScroll_;
        if (eligible.empty()) {
            drawText(offline.empty() ? "No paired desks yet. Connect to a desk once and choose Pair."
                                     : "None of your paired desks are on this network right now.",
                     { mx, ry, mrx, ry + 40.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY);
            ry += 48.0f;
        }
        for (const auto& m : eligible) {
            const UiRect row = { rx0, ry, rx1, ry + rowH };
            const bool on = isPicked(m.deskId);
            const bool can = on || picked < FleetManager::kMaxMembers;
            const std::string rid = "fleet_pick_" + std::to_string(m.deskId);
            const float hT = std::clamp(widgetAnims_[rid].hoverT, 0.0f, 1.0f);
            fillRoundRect(row, 10.0f, lerpColor(COL_BG_MAIN, on ? COL_BG_SELECTED : COL_BG_SUBTLE, on ? 1.0f : hT));
            const UiRect box = { row.left + 10.0f, row.centerY() - 10.0f, row.left + 30.0f, row.centerY() + 10.0f };
            if (on) {
                fillRoundRect(box, 6.0f, COL_PRIMARY_ACCENT);
                drawText("\xE2\x9C\x93", box, ui::FontRole::Small, COL_TEXT_ON_ACCENT, ui::HAlign::Center, ui::VAlign::Center);
            } else {
                strokeRoundRect(box, 6.0f, can ? COL_BORDER_ALT : COL_BORDER, 1.5f);
            }
            drawText(m.name, { row.left + 44.0f, row.top, row.right - 130.0f, row.bottom }, ui::FontRole::BodyBold,
                     can ? COL_TEXT_PRIMARY : COL_TEXT_MUTED);
            drawText(CryptoUtils::formatDeskId(m.deskId), { row.right - 126.0f, row.top, row.right - 10.0f, row.bottom },
                     ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Trailing);
            if (can && row.bottom <= listR.bottom && row.top >= listR.top) {   // a clipped row is not clickable
                clickRegions_.push_back({ row, rid, [this, id = m.deskId]() {
                    auto it = std::find(fleetPicked_.begin(), fleetPicked_.end(), id);
                    if (it != fleetPicked_.end()) fleetPicked_.erase(it);
                    else fleetPicked_.push_back(id);
                }, false });
            }
            ry += rowH + 2.0f;
        }
        for (const auto& p : offline) {
            const UiRect row = { rx0, ry, rx1, ry + rowH };
            strokeRoundRect({ row.left + 10.0f, row.centerY() - 10.0f, row.left + 30.0f, row.centerY() + 10.0f }, 6.0f, COL_BORDER, 1.5f);
            drawText(peerName(p.hostname), { row.left + 44.0f, row.top, row.right - 130.0f, row.bottom }, ui::FontRole::BodyBold, COL_TEXT_MUTED);
            drawText("Offline", { row.right - 126.0f, row.top, row.right - 10.0f, row.bottom }, ui::FontRole::Small,
                     COL_TEXT_MUTED, ui::HAlign::Trailing);
            ry += rowH + 2.0f;
        }
        canvas_->popClip();
        homeMaxScroll_ = std::max(0.0f, ry + homeScroll_ - listR.bottom);

        const float by = bounds.bottom - 16.0f - 36.0f;
        drawButton("fleet_pick_cancel", { mrx - 270.0f, by, mrx - 160.0f, by + 36.0f }, "Cancel",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 9.0f, [this]() {
                       homeGridSelect_ = false;
                       fleetPicked_.clear();
                   }, ui::FontRole::Small);
        const UiRect openBtn = { mrx - 150.0f, by, mrx, by + 36.0f };
        const std::string openLabel = "Open grid (" + std::to_string(picked) + ")";
        if (picked == 0) {   // disabled: nothing ticked
            fillRoundRect(openBtn, 9.0f, COL_SEC_BTN_BG);
            drawText(openLabel, openBtn, ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center, ui::VAlign::Center);
        } else {
            std::vector<FleetMember> chosen;
            for (const auto& m : eligible)
                if (isPicked(m.deskId)) chosen.push_back(m);
            drawButton("fleet_pick_open", openBtn, openLabel, COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 9.0f,
                       [this, chosen]() {
                           homeGridSelect_ = false;
                           fleetPicked_.clear();
                           openFleetGrid(chosen);
                       }, ui::FontRole::Small);
        }
    } else {
        size_t nearbyStart = 0;
        const std::vector<HomeRow> before = std::exchange(homeRows_, buildHomeRows(nearbyStart));
        for (int* at : { &homeSel_, &homeLastClickRow_ }) {   // both stay on their desk when the list changes, or on none
            if (*at < 0 || *at >= static_cast<int>(before.size())) {
                *at = -1;
                continue;
            }
            const HomeRow& was = before[static_cast<size_t>(*at)];
            const auto now = std::find_if(homeRows_.begin(), homeRows_.end(), [&](const HomeRow& r) {
                return r.deskId == was.deskId && (was.deskId > 0 || r.endpoint == was.endpoint);
            });
            *at = now == homeRows_.end() ? -1 : static_cast<int>(now - homeRows_.begin());
        }

        if (homeRows_.empty()) {
            const bool nothingAtAll = identity_.recentSessions().empty() && network_.discoveredPeers().empty();
            const uint64_t typedId = CryptoUtils::parseDeskId(remoteIdInput_);
            const std::string title = nothingAtAll ? "No desks yet" : "No desks match";
            const std::string body = nothingAtAll ? "Enter a desk ID above. Desks on your network also appear here."
                                   : typedId != 0 ? "Press Enter to connect to " + CryptoUtils::formatDeskId(typedId) + "."
                                   : dashboardFilterTag_ == "Favorites" && remoteIdInput_.empty() ? "Add a desk to favorites from its menu."
                                   : dashboardFilterTag_ == "Nearby" && remoteIdInput_.empty() ? "Desks on this network appear here."
                                                                                              : "Try another name or ID.";
            const float cy = listR.top + std::min(140.0f, listR.height() * 0.4f);
            drawText(title, { mx, cy - 26.0f, mrx, cy }, ui::FontRole::Subheading, COL_TEXT_PRIMARY, ui::HAlign::Center);
            drawText(body, { mx, cy + 2.0f, mrx, cy + 24.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY, ui::HAlign::Center);
        }

        canvas_->pushClip(listR);
        float ry = 0.0f;
        std::vector<std::string> shown;
        for (size_t i = 0; i < homeRows_.size(); ++i) {
            const HomeRow& row = homeRows_[i];
            if (i == nearbyStart && i > 0 && dashboardFilterTag_ == "All") {
                const float hy = listR.top + glideTo("home_y_nearby", ry) - homeScroll_;
                drawText("Nearby", { mx, hy + 14.0f, mrx, hy + headH - 4.0f }, ui::FontRole::Small, COL_TEXT_MUTED);
                ry += headH;
            }
            // Rows cascade in 30 ms apart the first time Home shows. After that they glide to a new place
            const float introT = std::clamp((homeIntroT_ - 0.03f * static_cast<float>(std::min<size_t>(i, 10))) / 0.16f, 0.0f, 1.0f);
            const float introE = 1.0f - (1.0f - introT) * (1.0f - introT);
            const std::string key = "home_y_" + (row.deskId != 0 ? std::to_string(row.deskId) : row.endpoint);
            shown.push_back(key);
            const float top = listR.top + glideTo(key, ry) - homeScroll_ + (1.0f - introE) * 8.0f;
            const UiRect rr = { rx0, top, rx1, top + rowH };
            const float at = listR.top + ry - homeScroll_;   // clicks go by where the row is headed
            homeRowTops_.push_back(ry);
            homeRowRects_.push_back({ rr.left, std::max(at, listR.top), rr.right, std::min(at + rowH, listR.bottom) });
            ry += rowH;
            if (rr.bottom < listR.top || rr.top > listR.bottom) continue;

            const std::string rid = "home_row_" + std::to_string(i);
            const std::string cid = "home_conn_" + std::to_string(i);
            const std::string oid = "home_more_" + std::to_string(i);
            // Added up, not the largest: as the pointer goes from the row to a button one falls while the other rises
            const float hT = std::clamp(widgetAnims_[rid].hoverT + widgetAnims_[cid].hoverT + widgetAnims_[oid].hoverT, 0.0f, 1.0f);
            const bool sel = static_cast<int>(i) == homeSel_;
            canvas_->pushOpacity(introE);
            if (sel || hT > 0.01f) fillRoundRect({ rr.left, rr.top + 1.0f, rr.right, rr.bottom - 2.0f }, 10.0f, sel ? COL_BG_SELECTED : withAlpha(COL_BG_SUBTLE, hT));
            if (i + 1 < homeRows_.size() && i + 1 != nearbyStart) fillRoundRect({ mx + 50.0f, rr.bottom - 1.0f, mrx, rr.bottom }, 0.0f, COL_BORDER);

            const UiRect hit = homeRowRects_.back();
            clickRegions_.push_back({ hit, rid, [this, i]() {
                const uint64_t now = shell_->nowMs();
                const bool twice = homeLastClickRow_ == static_cast<int>(i) && now - homeLastClickTick_ < 450;
                homeLastClickRow_ = static_cast<int>(i);
                homeLastClickTick_ = now;
                homeSel_ = static_cast<int>(i);
                homeMenu_ = false;
                if (twice && i < homeRows_.size()) connectHomeRow(homeRows_[i], false);
            }, false });

            drawAvatar(mx + 18.0f, rr.centerY(), 18.0f,
                       row.deskId != 0 ? row.deskId : std::hash<std::string>{}(row.endpoint), row.name, 1.0f);

            const bool showActions = hT > 0.5f || sel;
            const float textRight = mrx - (showActions ? 160.0f : 170.0f);
            drawText(row.name, { mx + 50.0f, rr.top + 11.0f, textRight, rr.top + 31.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            drawText(row.sub, { mx + 50.0f, rr.top + 31.0f, textRight, rr.top + 49.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);

            float cx = mrx;
            if (row.favorite) {
                drawIconStar(cx - 7.0f, rr.centerY(), 7.5f, COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT, 0.8f);   // a full line would fill the notches
                cx -= 24.0f;
            }
            if (showActions) {
                const size_t firstRegion = clickRegions_.size();
                const UiRect more = { cx - 32.0f, rr.centerY() - 16.0f, cx, rr.centerY() + 16.0f };
                drawIconButton(oid, more, UiIcon::Dots, "More", false, [this, i, more]() {
                    if (i < homeRows_.size()) {
                        homeSel_ = static_cast<int>(i);
                        openHomeMenu(homeRows_[i], more.right - 212.0f, more.bottom + 4.0f);
                    }
                });
                const UiRect conn = { more.left - 88.0f, more.top, more.left - 6.0f, more.bottom };
                drawButton(cid, conn, "Connect", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f, [this, i]() {
                    if (i < homeRows_.size()) connectHomeRow(homeRows_[i], homeSel_ == static_cast<int>(i));   // the box shows for the selected row
                }, ui::FontRole::Small);
                for (size_t k = firstRegion; k < clickRegions_.size(); ++k) {   // no clicks where the list is cut off
                    clickRegions_[k].rect.top = std::max(clickRegions_[k].rect.top, listR.top);
                    clickRegions_[k].rect.bottom = std::min(clickRegions_[k].rect.bottom, listR.bottom);
                }
            } else {
                auto status = [&](const std::string& s) {
                    const float sw = canvas_->measureTextWidth(s, ui::FontRole::Small) + 2.0f;
                    drawText(s, { cx - sw, rr.top, cx, rr.bottom }, ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Trailing);
                    cx -= sw + 14.0f;
                };
                const bool open = std::any_of(sessionTabs_.tabs().begin(), sessionTabs_.tabs().end(), [&](const SessionTab& tab) {
                    return tab.deskId != 0 && tab.deskId == row.deskId && tab.state == ViewerConnectionState::Connected; });
                if (open) status("Connected");
                else if (row.live) status("Nearby");
                if (row.paired) status("Paired");
            }
            canvas_->popOpacity();
        }
        canvas_->popClip();
        // Forget the places of rows that are gone, so they do not glide in from there later
        std::erase_if(widgetAnims_, [&](const auto& a) {
            return a.first.rfind("home_y_", 0) == 0 && a.first != "home_y_nearby" && std::find(shown.begin(), shown.end(), a.first) == shown.end();
        });
        homeMaxScroll_ = std::max(0.0f, listR.top + ry + 16.0f - listR.bottom);
    }
    homeScroll_ = std::clamp(homeScroll_, 0.0f, homeMaxScroll_);
    if (homeMaxScroll_ > 0.5f) {   // a thin thumb says the list scrolls
        const float trackH = listR.height() - 16.0f;
        const float thumbH = std::max(28.0f, trackH * listR.height() / (listR.height() + homeMaxScroll_));
        const float thumbY = listR.top + 8.0f + (trackH - thumbH) * (homeScroll_ / homeMaxScroll_);
        fillRoundRect({ listR.right - 5.0f, thumbY, listR.right - 2.0f, thumbY + thumbH }, 1.5f, withAlpha(COL_TEXT_MUTED, 0.5f));
    }

    if (homeMenu_ || homeMenuAnimT_ > 0.004f) drawHomeMenu(bounds.right, bounds.bottom);
    if (homeMore_ || homeMoreAnimT_ > 0.004f) {
        std::vector<MenuEntry> items;
        if (fleet_.size() == 0) items.push_back({ "dash_fleet", "Group control\xE2\x80\xA6", false, [this]() { pickGroup(); } });
        items.push_back({ "btn_refresh_lan", "Refresh", false, [this]() { refreshNearby(); } });
        drawPopoverMenu(items, homeMoreRect_.right, homeMoreRect_.bottom + 4.0f, true, homeMore_, homeMoreAnimT_, bounds.right, bounds.bottom, "home_more_menu");
    }
    if (alpha < 0.995f) canvas_->popOpacity();
}


std::string AppUi::sessionTabTitle(const SessionTab& tab) {
    return !tab.title.empty() ? tab.title : !tab.targetInput.empty() ? tab.targetInput : "Desk " + std::to_string(tab.deskId);
}

// Files first: on Linux the file manager that copied them offers their paths as text too
void AppUi::sendClipboard() {
    if (network_.offerClipboardFilesNow()) {
        showToast("Files are ready to paste on the other desk");
        return;
    }
    std::string text = ClipboardManager::getClipboardUtf8();
#if !defined(_WIN32)
    std::vector<VirtualFileEntry> files;
    std::vector<std::wstring> paths;
    if (ShellClipboard::getLocalClipboardFiles(files, paths)) text.clear();   // their paths or names are not what was copied
#endif
    if (text.empty()) showToast("Nothing was sent. Copied files need clipboard sharing on, and at most 2 GB.", true);
    else if (network_.pushLocalClipboardNow(std::move(text))) showToast("Clipboard sent");
}

// Leaving a session: everything that runs on it stops first.
void AppUi::endSession() {
    if (sessionRecorder_.isRecording()) sessionRecorder_.stopRecording();
    if (network_.isVoiceIntercomActive()) network_.stopVoiceIntercom();
    clearRewind();
    showRewindScrubber_ = false;
    rewindFrozen_ = false;
    rewindOffsetMs_ = 0;
    if (network_.isRebootPending()) network_.cancelAutoReconnection();
    network_.disconnectViewer();
    network_.forgetClipboardHistory();
    hardResetViewerUiState();
    if (sessionTabs_.tabCount() > 0) {
        closeSessionTab(sessionTabs_.activeTabId());
    } else {
        switchTab(ActiveTab::Dashboard);
        showToast("Disconnected");
    }
}

// One bar on a session: sidebar button, tabs, the everyday controls, the rest in a menu, and End.
void AppUi::drawSessionBar(const UiRect& bar, const ViewerSessionStats& stats) {
    fillRoundRect(bar, 0.0f, COL_BG_MAIN);
    fillRoundRect({ bar.left, bar.bottom - 1.0f, bar.right, bar.bottom }, 0.0f, COL_BORDER);
    const float top = bar.top + 6.0f, bottom = bar.bottom - 6.0f, cy = bar.centerY();

    // Right side, from the edge inwards
    float right = bar.right - buttonsBeside() - 46.0f;   // the theme button and the window's own come after it
    auto place = [&](float w) {
        const UiRect r = { right - w, top, right, bottom };
        right = r.left - 4.0f;
        return r;
    };
    drawButton("sess_disconnect", place(52.0f), "End", ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_DANGER, 0.12f), COL_DANGER_TEXT, 7.0f,
               [this]() { endSession(); }, ui::FontRole::BodyBold);

    sessMoreBtnRect_ = place(32.0f);
    drawIconButton("sess_more", sessMoreBtnRect_, UiIcon::Dots, "More", false, [this]() {
        if (!sessMore_) sessMoreAnimT_ = 0.0f;
        sessMore_ = true;
    });
    drawIconButton("sess_fullscreen", place(32.0f), UiIcon::Fullscreen, "Full screen", false, [this]() { toggleFullscreen(); });

    const uint32_t unreadChat = network_.unreadChatCount();
    const bool chatOpen = showFileDrawer_ && drawerTab_ == DrawerTab::LiveChat;
    const UiRect chatRect = place(32.0f);
    drawIconButton("sess_chat", chatRect, UiIcon::Chat, unreadChat > 0 ? "Chat (" + std::to_string(unreadChat) + " new)" : "Chat", chatOpen, [this]() { toggleChat(); });
    if (unreadChat > 0) drawBadge(chatRect, COL_BG_MAIN);

    const bool muted = network_.isAudioMuted();
    sessAudioBtnRect_ = place(32.0f);
    drawIconButton("sess_audio_btn", sessAudioBtnRect_, muted ? UiIcon::SoundOff : UiIcon::Sound,
                   muted ? "Sound: muted" : "Sound: " + std::to_string(network_.audioVolume()) + "%", false,
                   [this]() { showAudioVolumePopup_ = !showAudioVolumePopup_; });

    const bool canControl = (stats.grantedPermissions & PERM_INPUT) != 0;
    const bool inputActive = canControl && remoteInputEnabled_;
    drawIconButton("sess_input_toggle", place(32.0f), UiIcon::Pointer, inputActive ? "Control: on" : "View only", inputActive, [this, canControl]() {
        if (canControl) {
            remoteInputEnabled_ = !remoteInputEnabled_;
            if (!remoteInputEnabled_) network_.sendReleaseAllModifiers();
            showToast(remoteInputEnabled_ ? "Control on" : "View only");
        } else {
            showToast("The remote desk doesn't allow mouse and keyboard control", true);
        }
    });

    right -= 8.0f;   // 8 more pixels between Deskpal and the Pointer control button
    const bool words = bar.width() >= 640.0f;
    drawDeskpalButton("sess_deskpal", place(words ? 45.0f + std::ceil(canvas_->measureTextWidth(ai::kDeskpal, ui::FontRole::Body)) : 32.0f), words);

    // A recording or a live microphone always shows, with its own stop
    const bool recording = snapshotSessionBusy_ || sessionRecorder_.isRecording();
    if (recording) {
        const uint64_t sec = snapshotSessionBusy_ ? 75 : sessionRecorder_.durationSeconds();
        char time[24];
        std::snprintf(time, sizeof(time), "%llu:%02llu", (unsigned long long)(sec / 60), (unsigned long long)(sec % 60));
        const UiRect r = place(38.0f + std::ceil(canvas_->measureTextWidth(sec >= 600 ? "00:00" : "0:00", ui::FontRole::BodyBold)));
        drawButton("sess_rec_timer", r, "", withAlpha(COL_DANGER, 0.10f), withAlpha(COL_DANGER, 0.18f), COL_DANGER_TEXT, 7.0f, [this]() { toggleScreenRecording(); });
        canvas_->fillEllipse(r.left + 14.0f, cy, 4.0f, 4.0f, COL_DANGER);
        drawText(time, { r.left + 25.0f, r.top, r.right, r.bottom }, ui::FontRole::BodyBold, COL_DANGER_TEXT);
        activeTooltips_.push_back({ r, "Recording. Click to stop.", "sess_rec_timer" });
    }
    const bool talking = snapshotSessionBusy_ || network_.isVoiceIntercomActive();
    if (talking) {
        const bool micMuted = network_.isVoiceIntercomMicMuted();
        const UiRect r = place(32.0f);
        if (!micMuted) {   // the ring grows with your voice
            const float level = std::clamp(network_.voiceIntercomInputLevel() * 2.0f, 0.0f, 1.0f);
            fillRoundRect(r, 7.0f, withAlpha(COL_PRIMARY_ACCENT, 0.12f + 0.25f * level));
        }
        drawIconButton("sess_mic_live", r, UiIcon::Mic, micMuted ? "Your microphone is muted. Click to unmute." : "Your microphone is on. Click to stop.",
                       !micMuted, [this, micMuted]() {
                           if (micMuted) {   // only dictation mutes it, and nothing else would unmute
                               network_.setVoiceIntercomMicMuted(false);
                               return;
                           }
                           network_.stopVoiceIntercom();
                           showToast("Intercom off");
                       });
    }

    // Left side: the sidebar button, marked while someone is connected to this desk
    const UiRect sideBtn = { bar.left + 10.0f, top, bar.left + 42.0f, bottom };
    const bool hostBusy = someoneOnThisDesk();
    drawIconButton("sess_sidebar", sideBtn, UiIcon::Sidebar, hostBusy ? "Sidebar: someone is connected to this desk" : "Sidebar", false,
                   [this]() { sideOpen_ = !sideOpen_; });
    if (hostBusy) drawBadge(sideBtn, COL_BG_MAIN);

    // Tabs: as wide as their names, then narrower, then the strip scrolls to the one in use
    struct Tab { uint32_t id; std::string title, note; bool on; float noteW, w; };
    std::vector<Tab> tabs;
    const bool showFps = identity_.settings().showSessionHud;
    auto addTab = [&](uint32_t id, std::string title, ViewerConnectionState st, bool on) {
        std::string note = stateWord(st);
        float noteW = canvas_->measureTextWidth(note, ui::FontRole::Small);
        if (on && note.empty() && showFps) {
            note = std::to_string(static_cast<int>(std::lround(stats.fps))) + " FPS";
            noteW = canvas_->measureTextWidth("000 FPS", ui::FontRole::Small);   // the tab keeps its width as the number changes
        }
        const float w = 14.0f + canvas_->measureTextWidth(title, ui::FontRole::BodyBold) + (note.empty() ? 0.0f : 8.0f + noteW) + 24.0f;
        tabs.push_back({ id, std::move(title), std::move(note), on, noteW, std::clamp(std::ceil(w), 90.0f, 260.0f) });
    };
    for (const auto& tab : sessionTabs_.tabs()) {
        const bool on = tab.id == sessionTabs_.activeTabId();
        addTab(tab.id, sessionTabTitle(tab), on ? stats.state : tab.state, on);
    }
    if (tabs.empty()) {
        addTab(0, stats.remoteHostname.empty() ? CryptoUtils::formatDeskId(stats.remoteDeskId) : profile::splitWireName(stats.remoteHostname).name, stats.state, true);
    }
    const UiRect strip = { sideBtn.right + 6.0f, bar.top, right - 40.0f, bar.bottom - 1.0f };
    const float gap = 4.0f, avail = std::max(90.0f, strip.width());
    // In the narrowest bar the one tab gives way so "+" stays beside it
    if (tabs.size() == 1 && strip.width() < 90.0f) {
        tabs.front().w = std::max(0.0f, strip.width());
        tabs.front().note.clear();
    }
    float total = -gap, activeLeft = 0.0f, activeRight = 0.0f;
    for (const Tab& s : tabs) total += s.w + gap;
    if (total > avail) {
        const float each = std::max(90.0f, (avail + gap) / static_cast<float>(tabs.size()) - gap);
        total = -gap;
        for (Tab& s : tabs) { s.w = std::min(s.w, each); total += s.w + gap; }
    }
    float x = 0.0f;
    for (const Tab& s : tabs) {
        if (s.on) { activeLeft = x; activeRight = x + s.w; }
        x += s.w + gap;
    }
    sessTabScroll_ = std::clamp(sessTabScroll_, std::max(0.0f, activeRight - avail), std::max(0.0f, activeLeft));
    sessTabScroll_ = std::clamp(sessTabScroll_, 0.0f, std::max(0.0f, total - avail));
    const float scroll = glideTo("sess_tab_scroll", sessTabScroll_);

    const size_t firstRegion = clickRegions_.size();
    canvas_->pushClip(strip);
    const float onL = strip.left - scroll + glideTo("sess_tab_on_x", activeLeft), onW = glideTo("sess_tab_on_w", activeRight - activeLeft);
    fillRoundRect({ onL, top, onL + onW, bottom }, 7.0f, COL_BG_SELECTED);
    x = 0.0f;
    float shownEnd = strip.left;
    for (const Tab& s : tabs) {
        const std::string n = std::to_string(s.id), chipId = "tab_chip_" + n, closeId = "tab_close_" + n;
        if (tabs.size() > 1 && !widgetAnims_["sess_tab_w_" + n].toggleInitialized) glideTo("sess_tab_w_" + n, 0.0f);   // a new tab grows in
        const float l = strip.left - scroll + glideTo("sess_tab_x_" + n, x), w = glideTo("sess_tab_w_" + n, s.w);
        x += s.w + gap;
        const UiRect r = { l, top, l + w, bottom };
        shownEnd = std::max(shownEnd, r.right);
        const bool hovered = s.id != 0 && (hoveredWidgetId_ == chipId || hoveredWidgetId_ == closeId);
        if (s.id != 0) {
            drawButton(chipId, r, "", ui::Color{ 0, 0, 0, 0 }, s.on ? ui::Color{ 0, 0, 0, 0 } : withAlpha(COL_BG_SELECTED, 0.6f), COL_TEXT_PRIMARY, 7.0f,
                       [this, tabId = s.id]() { switchToSessionTab(tabId); });
        }
        canvas_->pushClip(r);
        float textR = r.right - (hovered ? 26.0f : 12.0f);
        if (!s.note.empty()) {
            const float noteR = r.right - 24.0f, noteL = noteR - s.noteW;
            if (noteL > r.left + 44.0f) {
                drawText(s.note, { noteL, r.top, noteR + 2.0f, r.bottom }, ui::FontRole::Small, s.note == "Error" ? COL_DANGER_TEXT : COL_TEXT_MUTED);
                textR = noteL - 6.0f;
            }
        }
        const ui::FontRole font = s.on ? ui::FontRole::BodyBold : ui::FontRole::Body;
        std::string title = s.title;
        const float room = textR - (r.left + 14.0f);
        if (canvas_->measureTextWidth(title, font) > room) {   // three dots, never a flat cut
            while (!title.empty() && canvas_->measureTextWidth(title + "\xE2\x80\xA6", font) > room) textinput::popLastCodePoint(title);
            title += "\xE2\x80\xA6";
        }
        drawText(title, { r.left + 14.0f, r.top, textR, r.bottom }, font, s.on ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY);
        canvas_->popClip();
        if (hovered) {
            const UiRect c = { r.right - 24.0f, r.centerY() - 9.0f, r.right - 6.0f, r.centerY() + 9.0f };
            drawButton(closeId, c, "", ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_TEXT_PRIMARY, 0.10f), COL_TEXT_PRIMARY, 5.0f, [this, tabId = s.id]() { closeSessionTab(tabId); });
            drawIconClose(c.centerX(), c.centerY(), 3.6f, COL_TEXT_SECONDARY, 1.4f);
        }
    }
    canvas_->popClip();
    // Tabs scrolled out of the strip take no clicks from the buttons beside it
    for (size_t i = firstRegion; i < clickRegions_.size();) {
        UiRect& r = clickRegions_[i].rect;
        r.left = std::max(r.left, strip.left);
        r.right = std::min(r.right, strip.right);
        if (r.right - r.left < 8.0f) clickRegions_.erase(clickRegions_.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }
    const float plusL = std::min(shownEnd, strip.right) + 4.0f;
    drawIconButton("tab_plus_btn", { plusL, top, plusL + 32.0f, bottom }, UiIcon::Plus, "New connection", false, [this]() {
        switchTab(ActiveTab::Dashboard);
        focusedField_ = FocusedField::RemoteId;
    });

    buildSessionMenu(stats);
}

void AppUi::buildSessionMenu(const ViewerSessionStats& stats) {
    // The menu, in groups. A tick marks what is on.
    sessMoreItems_.clear();
    const bool recording = snapshotSessionBusy_ || sessionRecorder_.isRecording();
    auto item = [this](const char* group, const char* id, std::string label, bool on, std::function<void()> act) {
        sessMoreItems_.push_back({ id, std::move(label), false, std::move(act), group, on });
    };
    const ConnectionProfile curProf = stats.connectionProfile;
    if (!isFullscreen_) {   // full screen has this choice in its own Quality menu, and little room here
        for (const auto& [id, prof] : { std::pair{ "sess_q_low", ConnectionProfile::LowBandwidth }, std::pair{ "sess_q_bal", ConnectionProfile::BalancedBandwidth },
                                        std::pair{ "sess_q_high", ConnectionProfile::HighBandwidth }, std::pair{ "sess_q_ultra", ConnectionProfile::VeryHighBandwidth } }) {
            QualityPreset qp; uint8_t fps; bool adap;
            getProfileSettings(prof, qp, fps, adap);
            item("Picture", id, std::string(connectionProfileName(prof)) + ", " + std::to_string(fps) + " FPS", curProf == prof, [this, prof = prof, qp, fps, adap]() {
                network_.applyConnectionProfile(prof);
                AppSettings ns = identity_.settings();
                ns.connectionProfile = prof;
                ns.defaultQuality = qp;
                ns.targetFps = fps;
                ns.adaptiveFps = adap;
                identity_.updateSettings(ns);
                showToast(std::string("Quality: ") + connectionProfileName(prof));
            });
        }
    }
    const char* scaleLabel = scaleMode_ == ScaleMode::FitAspect ? "Fit" : scaleMode_ == ScaleMode::FillAspect ? "Fill" : scaleMode_ == ScaleMode::Stretch ? "Stretch" : "1:1";
    item("Picture", "sess_scale", std::string("Scale: ") + scaleLabel, false, [this]() {
        if (scaleMode_ == ScaleMode::FitAspect) scaleMode_ = ScaleMode::FillAspect;
        else if (scaleMode_ == ScaleMode::FillAspect) scaleMode_ = ScaleMode::Stretch;
        else if (scaleMode_ == ScaleMode::Stretch) scaleMode_ = ScaleMode::Original;
        else scaleMode_ = ScaleMode::FitAspect;
    });
    item("Picture", "sess_match_res", "Match resolution", false, [this]() {
        float dpiScale = shell_->dpiScale();
        float dipW = (stageRect_.width() > 1.0f) ? stageRect_.width() : 1280.0f;
        float dipH = (stageRect_.height() > 1.0f) ? stageRect_.height() : 480.0f;
        uint32_t targetW = static_cast<uint32_t>(std::max(640.0f, std::round(dipW * dpiScale)));
        uint32_t targetH = static_cast<uint32_t>(std::max(480.0f, std::round(dipH * dpiScale)));
        network_.requestHostResolution(targetW, targetH, 2);
        showToast("Requested a matching resolution (" + std::to_string(targetW) + "x" + std::to_string(targetH) + ")");
    });
    if (stats.monitorCount > 1) {
        item("Picture", "sess_monitor", stats.activeMonitorIndex == -1 ? "Display: all" : "Display: " + std::to_string(stats.activeMonitorIndex + 1), false, [this, stats]() {
        int nextMon = 0;
        if (stats.activeMonitorIndex >= 0 && stats.activeMonitorIndex + 1 < stats.monitorCount) {
            nextMon = stats.activeMonitorIndex + 1;
        } else if (stats.activeMonitorIndex >= 0) {
            nextMon = -1;
        } else {
            nextMon = 0;
        }
        network_.selectRemoteMonitor(nextMon);
        showToast(nextMon == -1 ? "Showing all displays" : ("Showing display " + std::to_string(nextMon + 1)));
    });
    }
    item("Picture", "sess_hud_btn", "Statistics", showPerformanceHud_, [this]() { showPerformanceHud_ = !showPerformanceHud_; });
    const bool diagOpen = showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics;
    item("Tools", "sess_taskmgr", "Task manager", diagOpen, [this, diagOpen]() {
        if (diagOpen) {
            network_.setDiagnosticsActive(false);
            showFileDrawer_ = false;
        } else {
            showFileDrawer_ = true;
            drawerTab_ = DrawerTab::Diagnostics;
            network_.setDiagnosticsActive(true);
        }
    });
    item("Tools", "sess_whiteboard_btn", "Whiteboard", whiteboardActive_, [this]() { whiteboardActive_ = !whiteboardActive_; });
    item("Tools", "sess_tunnels_btn", "Port forwarding", showPortForwardModal_, [this]() { showPortForwardModal_ = !showPortForwardModal_; });
    if (stats.hostControlsPc.value_or(true)) {
        item("Tools", "sess_privacy", "Privacy screen", stats.privacyModeEngaged, [this]() { togglePrivacyScreen(); });
    }
    const bool voiceActive = network_.isVoiceIntercomActive();
    item("Tools", "sess_voice_intercom", "Intercom", voiceActive, [this, voiceActive]() {
        if (!voiceActive) {
            if (network_.startVoiceIntercom()) showToast("Intercom on. The other person can hear you.");
            else showToast("Couldn't open the microphone. Check that it's connected.", true);
        } else {
            network_.stopVoiceIntercom();
            showToast("Intercom off");
        }
        shell_->invalidate();
    });
    item("Tools", "sess_palette", "Commands", showOmnibarModal_, [this]() {
        showOmnibarModal_ = !showOmnibarModal_;
        if (showOmnibarModal_) {
            focusedField_ = FocusedField::OmnibarInput;
            omnibarQuery_.clear();
            omnibarSelectedIndex_ = 0;
            omnibarFiltered_ = network_.commandPaletteManager().getCatalog();
            omnibarHasOutput_ = false;
        } else {
            focusedField_ = FocusedField::None;
        }
        shell_->invalidate();
    });
    item("Capture", "sess_screenshot", "Screenshot", false, [this]() { saveRemoteScreenshot(); });
    item("Capture", "sess_record", recording ? "Stop recording" : "Record", recording, [this]() { toggleScreenRecording(); });
    item("Capture", "sess_rewind", "Rewind", showRewindScrubber_, [this]() {
        showRewindScrubber_ = !showRewindScrubber_;
        if (!showRewindScrubber_) {
            rewindFrozen_ = false;
            rewindOffsetMs_ = 0;
            displayedFrameSeq_ = 0;
            { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
        }
        showToast(showRewindScrubber_ ? "Rewind on" : "Back to live");
        shell_->invalidate();
    });
    item("This bar", "island_help_btn", "Keyboard shortcuts", false, [this]() { toggleShortcutsModal(); });
}

void AppUi::togglePrivacyScreen() {
    const ViewerSessionStats stats = network_.viewerStats();
    if ((stats.grantedPermissions & PERM_INPUT) == 0) {   // the host would drop the request without a word
        showToast("The remote desk doesn't allow mouse and keyboard control", true);
        return;
    }
    privacyAskedMs_ = shell_->nowMs();
    privacyAnswersAtAsk_ = stats.privacyAnswers;
    network_.requestTogglePrivacyMode();
}

void AppUi::sendSystemAction(SystemActionType action, const char* sent) {
    if (network_.viewerStats().hostControlsPc == false) {
        showToast("Only available when the remote desk runs Windows", true);
        return;
    }
    network_.sendSystemAction(action);
    showToast(sent);   // the host does not report back, so no more than this is known
}

// What the session is doing while there is no live picture: in the middle, in words, with a way out.
void AppUi::drawSessionState(const UiRect& stage, const ViewerSessionStats& stats, float t, float overPicture, bool active) {
    const SessionTab* tab = sessionTabs_.activeTab();
    const std::string name = tab ? sessionTabTitle(*tab) : stats.remoteHostname.empty() ? CryptoUtils::formatDeskId(stats.remoteDeskId)
                                                                                        : profile::splitWireName(stats.remoteHostname).name;
    std::string title = "Connecting to " + name, detail = stats.statusMessage;
    bool over = false;
    if (network_.isRebootPending()) {
        title = name + " is restarting";
        detail = "CppDesk will reconnect when it's back online.";
    } else if (stats.state == ViewerConnectionState::WaitingApproval) {
        title = "Waiting for " + name;
        detail = "Someone at the remote desk needs to accept.";
    } else if (stats.state == ViewerConnectionState::WaitingTotp) {
        title = name + " needs a code";
    } else if (stats.state == ViewerConnectionState::Reconnecting) {
        title = "Reconnecting to " + name;
    } else if (stats.state == ViewerConnectionState::Error) {
        title = "Couldn't connect to " + name;
        over = true;
    } else if (stats.state == ViewerConnectionState::Disconnected) {
        title = "Session ended";
        detail.clear();
        over = true;
    }
    canvas_->pushOpacity(t);
    if (overPicture > 0.01f) fillRoundRect(stage, 0.0f, rgba(0, 0, 0, 0.60f * overPicture));
    const float cx = stage.centerX(), y = stage.centerY() - 92.0f;
    const ui::Color white = rgba(255, 255, 255);
    drawAvatar(cx, y + 32.0f, 32.0f, tab && tab->deskId ? tab->deskId : stats.remoteDeskId, name, t);
    if (!over) {   // a short arc runs around the picture while we wait
        const float a = g_reduceMotion ? -1.57f : animTimeSec_ * 4.2f, ring = 39.0f;
        ui::Path p;
        p.moveTo(cx + ring * std::cos(a), y + 32.0f + ring * std::sin(a));
        p.arcTo(cx + ring * std::cos(a + 1.5f), y + 32.0f + ring * std::sin(a + 1.5f), ring, true, false);
        canvas_->strokePath(p, COL_PRIMARY_ACCENT, 2.5f);
        if (!g_reduceMotion) inlineAnimActive_ = true;
    }
    const float half = std::min(280.0f, stage.width() * 0.5f - 20.0f);
    drawText(title, { cx - half, y + 84.0f, cx + half, y + 118.0f }, ui::FontRole::Heading, lerpColor(COL_TEXT_PRIMARY, white, overPicture), ui::HAlign::Center);
    if (!detail.empty()) {
        drawText(detail, { cx - half, y + 118.0f, cx + half, y + 154.0f }, ui::FontRole::Body, lerpColor(COL_TEXT_SECONDARY, rgba(255, 255, 255, 0.85f), overPicture),
                 ui::HAlign::Center);
    }
    if (active) {
        const bool retry = stats.state == ViewerConnectionState::Error && stats.retryHelps && tab && !tab->targetInput.empty() && !glide_;
        const float closeX = retry ? cx + 56.0f : cx;
        if (retry) {
            drawButton("sess_state_retry", { cx - 108.0f, y + 164.0f, cx - 4.0f, y + 196.0f }, "Try again", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV,
                       COL_TEXT_ON_ACCENT, 7.0f, [this, id = tab->id]() { retryTab(id); });
        }
        drawButton("sess_state_close", { closeX - 52.0f, y + 164.0f, closeX + 52.0f, y + 196.0f }, over ? "Close" : "Cancel", COL_SEC_BTN_BG, COL_SEC_BTN_HV,
                   COL_TEXT_PRIMARY, 7.0f, [this]() { if (shell_->nowMs() >= retryClickUntilMs_) endSession(); });
    }
    canvas_->popOpacity();
}

// Dials a failed tab again, with the password it has
void AppUi::retryTab(uint32_t tabId) {
    if (glide_ || !sessionTabs_.getTab(tabId)) return;
    if (tabId == dialedTabId_ && network_.viewerStats().state != ViewerConnectionState::Error) {   // it is on its way already
        switchTab(ActiveTab::RemoteSession);
        return;
    }
    retryClickUntilMs_ = shell_->nowMs() + 500;   // Cancel comes partly under the button: the second half of a double click is not for it
    switchToSessionTab(tabId, true, true);
}

void AppUi::drawRemoteSessionView(const UiRect& bounds, float alpha) {
    if (alpha <= 0.01f) return;

    auto stats = network_.viewerStats();
    if (snapshotViewerState_) stats.state = *snapshotViewerState_;
    const auto& appSett = identity_.settings();

    UiRect stageRect = bounds;
    if (!isFullscreen_) {
        drawSessionBar({ bounds.left, bounds.top, bounds.right, bounds.top + theme::barHeight }, stats);
        stageRect.top = bounds.top + theme::barHeight;
    }
    stageRect_ = stageRect;

    // If scrubber was closed without clicking Live, force snap back to live stream
    if (!showRewindScrubber_ && rewindFrozen_) {
        rewindFrozen_ = false;
        rewindOffsetMs_ = 0;
        displayedFrameSeq_ = 0;
        { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
    }

    RECT dirtyBounds{};
    if (!drawingAgain_ && network_.copyLatestViewerFrame(displayedFrameSeq_, frameBufferBgra_, frameBufferW_, frameBufferH_, remoteCursor_, &dirtyBounds)) {
        if (frameBufferW_ > 0 && frameBufferH_ > 0 && canvas_) {
            if (sessionRecorder_.isRecording()) {
                if (sessionRecorder_.pushFrame(frameBufferBgra_.data(), frameBufferW_, frameBufferH_)) {
                    showToast("Recording continues in a new file");
                }
            }
            uint64_t nowTick = shell_->nowMs();
            if (nowTick - lastRewindPushTickMs_ >= 500 &&
                (!rewindPush_.valid() || rewindPush_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
                lastRewindPushTickMs_ = nowTick;
                // Packing a 4K picture takes longer than several frames, so it is done beside the window
                rewindPush_ = std::async(std::launch::async, [this, nowTick, bgra = frameBufferBgra_, w = frameBufferW_, h = frameBufferH_] {
                    rewindBuffer_.pushFrame(nowTick, bgra.data(), w, h);
                });
            }
            if (!rewindFrozen_) {
                if (!remoteBitmap_.valid() || bitmapW_ != frameBufferW_ || bitmapH_ != frameBufferH_) {
                    releaseImage(remoteBitmap_);
                    remoteBitmap_ = canvas_->createImage(frameBufferW_, frameBufferH_, true);
                    canvas_->updateImage(remoteBitmap_, frameBufferBgra_.data(), frameBufferW_ * 4,
                                         ui::Rect{0.0f, 0.0f, static_cast<float>(frameBufferW_), static_cast<float>(frameBufferH_)});
                    bitmapW_ = frameBufferW_;
                    bitmapH_ = frameBufferH_;
                } else {
                    LONG clLeft = std::clamp<LONG>(dirtyBounds.left, 0, static_cast<LONG>(frameBufferW_));
                    LONG clRight = std::clamp<LONG>(dirtyBounds.right, 0, static_cast<LONG>(frameBufferW_));
                    LONG clTop = std::clamp<LONG>(dirtyBounds.top, 0, static_cast<LONG>(frameBufferH_));
                    LONG clBottom = std::clamp<LONG>(dirtyBounds.bottom, 0, static_cast<LONG>(frameBufferH_));
                    if (clRight > clLeft && clBottom > clTop) {
                        canvas_->updateImage(remoteBitmap_, frameBufferBgra_.data(), frameBufferW_ * 4,
                                             ui::Rect{static_cast<float>(clLeft), static_cast<float>(clTop),
                                                      static_cast<float>(clRight), static_cast<float>(clBottom)});
                    }
                }
            }
        }
    }

    if (!drawingAgain_ && showRewindScrubber_ && rewindFrozen_ && !rewindCachedFrameBgra_.empty() && rewindCachedW_ > 0 && rewindCachedH_ > 0 && canvas_) {
        if (!remoteBitmap_.valid() || bitmapW_ != rewindCachedW_ || bitmapH_ != rewindCachedH_) {
            releaseImage(remoteBitmap_);
            remoteBitmap_ = canvas_->createImage(rewindCachedW_, rewindCachedH_, true);
            bitmapW_ = rewindCachedW_;
            bitmapH_ = rewindCachedH_;
        }
        canvas_->updateImage(remoteBitmap_, rewindCachedFrameBgra_.data(), rewindCachedW_ * 4,
                             ui::Rect{0.0f, 0.0f, static_cast<float>(rewindCachedW_), static_cast<float>(rewindCachedH_)});
    }

    // The picture fades in over the page, and the words that stood in its place fade out
    const bool hasPicture = remoteBitmap_.valid() && bitmapW_ > 0 && bitmapH_ > 0;
    const float picT = glideTo("stage_picture", hasPicture ? 100.0f : 0.0f) * 0.01f;
    fillRoundRect(stageRect, 0.0f, lerpColor(COL_BG_MAIN, isFullscreen_ ? rgba(0, 0, 0) : COL_STAGE_BG, picT));

    if (hasPicture) {
        float availW = stageRect.width();
        float availH = stageRect.height();
        float drawW = availW;
        float drawH = availH;

        if (scaleMode_ == ScaleMode::FitAspect) {
            float scale = std::min(availW / bitmapW_, availH / bitmapH_);
            drawW = bitmapW_ * scale;
            drawH = bitmapH_ * scale;
        } else if (scaleMode_ == ScaleMode::FillAspect) {
            float scale = std::max(availW / bitmapW_, availH / bitmapH_);
            drawW = bitmapW_ * scale;
            drawH = bitmapH_ * scale;
        } else if (scaleMode_ == ScaleMode::Original) {
            // 1:1 means one remote pixel per physical pixel, which is 96/dpi DIPs.
            drawW = std::min(availW, pxToDip(static_cast<float>(bitmapW_), uiDpi()));
            drawH = std::min(availH, pxToDip(static_cast<float>(bitmapH_), uiDpi()));
        }

        float left = stageRect.left + (stageRect.width() - drawW) * 0.5f;
        float top  = stageRect.top + (stageRect.height() - drawH) * 0.5f;
        if (scaleMode_ == ScaleMode::Original) {
            // Whole physical pixels, or the 1:1 image is resampled and soft at fractional scales.
            left = snapToPx(left, uiDpi());
            top = snapToPx(top, uiDpi());
        }
        renderedCanvasRect_ = { left, top, left + drawW, top + drawH };

        if (scaleMode_ == ScaleMode::FillAspect) {
            ui::Rect clipRect = ui::Rect{stageRect.left, stageRect.top, stageRect.right, stageRect.bottom};
            canvas_->pushClip(clipRect);
        }

        ui::Rect dRect = ui::Rect{renderedCanvasRect_.left, renderedCanvasRect_.top, renderedCanvasRect_.right, renderedCanvasRect_.bottom};
        canvas_->drawImage(remoteBitmap_, dRect, alpha * picT);

        if (scaleMode_ == ScaleMode::FillAspect) {
            canvas_->popClip();
        }

        if (remoteCursor_.visible && appSett.showRemoteCursor) {
            float curX = renderedCanvasRect_.left + remoteCursor_.normX * renderedCanvasRect_.width();
            float curY = renderedCanvasRect_.top + remoteCursor_.normY * renderedCanvasRect_.height();
            brushColor_ = withAlpha(COL_PRIMARY_ACCENT, 0.92f);
            canvas_->fillEllipse((ui::Point{curX, curY}).x, (ui::Point{curX, curY}).y, 5.0f, 5.0f, brushColor_);
            brushColor_ = rgba(255, 255, 255, 0.98f);
            canvas_->strokeEllipse((ui::Point{curX, curY}).x, (ui::Point{curX, curY}).y, 6.0f, 6.0f, brushColor_, 1.6f);
        }

        // Multi-Monitor Grid Partition Overlays & Badges
        if (stats.activeMonitorIndex == -1 && stats.monitors.size() > 1) {
            constexpr size_t kMaxGridMonitors = 16;
            const size_t monCount = std::min(stats.monitors.size(), kMaxGridMonitors);
            int64_t minX = 0, minY = 0, maxX = 0, maxY = 0;
            bool hasBounds = false;
            for (size_t i = 0; i < monCount; ++i) {
                const auto& m = stats.monitors[i];
                if (m.width <= 0 || m.height <= 0) continue;
                const int64_t mx0 = static_cast<int64_t>(m.x);
                const int64_t my0 = static_cast<int64_t>(m.y);
                const int64_t mx1 = mx0 + static_cast<int64_t>(m.width);
                const int64_t my1 = my0 + static_cast<int64_t>(m.height);
                if (!hasBounds) {
                    minX = mx0; minY = my0;
                    maxX = mx1; maxY = my1;
                    hasBounds = true;
                } else {
                    minX = std::min(minX, mx0);
                    minY = std::min(minY, my0);
                    maxX = std::max(maxX, mx1);
                    maxY = std::max(maxY, my1);
                }
            }
            if (hasBounds) {
                float totalW = static_cast<float>(std::max<int64_t>(1, maxX - minX));
                float totalH = static_cast<float>(std::max<int64_t>(1, maxY - minY));

                for (size_t i = 0; i < monCount; ++i) {
                    const auto& m = stats.monitors[i];
                    if (m.width <= 0 || m.height <= 0) continue;
                    float relX = static_cast<float>(static_cast<int64_t>(m.x) - minX) / totalW;
                    float relY = static_cast<float>(static_cast<int64_t>(m.y) - minY) / totalH;
                    float relW = static_cast<float>(m.width) / totalW;
                    float relH = static_cast<float>(m.height) / totalH;
                    UiRect subRect = {
                        renderedCanvasRect_.left + relX * renderedCanvasRect_.width(),
                        renderedCanvasRect_.top + relY * renderedCanvasRect_.height(),
                        renderedCanvasRect_.left + (relX + relW) * renderedCanvasRect_.width(),
                        renderedCanvasRect_.top + (relY + relH) * renderedCanvasRect_.height()
                    };

                    // Subtle hairline border around each monitor partition
                    strokeRoundRect(subRect, 0.0f, withAlpha(COL_PRIMARY_ACCENT, 0.40f * alpha), 1.0f);

                    // Sleek clickable badge at the top-left of each monitor
                    float badgeW = 126.0f;
                    float badgeH = 22.0f;
                    UiRect badgeRect = { subRect.left + 8.0f, subRect.top + 8.0f, subRect.left + 8.0f + badgeW, subRect.top + 8.0f + badgeH };
                    const int64_t dispNum = static_cast<int64_t>(m.index) + 1;
                    std::string badgeLabel = "Disp " + std::to_string(dispNum) + " (" + std::to_string(m.width) + "x" + std::to_string(m.height) + ")";
                    drawButton("grid_mon_badge_" + std::to_string(i), badgeRect, badgeLabel,
                               rgba(20, 24, 32, 0.75f), rgba(30, 42, 60, 0.90f),
                               COL_TEXT_ON_ACCENT, 5.0f, [this, m, dispNum]() {
                                   network_.selectRemoteMonitor(m.index);
                                   showToast("Showing display " + std::to_string(dispNum));
                               }, ui::FontRole::Small);
                }
            }
        }

        // Draw Whiteboard overlay annotations and floating tool palette
        drawWhiteboardOverlay(renderedCanvasRect_);

        // Deskpal pointing overlay (this side only; never alters frameBufferBgra_ or remote input)
        drawAskPointOverlay();

        // 60-Second Visual Time-Machine Session Rewind Scrubber
        drawRewindScrubberBar(stageRect);

        // Direct Canvas Drag-and-Drop Confirmation Ripple Effect (Feature 2)
        if (canvasDropEffectActive_) {
            uint64_t elapsed = shell_->nowMs() - canvasDropTick_;
            if (elapsed < 1400) {
                float t = static_cast<float>(elapsed) / 1400.0f;
                float ripRadius = 16.0f + 64.0f * std::sin(t * 1.57079f);
                float ripAlpha = (1.0f - t) * alpha;

                brushColor_ = withAlpha(COL_PRIMARY_ACCENT, ripAlpha * 0.7f);
                canvas_->strokeEllipse((canvasDropPos_).x, (canvasDropPos_).y, ripRadius, ripRadius, brushColor_, 2.4f);

                brushColor_ = withAlpha(COL_PRIMARY_ACCENT, ripAlpha * 0.35f);
                canvas_->fillEllipse((canvasDropPos_).x, (canvasDropPos_).y, 12.0f * (1.0f - t), 12.0f * (1.0f - t), brushColor_);

                UiRect badge = { canvasDropPos_.x - 85.0f, canvasDropPos_.y + ripRadius + 6.0f,
                                 canvasDropPos_.x + 85.0f, canvasDropPos_.y + ripRadius + 28.0f };
                fillRoundRect(badge, 6.0f, rgba(28, 28, 30, ripAlpha * 0.92f));
                strokeRoundRect(badge, 6.0f, withAlpha(COL_PRIMARY_ACCENT, ripAlpha * 0.5f));
                drawText("Dropped " + std::to_string(canvasDropCount_) + " file(s)", badge, ui::FontRole::Small,
                         withAlpha(COL_TEXT_PRIMARY, ripAlpha), ui::HAlign::Center);
            } else {
                canvasDropEffectActive_ = false;
            }
        }

        // Floating In-Canvas File Transfer Progress HUD Pill (Feature 2)
        auto transfers = network_.fileTransferManager().snapshotTransfers();
        const FileTransferItem* activeItem = nullptr;
        for (const auto& item : transfers) {
            if (item.status == TransferStatus::InProgress) {
                activeItem = &item;
                break;
            }
        }

        if (activeItem && !showFileDrawer_) {
            float pillW = 280.0f;
            float pillH = 46.0f;
            UiRect hudPill = { renderedCanvasRect_.right - pillW - 16.0f,
                               renderedCanvasRect_.bottom - pillH - 16.0f,
                               renderedCanvasRect_.right - 16.0f,
                               renderedCanvasRect_.bottom - 16.0f };

            fillRoundRect(hudPill, 9.0f, COL_HUD_BG);
            strokeRoundRect(hudPill, 9.0f, COL_BORDER_ALT);

            float pct = (activeItem->totalBytes > 0)
                ? std::clamp(static_cast<float>(activeItem->transferredBytes) / static_cast<float>(activeItem->totalBytes), 0.0f, 1.0f)
                : 0.0f;

            char pctBuf[32];
            std::snprintf(pctBuf, sizeof(pctBuf), "%.0f%%", pct * 100.0f);

            std::string dirIcon = activeItem->isOutgoing ? "^" : "v";
            drawText(dirIcon, { hudPill.left + 10.0f, hudPill.top + 6.0f, hudPill.left + 24.0f, hudPill.top + 22.0f },
                     ui::FontRole::BodyBold, COL_PRIMARY_ACCENT);

            drawText(activeItem->fileName, { hudPill.left + 26.0f, hudPill.top + 6.0f, hudPill.right - 50.0f, hudPill.top + 22.0f },
                     ui::FontRole::Small, COL_HUD_TEXT);

            drawText(pctBuf, { hudPill.right - 48.0f, hudPill.top + 6.0f, hudPill.right - 10.0f, hudPill.top + 22.0f },
                     ui::FontRole::Small, COL_HUD_TEXT_ACCENT, ui::HAlign::Trailing);

            UiRect barBg = { hudPill.left + 10.0f, hudPill.bottom - 14.0f, hudPill.right - 10.0f, hudPill.bottom - 8.0f };
            fillRoundRect(barBg, 3.0f, rgba(255, 255, 255, 0.08f));
            UiRect barFill = { barBg.left, barBg.top, barBg.left + barBg.width() * pct, barBg.bottom };
            fillRoundRect(barFill, 3.0f, COL_PRIMARY_ACCENT);

            clickRegions_.push_back({ hudPill, "canvas_transfer_hud", [this]() {
                drawerTab_ = DrawerTab::FilesAndClip;
                showFileDrawer_ = true;
            }, false });
        }

        // Screen Recording Live Watermark Pill (Feature 3); outside full screen the session bar shows it
        if (isFullscreen_ && sessionRecorder_.isRecording()) {
            float recPillW = 158.0f;
            float recPillH = 32.0f;
            UiRect recPill = { renderedCanvasRect_.left + 16.0f,
                               renderedCanvasRect_.top + 16.0f,
                               renderedCanvasRect_.left + 16.0f + recPillW,
                               renderedCanvasRect_.top + 16.0f + recPillH };

            fillRoundRect(recPill, 16.0f, COL_HUD_BG);

            uint64_t tick = shell_->nowMs();
            float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(tick % 1000) / 1000.0f * 6.28318f);
            ui::Color dotColor = ui::Color{0.95f, 0.2f, 0.2f, 0.5f + 0.5f * pulse};
            brushColor_ = dotColor;
            canvas_->fillEllipse((ui::Point{recPill.left + 16.0f, recPill.centerY()}).x, (ui::Point{recPill.left + 16.0f, recPill.centerY()}).y, 5.0f, 5.0f, brushColor_);

            uint64_t durSec = sessionRecorder_.durationSeconds();
            char recTimeBuf[32];
            std::snprintf(recTimeBuf, sizeof(recTimeBuf), "Recording %llu:%02llu",
                          (unsigned long long)(durSec / 60), (unsigned long long)(durSec % 60));

            UiRect recTextRect = { recPill.left + 28.0f, recPill.top, recPill.right - 30.0f, recPill.bottom };
            drawText(recTimeBuf, recTextRect, ui::FontRole::Small, rgba(255, 255, 255, 0.95f), ui::HAlign::Leading);

            // Interactive stop / dismiss button on pill
            UiRect recStopBtn = { recPill.right - 26.0f, recPill.top + 4.0f, recPill.right - 6.0f, recPill.bottom - 4.0f };
            drawButton("rec_pill_stop", recStopBtn, kCross,
                       rgba(255, 255, 255, 0.08f), COL_DANGER, rgba(255, 255, 255, 0.90f),
                       10.0f, [this]() {
                           toggleScreenRecording();
                           shell_->invalidate();
                       }, ui::FontRole::Small);
        }

        // Voice Intercom Live In-Canvas Pill (Feature 4)
        if (isFullscreen_ && (snapshotSessionBusy_ || network_.isVoiceIntercomActive())) {   // as in the bar
            float topY = sessionRecorder_.isRecording()
                ? (renderedCanvasRect_.top + 16.0f + 32.0f + 8.0f)
                : (renderedCanvasRect_.top + 16.0f);
            float icomW = 158.0f;
            float icomH = 32.0f;
            UiRect icomPill = { renderedCanvasRect_.left + 16.0f,
                                topY,
                                renderedCanvasRect_.left + 16.0f + icomW,
                                topY + icomH };

            bool isMuted = network_.isVoiceIntercomMicMuted();
            ui::Color accentCol = isMuted ? COL_DANGER : COL_SUCCESS;

            fillRoundRect(icomPill, 16.0f, COL_HUD_BG);

            // Audio level indicator dot with size responding to RMS volume
            float lvl = network_.voiceIntercomInputLevel();
            float dotRadius = 4.0f + std::min(lvl * 12.0f, 4.0f);
            brushColor_ = accentCol;
            canvas_->fillEllipse((ui::Point{icomPill.left + 16.0f, icomPill.centerY()}).x, (ui::Point{icomPill.left + 16.0f, icomPill.centerY()}).y, dotRadius, dotRadius, brushColor_);

            std::string icomText = isMuted ? "Microphone off" : "Microphone on";
            UiRect icomTextRect = { icomPill.left + 28.0f, icomPill.top, icomPill.right - 30.0f, icomPill.bottom };
            drawText(icomText, icomTextRect, ui::FontRole::Small, rgba(255, 255, 255, 0.95f), ui::HAlign::Leading);
            if (isMuted) {   // only dictation mutes it, and there is no bar here to unmute it
                const UiRect words = { icomPill.left, icomPill.top, icomPill.right - 30.0f, icomPill.bottom };
                clickRegions_.push_back({ words, "icom_pill_mic", [this]() {
                    network_.setVoiceIntercomMicMuted(false);
                    shell_->invalidate();
                } });
                activeTooltips_.push_back({ words, "Turn the microphone on", "icom_pill_mic" });
            }

            // Interactive stop / dismiss button on pill
            UiRect icomStopBtn = { icomPill.right - 26.0f, icomPill.top + 4.0f, icomPill.right - 6.0f, icomPill.bottom - 4.0f };
            drawButton("icom_pill_stop", icomStopBtn, kCross,
                       rgba(255, 255, 255, 0.08f), COL_DANGER, rgba(255, 255, 255, 0.90f),
                       10.0f, [this]() {
                           network_.stopVoiceIntercom();
                           showToast("Intercom off");
                           shell_->invalidate();
                       }, ui::FontRole::Small);
        }
    } else {
        renderedCanvasRect_ = {};
    }

    const bool waiting = !hasPicture || (stats.state != ViewerConnectionState::Connected && !rewindFrozen_);
    const float stateT = glideTo("stage_state", waiting ? 100.0f : 0.0f) * 0.01f;
    if (stateT > 0.01f) drawSessionState(stageRect, stats, stateT * alpha, picT, waiting);

    // Real-Time Performance & Diagnostics HUD Overlay
    drawPerformanceHud(stageRect_, alpha);

    // Master Volume Popup
    if (audioPopAnimT_ > 0.005f && !isFullscreen_) {
        drawAudioVolumePopup(sessAudioBtnRect_.centerX(), sessAudioBtnRect_.bottom + 6.0f);
    }
}

// Settings > Glide: click a paired PC to pick it, then an edge slot to place it there (or an occupied slot with nothing picked to clear it).
void AppUi::drawGlideSettings(float cx, float crx, float& cy) {
    drawText("Move the pointer past a screen edge to control the desk placed there.",
             { cx, cy, crx, cy + 20.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY);
    cy += 36.0f;

    const bool cursorKnown = shell_->cursorScreenPos().has_value();
    const char* note = nullptr;
    if (!cursorKnown) note = "Glide requires X11. On Wayland, other desks can still glide to this one.";
    else if (glidePaused(sessionTabs_.tabCount() > 0, fleet_.size() > 0, false, true))
        note = "Glide is paused while a session or group control is open.";
    if (note) {
        drawText(note, { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_WARNING);
        cy += 22.0f;
    }

    const std::vector<PairedPeer> hosts = identity_.pairedHosts();
    if (hosts.empty()) {
        drawGroup("", { { 52.0f, [this](const UiRect& r) {
            drawText("No paired desks yet. Connect to a desk and choose Pair.", r, ui::FontRole::Body, COL_TEXT_SECONDARY);
        } } }, cx, crx, cy);
        return;
    }
    if (std::none_of(hosts.begin(), hosts.end(), [&](const PairedPeer& h) { return h.deskId == glidePickedDesk_; }))
        glidePickedDesk_ = 0;   // forgotten while picked

    const auto eligible = FleetManager::eligibleMembers(identity_, network_.discoveredPeers());
    auto online = [&](uint64_t id) {
        return std::any_of(eligible.begin(), eligible.end(), [&](const FleetMember& m) { return m.deskId == id; });
    };
    auto nameOf = [&](uint64_t id) {
        for (const auto& h : hosts) if (h.deskId == id) return peerName(h.hostname);
        return std::string();
    };
    const AppSettings s = identity_.settings();

    // "This PC" with an edge slot on each side
    // shortcut: a hostname wider than the slot is clipped, not shortened; add an ellipsis helper if long names matter
    const float slotW = 150.0f, slotH = 46.0f, diaH = 236.0f;
    UiRect dia = { cx, cy, crx, cy + diaH };
    fillRoundRect(dia, 10.0f, COL_BG_SUBTLE);
    UiRect me = { dia.centerX() - 60.0f, dia.centerY() - 28.0f, dia.centerX() + 60.0f, dia.centerY() + 28.0f };
    fillRoundRect(me, 10.0f, COL_BG_SELECTED);
    drawText("This desk", me, ui::FontRole::BodyBold, COL_TEXT_PRIMARY, ui::HAlign::Center, ui::VAlign::Center);

    struct Slot { GlideEdge edge; const char* id; UiRect rect; };
    const Slot slots[] = {
        { GlideEdge::Top,    "glide_slot_top",    { dia.centerX() - slotW * 0.5f, dia.top + 16.0f, dia.centerX() + slotW * 0.5f, dia.top + 16.0f + slotH } },
        { GlideEdge::Bottom, "glide_slot_bottom", { dia.centerX() - slotW * 0.5f, dia.bottom - 16.0f - slotH, dia.centerX() + slotW * 0.5f, dia.bottom - 16.0f } },
        { GlideEdge::Left,   "glide_slot_left",   { dia.left + 16.0f, dia.centerY() - slotH * 0.5f, dia.left + 16.0f + slotW, dia.centerY() + slotH * 0.5f } },
        { GlideEdge::Right,  "glide_slot_right",  { dia.right - 16.0f - slotW, dia.centerY() - slotH * 0.5f, dia.right - 16.0f, dia.centerY() + slotH * 0.5f } },
    };
    for (const auto& sl : slots) {
        const uint64_t at = glidePcAt(s, sl.edge);
        const bool filled = at != 0 && !nameOf(at).empty();
        drawButton(sl.id, sl.rect, filled ? nameOf(at) : "Empty",
                   filled ? COL_SEC_BTN_BG : COL_BG_SUBTLE, COL_SEC_BTN_HV,
                   filled && online(at) ? COL_TEXT_PRIMARY : COL_TEXT_MUTED,
                   8.0f, [this, e = sl.edge]() {
                       AppSettings ns = identity_.settings();
                       glidePlace(ns, e, glidePickedDesk_);   // nothing picked: clears the slot
                       glidePickedDesk_ = 0;
                       identity_.updateSettings(ns);
                   }, ui::FontRole::Small);
        if (!filled) strokeRoundRect(sl.rect, 8.0f, COL_BORDER_ALT, 1.0f);   // a place to click
    }

    cy = dia.bottom + 28.0f;

    drawText("Select a desk, then click an edge.", { cx, cy, crx, cy + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    cy += 28.0f;
    std::vector<SettingRow> rows;
    for (const auto& h : hosts) {
        rows.push_back({ 46.0f, [this, h, here = online(h.deskId)](const UiRect& r) {
            const bool picked = h.deskId == glidePickedDesk_;
            drawButton("glide_pc_" + std::to_string(h.deskId), { r.left - 10.0f, r.top + 4.0f, r.right + 10.0f, r.bottom - 4.0f }, "",
                       picked ? COL_BG_SELECTED : ui::Color{ 0, 0, 0, 0 }, picked ? COL_BG_SELECTED : withAlpha(COL_BG_SELECTED, 0.6f), COL_TEXT_PRIMARY,
                       8.0f, [this, id = h.deskId]() { glidePickedDesk_ = (glidePickedDesk_ == id) ? 0 : id; });
            drawText(peerName(h.hostname), { r.left, r.top, r.right - 80.0f, r.bottom }, ui::FontRole::Body, here ? COL_TEXT_PRIMARY : COL_TEXT_MUTED);
            if (picked) drawIcon(UiIcon::Check, r.right - 8.0f, r.centerY(), COL_TEXT_ACCENT, 0.9f);
            else if (!here) drawText("Offline", { r.right - 80.0f, r.top, r.right, r.bottom }, ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Trailing);
        } });
    }
    drawGroup("", rows, cx, crx, cy);
}

void AppUi::commitDisplayName() {
    const std::string n = profile::normaliseName(displayNameEdit_);
    displayNameEdit_ = n;
    AppSettings s = identity_.settings();
    if (s.displayName == n) return;
    s.displayName = n;
    identity_.updateSettings(s);
}

void AppUi::setOwnPicture(const std::string& path) {
    namespace fs = std::filesystem;
    const fs::path src{ std::u8string(path.begin(), path.end()) };
    std::error_code ec;
    const uintmax_t size = fs::file_size(src, ec);
    std::optional<std::vector<uint8_t>> jpeg;
    if (!ec && size <= avatar::kMaxInputBytes) {
        std::ifstream in(src, std::ios::binary);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!bytes.empty()) jpeg = avatar::normaliseJpeg(bytes);
    }
    const fs::path dst = identity_.ownPicturePath();
    bool saved = false;
    if (jpeg) {
        fs::create_directories(dst.parent_path(), ec);
        std::ofstream out(dst, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(jpeg->data()), static_cast<std::streamsize>(jpeg->size()));
        saved = out.good();
    }
    if (!saved) {
        showToast("Couldn't use that picture. Choose a JPEG image.", true);
        return;
    }
    network_.sendProfilePicture();   // also refreshes the avatars here
    showToast("Picture updated");
}

// ========== SETTINGS ==========
// A page is a column of groups; a group is a rounded block of rows with thin lines between them.
void AppUi::drawGroup(const std::string& title, const std::vector<SettingRow>& rows, float x, float rx, float& y) {
    float h = 0.0f;
    for (const SettingRow& r : rows) h += r.height;
    if (h < 1.0f) return;
    if (!settingsJump_.empty() && settingsJump_ == title) settingsJumpY_ = y;
    if (!title.empty()) {
        drawText(title, { x, y, rx, y + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        y += 28.0f;
    }
    fillRoundRect({ x, y, rx, y + h }, 10.0f, COL_BG_SUBTLE);
    float ry = y;
    for (size_t i = 0; i < rows.size(); ++i) {
        const float bottom = ry + rows[i].height;
        if (rows[i].height > 1.0f) {
            if (i > 0) fillRoundRect({ x + 16.0f, ry, rx - 16.0f, ry + 1.0f }, 0.0f, COL_BORDER);
            if (rows[i].opening) canvas_->pushClip({ x, ry, rx, bottom });
            rows[i].draw({ x + 16.0f, ry, rx - 16.0f, bottom });
            if (rows[i].opening) canvas_->popClip();
        }
        ry = bottom;
    }
    y = ry + 28.0f;
}

// Asks in its own row. Cancel lands where the button was, so a double click changes nothing.
AppUi::SettingRow AppUi::askFirst(std::string label, std::string detail, MenuEntry button, std::string question, std::string loss, std::string yes) {
    if (settingsAsk_ != button.id) {
        button.act = [this, id = button.id]() { settingsAsk_ = id; };
        return actionRow(std::move(label), std::move(detail), { button });
    }
    return actionRow(std::move(question), std::move(loss), { { "sett_ask_yes", std::move(yes), true, [this, act = button.act]() { settingsAsk_.clear(); act(); } },
                                                             { "sett_ask_no", "Cancel", false, [this]() { settingsAsk_.clear(); } } });
}

// A switch with its help on hover, or always in view when it is about security.
AppUi::SettingRow AppUi::switchRow(std::string id, std::string label, bool on, std::function<void()> act, std::string help, bool showHelp) {
    return { showHelp ? 62.0f : 46.0f, [=, this](const UiRect& r) {
        if (!showHelp) {
            drawToggleSwitch(id, r, on, label, act, help);
            return;
        }
        drawToggleSwitch(id, r, on, "", act, "");
        drawText(label, { r.left, r.top + 11.0f, r.right - 50.0f, r.top + 31.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
        drawText(help, { r.left, r.top + 31.0f, r.right - 50.0f, r.top + 49.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    } };
}

// A name on the left, a control of a fixed width on the right.
AppUi::SettingRow AppUi::controlRow(std::string label, float controlW, std::function<void(const UiRect&)> control, std::string help) {
    return { 50.0f, [=, this](const UiRect& r) {
        const UiRect c = { r.right - controlW, r.centerY() - 16.0f, r.right, r.centerY() + 16.0f };
        drawText(label, { r.left, r.top, c.left - 12.0f, r.bottom }, ui::FontRole::Body, COL_TEXT_PRIMARY);
        if (!help.empty()) activeTooltips_.push_back({ { r.left, r.top, c.left, r.bottom }, help, "" });
        control(c);
    } };
}

void AppUi::drawMenuButton(const std::string& id, const UiRect& r, const std::string& name, std::function<void()> act) {
    drawButton(id, r, "", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, std::move(act), ui::FontRole::Small);
    drawText(name, { r.left + 12.0f, r.top, r.right - 26.0f, r.bottom }, ui::FontRole::Small, COL_TEXT_PRIMARY);
    const float cx = r.right - 14.0f, cy = r.centerY();
    ui::Path p;
    p.moveTo(cx - 3.5f, cy - 1.8f);
    p.lineTo(cx, cy + 1.8f);
    p.lineTo(cx + 3.5f, cy - 1.8f);
    canvas_->strokePath(p, COL_TEXT_SECONDARY, 1.4f);
}

AppUi::SettingRow AppUi::pickRow(std::string label, std::string detail, std::string id, std::vector<MenuEntry> values) {
    return { 62.0f, [=, this](const UiRect& r) {
        const UiRect c = { r.right - 140.0f, r.centerY() - 16.0f, r.right, r.centerY() + 16.0f };
        drawText(label, { r.left, r.top + 11.0f, c.left - 12.0f, r.top + 31.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
        drawText(detail, { r.left, r.top + 31.0f, c.left - 12.0f, r.top + 49.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        const auto now = std::find_if(values.begin(), values.end(), [](const MenuEntry& e) { return e.checked; });
        drawMenuButton(id, c, now == values.end() ? "Custom" : now->label, [this, id]() {
            pickId_ = id;
            pickOpen_ = true;
        });
        if (pickId_ == id) {
            pickAt_ = c;
            pickValues_ = values;
        }
    } };
}

// A name, a line about it, and buttons. A checked button is the main one.
AppUi::SettingRow AppUi::actionRow(std::string label, std::string detail, std::vector<MenuEntry> buttons, std::optional<ui::Color> dot, bool isPath) {
    return { detail.empty() ? 50.0f : 62.0f, [=, this](const UiRect& r) {
        float right = r.right;
        for (auto b = buttons.rbegin(); b != buttons.rend(); ++b) {
            const float w = std::ceil(canvas_->measureTextWidth(b->label, ui::FontRole::Small)) + 26.0f;
            drawButton(b->id, { right - w, r.centerY() - 15.0f, right, r.centerY() + 15.0f }, b->label,
                       b->checked ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, b->checked ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                       b->checked ? COL_TEXT_ON_ACCENT : b->danger ? COL_DANGER_TEXT : COL_TEXT_PRIMARY, 7.0f, b->act, ui::FontRole::Small);
            right -= w + 8.0f;
        }
        const float textR = right - 4.0f;
        if (detail.empty()) {
            drawText(label, { r.left, r.top, textR, r.bottom }, ui::FontRole::Body, COL_TEXT_PRIMARY);
            return;
        }
        drawText(label, { r.left, r.top + 11.0f, textR, r.top + 31.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
        const float dl = r.left + (dot ? 14.0f : 0.0f);
        if (dot) drawPulseDot(r.left + 4.0f, r.top + 40.0f, 3.5f, *dot);
        drawText(isPath ? keepTail(detail, textR - dl) : detail, { dl, r.top + 31.0f, textR, r.top + 49.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    } };
}

void AppUi::drawSettingsGeneral(float x, float rx, float& y) {
    const AppSettings s = identity_.settings();

    std::error_code ec;
    std::vector<MenuEntry> pictureButtons = { { "sett_profile_pick", "Change picture...", false, [this]() {
        shell_->chooseOpenFile("Choose a picture", "JPEG images", "*.jpg;*.jpeg",
                               [this](std::optional<std::string> path) { if (path) setOwnPicture(*path); });
    } } };
    if (std::filesystem::exists(identity_.ownPicturePath(), ec)) {
        pictureButtons.push_back({ "sett_profile_remove", "Remove", false, [this]() {
            std::error_code rec;
            std::filesystem::remove(identity_.ownPicturePath(), rec);
            network_.sendProfilePicture();
        } });
    }
    const SettingRow pictureRow = actionRow("", "", pictureButtons);
    drawGroup("Profile", {
        { 68.0f, [this, pictureRow](const UiRect& r) {
            drawAvatar(r.left + 22.0f, r.centerY(), 22.0f, identity_.deskId(), ownAvatarName(), 1.0f);
            drawText("Shown to anyone you connect with", { r.left + 58.0f, r.top, r.right - 200.0f, r.bottom }, ui::FontRole::Small, COL_TEXT_SECONDARY);
            pictureRow.draw(r);
        } },
        controlRow("Username", 260.0f, [this](const UiRect& c) {
            drawTextField("field_display_name", FocusedField::DisplayName, c, displayNameEdit_, identity_.hostname(), false);
        }),
    }, x, rx, y);

    auto setTheme = [this](bool dark) { setDarkTheme(dark, dark ? "sett_theme_dark" : "sett_theme_light"); };
    auto setText = [this](uint8_t size) {
        changeSettings([&](AppSettings& ns) { ns.textSize = size; });
        shell_->applyTextSize();
    };
    auto setMotion = [this](uint8_t m) { changeSettings([&](AppSettings& ns) { ns.reduceMotion = m; }); };
    drawGroup("Appearance", {
        controlRow("Theme", 180.0f, [=, this](const UiRect& c) {
            drawSegmented(c, { { "sett_theme_light", "Light", false, [setTheme]() { setTheme(false); } },
                               { "sett_theme_dark", "Dark", false, [setTheme]() { setTheme(true); } } }, s.darkTheme ? 1 : 0);
        }),
        controlRow("Text size", 320.0f, [=, this](const UiRect& c) {
            drawSegmented(c, { { "sett_text_Small", "Small", false, [setText]() { setText(0); } },
                               { "sett_text_Medium", "Medium", false, [setText]() { setText(1); } },
                               { "sett_text_Large", "Large", false, [setText]() { setText(2); } },
                               { "sett_text_Largest", "Largest", false, [setText]() { setText(3); } } }, s.textSize);
        }, "Changes the size of text, buttons and rows."),
        controlRow("Reduce motion", 240.0f, [=, this](const UiRect& c) {
            drawSegmented(c, { { "sett_motion_System", "System", false, [setMotion]() { setMotion(0); } },
                               { "sett_motion_On", "On", false, [setMotion]() { setMotion(1); } },
                               { "sett_motion_Off", "Off", false, [setMotion]() { setMotion(2); } } }, s.reduceMotion);
        }, "Minimizes animations throughout the app."),
    }, x, rx, y);

    drawGroup("During a session", {
        switchRow("sett_show_cursor", "Show remote cursor", s.showRemoteCursor,
                  [this]() { changeSettings([](AppSettings& ns) { ns.showRemoteCursor = !ns.showRemoteCursor; }); }, "Shows the remote pointer over the picture."),
        switchRow("sett_show_hud", "Show frame rate in the session bar", s.showSessionHud,
                  [this]() { changeSettings([](AppSettings& ns) { ns.showSessionHud = !ns.showSessionHud; }); }, "Shows the live frame rate next to the desk's name."),
    }, x, rx, y);

    std::vector<SettingRow> notify;
    if (shell_->has(ui::Capability::ActionCenterToasts)) {
        notify.push_back(switchRow("sett_push_notif", "Windows notifications", s.enablePushNotifications,
                                   [this]() { changeSettings([](AppSettings& ns) { ns.enablePushNotifications = !ns.enablePushNotifications; }); },
                                   "Shows a notification when a session starts or ends."));
    }
    notify.push_back(switchRow("sett_taskbar_flash", "Taskbar alerts", s.enableTaskbarFlash,
                               [this]() { changeSettings([](AppSettings& ns) { ns.enableTaskbarFlash = !ns.enableTaskbarFlash; }); },
                               "Flashes the taskbar button when someone asks to connect."));
    notify.push_back(switchRow("sett_notif_sound", "Sound alerts", s.enableNotificationSounds,
                               [this]() { changeSettings([](AppSettings& ns) { ns.enableNotificationSounds = !ns.enableNotificationSounds; }); },
                               "Plays a chime when someone asks to connect."));
    if (shell_->has(ui::Capability::TrayIcon)) {
        notify.push_back(switchRow("sett_min_to_tray", "Minimize to tray", s.minimizeToTray,
                                   [this]() { changeSettings([](AppSettings& ns) { ns.minimizeToTray = !ns.minimizeToTray; }); },
                                   onWindowsShell() ? "Keeps CppDesk in the notification area when minimized." : "Keeps CppDesk in the tray when minimized."));
    }
    if (onWindowsShell()) {
        if (!systemServiceCacheValid_) refreshSystemServiceCache();
        const bool isUriReg = cachedUriProtocolReg_;
        notify.push_back(switchRow("sett_reg_uri", "Open cppdesk:// links", isUriReg, [this, isUriReg]() {
            if (ShortcutManager::setUriProtocolRegistered(!isUriReg)) {
                cachedUriProtocolReg_ = !isUriReg;
                showToast(!isUriReg ? "cppdesk:// links now open in CppDesk" : "cppdesk:// links no longer open in CppDesk");
            } else {
                showToast("Couldn't change how cppdesk:// links open", true);
            }
            refreshSystemServiceCache();
        }, "Opens links such as cppdesk://123456789 in CppDesk."));
    }
    drawGroup("Notifications", notify, x, rx, y);

    if (shell_->has(ui::Capability::WindowsService)) {
        if (!systemServiceCacheValid_) refreshSystemServiceCache();
        const ui::ServiceState st = cachedServiceState_;
        auto act = [this](ui::ServiceAction what, const char* done, const char* failed) {
            return [this, what, done, failed]() {
                if (shell_->runServiceAction(what)) showToast(done);
                else showToast(failed, true);
                refreshSystemServiceCache();
            };
        };
        // Only what makes sense right now
        std::vector<MenuEntry> buttons;
        if (st == ui::ServiceState::NotInstalled) {
            buttons.push_back({ "sett_svc_install", "Install", false, act(ui::ServiceAction::Install, "Service installed", "Couldn't install the service. Run CppDesk as administrator.") });
        } else {
            if (st == ui::ServiceState::Stopped) buttons.push_back({ "sett_svc_start", "Start", false, act(ui::ServiceAction::Start, "Service started", "Couldn't start the service. Run CppDesk as administrator.") });
            if (st == ui::ServiceState::Running) buttons.push_back({ "sett_svc_stop", "Stop", false, act(ui::ServiceAction::Stop, "Service stopped", "Couldn't stop the service. Run CppDesk as administrator.") });
            buttons.push_back({ "sett_svc_uninstall", "Uninstall", true, act(ui::ServiceAction::Uninstall, "Service uninstalled", "Couldn't uninstall the service. Run CppDesk as administrator.") });
        }
        drawGroup("Windows service", {
            actionRow("Access before sign-in",
                      st == ui::ServiceState::Running ? "Running" : st == ui::ServiceState::Stopped ? "Stopped" : st == ui::ServiceState::Pending ? "Pending..." : "Not installed",
                      buttons, st == ui::ServiceState::Running ? COL_SUCCESS : st == ui::ServiceState::NotInstalled ? COL_TEXT_MUTED : COL_WARNING),
        }, x, rx, y);
    }

    drawGroup("Data and reset", {
        actionRow("Received files", network_.fileTransferManager().receiveDirectory(), {
            { "sett_recv_dir_change", "Change", false, [this]() {
                shell_->chooseFolder("Choose a folder for received files", [this](std::optional<std::string> path) {
                    if (!path) return;
                    changeSettings([&](AppSettings& ns) { ns.receiveDir = *path; });
                    network_.applyReceiveDirectory();
                    showToast("Received files are now saved to " + std::filesystem::path(*path).filename().string());
                });
            } },
            { "sett_open_recv", "Open", false, [this]() { network_.fileTransferManager().openReceiveDirectoryInExplorer(); } } }, std::nullopt, true),
        askFirst("History", "Desks you have connected to.", { "sett_clear_recents", "Clear", false, [this]() {
            identity_.clearRecentSessions();
            showToast("History cleared");
        } }, "Clear history and saved desks?", "Names, tags and favorites go too. You can't undo this.", "Clear all"),
        askFirst("All settings", "Resets all settings to their defaults.", { "sett_reset_defaults", "Reset", true, [this]() {
                identity_.resetSettingsToDefault();
                network_.applyReceiveDirectory();
                const auto& ds = identity_.settings();
                relayServerEdit_ = ds.relayServer.empty() ? identity_.relayServerAddress() : ds.relayServer;
                relayAuthKeyEdit_ = ds.relayAuthKey;
                stunServerEdit_ = ds.stunServer;
                relayModeEdit_ = ds.relayMode;
                privacyBrandEdit_ = ds.privacyBrandName;
                privacyNoticeEdit_ = ds.privacyCustomNotice;
                privacyKeywordsEdit_ = ds.privacyCloakKeywords;
                displayNameEdit_ = ds.displayName;
                totpEnrollCodeEdit_.clear();
                totpEnrollFeedback_.clear();
                totpEnrollSuccess_ = false;
                applyWindowThemeAttribute();
                shell_->applyTextSize();
                scaleMode_ = static_cast<ScaleMode>(std::clamp<int>(ds.defaultScaleMode, 0, 3));
                network_.setAudioVolume(ds.defaultAudioVolume);
                network_.setAudioMuted(ds.audioMutedDefault);
                network_.setVoiceInputDevice(ds.audioInputDeviceId);
                network_.setVoiceOutputDevice(ds.audioOutputDeviceId);
                network_.setAutoAcceptIncoming(ds.autoAcceptIncoming, PERM_ALL);
                network_.setSessionFpsConfig(ds.targetFps, ds.adaptiveFps);
                network_.configurePrivacyCurtain(ds.privacyCustomNotice, ds.privacyBrandName, ds.privacyShowDeskId);
                network_.configurePrivacyCloak(ds.privacyCloakEnabled, ds.privacyCloakStyle, ds.privacyCloakKeywords);
                network_.setRelayAddressAndReconnect(relayServerEdit_);
                updateTotpQrMatrix();
                showToast("Settings reset to defaults");
            } }, "Reset all settings?", ai_ && (ai_->setup(ai::Maker::OpenAI).saved || ai_->setup(ai::Maker::Claude).saved) ? "You can't undo this. Saved AI keys are not removed." : "You can't undo this.", "Reset"),
    }, x, rx, y);

    std::vector<MenuEntry> tutorialButton;
    if (!sessionRunning()) tutorialButton.push_back({ "sett_show_tutorial", "Show tutorial", false, [this]() { showWelcome(); } });
    drawGroup("About", {
        { 68.0f, [this](const UiRect& r) {
            const UiRect icon = { r.left, r.centerY() - 20.0f, r.left + 40.0f, r.centerY() + 20.0f };
            drawAppIcon(icon);
            const float w = std::ceil(canvas_->measureTextWidth("Check for updates", ui::FontRole::Small)) + 26.0f;
            const UiRect check = { r.right - w, r.centerY() - 15.0f, r.right, r.centerY() + 15.0f };
            drawButton("sett_check_updates_top", check, isCheckingUpdates_ ? "Checking..." : "Check for updates", COL_SEC_BTN_BG, COL_SEC_BTN_HV,
                       COL_TEXT_PRIMARY, 7.0f, [this]() { triggerUpdateCheck(true); }, ui::FontRole::Small);
            const float tx = icon.right + 14.0f;
            drawText("CppDesk v" + std::string(CPP_DESK_VERSION), { tx, r.top + 13.0f, check.left - 12.0f, r.top + 34.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            drawPulseDot(tx + 4.0f, r.top + 45.0f, 3.5f, latestUpdateInfo_.updateRequired ? COL_DANGER : isCheckingUpdates_ ? COL_WARNING : COL_SUCCESS);
            drawText(updateStatusText_, { tx + 14.0f, r.top + 35.0f, check.left - 12.0f, r.top + 55.0f }, ui::FontRole::Small,
                     latestUpdateInfo_.updateRequired ? COL_DANGER_TEXT : COL_TEXT_SECONDARY);
        } },
        actionRow("Free and open source", onWindowsShell() ? "Fast, secure remote desktop for Windows" : "Fast, secure remote desktop", {
            { "sett_view_release_top", "Release notes", false, [this]() { shell_->openUrl("https://github.com/oocsng/cppdesk/releases/latest"); } },
            { "sett_about_github", "GitHub", false, [this]() { shell_->openUrl("https://github.com/oocsng/cppdesk"); } },
            { "sett_about_license", "License", false, [this]() { shell_->openUrl("https://github.com/oocsng/cppdesk/blob/main/LICENSE"); } } }),
        actionRow("Tutorial", sessionRunning() ? "End your session first" : "Takes about a minute.", tutorialButton),
    }, x, rx, y);
}

void AppUi::drawSettingsPictureSound(float x, float rx, float& y) {
    const AppSettings s = identity_.settings();
    const float wide = 384.0f;

    auto setProfile = [this](ConnectionProfile cp) {
        QualityPreset qp; uint8_t fps; bool adap;
        getProfileSettings(cp, qp, fps, adap);
        changeSettings([&](AppSettings& ns) {
            ns.connectionProfile = cp;
            ns.defaultQuality = qp;
            ns.targetFps = fps;
            ns.adaptiveFps = adap;
        });
        network_.applyConnectionProfile(cp);
        showToast(std::string("Applied the ") + connectionProfileName(cp) + " preset");
    };
    auto setFps = [this](uint8_t fps) {
        changeSettings([&](AppSettings& ns) { ns.targetFps = fps; });
        network_.setSessionFpsConfig(fps, identity_.settings().adaptiveFps);
    };
    auto setQuality = [this](QualityPreset qp) {
        changeSettings([&](AppSettings& ns) { ns.defaultQuality = qp; });
        const AppSettings ns = identity_.settings();
        const auto st = network_.viewerStats();
        if (st.state == ViewerConnectionState::Connected) {
            network_.requestVideoSettings(qp, st.activeMonitorIndex, true, ns.targetFps, ns.adaptiveFps ? 1 : 0);
        }
    };
    auto setScale = [this](uint8_t mode) {
        changeSettings([&](AppSettings& ns) { ns.defaultScaleMode = mode; });
        scaleMode_ = static_cast<ScaleMode>(mode);
    };
    const ConnectionProfile prof = inferConnectionProfile(s.defaultQuality, s.targetFps, s.adaptiveFps);
    const uint8_t fps = clampTargetFps(s.targetFps);
    const QualityPreset q = s.defaultQuality;
    const uint8_t scale = s.defaultScaleMode;

    // Each preset is a card that says what it sets; the bars say how fast a connection it needs
    auto presetCard = [this, setProfile, prof](const UiRect& r, int level, const char* id, const char* name, const char* sets, ConnectionProfile cp) {
        const float onT = glideTo(std::string(id) + "_on", prof == cp ? 100.0f : 0.0f) * 0.01f;
        drawButton(id, r, "", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [setProfile, cp]() { setProfile(cp); });
        const UiRect a = getWidgetAnimRect(id, r);
        if (onT > 0.005f) {
            fillRoundRect(a, 8.0f, withAlpha(COL_PRIMARY_ACCENT, 0.10f * onT));
            strokeRoundRect(a, 8.0f, withAlpha(COL_PRIMARY_ACCENT, onT), 1.5f);
        }
        drawText(name, { a.left + 10.0f, a.top + 11.0f, a.right - 27.0f, a.top + 31.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
        drawText(sets, { a.left + 10.0f, a.top + 32.0f, a.right - 8.0f, a.top + 50.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        for (int i = 0; i < 4; ++i) {
            const float bx = a.right - 24.0f + 4.5f * static_cast<float>(i), by = a.top + 27.0f;
            fillRoundRect({ bx, by - 4.0f - 2.5f * static_cast<float>(i), bx + 3.0f, by }, 1.0f,
                          i <= level ? lerpColor(COL_TEXT_SECONDARY, COL_PRIMARY_ACCENT, onT) : withAlpha(COL_TEXT_MUTED, 0.35f));
        }
    };

    drawGroup("Picture", {
        { 134.0f, [=, this](const UiRect& r) {
            drawText("Connection preset", { r.left, r.top + 11.0f, r.right, r.top + 31.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
            drawText(prof == ConnectionProfile::Custom ? "Uses the custom settings below." : "Sets the frame rate and picture quality together.",
                     { r.left, r.top + 31.0f, r.right, r.top + 49.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
            const float w = (r.width() - 24.0f) / 4.0f;
            auto at = [&](float i) { return UiRect{ r.left + (w + 8.0f) * i, r.top + 58.0f, r.left + (w + 8.0f) * i + w, r.top + 118.0f }; };
            presetCard(at(0.0f), 0, "sett_prof_low", "Low bandwidth", "15 FPS \xC2\xB7 Fast", ConnectionProfile::LowBandwidth);
            presetCard(at(1.0f), 1, "sett_prof_bal", "Balanced", "30 FPS \xC2\xB7 Balanced", ConnectionProfile::BalancedBandwidth);
            presetCard(at(2.0f), 2, "sett_prof_high", "High", "45 FPS \xC2\xB7 Balanced", ConnectionProfile::HighBandwidth);
            presetCard(at(3.0f), 3, "sett_prof_ultra", "Very high", "60 FPS \xC2\xB7 High", ConnectionProfile::VeryHighBandwidth);
        } },
        pickRow("Frame rate", "Higher is smoother and uses more data.", "sett_fps_menu",
                { { "sett_fps_15", "15 FPS", false, [=]() { setFps(15); }, {}, fps == 15 }, { "sett_fps_30", "30 FPS", false, [=]() { setFps(30); }, {}, fps == 30 },
                  { "sett_fps_45", "45 FPS", false, [=]() { setFps(45); }, {}, fps == 45 }, { "sett_fps_60", "60 FPS", false, [=]() { setFps(60); }, {}, fps == 60 } }),
        pickRow("Picture quality", "Higher is sharper and uses more data.", "sett_quality_menu",
                { { "sett_q_fast", "Fast", false, [=]() { setQuality(QualityPreset::LowBandwidth); }, {}, q == QualityPreset::LowBandwidth },
                  { "sett_q_bal", "Balanced", false, [=]() { setQuality(QualityPreset::Balanced); }, {}, q == QualityPreset::Balanced },
                  { "sett_q_ultra", "High", false, [=]() { setQuality(QualityPreset::Ultra); }, {}, q == QualityPreset::Ultra } }),
        switchRow("sett_adaptive_fps", "Adjust automatically on slow connections", s.adaptiveFps, [this]() {
            changeSettings([](AppSettings& ns) { ns.adaptiveFps = !ns.adaptiveFps; });
            const AppSettings ns = identity_.settings();
            network_.setSessionFpsConfig(ns.targetFps, ns.adaptiveFps);
        }, "Lowers the frame rate on a busy network to keep input responsive.", true),
        pickRow("Scaling", scale == 0 ? "Shows the whole remote screen." : scale == 3 ? "Fills the window. The edges may be cropped." :
                           scale == 1 ? "Fills the window. The picture may look stretched." : "Shows the remote screen at its actual size.", "sett_scale_menu",
                { { "sett_sc_fit", "Fit", false, [=]() { setScale(0); }, {}, scale == 0 }, { "sett_sc_fill", "Fill", false, [=]() { setScale(3); }, {}, scale == 3 },
                  { "sett_sc_str", "Stretch", false, [=]() { setScale(1); }, {}, scale == 1 }, { "sett_sc_orig", "1:1", false, [=]() { setScale(2); }, {}, scale == 2 } }),
    }, x, rx, y);

    drawGroup("Graphics", {
        switchRow("sett_hw_accel", "Hardware acceleration", s.hardwareAcceleration, [this]() {
            changeSettings([this](AppSettings& ns) {
                pendingHwAccelChoice_ = !ns.hardwareAcceleration;
                ns.hardwareAcceleration = pendingHwAccelChoice_;
            });
            showHwAccelRestartModal_ = true;
        }, "Uses the GPU to draw the picture. Turn this off if you see glitches."),
        switchRow("sett_auto_virtual_display", "Placeholder display", s.autoVirtualDisplay,
                  [this]() { changeSettings([](AppSettings& ns) { ns.autoVirtualDisplay = !ns.autoVirtualDisplay; }); },
                  "Shows a placeholder image when this desk has no monitor. Doesn't install a display driver."),
    }, x, rx, y);

    if (cachedInputDevices_.empty()) cachedInputDevices_ = VoiceIntercom::enumerateInputDevices();
    if (cachedOutputDevices_.empty()) cachedOutputDevices_ = VoiceIntercom::enumerateOutputDevices();
    auto nameOf = [](const auto& devices, auto id) {
        for (const auto& d : devices) if (d.id == id) return d.name;
        return std::string("System default");
    };
    auto deviceButton = [this](const char* id, const UiRect& r, const std::string& name, bool& open, bool& other) {
        drawMenuButton(id, r, name, [&open, &other]() { open = !open; other = false; });
    };
    const float besideW = 116.0f;
    auto withButton = [besideW](const UiRect& c) { return std::pair<UiRect, UiRect>{ { c.left, c.top, c.right - besideW - 8.0f, c.bottom }, { c.right - besideW, c.top, c.right, c.bottom } }; };

    // The microphone opens only when asked, and the page says so while it is on
    const bool testing = network_.isVoiceMonitoring();
    const float meterT = glideTo("mic_meter", testing ? 100.0f : 0.0f) * 0.01f;
    drawGroup("Sound", {
        controlRow("Microphone", wide, [=, this](const UiRect& c) {
            const auto [device, test] = withButton(c);
            audioInputBtnRect_ = device;
            deviceButton("sett_audio_in_dropdown", device, nameOf(cachedInputDevices_, s.audioInputDeviceId), showAudioInputMenu_, showAudioOutputMenu_);
            drawButton("sett_mic_test", test, testing ? "Stop test" : "Test microphone", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this, testing]() {
                if (testing) network_.stopVoiceMonitor();
                else if (!network_.startVoiceMonitor()) showToast("Couldn't open the microphone. Check that it's connected.", true);
            }, ui::FontRole::Small);
        }),
        { 42.0f * meterT, [this](const UiRect& r) {
            drawText("Input level", { r.left, r.top, r.left + 120.0f, r.top + 42.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
            const UiRect track = { r.right - 384.0f, r.top + 18.0f, r.right, r.top + 24.0f };
            fillRoundRect(track, 3.0f, COL_SEC_BTN_HV);
            const float raw = network_.voiceIntercomInputLevel();
            const float target = raw > 0.0001f ? std::clamp((20.0f * std::log10(raw) + 45.0f) / 45.0f, 0.0f, 1.0f) : 0.0f;
            vuSmoothLevel_ = target > vuSmoothLevel_ ? target : vuSmoothLevel_ * 0.82f + target * 0.18f;
            if (vuSmoothLevel_ > 0.01f) {
                fillRoundRect({ track.left, track.top, track.left + track.width() * vuSmoothLevel_, track.bottom }, 3.0f,
                              vuSmoothLevel_ > 0.85f ? COL_DANGER : vuSmoothLevel_ > 0.65f ? COL_WARNING : COL_SUCCESS);
            }
        }, true },
        controlRow("Speakers", wide, [=, this](const UiRect& c) {
            const auto [device, test] = withButton(c);
            audioOutputBtnRect_ = device;
            deviceButton("sett_audio_out_dropdown", device, nameOf(cachedOutputDevices_, s.audioOutputDeviceId), showAudioOutputMenu_, showAudioInputMenu_);
            drawButton("sett_audio_test_chime", test, "Play test sound", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f,
                       [this]() { shell_->playAlertSound(); }, ui::FontRole::Small);
        }),
        controlRow("Default volume", wide, [=, this](const UiRect& c) {
            const int shown = defaultVolumeEdit_.value_or(s.defaultAudioVolume);
            const UiRect track = { c.left + 8.0f, c.centerY() - 2.0f, c.right - 52.0f, c.centerY() + 2.0f };
            const float at = track.left + track.width() * (static_cast<float>(shown) / 100.0f);
            fillRoundRect(track, 2.0f, COL_SEC_BTN_HV);
            fillRoundRect({ track.left, track.top, at, track.bottom }, 2.0f, COL_PRIMARY_ACCENT);
            canvas_->fillEllipse(at, c.centerY() + 1.0f, 9.0f, 9.0f, rgba(0, 0, 0, 0.16f));
            canvas_->fillEllipse(at, c.centerY(), 8.5f, 8.5f, rgba(255, 255, 255));
            drawText(std::to_string(shown) + "%", { track.right + 12.0f, c.top, c.right, c.bottom }, ui::FontRole::Small, COL_TEXT_PRIMARY, ui::HAlign::Trailing);
            clickRegions_.push_back(ClickRegion{ track.inflate(8.0f, 12.0f), "sett_audio_vol_slider", [this, track]() {
                startVolumeDrag([this, track]() {
                    defaultVolumeEdit_ = sliderPercent(track);   // saved once, when it is let go
                    network_.setAudioVolume(*defaultVolumeEdit_);
                });
            }, false });
        }),
        switchRow("sett_audio_mute_default", "Mute remote audio by default", s.audioMutedDefault, [this]() {
            changeSettings([](AppSettings& ns) { ns.audioMutedDefault = !ns.audioMutedDefault; });
            identity_.saveConfig();
            network_.setAudioMuted(identity_.settings().audioMutedDefault);
        }, "Starts every session with remote audio muted."),
    }, x, rx, y);
}

void AppUi::drawSettingsAccess(float x, float rx, float& y) {
    const AppSettings s = identity_.settings();

    if (hostPermissionsActive()) {   // what macOS has allowed, with a button for each one that is still off
        auto permission = [this](ui::HostPermission which, const char* name, bool granted, const char* id) {
            std::vector<MenuEntry> buttons;
            if (!granted) buttons.push_back({ id, "Allow...", false, [this, which]() { openHostPermission(which); }, {}, true });
            return actionRow(name, granted ? "Allowed" : "Needs permission", buttons, granted ? COL_SUCCESS : COL_WARNING);
        };
        drawGroup("macOS permissions", {
            permission(ui::HostPermission::ScreenRecording, "Screen Recording", hostPerms_.screenRecording, "sett_perm_screen"),
            permission(ui::HostPermission::Accessibility, "Accessibility", hostPerms_.accessibility, "sett_perm_access"),
        }, x, rx, y);
    }
    const wayland::NoticeText share = wayland::describeShareNotice(currentShareNotice());
    if (share.visible) {
        const float bodyH = canvas_->measureTextBlock(share.body, ui::FontRole::Small, rx - x - 32.0f).y;
        drawGroup("Wayland screen sharing (experimental)", { { 48.0f + bodyH, [this, share](const UiRect& r) {
            drawText(share.title, { r.left, r.top + 10.0f, r.right, r.top + 30.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
            drawText(share.body, { r.left, r.top + 34.0f, r.right, r.bottom - 14.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        } } }, x, rx, y);
    }

    auto allow = [this](uint8_t bit) {
        return [this, bit]() {
            changeSettings([&](AppSettings& ns) { ns.defaultPermissions ^= bit; });
            const AppSettings ns = identity_.settings();
            network_.setAutoAcceptIncoming(ns.autoAcceptIncoming, ns.defaultPermissions);
        };
    };
    std::vector<MenuEntry> syncButtons = { { "sett_sync_folder_choose", "Choose\xE2\x80\xA6", false, [this]() {
        shell_->chooseFolder("Choose the shared sync folder", [this](std::optional<std::string> path) {
            if (path) changeSettings([&](AppSettings& ns) { ns.syncFolder = *path; });
        });
    } } };
    if (!s.syncFolder.empty()) {
        syncButtons.push_back({ "sett_sync_folder_clear", "Clear", false, [this]() { changeSettings([](AppSettings& ns) { ns.syncFolder.clear(); }); } });
    }
    const bool canLock = shell_->has(ui::Capability::SessionEndLock);
    drawGroup("Incoming connections", {
        switchRow("sett_auto_accept", "Accept connections automatically", s.autoAcceptIncoming, [this]() {
            changeSettings([](AppSettings& ns) { ns.autoAcceptIncoming = !ns.autoAcceptIncoming; });
            const AppSettings ns = identity_.settings();
            network_.setAutoAcceptIncoming(ns.autoAcceptIncoming, ns.defaultPermissions);
        }, "Anyone who can reach this PC gets in without a password or two-factor code.", true),
        switchRow("sett_def_perm_input", "Allow mouse and keyboard control", (s.defaultPermissions & PERM_INPUT) != 0, allow(PERM_INPUT), "Lets the other person use your mouse and keyboard."),
        switchRow("sett_def_perm_clip", "Allow clipboard sharing", (s.defaultPermissions & PERM_CLIPBOARD) != 0, allow(PERM_CLIPBOARD), "Copy on one desk, paste on the other."),
        switchRow("sett_def_perm_file", "Allow file transfers", (s.defaultPermissions & PERM_FILE_TRANSFER) != 0, allow(PERM_FILE_TRANSFER), "Send files both ways during a session."),
        // The one folder that folder sync may read, change or delete in; needs file transfers as well
        actionRow("Shared sync folder", s.syncFolder.empty() ? "No folder selected. Folder sync is off." : s.syncFolder, syncButtons, std::nullopt, true),
        canLock ? switchRow("sett_lock_disc", "Lock this desk when a session ends", s.lockWorkstationOnDisconnect,
                            [this]() { changeSettings([](AppSettings& ns) { ns.lockWorkstationOnDisconnect = !ns.lockWorkstationOnDisconnect; }); },
                            "Locks the screen when the other person disconnects.")
                : SettingRow{ 0.0f, {} },
    }, x, rx, y);

    drawGroup("Pairing", {
        switchRow("sett_allow_pairing", "Allow pairing", s.allowPairing,
                  [this]() { changeSettings([](AppSettings& ns) { ns.allowPairing = !ns.allowPairing; }); },
                  "Paired desks can connect again without a password. Off by default.", true),
    }, x, rx, y);
    auto pairedList = [&](const char* title, const std::vector<PairedPeer>& peers, bool viewers) {
        std::vector<SettingRow> rows;
        for (const PairedPeer& p : peers) {
            const std::time_t when = static_cast<std::time_t>(p.pairedAtUnix);
            std::tm tmUtc{};
            bool tmOk = false;
#ifdef _WIN32
            tmOk = (gmtime_s(&tmUtc, &when) == 0);
#else
            tmOk = (gmtime_r(&when, &tmUtc) != nullptr);
#endif
            char date[16] = {};
            if (when <= 0 || !tmOk || std::strftime(date, sizeof(date), "%Y-%m-%d", &tmUtc) == 0) std::snprintf(date, sizeof(date), "unknown");
            rows.push_back(askFirst(peerName(p.hostname), CryptoUtils::formatDeskId(p.deskId) + " \xC2\xB7 paired " + date,
                                    { (viewers ? "forget_viewer_" : "forget_host_") + std::to_string(p.deskId), "Forget", false, [this, id = p.deskId, viewers]() {
                                        if (viewers) identity_.removePairedViewer(id);
                                        else identity_.removePairedHost(id);
                                    } }, "Forget " + peerName(p.hostname) + "?",
                                    viewers ? "It will need a password to connect here again." : "You will need its password to connect again.", "Forget"));
        }
        if (rows.empty()) {
            rows.push_back({ 44.0f, [this](const UiRect& r) { drawText("No paired desks", r, ui::FontRole::Body, COL_TEXT_MUTED); } });
        }
        drawGroup(title, rows, x, rx, y);
    };
    pairedList("Paired desks", identity_.pairedViewers(), true);
    pairedList("Desks this one can access", identity_.pairedHosts(), false);

    // The key and the code box open when they are needed
    const float setupT = glideTo("totp_setup", s.totpEnabled || totpSetupOpen_ ? 100.0f : 0.0f) * 0.01f;
    const std::string secret = s.totpSecret.empty() ? identity_.totpManager().getSecretBase32() : s.totpSecret;
    const bool askOff = s.totpEnabled && settingsAsk_ == "sett_totp_enable", askNewKey = s.totpEnabled && settingsAsk_ == "sett_totp_regen";
    drawGroup("Two-factor authentication", {
        askOff ? askFirst("", "", { "sett_totp_enable", "", false, [this]() {
            changeSettings([](AppSettings& ns) { ns.totpEnabled = false; });
            totpEnrollSuccess_ = false;
            totpSetupOpen_ = false;
            totpEnrollFeedback_.clear();
            showToast("Two-factor authentication is off");
        } }, "Turn off two-factor authentication?", "The password alone is then enough to connect.", "Turn off") :
        switchRow("sett_totp_enable", "Require a code for unattended access", s.totpEnabled, [this, on = s.totpEnabled]() {
            if (on) settingsAsk_ = "sett_totp_enable";
            else totpSetupOpen_ = !totpSetupOpen_;
        }, "Asks for a code from an authenticator app when someone connects while you are away.", true),
        { 142.0f * setupT, [this, secret, askNewKey, on = s.totpEnabled](const UiRect& r) {
            const UiRect qr = { r.left, r.top + 16.0f, r.left + 110.0f, r.top + 126.0f };
            renderQrCodeDirect2D(qr, totpQrMatrix_, totpQrMatrixSize_, 1.0f);
            const float kx = qr.right + 18.0f;
            auto newKey = [this]() {
                identity_.totpManager().generateNewSecret();
                changeSettings([this](AppSettings& ns) {
                    ns.totpSecret = identity_.totpManager().getSecretBase32();
                    ns.totpEnabled = false;
                });
                updateTotpQrMatrix();
                totpEnrollCodeEdit_.clear();
                totpEnrollSuccess_ = false;
                totpSetupOpen_ = true;
                totpEnrollFeedback_ = "New key created. Enter its code to turn this on.";
                showToast("New key created", false, 1800);
            };
            if (askNewKey) {   // Cancel lands where New key was
                drawText("Create a new key?", { kx, qr.top, r.right, qr.top + 20.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
                drawText("The old key stops working. Two-factor is off until you enter a new code.", { kx, qr.top + 28.0f, r.right, qr.top + 50.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
                drawButton("sett_ask_yes", { kx, qr.top + 64.0f, kx + 84.0f, qr.top + 94.0f }, "New key", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_DANGER_TEXT, 7.0f,
                           [this, newKey]() { settingsAsk_.clear(); newKey(); }, ui::FontRole::Small);
                drawButton("sett_ask_no", { kx + 92.0f, qr.top + 64.0f, kx + 176.0f, qr.top + 94.0f }, "Cancel", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f,
                           [this]() { settingsAsk_.clear(); }, ui::FontRole::Small);
                return;
            }
            drawText("Scan with your authenticator app, or enter the key.", { kx, qr.top, r.right, qr.top + 20.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
            drawText(TotpManager::formatBase32Secret(secret), { kx, qr.top + 28.0f, r.right, qr.top + 50.0f }, ui::FontRole::Mono, COL_TEXT_PRIMARY);
            drawButton("sett_totp_copy", { kx, qr.top + 64.0f, kx + 84.0f, qr.top + 94.0f }, "Copy key", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this, secret]() {
                copyText(secret, "Key copied");
            }, ui::FontRole::Small);
            drawButton("sett_totp_regen", { kx + 92.0f, qr.top + 64.0f, kx + 176.0f, qr.top + 94.0f }, "New key", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this, on, newKey]() {
                if (on) settingsAsk_ = "sett_totp_regen";
                else newKey();
            }, ui::FontRole::Small);
        }, true },
        { 64.0f * setupT, [this, on = s.totpEnabled](const UiRect& r) {
            const UiRect verify = { r.right - 116.0f, r.top + 16.0f, r.right, r.top + 48.0f };
            const UiRect field = { verify.left - 128.0f, verify.top, verify.left - 8.0f, verify.bottom };
            drawText("Verification code", { r.left, r.top + 12.0f, field.left - 12.0f, r.top + 32.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
            drawText(!totpEnrollFeedback_.empty() ? totpEnrollFeedback_ : on ? "Two-factor authentication is on." : "Enter the code to turn this on.",
                     { r.left, r.top + 32.0f, field.left - 12.0f, r.top + 50.0f }, ui::FontRole::Small,
                     totpEnrollSuccess_ ? COL_SUCCESS : totpEnrollFeedback_.empty() ? COL_TEXT_SECONDARY : COL_DANGER_TEXT);
            drawTextField("field_totp_enroll", FocusedField::TotpEnrollTestCode, field, totpEnrollCodeEdit_, "000000", false);
            drawButton("sett_totp_verify", verify, on ? "Verified" : "Turn on", on ? COL_SEC_BTN_BG : COL_PRIMARY_ACCENT, on ? COL_SEC_BTN_HV : COL_PRIMARY_ACCENT_HV,
                       on ? COL_TEXT_PRIMARY : COL_TEXT_ON_ACCENT, 7.0f, [this]() {
                           if (totpEnrollCodeEdit_.size() != 6) {
                               totpEnrollFeedback_ = "Enter all 6 digits.";
                           } else if (identity_.totpManager().verifyCode(totpEnrollCodeEdit_)) {
                               changeSettings([](AppSettings& ns) { ns.totpEnabled = true; });
                               totpEnrollSuccess_ = true;
                               totpEnrollFeedback_ = "Code accepted. Two-factor authentication is on.";
                               showToast("Two-factor authentication is on");
                           } else {
                               totpEnrollSuccess_ = false;
                               totpEnrollFeedback_ = "Incorrect code. Check your phone's clock.";
                               showToast("Incorrect code", true);
                           }
                       }, ui::FontRole::Small);
        }, true },
    }, x, rx, y);

    if (!onWindowsShell()) return;   // the privacy screen and hidden windows only exist in the Windows host
    auto savePrivacy = [this]() {
        const AppSettings ns = identity_.settings();
        network_.configurePrivacyCurtain(ns.privacyCustomNotice, ns.privacyBrandName, ns.privacyShowDeskId);
    };
    auto saveCloak = [this]() {
        const AppSettings ns = identity_.settings();
        network_.configurePrivacyCloak(ns.privacyCloakEnabled, ns.privacyCloakStyle, ns.privacyCloakKeywords);
    };
    drawGroup("Privacy screen", {
        controlRow("Title", 340.0f, [this](const UiRect& c) {
            drawTextField("field_priv_brand", FocusedField::PrivacyBrand, c, privacyBrandEdit_, "Organization name", false);
        }, "Shown to people at this desk during a session."),
        controlRow("Message", 340.0f, [=, this](const UiRect& c) {
            drawTextField("field_priv_notice", FocusedField::PrivacyNotice, { c.left, c.top, c.right - 72.0f, c.bottom }, privacyNoticeEdit_, "Message on the privacy screen", false);
            drawButton("sett_priv_save", { c.right - 64.0f, c.top, c.right, c.bottom }, "Save", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [=, this]() {
                changeSettings([this](AppSettings& ns) {
                    ns.privacyBrandName = privacyBrandEdit_.empty() ? "CppDesk" : privacyBrandEdit_;
                    ns.privacyCustomNotice = privacyNoticeEdit_.empty() ? "Privacy screen is on. Move the mouse or press a key on this PC to end it." : privacyNoticeEdit_;
                });
                savePrivacy();
                showToast("Privacy screen updated");
            }, ui::FontRole::Small);
        }),
        switchRow("sett_priv_show_id", "Show this desk's ID on the privacy screen", s.privacyShowDeskId, [=, this]() {
            changeSettings([](AppSettings& ns) { ns.privacyShowDeskId = !ns.privacyShowDeskId; });
            savePrivacy();
        }, "Anyone at this desk can read the ID on the screen."),
    }, x, rx, y);

    auto setCloakStyle = [=, this](uint8_t style) {
        changeSettings([&](AppSettings& ns) { ns.privacyCloakStyle = style; });
        saveCloak();
        showToast(style == 0 ? "Sensitive windows are covered with a solid block" : "Sensitive windows are pixelated");
    };
    drawGroup("Sensitive windows", {
        switchRow("sett_cloak_enable", "Hide sensitive windows from the remote view", s.privacyCloakEnabled, [=, this]() {
            changeSettings([](AppSettings& ns) { ns.privacyCloakEnabled = !ns.privacyCloakEnabled; });
            saveCloak();
            showToast(identity_.settings().privacyCloakEnabled ? "Sensitive windows hidden" : "Sensitive windows shown");
        }, "Covers windows whose titles match the list below before the picture leaves this desk."),
        controlRow("Cover style", 240.0f, [=, this](const UiRect& c) {
            drawSegmented(c, { { "sett_cloak_style_char", "Solid block", false, [setCloakStyle]() { setCloakStyle(0); } },
                               { "sett_cloak_style_mos", "Pixelated", false, [setCloakStyle]() { setCloakStyle(1); } } }, s.privacyCloakStyle == 0 ? 0 : 1);
        }),
        controlRow("Window titles", 400.0f, [=, this](const UiRect& c) {
            drawTextField("field_cloak_keywords", FocusedField::PrivacyKeywords, { c.left, c.top, c.right - 72.0f, c.bottom }, privacyKeywordsEdit_, "KeePass, Bitwarden, .env", false);
            drawButton("sett_cloak_save", { c.right - 64.0f, c.top, c.right, c.bottom }, "Save", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f,
                       [this]() { saveWindowTitles(); }, ui::FontRole::Small);
        }, "Hides windows whose titles contain these words. Separate them with commas."),
    }, x, rx, y);
}

void AppUi::saveWindowTitles() {
    changeSettings([this](AppSettings& ns) { ns.privacyCloakKeywords = privacyKeywordsEdit_; });
    const AppSettings ns = identity_.settings();
    network_.configurePrivacyCloak(ns.privacyCloakEnabled, ns.privacyCloakStyle, ns.privacyCloakKeywords);
    showToast("Window titles saved");
}

void AppUi::saveNetworkSettings() {
    changeSettings([this](AppSettings& ns) {
        ns.relayServer = relayServerEdit_;
        ns.relayAuthKey = relayAuthKeyEdit_;
        ns.stunServer = stunServerEdit_;
        ns.relayMode = relayModeEdit_;
    });
    network_.setRelayAddressAndReconnect(relayServerEdit_);
    showToast("Network settings saved. Reconnecting.");
}

void AppUi::drawSettingsNetwork(float x, float rx, float& y) {
    const bool testing = network_.isNetworkDiagnosticRunning();
    RelayProbeResult relay;
    StunNatResult nat;
    ui::Color dot = COL_TEXT_MUTED;
    std::string result = std::string("Mode: ") + (relayModeEdit_ == 0 ? "Automatic" : relayModeEdit_ == 1 ? "Self-hosted relay" : "Direct LAN");
    if (testing) {
        dot = COL_WARNING;
        result = "Testing the relay and your network\xE2\x80\xA6";
    } else if (network_.getNetworkDiagnosticResult(relay, nat)) {
        dot = relay.reachable ? COL_SUCCESS : COL_DANGER;
        result = "Relay: " + relay.message + "  |  " + (relay.reachable && nat.success ? "NAT: " + nat.publicIp + ":" + std::to_string(nat.publicPort) : nat.natTypeDescription);
    }
    auto preset = [this](const char* stun, uint8_t mode) {
        return [this, stun, mode]() {
            relayServerEdit_ = "127.0.0.1:50999";
            stunServerEdit_ = stun;
            relayModeEdit_ = mode;
        };
    };
    const AppSettings s = identity_.settings();
    SettingRow connection = actionRow("Connection", result, {
            { "sett_ping_btn", testing ? "Testing..." : "Test connection", false, [this]() { network_.startNetworkDiagnostics(relayServerEdit_, stunServerEdit_); } },
            { "sett_apply_relay", "Save and apply", false, [this]() { saveNetworkSettings(); }, {}, true } }, dot);
    if (relayServerEdit_ != (s.relayServer.empty() ? identity_.relayServerAddress() : s.relayServer) || relayAuthKeyEdit_ != s.relayAuthKey ||
        stunServerEdit_ != s.stunServer || relayModeEdit_ != s.relayMode) {
        connection.draw = [this, draw = connection.draw](const UiRect& r) {
            draw(r);
            const float tx = r.left + canvas_->measureTextWidth("Connection", ui::FontRole::Body) + 12.0f;
            drawText("Not saved yet", { tx, r.top + 11.0f, tx + 110.0f, r.top + 31.0f }, ui::FontRole::Small, COL_WARNING);
        };
    }
    drawText("How this desk connects to desks outside your local network.", { x, y, rx, y + 20.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY);
    y += 40.0f;
    drawGroup("", {
        controlRow("Preset", 200.0f, [=, this](const UiRect& c) {
            drawSegmented(c, { { "sett_pre_loc", "Localhost", false, preset("stun.l.google.com:19302", 1) }, { "sett_pre_lan", "LAN", false, preset("", 2) } },
                          relayModeEdit_ == 1 ? 0 : relayModeEdit_ == 2 ? 1 : -1);
        }),
        controlRow("Relay server", 340.0f, [this](const UiRect& c) {
            drawTextField("field_relay_srv_sett", FocusedField::RelayServer, c, relayServerEdit_, "127.0.0.1:50999", false);
        }),
        controlRow("Authentication key", 340.0f, [this](const UiRect& c) {
            drawTextField("field_relay_key_sett", FocusedField::RelayAuthKey, c, relayAuthKeyEdit_, "Optional", true);
        }),
        controlRow("STUN server", 340.0f, [this](const UiRect& c) {
            drawTextField("field_stun_srv_sett", FocusedField::StunServer, c, stunServerEdit_, "stun.l.google.com:19302", false);
        }, "Finds this desk's public address."),
        connection,
    }, x, rx, y);

    const bool running = network_.isLocalRelayRunning();
    drawGroup("", {
        switchRow("sett_toggle_relay", "Run a relay on this desk", running, [this, running]() {
            if (running) {
                changeSettings([](AppSettings& ns) { ns.localRelay = false; });   // first: the engine retries a wanted relay
                network_.stopLocalRelayServer();
                showToast("Relay stopped");
            } else if (network_.startLocalRelayServer(DEFAULT_RELAY_PORT)) {
                changeSettings([](AppSettings& ns) { ns.localRelay = true; });
                showToast("Relay started on port 50999");
            } else {
                showToast("Couldn't start the relay. Port 50999 is in use.", true);
            }
        }, "Lets other desks connect through this one on port 50999."),
    }, x, rx, y);
}

void AppUi::openSettingsPage(SettingsPage page) {
    if (settingsPage_ == page) return;
    settingsAsk_.clear();
    network_.stopVoiceMonitor();
    systemServiceCacheValid_ = false;
    showAudioInputMenu_ = false;
    showAudioOutputMenu_ = false;
    pickOpen_ = false;
    settingsPage_ = page;
    settingsScrollOffset_ = settingsScrollTarget_ = settingsScrollVel_ = 0.0f;
    tabEnterStaggerT_ = 0.0f;   // the new page fades in
}

void AppUi::drawSettingsView(const UiRect& bounds, float alpha) {
    if (alpha <= 0.01f) return;
    const size_t firstRegion = clickRegions_.size(), firstTip = activeTooltips_.size();
    canvas_->pushClip(bounds);
    if (alpha < 0.995f) canvas_->pushOpacity(alpha);

    const float colW = std::min(620.0f, bounds.width() - 64.0f);
    const float x = std::floor(bounds.left + (bounds.width() - colW) * 0.5f), rx = x + colW;
    const float start = bounds.top + std::min(20.0f, bounds.height() * 0.03f) - settingsScrollOffset_;
    float y = start;
    settingsJumpY_.reset();
    static const char* const titles[] = { "General", "Picture and sound", "Access", "Network", "Glide", ai::kDeskpal };
    drawText(titles[static_cast<size_t>(settingsPage_)], { x, y, rx, y + 38.0f }, ui::FontRole::Title, COL_TEXT_PRIMARY);
    y += 56.0f;
    switch (settingsPage_) {
        case SettingsPage::General:      drawSettingsGeneral(x, rx, y); break;
        case SettingsPage::PictureSound: drawSettingsPictureSound(x, rx, y); break;
        case SettingsPage::Access:       drawSettingsAccess(x, rx, y); break;
        case SettingsPage::Network:      drawSettingsNetwork(x, rx, y); break;
        case SettingsPage::Glide:        drawGlideSettings(x, rx, y); break;
        case SettingsPage::AiHelper:     drawSettingsAi(x, rx, y); break;
    }
    if (alpha < 0.995f) canvas_->popOpacity();
    canvas_->popClip();

    // Nothing outside the pane takes a click or shows a name
    auto keepInside = [&](UiRect& r) {
        r.top = std::max(r.top, bounds.top);
        r.bottom = std::min(r.bottom, bounds.bottom);
        if (r.bottom <= r.top) r = { -10000.0f, -10000.0f, -10000.0f, -10000.0f };
    };
    for (size_t i = firstRegion; i < clickRegions_.size(); ++i) keepInside(clickRegions_[i].rect);
    for (size_t i = firstTip; i < activeTooltips_.size(); ++i) keepInside(activeTooltips_[i].rect);

    // The page is as tall as what was drawn
    const float contentH = y - start + (start + settingsScrollOffset_ - bounds.top);
    settingsMaxScroll_ = std::max(0.0f, contentH - bounds.height());
    if (settingsJumpY_) {
        settingsScrollOffset_ = settingsScrollTarget_ = std::max(0.0f, *settingsJumpY_ + settingsScrollOffset_ - bounds.top - 24.0f);
        settingsJump_.clear();
        inlineAnimActive_ = true;
    }
    settingsScrollTarget_ = std::clamp(settingsScrollTarget_, 0.0f, settingsMaxScroll_);
    settingsScrollOffset_ = std::clamp(settingsScrollOffset_, 0.0f, settingsMaxScroll_);

    settingsScrollTrackRect_ = {};
    settingsScrollThumbRect_ = {};
    if (settingsMaxScroll_ > 0.5f) {
        const UiRect track = { bounds.right - 11.0f, bounds.top + 8.0f, bounds.right - 5.0f, bounds.bottom - 8.0f };
        const float thumbH = std::max(36.0f, track.height() * bounds.height() / contentH);
        const float top = track.top + (track.height() - thumbH) * (settingsScrollOffset_ / settingsMaxScroll_);
        settingsScrollTrackRect_ = track;
        settingsScrollThumbRect_ = { track.left, top, track.right, top + thumbH };
        const bool hot = draggingSettingsScrollbar_ || (!guiding() && track.inflate(4.0f, 2.0f).contains(mouseX_, mouseY_));
        fillRoundRect(settingsScrollThumbRect_, 3.0f, withAlpha(COL_TEXT_MUTED, (hot ? 0.75f : 0.35f) * alpha));
    }

    if ((settingsPage_ == SettingsPage::PictureSound || settingsPage_ == SettingsPage::AiHelper) && (pickOpen_ || pickAnimT_ >= 0.005f)) {
        drawPopoverMenu(pickValues_, pickAt_.right, pickAt_.bottom + 4.0f, true, pickOpen_, pickAnimT_, bounds.right, bounds.bottom, "sett_pick");
    }

    // The device lists open from their buttons
    auto deviceMenu = [&](auto& devices, auto current, const UiRect& at, bool& open, float t, const std::string& prefix, const char* scrim, auto choose) {
        if (settingsPage_ != SettingsPage::PictureSound || (!open && t < 0.005f)) return;
        std::vector<MenuEntry> items;
        for (size_t i = 0; i < devices.size(); ++i) {
            items.push_back({ prefix + std::to_string(i) + "_" + std::to_string(devices[i].id), devices[i].name, false, [choose, dev = devices[i]]() { choose(dev); }, {}, devices[i].id == current });
        }
        drawPopoverMenu(items, at.left, at.bottom + 4.0f, false, open, t, bounds.right, bounds.bottom, scrim);
    };
    const AppSettings s = identity_.settings();
    deviceMenu(cachedInputDevices_, s.audioInputDeviceId, audioInputBtnRect_, showAudioInputMenu_, audioInputMenuAnimT_, "sett_drop_in_", "audio_in_menu", [this](const auto& dev) {
        changeSettings([&](AppSettings& ns) { ns.audioInputDeviceId = dev.id; });
        network_.setVoiceInputDevice(dev.id);
        showToast("Selected Microphone: " + dev.name);
    });
    deviceMenu(cachedOutputDevices_, s.audioOutputDeviceId, audioOutputBtnRect_, showAudioOutputMenu_, audioOutputMenuAnimT_, "sett_drop_out_", "audio_out_menu", [this](const auto& dev) {
        changeSettings([&](AppSettings& ns) { ns.audioOutputDeviceId = dev.id; });
        network_.setVoiceOutputDevice(dev.id);
        showToast("Selected Speaker: " + dev.name);
    });
}

// The line cut into rows no wider than the room: after a space if the row has one behind a word, else between two characters.
// Spaces at the end of a row may reach past it. Widths are kept, as measuring is slow.
std::vector<std::string_view> AppUi::wrapTerminalLine(std::string_view line, float room) {
    std::vector<std::string_view> rows;
    size_t start = 0, cut = 0;   // cut: where the row can end after a space; 0 = nowhere
    float w = 0.0f, wCut = 0.0f;
    bool word = false;
    for (size_t i = 0; i < line.size();) {
        const auto lead = static_cast<unsigned char>(line[i]);
        size_t n = 1;
        float cw = terminalCharW_;
        if (lead < 0x20 || lead > 0x7E) {   // not plain ASCII: of any width
            uint32_t key = lead;
            for (; n < 4 && i + n < line.size() && (static_cast<unsigned char>(line[i + n]) & 0xC0) == 0x80; ++n)
                key = key << 8 | static_cast<unsigned char>(line[i + n]);
            const auto [it, isNew] = terminalWideW_.try_emplace(key, 0.0f);
            if (isNew) it->second = canvas_->measureTextWidth(line.substr(i, n), ui::FontRole::Mono);
            cw = it->second;
        }
        if (lead != ' ' && w + cw > room && i > start) {
            const size_t end = cut ? cut : i;
            rows.push_back(line.substr(start, end - start));
            w -= cut ? wCut : w;
            start = end;
            cut = 0;
            word = start < i;
            continue;   // the same character again, in the new row
        }
        w += cw;
        i += n;
        if (lead != ' ') {
            word = word || i > n || lead != '>';   // the mark of a command stays with it
        } else if (word) {
            cut = i;
            wCut = w;
        }
    }
    rows.push_back(line.substr(start));
    return rows;
}

void AppUi::drawFileTransferDrawer(const UiRect& bounds, float slideProgress) {
    float slideOffsetX = (bounds.width() + 24.0f) * (1.0f - slideProgress);
    UiRect r = bounds.offset(slideOffsetX, 0.0f);

    drawCardSurface(r, 16.0f, std::clamp(slideProgress, 0.0f, 1.0f));
    if (showFileDrawer_) {
        clickRegions_.push_back({ r, "drawer_panel_bg", []() {}, false });
    }

    float x = r.left + 20.0f;
    float rx = r.right - 20.0f;
    float y = r.top + 16.0f;

    UiRect closeBtn = { rx - 28.0f, y + 1.0f, rx, y + 31.0f };
    drawButton("drawer_close", closeBtn, "", COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_SECONDARY, 7.5f, [this]() {
        if (drawerTab_ == DrawerTab::Diagnostics) {
            network_.setDiagnosticsActive(false);
        }
        endAsk_ = {};
        showFileDrawer_ = false;
    }, ui::FontRole::Small, COL_TEXT_ON_ACCENT);
    UiRect closeAnim = getWidgetAnimRect("drawer_close", closeBtn);
    float closeHover = std::clamp(widgetAnims_["drawer_close"].hoverT, 0.0f, 1.0f);
    drawIconClose(closeAnim.centerX(), closeAnim.centerY(), 4.2f,
                  lerpColor(COL_TEXT_SECONDARY, COL_TEXT_ON_ACCENT, closeHover), 1.6f);

    uint32_t unread = network_.unreadChatCount();

    // Header: a segmented control picks the group, underline tabs pick the page inside it
    struct DrawerTabDef { DrawerTab tab; int group; std::string id, label; std::function<void()> onClick; };
    std::vector<DrawerTabDef> drawerTabs = {
        { DrawerTab::FilesAndClip, 0, "drawer_tab_files", "Transfers", [this]() { drawerTab_ = DrawerTab::FilesAndClip; } },
        { DrawerTab::FileManager, 0, "drawer_tab_filemgr", "Explorer", [this]() {
            drawerTab_ = DrawerTab::FileManager;
            if (localFilePane_.entries.empty()) {
                std::string canon, err;
                RemoteFileBrowserManager::listLocalDirectory("$DRIVES$", localFilePane_.entries, canon, err);
                localFilePane_.currentPath = canon;
                localFilePane_.availableDrives = RemoteFileBrowserManager::getLocalDrives();
                fileBrowserInputLocalPath_.clear();
            }
            if (remoteFilePane_.entries.empty()) {
                network_.requestRemoteFileList("$DRIVES$");
                remoteFilePane_.beginLoading(shell_->nowMs());
            }
        } },
        { DrawerTab::Sync, 0, "drawer_tab_sync", "Sync", [this]() { drawerTab_ = DrawerTab::Sync; } },
        { DrawerTab::ClipboardHistory, 0, "drawer_tab_hist", "Clipboard", [this]() {
            drawerTab_ = DrawerTab::ClipboardHistory;
            focusedField_ = FocusedField::ClipboardSearch;
        } },
        { DrawerTab::LiveChat, 1, "drawer_tab_chat", "Messages", [this]() {
            drawerTab_ = DrawerTab::LiveChat;
            focusedField_ = FocusedField::ChatInput;
            network_.markChatRead();
        } },
        { DrawerTab::Notes, 1, "drawer_tab_notes", "Notes", [this]() {
            drawerTab_ = DrawerTab::Notes;
            focusedField_ = FocusedField::ScratchpadText;
        } },
        { DrawerTab::RemoteTerminal, 2, "drawer_tab_term", "Terminal", [this]() {
            drawerTab_ = DrawerTab::RemoteTerminal;
            focusedField_ = FocusedField::TerminalInput;
        } },
        { DrawerTab::Diagnostics, 2, "drawer_tab_diag", "Task Manager", [this]() {
            drawerTab_ = DrawerTab::Diagnostics;
            network_.setDiagnosticsActive(true);
        } },
    };
    auto pick = [this](const DrawerTabDef& t) {
        return [this, tab = t.tab, act = t.onClick]() {
            if (drawerTab_ == DrawerTab::Diagnostics && tab != DrawerTab::Diagnostics) network_.setDiagnosticsActive(false);
            focusedField_ = FocusedField::None;   // a box on the page before this one is out of sight
            endAsk_ = {};
            act();
        };
    };
    int activeGroup = 0;
    for (const auto& t : drawerTabs) if (t.tab == drawerTab_) activeGroup = t.group;

    static const char* const kGroupLabels[] = { "Files", "Chat", "Tools" };
    static const char* const kGroupIds[] = { "drawer_group_files", "drawer_group_chat", "drawer_group_tools" };
    std::vector<MenuEntry> groupSegs;
    for (int g = 0; g < 3; ++g) {
        std::string label = kGroupLabels[g];
        if (g == 1 && unread > 0) label += " (" + std::to_string(unread) + ")";
        const auto first = std::find_if(drawerTabs.begin(), drawerTabs.end(), [g](const DrawerTabDef& t) { return t.group == g; });
        groupSegs.push_back({ kGroupIds[g], label, false, g == activeGroup ? std::function<void()>([]() {}) : pick(*first) });
    }
    drawSegmented({ x, y, closeBtn.left - 10.0f, y + 32.0f }, groupSegs, activeGroup);
    y += 42.0f;

    float tabX = x;
    for (const auto& t : drawerTabs) {
        if (t.group != activeGroup) continue;
        const bool on = t.tab == drawerTab_;
        const float tw = canvas_->measureTextWidth(t.label, ui::FontRole::Small) + 20.0f;
        const UiRect tr = { tabX, y, tabX + tw, y + 30.0f };
        drawButton(t.id, tr, t.label, ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, on ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY,
                   6.0f, pick(t), ui::FontRole::Small);
        if (on) fillRoundRect({ tr.left + 8.0f, tr.bottom - 2.0f, tr.right - 8.0f, tr.bottom }, 1.0f, COL_PRIMARY_ACCENT);
        tabX += tw + 4.0f;
    }
    fillRoundRect({ x, y + 30.0f, rx, y + 31.0f }, 0.0f, COL_BORDER);
    y += 42.0f;

    if (drawerTab_ == DrawerTab::FilesAndClip) {
        // The drop target leads: most sends start with a drag
        const UiRect drop = { x, y, rx, y + 118.0f };
        fillRoundRect(drop, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(drop, 12.0f, COL_BORDER_ALT, 1.0f);
        drawIcon(UiIcon::Folder, drop.centerX(), drop.top + 24.0f, COL_TEXT_SECONDARY);
        drawText("Drop files anywhere to send them", { drop.left + 12.0f, drop.top + 40.0f, drop.right - 12.0f, drop.top + 60.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY, ui::HAlign::Center);
        const UiRect sendFileBtn = { drop.centerX() - 66.0f, drop.top + 72.0f, drop.centerX() + 66.0f, drop.top + 104.0f };
        drawButton("drawer_send_file", sendFileBtn, "Choose files\xE2\x80\xA6",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                       openSendFileDialog();
                   }, ui::FontRole::Small);
        y = drop.bottom + 8.0f;

        // Less frequent actions stay one click away as quiet links
        struct DrawerLink { const char* id; const char* label; std::function<void()> act; };
        const DrawerLink links[] = {
            { "drawer_open_dir", "Received files", [this]() { network_.fileTransferManager().openReceiveDirectoryInExplorer(); } },
            { "drawer_sync_clip", "Send clipboard", [this]() {
                sendClipboard();
            } },
            { "drawer_open_player", "Recordings\xE2\x80\xA6", [this]() { openRecordingPlayer(); } },
        };
        float linkX = x - 8.0f;
        for (const auto& l : links) {
            const float lw = canvas_->measureTextWidth(l.label, ui::FontRole::Small) + 16.0f;
            drawButton(l.id, { linkX, y, linkX + lw, y + 28.0f }, l.label, ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV,
                       COL_TEXT_ACCENT, 6.0f, l.act, ui::FontRole::Small);
            linkX += lw + 2.0f;
        }
        y += 40.0f;

        auto items = network_.fileTransferManager().snapshotTransfers();
        const double activeBw = network_.fileTransferManager().aggregateActiveBandwidthBps();
        std::string xferHeader = "Transfers";
        if (activeBw > 0.0) xferHeader += " \xC2\xB7 " + FileTransferItem::formatSpeed(activeBw);
        drawText(xferHeader, { x, y, rx - 60.0f, y + 20.0f }, ui::FontRole::Subheading, COL_TEXT_PRIMARY);
        const bool anyDone = std::any_of(items.begin(), items.end(), [](const FileTransferItem& it) { return it.status != TransferStatus::InProgress; });
        if (anyDone) {
            drawButton("drawer_clear_done", { rx - 52.0f, y - 3.0f, rx + 6.0f, y + 23.0f }, "Clear", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV,
                       COL_TEXT_SECONDARY, 6.0f, [this]() { network_.fileTransferManager().clearCompleted(); }, ui::FontRole::Small);
        }
        y += 30.0f;

        if (items.empty()) {
            drawText("Files you send or receive appear here.", { x, y + 12.0f, rx, y + 32.0f },
                     ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);
        } else {
            const float rowH = 56.0f, listTop = y;
            const int total = static_cast<int>(items.size());
            const int visible = std::max(1, static_cast<int>((r.bottom - 10.0f - y) / rowH));
            const int maxScroll = std::max(0, total - visible);
            transferScroll_ = std::clamp(transferScroll_, 0, maxScroll);
            if (transferProgSmooth_.size() < items.size()) transferProgSmooth_.resize(items.size());
            for (size_t i = static_cast<size_t>(transferScroll_); i < items.size() && i < static_cast<size_t>(transferScroll_ + visible); ++i) {
                const auto& it = items[i];

                if (stepExp(transferProgSmooth_[i], std::clamp(it.progressFraction(), 0.0f, 1.0f), 18.0f, lastDt_)) {
                    inlineAnimActive_ = true;
                }
                const bool failed = it.status == TransferStatus::Failed || it.status == TransferStatus::Cancelled;
                const bool done = it.status == TransferStatus::Completed;
                const ui::Color tone = done ? COL_SUCCESS : failed ? COL_DANGER : COL_PRIMARY_ACCENT;

                // Direction badge: up for sent, down for received
                const float bx = x + 16.0f, by = y + 20.0f;
                canvas_->fillEllipse(bx, by, 16.0f, 16.0f, withAlpha(tone, 0.14f));
                const float dir = it.isOutgoing ? -1.0f : 1.0f;
                ui::Path arrow;
                arrow.moveTo(bx, by - 6.0f * dir);
                arrow.lineTo(bx, by + 6.0f * dir);
                arrow.moveTo(bx - 4.5f, by + 1.5f * dir);
                arrow.lineTo(bx, by + 6.0f * dir);
                arrow.lineTo(bx + 4.5f, by + 1.5f * dir);
                canvas_->strokePath(arrow, tone, 1.5f);

                const bool show = done && !it.isOutgoing && !it.savedPath.empty();
                const float textL = x + 42.0f, textR = rx - (it.status == TransferStatus::InProgress || show ? 66.0f : 0.0f);
                drawText(it.fileName, { textL, y + 2.0f, textR, y + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
                drawText(it.statusText, { textL, y + 20.0f, textR, y + 36.0f }, ui::FontRole::Small, failed ? COL_DANGER_TEXT : COL_TEXT_SECONDARY);

                if (it.status == TransferStatus::InProgress) {
                    const uint32_t tid = it.transferId;
                    const SessionTarget from = it.session;
                    drawButton("xfer_cancel_" + std::to_string(tid), { rx - 60.0f, y + 4.0f, rx, y + 30.0f }, "Cancel",
                               ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_DANGER, 0.12f), COL_TEXT_SECONDARY, 6.0f, [this, tid, from]() {
                                   network_.cancelFileTransfer(tid, from);
                                   showToast("Transfer cancelled");
                               }, ui::FontRole::Small, COL_DANGER_TEXT);
                } else if (show) {
                    drawButton("xfer_show_" + std::to_string(it.transferId), { rx - 60.0f, y + 4.0f, rx, y + 30.0f }, "Show",
                               ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_ACCENT, 6.0f,
                               [this, path = it.savedPath]() { shell_->openFolder(std::filesystem::absolute(path).parent_path()); }, ui::FontRole::Small);
                }
                if (!done && !failed) {
                    const UiRect progBg = { textL, y + 40.0f, rx, y + 43.0f };
                    fillRoundRect(progBg, 1.5f, COL_BORDER);
                    const float fillW = progBg.width() * transferProgSmooth_[i];
                    if (fillW > 1.0f) fillRoundRect({ progBg.left, progBg.top, progBg.left + fillW, progBg.bottom }, 1.5f, tone);
                }
                fillRoundRect({ textL, y + 50.0f, rx, y + 51.0f }, 0.0f, COL_BORDER);
                y += rowH;
            }
            if (maxScroll > 0) {
                const UiRect track = { rx + 6.0f, listTop, rx + 9.0f, listTop + rowH * static_cast<float>(visible) - 6.0f };
                fillRoundRect(track, 1.5f, withAlpha(COL_BORDER, 0.5f));
                const float thumbH = std::max(18.0f, track.height() * static_cast<float>(visible) / static_cast<float>(total));
                const float thumbTop = track.top + (track.height() - thumbH) * static_cast<float>(transferScroll_) / static_cast<float>(maxScroll);
                fillRoundRect({ track.left, thumbTop, track.right, thumbTop + thumbH }, 1.5f, COL_TEXT_MUTED);
            }
        }
    } else if (drawerTab_ == DrawerTab::LiveChat) {
        UiRect chatBox = { x, y, rx, r.bottom - 64.0f };
        fillRoundRect(chatBox, 11.0f, COL_BG_SUBTLE);
        strokeRoundRect(chatBox, 11.0f, COL_BORDER);

        auto msgs = network_.chatMessages();
        const uint64_t chatPeerDesk = network_.viewerStats().state != ViewerConnectionState::Disconnected
            ? network_.viewerStats().remoteDeskId : network_.hostSessionStatus().viewerDeskId;
        if (msgs.empty()) {
            drawText("No messages yet.",
                     { chatBox.left + 14.0f, chatBox.centerY() - 14.0f, chatBox.right - 14.0f, chatBox.centerY() + 14.0f },
                     ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);
        } else {
            int totalMsgs = static_cast<int>(msgs.size());
            int maxOffset = std::max(0, totalMsgs - 1);
            chatScrollOffset_ = std::clamp(chatScrollOffset_, 0, maxOffset);
            size_t endIdx = static_cast<size_t>(std::max(1, totalMsgs - chatScrollOffset_));
            float availH = std::max(0.0f, chatBox.height() - 16.0f);
            float usedH = 0.0f;
            size_t startIdx = endIdx;
            while (startIdx > 0) {
                float h = (msgs[startIdx - 1].hasImage ? 86.0f : 46.0f) + 6.0f;
                if (startIdx < endIdx && usedH + h > availH) break;
                usedH += h;
                --startIdx;
            }
            float my = chatBox.top + 8.0f;
            canvas_->pushClip(ui::Rect{chatBox.left, chatBox.top, chatBox.right, chatBox.bottom});

            for (size_t i = startIdx; i < endIdx; ++i) {
                if (my >= chatBox.bottom) break;
                const auto& m = msgs[i];
                float msgH = m.hasImage ? 86.0f : 46.0f;
                UiRect bubble = m.fromLocal
                    ? UiRect{ chatBox.left + 36.0f, my, chatBox.right - 10.0f, my + msgH }
                    : UiRect{ chatBox.left + 10.0f, my, chatBox.right - 36.0f, my + msgH };
                fillRoundRect(bubble, 9.5f, m.fromLocal ? COL_BG_CARD_ALT : COL_BG_CARD);
                strokeRoundRect(bubble, 9.5f, m.fromLocal ? COL_BORDER_ALT : COL_BORDER);

                const std::string sender = profile::splitWireName(m.senderName).name;
                drawAvatar(bubble.left + 20.0f, bubble.top + 12.0f, 10.0f, m.fromLocal ? identity_.deskId() : chatPeerDesk, sender, 1.0f);
                drawText(sender, { bubble.left + 36.0f, bubble.top + 4.0f, bubble.right - 54.0f, bubble.top + 20.0f },
                         ui::FontRole::Small, m.fromLocal ? COL_PRIMARY_ACCENT : COL_TEXT_ACCENT);
                drawText(localTime(m.at, "%H:%M"), { bubble.right - 50.0f, bubble.top + 4.0f, bubble.right - 10.0f, bubble.top + 20.0f },
                         ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Trailing);

                if (m.hasImage) {
                    UiRect imgBadge = { bubble.left + 10.0f, bubble.top + 20.0f, bubble.right - 10.0f, bubble.top + 56.0f };
                    fillRoundRect(imgBadge, 6.0f, rgba(0, 0, 0, 0.28f));
                    strokeRoundRect(imgBadge, 6.0f, COL_BORDER);
                    char imgInfo[128];
                    std::snprintf(imgInfo, sizeof(imgInfo), "Image, %ux%u, %zu KB",
                                  m.imgWidth, m.imgHeight, m.imageJpegData.size() / 1024);
                    drawText(imgInfo, { imgBadge.left + 8.0f, imgBadge.top + 8.0f, imgBadge.right - 8.0f, imgBadge.bottom - 4.0f },
                             ui::FontRole::Small, COL_PRIMARY_ACCENT);

                    if (!m.text.empty()) {
                        drawText(m.text, { bubble.left + 10.0f, bubble.top + 60.0f, bubble.right - 10.0f, bubble.bottom - 4.0f },
                                 ui::FontRole::Body, COL_TEXT_PRIMARY);
                    }
                } else {
                    drawText(m.text, { bubble.left + 10.0f, bubble.top + 20.0f, bubble.right - 10.0f, bubble.bottom - 4.0f },
                             ui::FontRole::Body, COL_TEXT_PRIMARY);
                }
                if (!m.text.empty() && showFileDrawer_) {   // of a picture only the words under it
                    clickRegions_.push_back({ { bubble.left, bubble.top + (m.hasImage ? 58.0f : 0.0f), bubble.right, std::min(bubble.bottom, chatBox.bottom) },
                                              "chat_msg_" + std::to_string(i), [this, text = m.text]() { copyText(text, "Message copied"); }, false });
                }
                my += msgH + 6.0f;
            }
            canvas_->popClip();
        }

        UiRect chatField = { x, r.bottom - 52.0f, rx - 136.0f, r.bottom - 14.0f };
        drawTextField("field_chat_input", FocusedField::ChatInput, chatField,
                      chatInput_, "Message...", false);

        UiRect clipImgBtn = { chatField.right + 6.0f, chatField.top, chatField.right + 64.0f, chatField.bottom };
        drawButton("btn_send_img", clipImgBtn, "Image",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.5f, [this]() {
                       std::vector<uint8_t> jpeg;
                       uint32_t w = 0, h = 0;
                       if (ClipboardManager::getClipboardImageJpeg(jpeg, w, h)) {
                           if (network_.sendChatImage(jpeg, w, h, chatInput_)) {
                               chatInput_.clear();
                               showToast("Image sent");
                           } else {
                               showChatNotSent();
                           }
                       } else {
                           showToast("No image on the clipboard. Copy an image first.", true);
                       }
                   }, ui::FontRole::Small);

        UiRect sendChatBtn = { clipImgBtn.right + 6.0f, chatField.top, rx, chatField.bottom };
        drawButton("btn_send_chat", sendChatBtn, "Send",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.5f, [this]() {
                       sendChatFromInput();
                   }, ui::FontRole::Small);
    } else if (drawerTab_ == DrawerTab::RemoteTerminal) {
        // Quick commands as chips sized to their text; Clear sits apart on the right
        struct QuickCmd { const char* id; const char* label; const char* cmd; };
        static const QuickCmd kQuick[] = {
            { "term_ipconfig", "ipconfig", "ipconfig" }, { "term_tasklist", "tasklist", "tasklist" },
            { "term_netstat", "netstat", "netstat -ano" }, { "term_whoami", "whoami", "whoami" },
        };
        float chipX = x;
        for (const auto& q : kQuick) {
            const float cw = canvas_->measureTextWidth(q.label, ui::FontRole::Small) + 22.0f;
            drawButton(q.id, { chipX, y, chipX + cw, y + 28.0f }, q.label, COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
                       [this, cmd = q.cmd]() { runTerminalCommand(cmd); }, ui::FontRole::Small);
            chipX += cw + 6.0f;
        }
        drawButton("term_clear", { rx - 54.0f, y, rx, y + 28.0f }, "Clear", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 6.0f,
                   [this]() { network_.clearTerminalScrollback(); }, ui::FontRole::Small);
        y += 38.0f;

        UiRect termBox = { x, y, rx, r.bottom - 64.0f };
        fillRoundRect(termBox, 11.0f, rgba(28, 28, 30));   // a dark console in both themes
        strokeRoundRect(termBox, 11.0f, COL_BORDER);

        auto lines = network_.getTerminalScrollback();
        if (lines.empty()) {
            drawText("Run a command on the remote desk.",
                     { termBox.left + 14.0f, termBox.centerY() - 14.0f, termBox.right - 14.0f, termBox.centerY() + 14.0f },
                     ui::FontRole::Small, rgba(174, 174, 180), ui::HAlign::Center);
        } else {
            float lineH = 18.0f;
            int maxVisible = std::max(1, static_cast<int>((termBox.height() - 16.0f) / lineH));
            const float charW = canvas_->measureTextWidth("0", ui::FontRole::Mono);
            if (charW != terminalCharW_) {
                terminalCharW_ = charW;
                terminalWideW_.clear();
            }
            // The rows from the newest back, only as far as the view reaches: (line, its words)
            const size_t reach = static_cast<size_t>(maxVisible) + static_cast<size_t>(terminalScrollOffset_);
            std::vector<std::pair<size_t, std::string_view>> rows;
            for (size_t i = lines.size(); i-- > 0 && rows.size() < reach;) {
                const auto wrapped = wrapTerminalLine(lines[i], termBox.width() - 20.0f);
                for (auto row = wrapped.rbegin(); row != wrapped.rend(); ++row) rows.emplace_back(i, *row);
            }
            int maxOffset = std::max(0, static_cast<int>(rows.size()) - maxVisible);
            terminalScrollOffset_ = std::clamp(terminalScrollOffset_, 0.0f, static_cast<float>(maxOffset));
            const size_t scroll = static_cast<size_t>(terminalScrollOffset_);
            float ly = termBox.top + 8.0f;

            for (size_t n = std::min(rows.size(), scroll + static_cast<size_t>(maxVisible)); n-- > scroll;) {
                UiRect lr = { termBox.left + 10.0f, ly, termBox.right - 10.0f, ly + lineH };
                ui::Color lineCol = (lines[rows[n].first].rfind("> ", 0) == 0)
                    ? COL_PRIMARY_ACCENT
                    : rgba(229, 229, 234, 0.95f);
                drawText(std::string(rows[n].second), lr, ui::FontRole::Mono, lineCol, ui::HAlign::Leading);
                ly += lineH;
            }
        }

        UiRect termField = { x, r.bottom - 52.0f, rx - 76.0f, r.bottom - 14.0f };
        drawTextField("field_term_input", FocusedField::TerminalInput, termField,
                      terminalInputText_, "Command...", false);

        UiRect sendTermBtn = { termField.right + 6.0f, termField.top, rx, termField.bottom };
        drawButton("btn_send_term", sendTermBtn, "Run",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.5f, [this]() {
                       sendTerminalFromInput();
                   }, ui::FontRole::Small);
    } else if (drawerTab_ == DrawerTab::Diagnostics) {
        drawText("Hardware and running processes",
                 { x, y, rx, y + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        y += 24.0f;

        auto diag = network_.latestDiagnostics();

        // 1. Host Hardware Info Sheet Card
        UiRect hwBox = { x, y, rx, y + 96.0f };
        fillRoundRect(hwBox, 11.0f, COL_BG_SUBTLE);
        strokeRoundRect(hwBox, 11.0f, COL_BORDER);

        float hwx = hwBox.left + 14.0f;
        float hwrx = hwBox.right - 14.0f;
        float hwy = hwBox.top + 8.0f;

        drawText("Hardware",
                 { hwx, hwy, hwrx, hwy + 15.0f }, ui::FontRole::Small, COL_TEXT_ACCENT);
        hwy += 18.0f;

        // CPU & Cores
        std::string cpuText = (diag.cpuModel.empty() ? "Unknown" : diag.cpuModel);
        if (diag.cpuCores > 0) cpuText += " (" + std::to_string(diag.cpuCores) + " cores)";
        drawText("CPU: " + cpuText, { hwx, hwy, hwrx, hwy + 16.0f }, ui::FontRole::Small, COL_TEXT_PRIMARY);
        hwy += 18.0f;

        // GPU Model
        std::string gpuText = (diag.gpuModel.empty() ? "Unknown" : diag.gpuModel);
        drawText("GPU: " + gpuText, { hwx, hwy, hwrx, hwy + 16.0f }, ui::FontRole::Small, COL_TEXT_PRIMARY);
        hwy += 18.0f;

        // OS & Uptime
        std::string osText = (diag.osVersion.empty() ? "Windows" : diag.osVersion);
        uint64_t upSec = diag.uptimeSeconds;
        uint64_t days = upSec / 86400;
        uint64_t hrs = (upSec % 86400) / 3600;
        uint64_t mins = (upSec % 3600) / 60;
        char upBuf[64];
        if (days > 0) std::snprintf(upBuf, sizeof(upBuf), " • Uptime: %llud %lluh %llum", (unsigned long long)days, (unsigned long long)hrs, (unsigned long long)mins);
        else std::snprintf(upBuf, sizeof(upBuf), " • Uptime: %lluh %llum", (unsigned long long)hrs, (unsigned long long)mins);
        drawText("OS: " + osText + upBuf, { hwx, hwy, hwrx, hwy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);

        y = hwBox.bottom + 10.0f;

        // 2. Hardware Metrics Card (CPU, RAM, Disk)
        UiRect metricsBox = { x, y, rx, y + 104.0f };
        fillRoundRect(metricsBox, 11.0f, COL_BG_SUBTLE);
        strokeRoundRect(metricsBox, 11.0f, COL_BORDER);

        float mx = metricsBox.left + 14.0f;
        float mrx = metricsBox.right - 14.0f;
        float my = metricsBox.top + 10.0f;
        float mBarW = mrx - mx;

        // CPU Metric
        float cpu = std::clamp(diag.cpuUsagePercent, 0.0f, 100.0f);
        char cpuStr[64];
        std::snprintf(cpuStr, sizeof(cpuStr), "CPU: %.1f%%", cpu);
        drawText(cpuStr, { mx, my, mrx, my + 16.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        UiRect cpuBarBg = { mx, my + 17.0f, mrx, my + 23.0f };
        fillRoundRect(cpuBarBg, 3.0f, COL_SEC_BTN_HV);
        UiRect cpuBarFill = { mx, my + 17.0f, mx + mBarW * (cpu / 100.0f), my + 23.0f };
        ui::Color cpuCol = (cpu < 60.0f) ? COL_SUCCESS : (cpu < 85.0f) ? COL_WARNING : COL_DANGER;
        fillRoundRect(cpuBarFill, 3.0f, cpuCol);
        my += 29.0f;

        // RAM Metric
        double ramUsedGb = diag.ramUsedBytes / (1024.0 * 1024.0 * 1024.0);
        double ramTotalGb = diag.ramTotalBytes / (1024.0 * 1024.0 * 1024.0);
        float ramPct = (diag.ramTotalBytes > 0)
            ? static_cast<float>(diag.ramUsedBytes * 100.0 / diag.ramTotalBytes)
            : 0.0f;
        ramPct = std::clamp(ramPct, 0.0f, 100.0f);
        char ramStr[64];
        std::snprintf(ramStr, sizeof(ramStr), "RAM: %.1f / %.1f GB (%.0f%%)", ramUsedGb, ramTotalGb, ramPct);
        drawText(ramStr, { mx, my, mrx, my + 16.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        UiRect ramBarBg = { mx, my + 17.0f, mrx, my + 23.0f };
        fillRoundRect(ramBarBg, 3.0f, COL_SEC_BTN_HV);
        UiRect ramBarFill = { mx, my + 17.0f, mx + mBarW * (ramPct / 100.0f), my + 23.0f };
        ui::Color ramCol = (ramPct < 70.0f) ? COL_PRIMARY_ACCENT : (ramPct < 88.0f) ? COL_WARNING : COL_DANGER;
        fillRoundRect(ramBarFill, 3.0f, ramCol);
        my += 29.0f;

        // Disk Metric (C:)
        double diskUsedGb = diag.diskUsedBytes / (1024.0 * 1024.0 * 1024.0);
        double diskTotalGb = diag.diskTotalBytes / (1024.0 * 1024.0 * 1024.0);
        float diskPct = (diag.diskTotalBytes > 0)
            ? static_cast<float>(diag.diskUsedBytes * 100.0 / diag.diskTotalBytes)
            : 0.0f;
        diskPct = std::clamp(diskPct, 0.0f, 100.0f);
        char diskStr[64];
        std::snprintf(diskStr, sizeof(diskStr), "Disk (C:): %.0f / %.0f GB (%.0f%%)", diskUsedGb, diskTotalGb, diskPct);
        drawText(diskStr, { mx, my, mrx, my + 16.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        UiRect diskBarBg = { mx, my + 17.0f, mrx, my + 23.0f };
        fillRoundRect(diskBarBg, 3.0f, COL_SEC_BTN_HV);
        UiRect diskBarFill = { mx, my + 17.0f, mx + mBarW * (diskPct / 100.0f), my + 23.0f };
        ui::Color diskCol = (diskPct < 75.0f) ? COL_SUCCESS : (diskPct < 90.0f) ? COL_WARNING : COL_DANGER;
        fillRoundRect(diskBarFill, 3.0f, diskCol);

        y = metricsBox.bottom + 14.0f;

        // 2. Process Manager Controls Bar
        UiRect procSearchField = { x, y, rx - 146.0f, y + 30.0f };
        drawTextField("field_proc_search", FocusedField::ProcessSearch, procSearchField,
                      processSearchQuery_, "Filter processes or PID...", false);

        UiRect runTaskBtn = { rx - 140.0f, y, rx - 42.0f, y + 30.0f };
        drawButton("btn_open_run_task", runTaskBtn, "Run program",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f, [this]() {
                       showRunTaskModal_ = true;
                       runTaskCommandInput_.clear();
                       runTaskWorkingDirInput_.clear();
                       focusedField_ = FocusedField::RunTaskCommand;
                   }, ui::FontRole::Small);

        UiRect refreshProcsBtn = { rx - 36.0f, y, rx, y + 30.0f };
        drawButton("btn_refresh_procs", refreshProcsBtn, "↺",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
                       network_.setDiagnosticsActive(true);
                       showToast("Refreshing processes...");
                   }, ui::FontRole::Small);

        y += 36.0f;

        // Process Table Box
        UiRect tableBox = { x, y, rx, r.bottom - 16.0f };
        fillRoundRect(tableBox, 11.0f, COL_BG_SUBTLE);
        strokeRoundRect(tableBox, 11.0f, COL_BORDER);

        // Table Column Header (Sortable)
        UiRect colHeader = { tableBox.left + 8.0f, tableBox.top + 6.0f, tableBox.right - 8.0f, tableBox.top + 28.0f };
        fillRoundRect(colHeader, 5.0f, withAlpha(COL_BORDER, 0.25f));

        std::string sortNameLbl = "Name" + std::string(processSortColumn_ == ProcessSortColumn::Name ? (processSortAsc_ ? " ▲" : " ▼") : "");
        std::string sortPidLbl = "PID" + std::string(processSortColumn_ == ProcessSortColumn::Pid ? (processSortAsc_ ? " ▲" : " ▼") : "");
        std::string sortRamLbl = "RAM" + std::string(processSortColumn_ == ProcessSortColumn::Memory ? (processSortAsc_ ? " ▲" : " ▼") : "");

        UiRect hdrName = { colHeader.left + 6.0f, colHeader.top, colHeader.right - 200.0f, colHeader.bottom };
        drawButton("proc_hdr_name", hdrName, sortNameLbl,
                   ui::Color{0,0,0,0}, withAlpha(COL_PRIMARY_ACCENT, 0.15f), COL_TEXT_ACCENT, 4.0f, [this]() {
                       if (processSortColumn_ == ProcessSortColumn::Name) processSortAsc_ = !processSortAsc_;
                       else { processSortColumn_ = ProcessSortColumn::Name; processSortAsc_ = true; }
                   }, ui::FontRole::Small);

        UiRect hdrPid = { colHeader.right - 195.0f, colHeader.top, colHeader.right - 130.0f, colHeader.bottom };
        drawButton("proc_hdr_pid", hdrPid, sortPidLbl,
                   ui::Color{0,0,0,0}, withAlpha(COL_PRIMARY_ACCENT, 0.15f), COL_TEXT_ACCENT, 4.0f, [this]() {
                       if (processSortColumn_ == ProcessSortColumn::Pid) processSortAsc_ = !processSortAsc_;
                       else { processSortColumn_ = ProcessSortColumn::Pid; processSortAsc_ = false; }
                   }, ui::FontRole::Small);

        UiRect hdrRam = { colHeader.right - 125.0f, colHeader.top, colHeader.right - 65.0f, colHeader.bottom };
        drawButton("proc_hdr_ram", hdrRam, sortRamLbl,
                   ui::Color{0,0,0,0}, withAlpha(COL_PRIMARY_ACCENT, 0.15f), COL_TEXT_ACCENT, 4.0f, [this]() {
                       if (processSortColumn_ == ProcessSortColumn::Memory) processSortAsc_ = !processSortAsc_;
                       else { processSortColumn_ = ProcessSortColumn::Memory; processSortAsc_ = false; }
                   }, ui::FontRole::Small);

        UiRect hdrAction = { colHeader.right - 60.0f, colHeader.top, colHeader.right - 4.0f, colHeader.bottom };
        drawText("Action", hdrAction, ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);

        // Filter and Sort Processes
        std::vector<ProcessTelemetryItem> filteredProcs;
        filteredProcs.reserve(diag.processes.size());
        std::string queryLower = processSearchQuery_;
        std::transform(queryLower.begin(), queryLower.end(), queryLower.begin(), [](unsigned char c) { return (char)std::tolower(c); });

        for (const auto& p : diag.processes) {
            if (!queryLower.empty()) {
                std::string pNameLower = p.name;
                std::transform(pNameLower.begin(), pNameLower.end(), pNameLower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
                std::string pidStr = std::to_string(p.pid);
                if (pNameLower.find(queryLower) == std::string::npos && pidStr.find(queryLower) == std::string::npos) {
                    continue;
                }
            }
            filteredProcs.push_back(p);
        }

        std::sort(filteredProcs.begin(), filteredProcs.end(), [this](const ProcessTelemetryItem& a, const ProcessTelemetryItem& b) {
            if (processSortColumn_ == ProcessSortColumn::Name) {
                return processSortAsc_ ? (a.name < b.name) : (a.name > b.name);
            } else if (processSortColumn_ == ProcessSortColumn::Pid) {
                return processSortAsc_ ? (a.pid < b.pid) : (a.pid > b.pid);
            } else {
                return processSortAsc_ ? (a.workingSetBytes < b.workingSetBytes) : (a.workingSetBytes > b.workingSetBytes);
            }
        });

        if (filteredProcs.empty()) {
            std::string emptyMsg = diag.processes.empty() ? "Loading processes..." : "No matching processes found";
            drawText(emptyMsg,
                     { tableBox.left + 14.0f, tableBox.centerY() - 12.0f, tableBox.right - 14.0f, tableBox.centerY() + 12.0f },
                     ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);
        } else {
            float rowH = 34.0f;
            float listTop = colHeader.bottom + 4.0f;
            int maxVisible = std::max(1, static_cast<int>((tableBox.bottom - listTop - 8.0f) / rowH));
            int totalProcs = static_cast<int>(filteredProcs.size());
            int maxScroll = std::max(0, totalProcs - maxVisible);
            diagnosticsScrollOffset_ = std::clamp(diagnosticsScrollOffset_, 0.0f, static_cast<float>(maxScroll));
            int scroll = static_cast<int>(diagnosticsScrollOffset_);

            float py = listTop;
            for (int i = scroll; i < totalProcs && (i - scroll) < maxVisible; ++i) {
                const auto& proc = filteredProcs[i];
                UiRect rowRect = { tableBox.left + 8.0f, py, tableBox.right - 8.0f, py + rowH - 4.0f };

                bool isSelected = (selectedProcessPid_ == proc.pid);
                bool isRowHovered = rowRect.contains(mouseX_, mouseY_);
                if (isSelected) {
                    fillRoundRect(rowRect, 6.0f, withAlpha(COL_PRIMARY_ACCENT, 0.22f));
                    strokeRoundRect(rowRect, 6.0f, COL_PRIMARY_ACCENT, 1.2f);
                } else if (isRowHovered) {
                    fillRoundRect(rowRect, 6.0f, withAlpha(COL_PRIMARY_ACCENT, 0.10f));
                } else if ((i % 2) == 1) {
                    fillRoundRect(rowRect, 6.0f, withAlpha(COL_TEXT_PRIMARY, 0.035f));
                }

                // Click row to select
                std::string rowId = "proc_row_" + std::to_string(proc.pid);
                clickRegions_.push_back({ rowRect, rowId, [this, pid = proc.pid]() {
                    selectedProcessPid_ = pid;
                }, false });

                if (endAsk_ == std::pair(proc.pid, proc.name)) {   // Cancel is where End was, so a double click ends nothing
                    drawText("End " + proc.name + "?", { rowRect.left + 8.0f, rowRect.top + 2.0f, rowRect.right - 134.0f, rowRect.bottom },
                             ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
                    drawButton("proc_end_yes", { rowRect.right - 126.0f, rowRect.top + 2.0f, rowRect.right - 68.0f, rowRect.bottom - 2.0f }, "End",
                               COL_DANGER, COL_DANGER_HV, COL_TEXT_ON_ACCENT, 5.0f, [this]() {
                                   const auto [pid, name] = std::exchange(endAsk_, {});
                                   network_.sendProcessKill(pid);
                                   showToast("Ending " + name + " (PID " + std::to_string(pid) + ")...");
                               }, ui::FontRole::Small);
                    drawButton("proc_end_no", { rowRect.right - 62.0f, rowRect.top + 2.0f, rowRect.right - 4.0f, rowRect.bottom - 2.0f }, "Cancel",
                               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 5.0f, [this]() { endAsk_ = {}; }, ui::FontRole::Small);
                    py += rowH;
                    continue;
                }

                // Process Name
                drawText(proc.name, { rowRect.left + 8.0f, rowRect.top + 2.0f, rowRect.right - 200.0f, rowRect.bottom },
                         ui::FontRole::BodyBold, COL_TEXT_PRIMARY, ui::HAlign::Leading);

                // PID
                drawText(std::to_string(proc.pid), { rowRect.right - 195.0f, rowRect.top + 2.0f, rowRect.right - 130.0f, rowRect.bottom },
                         ui::FontRole::Mono, COL_TEXT_SECONDARY, ui::HAlign::Leading);

                // Memory in MB
                double memMb = proc.workingSetBytes / (1024.0 * 1024.0);
                char memBuf[32];
                std::snprintf(memBuf, sizeof(memBuf), "%.0f MB", memMb);
                drawText(memBuf, { rowRect.right - 130.0f, rowRect.top + 2.0f, rowRect.right - 68.0f, rowRect.bottom },
                         ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Trailing);

                // "End Task" action button
                UiRect killBtn = { rowRect.right - 62.0f, rowRect.top + 2.0f, rowRect.right - 4.0f, rowRect.bottom - 2.0f };
                std::string kBtnId = "proc_kill_" + std::to_string(proc.pid);
                uint32_t targetPid = proc.pid;
                std::string targetName = proc.name;

                drawButton(kBtnId, killBtn, "End", COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY, 5.0f,
                           [this, targetPid, targetName]() { endAsk_ = { targetPid, targetName }; }, ui::FontRole::Small, COL_TEXT_ON_ACCENT);

                py += rowH;
            }
        }
    } else if (drawerTab_ == DrawerTab::FileManager) {
        drawFileManagerDrawer({ x, y, rx, r.bottom - 16.0f });
    } else if (drawerTab_ == DrawerTab::ClipboardHistory) {
        UiRect searchField = { x, y, rx - 66.0f, y + 32.0f };
        drawTextField("field_clip_search", FocusedField::ClipboardSearch, searchField,
                      clipSearchQuery_, "Search copied text", false);

        UiRect clearBtn = { searchField.right + 6.0f, y, rx, y + 32.0f };
        drawButton("btn_clip_clear", clearBtn, "Clear",
                   ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_DANGER, 0.12f), COL_TEXT_SECONDARY, 7.5f, [this]() {
                       network_.clipboardManager().history().clear();
                       showToast("Clipboard history cleared");
                   }, ui::FontRole::Small, COL_DANGER_TEXT);

        y += 40.0f;

        UiRect listBox = { x, y, rx, r.bottom - 16.0f };
        fillRoundRect(listBox, 11.0f, COL_BG_SUBTLE);
        strokeRoundRect(listBox, 11.0f, COL_BORDER);

        auto histItems = network_.clipboardManager().history().search(clipSearchQuery_);
        if (histItems.empty()) {
            const bool noneAtAll = network_.clipboardManager().history().items().empty();
            drawText(noneAtAll ? "Text you copy during a session appears here." : "Nothing matches",
                     { listBox.left + 14.0f, listBox.centerY() - 14.0f, listBox.right - 14.0f, listBox.centerY() + 14.0f },
                     ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);
        } else {
            float cardH = 58.0f;
            int maxVisible = std::max(1, static_cast<int>((listBox.height() - 16.0f) / (cardH + 6.0f)));
            int totalItems = static_cast<int>(histItems.size());
            int maxOffset = std::max(0, totalItems - maxVisible);
            clipHistoryScrollOffset_ = std::clamp(clipHistoryScrollOffset_, 0, maxOffset);
            size_t startIdx = static_cast<size_t>(clipHistoryScrollOffset_);
            size_t endIdx = std::min(histItems.size(), startIdx + static_cast<size_t>(maxVisible));
            float cy = listBox.top + 8.0f;

            for (size_t i = startIdx; i < endIdx; ++i) {
                const auto& item = histItems[i];
                UiRect card = { listBox.left + 8.0f, cy, listBox.right - 8.0f, cy + cardH };
                fillRoundRect(card, 8.0f, COL_BG_CARD);
                strokeRoundRect(card, 8.0f, COL_BORDER);
                const uint32_t iid = item.id;
                const auto copyItem = [this, iid]() {
                    if (network_.clipboardManager().copyFromHistory(iid)) {
                        showToast("Copied to clipboard");
                    }
                };
                if (showFileDrawer_) clickRegions_.push_back({ card, "clip_card_" + std::to_string(iid), copyItem, false });   // under its buttons

                // Type badge pill
                float bx = card.left + 8.0f;
                UiRect badgeRect = { bx, card.top + 6.0f, bx + 42.0f, card.top + 22.0f };
                fillRoundRect(badgeRect, 4.0f, COL_BG_SUBTLE);
                drawText(item.typeBadge, badgeRect, ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Center);

                // Origin & chars
                char metaStr[64];
                std::snprintf(metaStr, sizeof(metaStr), "%s \xC2\xB7 %zu characters",
                              item.isFromRemote ? "Remote" : "Local", item.charCount);
                drawText(metaStr, { badgeRect.right + 8.0f, card.top + 6.0f, card.right - 90.0f, card.top + 22.0f },
                         ui::FontRole::Small, COL_TEXT_MUTED);

                // Copy button
                UiRect copyBtn = { card.right - 82.0f, card.top + 6.0f, card.right - 36.0f, card.top + 26.0f };
                drawButton("clip_copy_" + std::to_string(iid), copyBtn, "Copy",
                           COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 5.0f, copyItem, ui::FontRole::Small);

                // Delete button
                UiRect delBtn = { card.right - 30.0f, card.top + 6.0f, card.right - 6.0f, card.top + 26.0f };
                drawButton("clip_del_" + std::to_string(iid), delBtn, "\xC3\x97",
                           ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_DANGER, 0.12f), COL_TEXT_MUTED, 5.0f, [this, iid]() {
                               network_.clipboardManager().history().deleteItem(iid);
                           }, ui::FontRole::Small);

                // Text preview
                drawText(item.previewText, { card.left + 8.0f, card.top + 28.0f, card.right - 8.0f, card.bottom - 4.0f },
                         ui::FontRole::Small, COL_TEXT_PRIMARY);

                cy += cardH + 6.0f;
            }
        }
    } else if (drawerTab_ == DrawerTab::Sync) {
        drawSyncDrawer({ x, y, rx, r.bottom - 16.0f });
    } else if (drawerTab_ == DrawerTab::Notes) {
        // Snippets as chips sized to their text
        struct Snip { const char* id; const char* label; const char* kind; };
        static const Snip kSnips[] = {
            { "btn_snip_info", "+ Desk info", "host" }, { "btn_snip_sec", "+ Security", "security" }, { "btn_snip_time", "+ Timestamp", "timestamp" },
        };
        float snipX = x;
        for (const auto& sn : kSnips) {
            const float sw = canvas_->measureTextWidth(sn.label, ui::FontRole::Small) + 24.0f;
            drawButton(sn.id, { snipX, y, snipX + sw, y + 28.0f }, sn.label, COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
                       [this, kind = std::string(sn.kind)]() {
                           const auto s = network_.viewerStats();
                           const auto h = network_.hostSessionStatus();
                           const std::string name = s.remoteDeskId == notesDesk_ ? s.remoteHostname : h.viewerDeskId == notesDesk_ ? h.viewerHostname : "";
                           setNotes(scratchpadTextEdit_ + ScratchpadManager::generateSnippet(kind, static_cast<uint32_t>(notesDesk_), name));
                       }, ui::FontRole::Small);
            snipX += sw + 6.0f;
        }
        y += 38.0f;

        // Status metadata bar
        ScratchpadManager& pad = network_.scratchpadManager(notesDesk_);
        std::string metaStr = "On this desk only";
        if (notesDesk_ != 0) {
            metaStr = "Notes with " + CryptoUtils::formatDeskId(notesDesk_);
            if (const uint32_t lastEd = pad.getLastEditor(); lastEd > 0) metaStr += " \xC2\xB7 last edit by " + CryptoUtils::formatDeskId(lastEd);
            // An older version there says nothing, also not that it refused an edit
            if (pad.getRevision() > 0 && !pad.heard() && connectedDesk() == notesDesk_) metaStr = "If this does not show there, let them type first";
        }
        drawText(metaStr, { x, y, rx, y + 16.0f }, ui::FontRole::Small, COL_TEXT_MUTED);
        y += 20.0f;

        // Large Multi-line scratchpad text area
        UiRect textBox = { x, y, rx, r.bottom - 48.0f };
        fillRoundRect(textBox, 8.0f, (focusedField_ == FocusedField::ScratchpadText) ? COL_BG_INPUT_FOCUS : COL_BG_INPUT);
        strokeRoundRect(textBox, 8.0f, (focusedField_ == FocusedField::ScratchpadText) ? COL_BORDER_FOCUS : COL_BORDER, (focusedField_ == FocusedField::ScratchpadText) ? 1.5f : 1.0f);

        // Click to focus
        clickRegions_.push_back({ textBox, "field_scratchpad_text", [this]() {
            focusedField_ = FocusedField::ScratchpadText;
        }, true });

        std::string displayText = scratchpadTextEdit_.empty() ? "Shared notes. Edits appear on both desks as you type." : scratchpadTextEdit_;
        ui::Color textCol = scratchpadTextEdit_.empty() ? COL_TEXT_MUTED : COL_TEXT_PRIMARY;
        drawText(displayText, { textBox.left + 8.0f, textBox.top + 8.0f, textBox.right - 8.0f, textBox.bottom - 8.0f },
                 ui::FontRole::Small, textCol, ui::HAlign::Leading, ui::VAlign::Top);

        drawButton("btn_scratch_copy", { rx - 146.0f, r.bottom - 40.0f, rx - 76.0f, r.bottom - 12.0f }, "Copy", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV,
                   COL_TEXT_SECONDARY, 6.0f, [this]() {
            if (!scratchpadTextEdit_.empty()) copyText(scratchpadTextEdit_, "Notes copied");
        }, ui::FontRole::Small);

        // Written with nobody connected, or for this desk but not sent to it: shared only when asked to
        if (notesDesk_ != 0 && !(pad.earlier().empty() && network_.scratchpadManager(0).getText().empty())) {
            drawButton("btn_scratch_before", { x, r.bottom - 40.0f, x + 130.0f, r.bottom - 12.0f }, "Add earlier notes", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV,
                       COL_TEXT_SECONDARY, 6.0f, [this]() {
                ScratchpadManager& pad = network_.scratchpadManager(notesDesk_);
                const std::string kept = pad.earlier();
                std::string text = scratchpadTextEdit_;
                for (const std::string& add : { kept, network_.scratchpadManager(0).getText() }) {
                    if (!add.empty()) text += (text.empty() ? "" : "\n") + add;
                }
                setNotes(text);
                if (pad.current().text != text) return;   // refused: another host has just logged in under that desk's ID
                pad.dropEarlier(kept);
                network_.scratchpadManager(0).clear();
            }, ui::FontRole::Small);
        }

        // Clear button
        UiRect clrBtn = { rx - 70.0f, r.bottom - 40.0f, rx, r.bottom - 12.0f };
        drawButton("btn_scratch_clear", clrBtn, "Clear", ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_DANGER, 0.12f), COL_TEXT_SECONDARY, 6.0f, [this]() {
            const uint32_t hosts = network_.scratchpadManager(notesDesk_).otherHosts();
            const std::string was = network_.scratchpadManager(notesDesk_).getText();   // with what the other desk typed last
            setNotes("");
            if (was.empty()) return;
            showToast("Notes cleared", false, 6000);
            toastAction_ = { "Undo", [this, was, hosts, desk = notesDesk_]() {
                std::string now = network_.scratchpadManager(desk).getText();   // typed since, here or on the other desk: it stays, below
                if (notesDesk_ != desk || network_.scratchpadManager(desk).otherHosts() != hosts) {   // or another host with that desk's ID
                    showToast("Notes not restored: the connection changed", true);
                    return;
                }
                if (!now.starts_with(was)) now = now.empty() ? was : was + "\n" + now;
                setNotes(now);
            } };
        }, ui::FontRole::Small, COL_DANGER_TEXT);
    }
}

void AppUi::drawSyncDrawer(const UiRect& contentRect) {
    float x = contentRect.left;
    float rx = contentRect.right;
    float y = contentRect.top;

    const char* const about = "Keeps a folder on this desk in sync with one on the remote desk.";
    const float more = std::max(0.0f, std::ceil(canvas_->measureTextBlock(about, ui::FontRole::Small, rx - x).y - canvas_->measureTextBlock("Ag", ui::FontRole::Small, 200.0f).y));
    drawText(about, { x, y, rx, y + 16.0f + more }, ui::FontRole::Small, COL_TEXT_SECONDARY);   // wraps where the drawer is narrow
    y += 22.0f + more;

    // 1. Local Folder Input
    drawText("Folder on this desk", { x, y, rx, y + 14.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    y += 18.0f;
    float browseW = 68.0f;
    UiRect localFieldRect = { x, y, rx - browseW - 6.0f, y + 30.0f };
    drawTextField("sync_local_path", FocusedField::SyncLocalPath, localFieldRect,
                  syncLocalPathEdit_, "C:/local/folder/path", false);

    UiRect browseBtnRect = { rx - browseW, y, rx, y + 30.0f };
    drawButton("sync_browse_btn", browseBtnRect, "Browse\xE2\x80\xA6",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
                   openPickFolderDialog(syncLocalPathEdit_);
               }, ui::FontRole::Small, COL_PRIMARY_ACCENT);
    y += 36.0f;

    // 2. Remote Folder Input
    drawText("Folder inside the other desk's shared sync folder", { x, y, rx, y + 14.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    y += 18.0f;
    UiRect remoteFieldRect = { x, y, rx, y + 30.0f };
    drawTextField("sync_remote_path", FocusedField::SyncRemotePath, remoteFieldRect,
                  syncRemotePathEdit_, "Leave empty for the whole shared folder", false);
    y += 36.0f;

    // 3. Sync Mode Segmented Selector (Push, Pull, Two-Way)
    drawText("Direction", { x, y, rx, y + 14.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    y += 18.0f;
    struct ModeDef { const char* id; const char* label; SyncMode mode; };
    static const ModeDef kModes[] = {
        { "sync_mode_push", "Push \xE2\x86\x92", SyncMode::PushMirror },
        { "sync_mode_pull", "Pull \xE2\x86\x90", SyncMode::PullMirror },
        { "sync_mode_twoway", "Two-way \xE2\x86\x94", SyncMode::TwoWay },
    };
    std::vector<MenuEntry> modeSegs;
    int modeOn = 0;
    for (int i = 0; i < 3; ++i) {
        if (syncSelectedMode_ == kModes[i].mode) modeOn = i;
        modeSegs.push_back({ kModes[i].id, kModes[i].label, false, [this, m = kModes[i].mode]() { syncSelectedMode_ = m; } });
    }
    drawSegmented({ x, y, rx, y + 32.0f }, modeSegs, modeOn);
    y += 40.0f;

    // 4. Purge Toggle
    if (syncSelectedMode_ == SyncMode::TwoWay) {
        drawText("Two-way copies the newer files and never deletes.", { x, y, rx, y + 24.0f },
                 ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Leading, ui::VAlign::Center);
    } else {
        drawToggleSwitch("sync_purge_toggle", { x, y, rx, y + 24.0f },
                         syncMirrorPurgeChoice_, "Delete files missing from the source", [this]() {
                             syncMirrorPurgeChoice_ = !syncMirrorPurgeChoice_;
                         });
    }
    y += 30.0f;

    // 5. Preview, then Start. A plan is good only for the choices it was made with.
    auto& syncMgr = network_.fileSyncManager();
    const bool planCurrent = syncMgr.planMatches(syncLocalPathEdit_, syncRemotePathEdit_, syncSelectedMode_, syncMirrorPurgeChoice_);
    if (!planCurrent && syncMgr.syncState() == SyncState::DiffReady) syncMgr.invalidatePlan();
    const SyncStatus status = syncMgr.status();
    const SyncMetrics plan = syncMgr.metrics();
    const uint32_t planCopies = plan.newCount + plan.modCount;
    const bool isRunning = (status.state == SyncState::Scanning || status.state == SyncState::Syncing);
    const bool canStart = planCurrent && (planCopies + plan.delCount) > 0;

    float actW = (rx - x - 8.0f) * 0.5f;
    UiRect btnScan = { x, y, x + actW, y + 30.0f };
    UiRect btnAction = { btnScan.right + 8.0f, y, rx, y + 30.0f };

    drawButton("sync_btn_scan", btnScan, status.state == SyncState::Scanning ? "Scanning\xE2\x80\xA6" : "Preview changes",
               COL_SEC_BTN_BG, isRunning ? COL_SEC_BTN_BG : COL_SEC_BTN_HV,
               isRunning ? COL_TEXT_MUTED : COL_TEXT_PRIMARY, 7.5f, [this, isRunning]() {
                   if (isRunning) return;
                   if (syncLocalPathEdit_.empty()) {
                       showToast("Choose the folder on this desk first", true);
                       return;
                   }
                   network_.previewFolderSync(syncLocalPathEdit_, syncRemotePathEdit_, syncSelectedMode_, syncMirrorPurgeChoice_);
               }, ui::FontRole::Small, isRunning ? COL_TEXT_MUTED : COL_TEXT_ACCENT);

    if (isRunning) {
        drawButton("sync_btn_cancel", btnAction, "Cancel sync",
                   COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY, 7.5f, [this]() {
                       network_.cancelFolderSync();
                       showToast("Folder sync cancelled");
                   }, ui::FontRole::Small, COL_TEXT_ON_ACCENT);
    } else {
        drawButton("sync_btn_start", btnAction, "Start sync",
                   canStart ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, canStart ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_BG,
                   canStart ? COL_TEXT_ON_ACCENT : COL_TEXT_MUTED, 7.5f, [this, canStart]() {
                       if (!canStart) return;
                       if (!network_.startFolderSync(syncLocalPathEdit_, syncRemotePathEdit_,
                                                     syncSelectedMode_, syncMirrorPurgeChoice_)) {
                           showToast("Preview the changes again", true);
                       }
                   }, ui::FontRole::Small, canStart ? COL_TEXT_ON_ACCENT : COL_TEXT_MUTED);
    }
    y += 38.0f;

    // 6. Status and Telemetry Bar
    std::string stateStr;
    switch (status.state) {
        case SyncState::Scanning: stateStr = "Scanning folders\xE2\x80\xA6"; break;
        case SyncState::DiffReady:
            stateStr = canStart ? std::to_string(planCopies) + " to copy, " + std::to_string(plan.delCount) + " to delete" : "Nothing to change";
            break;
        case SyncState::Syncing: stateStr = "Copying changes\xE2\x80\xA6"; break;
        case SyncState::Completed: stateStr = "Sync complete"; break;
        case SyncState::Failed: stateStr = "Sync failed"; break;
        case SyncState::Cancelled: stateStr = "Sync cancelled"; break;
        default: stateStr = "Ready"; break;
    }
    const uint32_t skipped = status.state == SyncState::DiffReady ? plan.skippedCount :
                             status.state == SyncState::Completed ? status.skippedCount : 0;
    if (skipped > 0) stateStr += " (" + std::to_string(skipped) + " skipped)";

    ui::Color statusCol = (status.state == SyncState::Completed) ? COL_SUCCESS :
                             (status.state == SyncState::Failed) ? COL_DANGER_TEXT :
                             (isRunning) ? COL_PRIMARY_ACCENT : COL_TEXT_SECONDARY;

    drawText(stateStr, { x, y, rx, y + 16.0f }, ui::FontRole::BodyBold, statusCol);
    y += 20.0f;
    if (status.state == SyncState::Failed && !status.errorMessage.empty()) {
        drawText(status.errorMessage, { x, y, rx, y + 48.0f }, ui::FontRole::Tooltip, COL_TEXT_PRIMARY);   // the tooltip format wraps
        y += 52.0f;
    }

    // Progress bar
    float progress = (status.totalBytes > 0)
        ? static_cast<float>(static_cast<double>(status.bytesTransferred) / status.totalBytes)
        : (status.state == SyncState::Completed ? 1.0f : 0.0f);
    progress = std::clamp(progress, 0.0f, 1.0f);

    UiRect progBg = { x, y, rx, y + 6.0f };
    fillRoundRect(progBg, 3.0f, COL_BORDER);
    if (progress > 0.001f) {
        UiRect progFg = { x, y, x + (rx - x) * progress, y + 6.0f };
        fillRoundRect(progFg, 3.0f, COL_PRIMARY_ACCENT);
    }
    y += 10.0f;

    // Progress while it runs, then what was really done
    char statBuf[128];
    double mbDone = static_cast<double>(status.bytesTransferred) / (1024.0 * 1024.0);
    double mbTotal = static_cast<double>(status.totalBytes) / (1024.0 * 1024.0);
    double kbSec = static_cast<double>(status.bytesPerSec) / 1024.0;
    if (status.state == SyncState::Completed || (!isRunning && status.totalFiles > 0)) {
        std::snprintf(statBuf, sizeof(statBuf), "%u copied, %u deleted, %u failed",
                      status.copiedCount, status.deletedCount, status.failedCount);
    } else {
        std::snprintf(statBuf, sizeof(statBuf), "%u of %u files \xC2\xB7 %.1f of %.1f MB \xC2\xB7 %.0f KB/s",
                      status.filesCompleted, status.totalFiles, mbDone, mbTotal, kbSec);
    }
    drawText(statBuf, { x, y, rx, y + 14.0f }, ui::FontRole::Small, COL_TEXT_MUTED);
    y += 20.0f;

    // 7. Diff Actions List
    auto diffPlan = syncMgr.currentDiffPlan();
    std::erase_if(diffPlan, [](const SyncDiffItem& item) { return item.status == SyncDiffStatus::Match; });
    std::string planHeader = "Planned changes (" + std::to_string(diffPlan.size()) + ")";
    drawText(planHeader, { x, y, rx, y + 20.0f }, ui::FontRole::Subheading, COL_TEXT_PRIMARY);
    y += 26.0f;

    float listBottom = contentRect.bottom;
    if (listBottom > y + 40.0f) {
        UiRect listBox = { x, y, rx, listBottom };
        fillRoundRect(listBox, 8.0f, COL_BG_SUBTLE);
        strokeRoundRect(listBox, 8.0f, COL_BORDER);

        if (diffPlan.empty()) {
            drawText("Preview changes to see what a sync would do.",
                     listBox, ui::FontRole::Small, COL_TEXT_MUTED,
                     ui::HAlign::Center, ui::VAlign::Center);
        } else {
            float rowH = 30.0f;
            int maxVisible = static_cast<int>((listBox.height() - 8.0f) / rowH);
            if (maxVisible < 1) maxVisible = 1;
            int totalItems = static_cast<int>(diffPlan.size());
            int maxOffset = std::max(0, totalItems - maxVisible);
            syncDiffScrollOffset_ = std::clamp(syncDiffScrollOffset_, 0.0f, static_cast<float>(maxOffset));

            size_t startIdx = static_cast<size_t>(syncDiffScrollOffset_);
            size_t endIdx = std::min(diffPlan.size(), startIdx + static_cast<size_t>(maxVisible));
            float cy = listBox.top + 4.0f;

            for (size_t i = startIdx; i < endIdx; ++i) {
                const auto& item = diffPlan[i];
                UiRect card = { listBox.left + 5.0f, cy, listBox.right - 5.0f, cy + rowH - 4.0f };
                fillRoundRect(card, 5.0f, COL_BG_CARD);
                strokeRoundRect(card, 5.0f, COL_BORDER);

                std::string badge;
                ui::Color badgeBg;
                ui::Color badgeFg;
                const SyncActionType shown = item.status == SyncDiffStatus::DeleteTarget ? SyncActionType::DeleteFile :
                    item.isDirectory ? SyncActionType::CreateDir :
                    (item.status == SyncDiffStatus::NewRemote || item.status == SyncDiffStatus::ModifiedRemote)
                        ? SyncActionType::RequestFile : SyncActionType{};
                switch (shown) {
                    case SyncActionType::CreateDir:
                        badge = "DIR";
                        badgeBg = withAlpha(COL_SUCCESS, 0.14f);
                        badgeFg = COL_SUCCESS;
                        break;
                    case SyncActionType::DeleteFile:
                    case SyncActionType::DeleteDir:
                        badge = "DEL";
                        badgeBg = withAlpha(COL_DANGER, 0.14f);
                        badgeFg = COL_DANGER_TEXT;
                        break;
                    case SyncActionType::RequestFile:
                        badge = "PULL";
                        badgeBg = COL_BG_CARD_ALT;
                        badgeFg = COL_TEXT_ACCENT;
                        break;
                    default:
                        badge = "PUSH";
                        badgeBg = withAlpha(COL_PRIMARY_ACCENT, 0.14f);
                        badgeFg = COL_TEXT_ACCENT;
                        break;
                }

                UiRect badgeRect = { card.left + 4.0f, card.top + 3.0f, card.left + 46.0f, card.bottom - 3.0f };
                fillRoundRect(badgeRect, 3.5f, badgeBg);
                drawText(badge, badgeRect, ui::FontRole::Small, badgeFg,
                         ui::HAlign::Center, ui::VAlign::Center);

                char szBuf[32] = {};
                if (item.sizeBytes >= 1024 * 1024) {
                    std::snprintf(szBuf, sizeof(szBuf), "%.1f MB", static_cast<double>(item.sizeBytes) / (1024.0 * 1024.0));
                } else if (item.sizeBytes > 0) {
                    std::snprintf(szBuf, sizeof(szBuf), "%.1f KB", static_cast<double>(item.sizeBytes) / 1024.0);
                }

                UiRect sizeRect = { card.right - 62.0f, card.top, card.right - 6.0f, card.bottom };
                if (szBuf[0] != '\0') {
                    drawText(szBuf, sizeRect, ui::FontRole::Small, COL_TEXT_MUTED,
                             ui::HAlign::Trailing, ui::VAlign::Center);
                }

                UiRect pathRect = { badgeRect.right + 6.0f, card.top, card.right - 68.0f, card.bottom };
                drawText(item.relativePath, pathRect, ui::FontRole::Small, COL_TEXT_PRIMARY,
                         ui::HAlign::Leading, ui::VAlign::Center);

                cy += rowH;
            }
        }
    }
}

void AppUi::drawIncomingApprovalModal(float width, float height, float modalProgress) {
    auto req = network_.pendingIncomingRequest();
    if (!req.active && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    const size_t modalClickStart = clickRegions_.size();
    if (req.active) {
        clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_incoming_scrim", []() {}, false });
    }

    // A host whose macOS permissions are off says so before it accepts: the other person would see nothing.
    const ui::HostPermissionCard permCard = hostPermissionsActive() ? hostPermissionCard() : ui::HostPermissionCard{};
    float mw = 440.0f;
    float mh = 276.0f + (permCard.approvalWarning.empty() ? 0.0f : 52.0f);
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 20.0f, 1.0f);
    if (req.active) {
        clickRegions_.push_back({ modal, "modal_incoming_body", []() {}, false });
    }

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 24.0f;

    const std::string callerName = profile::splitWireName(req.callerHostname).name;
    // The picture is only the caller's while the request is open; the request keeps it after a decision
    const std::vector<uint8_t>& callerPic = req.active ? req.callerPicture : snapshotCallerPicture_;
    drawAvatar(mx + 22.0f, my + 27.0f, 22.0f, req.callerDeskId, callerName, alpha, &callerPic);
    drawText("Connection request", { mx + 56.0f, my, mrx, my + 28.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    my += 30.0f;

    const std::string callerId = CryptoUtils::formatDeskId(req.callerDeskId);
    const std::string callerLine = callerName.empty() ? "Desk " + callerId : callerName + " \xC2\xB7 " + callerId;
    drawText(callerLine, { mx + 56.0f, my, mrx, my + 24.0f }, ui::FontRole::Subheading, COL_TEXT_PRIMARY);
    my += 24.0f;

    drawText("They will see your screen. Choose what else to allow.",
             { mx, my, mrx, my + 20.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 28.0f;

    if (!permCard.approvalWarning.empty()) {
        const float warnH = canvas_->measureTextBlock(permCard.approvalWarning, ui::FontRole::Tooltip, mrx - mx).y;
        drawText(permCard.approvalWarning, { mx, my, mrx, my + warnH }, ui::FontRole::Tooltip, COL_WARNING);
        my += warnH + 12.0f;
    }

    drawToggleSwitch("modal_perm_input", { mx, my, mrx, my + 26.0f }, (modalPermissions_ & PERM_INPUT) != 0,
                     "Allow mouse and keyboard control", [this]() {
                         modalPermissions_ ^= PERM_INPUT;
                     });
    my += 32.0f;

    drawToggleSwitch("modal_perm_clip", { mx, my, mrx, my + 26.0f }, (modalPermissions_ & PERM_CLIPBOARD) != 0,
                     "Allow clipboard sharing", [this]() {
                         modalPermissions_ ^= PERM_CLIPBOARD;
                     });
    my += 32.0f;

    drawToggleSwitch("modal_perm_file", { mx, my, mrx, my + 26.0f }, (modalPermissions_ & PERM_FILE_TRANSFER) != 0,
                     "Allow file transfers", [this]() {
                         modalPermissions_ ^= PERM_FILE_TRANSFER;
                     });
    my += 40.0f;

    float btnW = (mrx - mx - 12.0f) * 0.5f;
    UiRect rejectBtn = { mx, my, mx + btnW, my + 42.0f };
    drawButton("modal_reject", rejectBtn, "Decline",
               COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY, 9.5f, [this]() {
                   network_.respondToIncomingRequest(false, 0);
                   showToast("Connection declined", true);
               }, ui::FontRole::BodyBold, COL_TEXT_ON_ACCENT);

    UiRect acceptBtn = { rejectBtn.right + 12.0f, my, mrx, my + 42.0f };
    drawButton("modal_accept", acceptBtn, "Accept",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 9.5f, [this]() {
                   network_.respondToIncomingRequest(true, modalPermissions_);
                   showToast("Connection accepted");
               });

    if (!req.active) {
        clickRegions_.resize(modalClickStart);
    }

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawDynamicIslandToolbar(float width, float height) {
    const ViewerSessionStats stats = network_.viewerStats();
    buildSessionMenu(stats);
    const bool clipOn = network_.isClipboardSyncEnabled();
    sessMoreItems_.push_back({ "island_clip_btn", "Share clipboard", false, [this, clipOn]() {
        network_.setClipboardSyncEnabled(!clipOn);
        showToast(!clipOn ? "Clipboard sharing is on" : "Clipboard sharing is off");
    }, "This bar", clipOn });
    // The bar in full screen has no tabs, plus or End of its own
    if (sessionTabs_.tabCount() > 1) sessMoreItems_.push_back({ "island_next_btn", "Next session", false, [this]() { stepSessionTab(false); }, "This bar" });
    sessMoreItems_.push_back({ "island_new_btn", "New connection", false, [this]() {
        switchTab(ActiveTab::Dashboard);
        focusedField_ = FocusedField::RemoteId;
    }, "This bar" });
    sessMoreItems_.push_back({ "island_end_btn", "End session", true, [this]() { endSession(); }, "This bar" });
    if (floatingToolbarY_ <= -58.0f) return;

    const SessionTab* tab = sessionTabs_.activeTab();
    const std::string title = tab ? sessionTabTitle(*tab) : CryptoUtils::formatDeskId(stats.remoteDeskId);
    const bool controlsPc = stats.hostControlsPc.value_or(true);
    const float h = 44.0f, gap = 2.0f, buttons = controlsPc ? 9.0f : 8.0f, rest = 75.0f + (buttons - 2.0f) * gap + 16.0f;   // beside the open panel the pill gets narrower: the name, then the buttons
    const float btn = std::clamp((width - rest) / buttons, 22.0f, 32.0f);
    const float titleW = std::clamp(std::ceil(canvas_->measureTextWidth(title, ui::FontRole::BodyBold)), 0.0f, std::clamp(width - rest - buttons * btn, 0.0f, 150.0f));
    if (!controlsPc) showAdminMenu_ = false;
    const float w = 14.0f + 20.0f + 8.0f + titleW + 12.0f + buttons * btn + (buttons - 2.0f) * gap + 13.0f + 8.0f;
    islandHalfW_ = w * 0.5f;
    const float top = floatingToolbarY_;
    const UiRect pill = { std::floor((width - w) * 0.5f), top, std::floor((width - w) * 0.5f) + w, top + h };
    drawCardShadow(pill, h * 0.5f, 1.2f);
    fillRoundRect(pill, h * 0.5f, COL_BG_CARD);
    strokeRoundRect(pill, h * 0.5f, COL_BORDER, 1.0f);

    drawAvatar(pill.left + 24.0f, pill.centerY(), 10.0f, stats.remoteDeskId, title, 1.0f);
    float x = pill.left + 42.0f;
    drawText(title, { x, top, x + titleW + 2.0f, pill.bottom }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    x += titleW + 12.0f;
    auto place = [&]() {
        const UiRect r = { x, pill.centerY() - btn * 0.5f, x + btn, pill.centerY() + btn * 0.5f };
        x = r.right + gap;
        return r;
    };

    drawDeskpalButton("sess_deskpal", place(), false);
    const UiRect monBtn = place();
    drawIconButton("island_mon_btn", monBtn, UiIcon::Monitor, stats.activeMonitorIndex == -1 ? "Display: all" : "Display: " + std::to_string(stats.activeMonitorIndex + 1),
                   showDisplayMenu_, [this]() { showDisplayMenu_ = true; });
    const UiRect qualBtn = place();
    drawIconButton("island_qual_btn", qualBtn, UiIcon::Quality, "Quality", showQualityMenu_, [this]() { showQualityMenu_ = true; });
    UiRect adminBtn{};
    if (controlsPc) {
        adminBtn = place();
        drawIconButton("island_admin_btn", adminBtn, UiIcon::Power, "Remote actions", showAdminMenu_, [this]() { showAdminMenu_ = true; });
    }
    const UiRect audioBtn = place();
    const bool muted = network_.isAudioMuted();
    drawIconButton("island_audio_btn", audioBtn, muted ? UiIcon::SoundOff : UiIcon::Sound, muted ? "Sound: muted" : "Sound: " + std::to_string(network_.audioVolume()) + "%",
                   showAudioVolumePopup_, [this]() { showAudioVolumePopup_ = !showAudioVolumePopup_; });
    const uint32_t unread = network_.unreadChatCount();
    const bool chatOpen = showFileDrawer_ && drawerTab_ == DrawerTab::LiveChat;
    const UiRect chatBtn = place();
    drawIconButton("island_chat_btn", chatBtn, UiIcon::Chat, unread > 0 ? "Chat (" + std::to_string(unread) + " new)" : "Chat", chatOpen, [this]() { toggleChat(); });
    if (unread > 0) canvas_->fillEllipse(chatBtn.centerX() + 9.0f, chatBtn.centerY() - 8.0f, 3.5f, 3.5f, COL_PRIMARY_ACCENT);
    sessMoreBtnRect_ = place();
    drawIconButton("island_more_btn", sessMoreBtnRect_, UiIcon::Dots, "More", sessMore_, [this]() {
        if (!sessMore_) sessMoreAnimT_ = 0.0f;
        sessMore_ = true;
    });
    x += 5.0f;
    fillRoundRect({ x, pill.centerY() - 9.0f, x + 1.0f, pill.centerY() + 9.0f }, 0.0f, COL_BORDER);
    x += 6.0f;
    drawIconButton("island_pin_btn", place(), UiIcon::Pin, floatingToolbarPinned_ ? "Always shown. Click to hide it when not in use." : "Keep this bar visible", floatingToolbarPinned_,
                   [this]() { floatingToolbarPinned_ = !floatingToolbarPinned_; });
    drawIconButton("island_fs_btn", place(), UiIcon::Fullscreen, "Leave full screen (Ctrl+Alt+Enter)", false, [this]() { toggleFullscreen(); });

    const float menuY = pill.bottom + 6.0f;
    if (showDisplayMenu_ || displayMenuAnimT_ > 0.005f) {
        std::vector<MenuEntry> items;
        auto pick = [this](int index, std::string toast) { return [this, index, toast]() { network_.selectRemoteMonitor(index); showToast(toast); }; };
        if (stats.monitors.empty()) items.push_back({ "drop_mon_0", "Main display", false, []() {}, "Show", true });
        if (stats.monitors.size() > 1) items.push_back({ "drop_mon_all", "All displays", false, pick(-1, "Showing all displays"), "Show", stats.activeMonitorIndex == -1 });
        for (size_t i = 0; i < stats.monitors.size(); ++i) {
            const auto& m = stats.monitors[i];
            const std::string name = m.name.empty() ? "Display " + std::to_string(m.index + 1) : m.name;
            items.push_back({ "drop_mon_" + std::to_string(i), name, false, pick(m.index, "Showing " + name), "Show", m.index == stats.activeMonitorIndex });
        }
        for (size_t i = 0; i < stats.monitors.size(); ++i) {
            const auto& m = stats.monitors[i];
            if (!m.isVirtual && m.name.find("[Virtual]") == std::string::npos) continue;
            items.push_back({ "drop_mon_del_" + std::to_string(i), m.name.empty() ? "Display " + std::to_string(m.index + 1) : m.name, false, [this, id = m.virtualId]() {
                network_.requestDestroyVirtualDisplay(id);
                showToast("Removing virtual display...");
            }, "Remove a virtual display" });
        }
        auto add = [&](const char* id, const char* label, uint32_t vw, uint32_t vh) {
            items.push_back({ id, label, false, [this, vw, vh]() {
                network_.requestCreateVirtualDisplay(vw, vh, 60);
                showToast("Creating virtual display (" + std::to_string(vw) + "x" + std::to_string(vh) + ")...");
            }, "Add a virtual display" });
        };
        add("chip_res_1080p", "1080p", 1920, 1080);
        add("chip_res_1440p", "1440p", 2560, 1440);
        add("chip_res_4k", "4K", 3840, 2160);
        add("chip_res_fit", "Match this screen", static_cast<uint32_t>(std::max(800.0f, width)), static_cast<uint32_t>(std::max(600.0f, height)));
        drawPopoverMenu(items, monBtn.left, menuY, false, showDisplayMenu_, displayMenuAnimT_, width, height, "sess_display_menu");
    }
    if (controlsPc && (showAdminMenu_ || adminMenuAnimT_ > 0.005f)) {
        auto send = [this](SystemActionType what, const char* sent) { return [this, what, sent]() { sendSystemAction(what, sent); }; };
        // No "Reboot & Reconnect" here: nothing restarts CppDesk after the reboot (no service, no autostart),
        // so the host would stay unreachable.
        drawPopoverMenu({ { "drop_adm_lock", "Lock", false, send(SystemActionType::LockWorkstation, "Lock command sent") },
                          { "drop_adm_desktop", "Show desktop", false, send(SystemActionType::ShowDesktop, "Show desktop command sent") },
                          { "drop_adm_sas", "Task manager (Ctrl+Alt+Del)", false, send(SystemActionType::SendCtrlAltDel, "Ctrl+Alt+Del sent") },
                          { "drop_adm_reboot", "Force restart...", true, [this]() {
                              rebootIsEmergency_ = true;
                              showRebootConfirmModal_ = true;
                          } } },
                        adminBtn.left, menuY, false, showAdminMenu_, adminMenuAnimT_, width, height, "sess_admin_menu");
    }
    if (showQualityMenu_ || qualityMenuAnimT_ > 0.005f) {
        std::vector<MenuEntry> items;
        auto profileItem = [&](const char* id, const char* label, ConnectionProfile prof) {
            items.push_back({ id, label, false, [this, prof]() {
                network_.applyConnectionProfile(prof);
                changeSettings([&](AppSettings& ns) {
                    QualityPreset qp; uint8_t fps; bool adap;
                    getProfileSettings(prof, qp, fps, adap);
                    ns.connectionProfile = prof;
                    ns.defaultQuality = qp;
                    ns.targetFps = fps;
                    ns.adaptiveFps = adap;
                });
            }, "Quality", stats.connectionProfile == prof });
        };
        profileItem("drop_q_ultra", "Very high", ConnectionProfile::VeryHighBandwidth);
        profileItem("drop_q_high", "High", ConnectionProfile::HighBandwidth);
        profileItem("drop_q_bal", "Balanced", ConnectionProfile::BalancedBandwidth);
        profileItem("drop_q_low", "Low bandwidth", ConnectionProfile::LowBandwidth);
        for (const uint8_t fps : { 60, 45, 30, 15 }) {
            items.push_back({ "drop_fps_" + std::to_string(fps), std::to_string(fps) + " FPS", false, [this, fps, preset = stats.qualityPreset, adaptive = stats.adaptiveFps]() {
                network_.updateQualitySettings(preset, fps, adaptive);
                changeSettings([&](AppSettings& ns) { ns.targetFps = fps; });
            }, "Frame rate", stats.targetFps == fps });
        }
        drawPopoverMenu(items, qualBtn.left, menuY, false, showQualityMenu_, qualityMenuAnimT_, width, height, "sess_quality_menu");
    }
    if (sessMore_ || sessMoreAnimT_ > 0.004f) {
        drawPopoverMenu(sessMoreItems_, sessMoreBtnRect_.right, menuY, true, sessMore_, sessMoreAnimT_, width, height, "sess_more_menu");
    }
    if (audioPopAnimT_ > 0.005f) drawAudioVolumePopup(audioBtn.centerX(), menuY);
}

std::string AppUi::shorten(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    size_t cut = maxBytes - 3;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
    return s.substr(0, cut) + "...";
}

void AppUi::drawClipboardTransferPill(float width, float /*height*/) {
    auto& clipMgr = network_.clipboardFileTransferManager();
    bool active = clipMgr.isTransferActive();

    // Check completion transition to trigger toast
    if (lastClipTransferActive_ && !active) {
        if (lastClipTransferBytes_ > 0) {
            std::string szStr;
            if (lastClipTransferBytes_ < 1024ULL * 1024ULL) {
                szStr = std::to_string(lastClipTransferBytes_ / 1024ULL) + " KB";
            } else {
                szStr = std::to_string(lastClipTransferBytes_ / (1024ULL * 1024ULL)) + " MB";
            }
            showToast("Clipboard file transfer complete (" + szStr + ")");
        }
        lastClipTransferBytes_ = 0;
    }
    lastClipTransferActive_ = active;

    if (!active) return;

    std::string fname = clipMgr.activeFileName();
    float progress = clipMgr.activeProgressFraction();
    float speedMBs = clipMgr.activeTransferRateMBs();
    lastClipTransferBytes_ = clipMgr.activeTotalBytes();

    int pct = std::clamp(static_cast<int>(progress * 100.0f), 0, 100);

    const float pillW = 380.0f, pillH = 40.0f;
    float pillLeft = (width - pillW) * 0.5f;
    float pillRight = pillLeft + pillW;
    float pillTop = isFullscreen_ ? (floatingToolbarY_ > 0.0f ? floatingToolbarY_ + 52.0f : 16.0f) : theme::barHeight + 14.0f;
    float pillBottom = pillTop + pillH;
    UiRect pillRect = { pillLeft, pillTop, pillRight, pillBottom };
    drawCardShadow(pillRect, 20.0f, 1.2f);
    fillRoundRect(pillRect, 20.0f, COL_BG_CARD);
    strokeRoundRect(pillRect, 20.0f, COL_BORDER, 1.0f);
    const UiRect track = { pillLeft + 20.0f, pillBottom - 8.0f, pillRight - 44.0f, pillBottom - 5.0f };
    fillRoundRect(track, 1.5f, COL_SEC_BTN_HV);
    fillRoundRect({ track.left, track.top, track.left + track.width() * std::clamp(progress, 0.0f, 1.0f), track.bottom }, 1.5f, COL_PRIMARY_ACCENT);

    // e.g. "Setup.iso, 78%, 24.6 MB/s"
    char buf[128];
    fname = shorten(fname, 18);
    if (speedMBs > 0.05f) {
        std::snprintf(buf, sizeof(buf), "%s, %d%%, %.1f MB/s", fname.c_str(), pct, speedMBs);
    } else {
        std::snprintf(buf, sizeof(buf), "%s, %d%%", fname.c_str(), pct);
    }
    UiRect textRect = { pillLeft + 20.0f, pillTop + 4.0f, pillRight - 44.0f, pillBottom - 10.0f };
    drawText(buf, textRect, ui::FontRole::Small, COL_TEXT_PRIMARY, ui::HAlign::Leading);

    UiRect cancelBtn = { pillRight - 32.0f, pillTop + 6.0f, pillRight - 8.0f, pillBottom - 6.0f };
    drawButton("island_clip_cancel_btn", cancelBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   network_.clipboardFileTransferManager().cancelActiveTransfer();
                   showToast("Clipboard transfer cancelled");
               }, ui::FontRole::Small);
}

void AppUi::drawShortcutsModal(float width, float height, float modalProgress) {
    if (modalProgress <= 0.005f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // Clicking scrim closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_sc_scrim", [this]() {
        showShortcutsModal_ = false;
    }, false });

    float mw = std::min(868.0f, width - 24.0f);   // two columns: the smallest window is 900 x 600
    const bool narrow = mw < 868.0f;   // beside the panel: each description under its key
    float mh = narrow ? 576.0f : 466.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_sc_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 20.0f, 1.0f);

    float mx = modal.left + (narrow ? 20.0f : 28.0f);
    float mrx = modal.right - (narrow ? 20.0f : 28.0f);
    float my = modal.top + 24.0f;

    drawText("Keyboard shortcuts", { mx, my, mrx - 40.0f, my + 28.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 28.0f, my, mrx, my + 28.0f };
    drawButton("modal_sc_close", closeBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
               [this]() { showShortcutsModal_ = false; }, ui::FontRole::Heading);
    my += 38.0f;

    drawText("While you control a desk, F1, F11 and Ctrl+Shift keys go to that desk.",
             { mx, my, mrx, my + (narrow ? 34.0f : 20.0f) }, narrow ? ui::FontRole::Tooltip : ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += narrow ? 40.0f : 26.0f;

    struct ShortcutRow {
        std::string key;
        std::string desc;
    };
    std::vector<ShortcutRow> rows = {
        { "Ctrl + F", "Search" },
        { "F2", "Rename & tags" },
#if defined(__APPLE__)
        { "Fn + Delete", "Remove the selected desk" },   // a Mac's own Delete key is Backspace
#else
        { "Delete", "Remove the selected desk" },
#endif
        { "F5", "Look for desks on this network" },
        { "Ctrl + Backspace", "Delete the last word" },
        { "Space", "Play or pause a recording" },
        { "F11", "Full screen" },
        { "Ctrl + Alt + Enter", "Full screen, also in a session" },
        { "F1", "Help" },
        { "?", "Keyboard shortcuts" },
        { "Esc", "Close a menu or leave full screen" },
        // The second column: a session
        { "F8", "Control or view only" },
        { "Ctrl + Alt + [1-9]", "Show one remote display" },
        { "Ctrl + Alt + 0", "Show all remote displays" },
        { "Ctrl + Alt + L", "Lock the remote desk" },
        { "Ctrl + Alt + D", "Show the remote desktop" },
        { "Ctrl + Alt + Del", "Task manager or lock screen" },
        { "Ctrl + Alt + S", "Screenshot" },
        { "Ctrl + Alt + C", "Chat" },
        { "Ctrl + Shift + O", "Statistics" },
        { "Ctrl + Shift + M", "Mute" }
    };

    const float rowH = narrow ? 38.0f : 30.0f, between = narrow ? 12.0f : 20.0f, keyH = narrow ? 20.0f : 24.0f;
    const size_t firstCol = 11;
    const float colW = (mrx - mx - between) * 0.5f, top = my;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        const float x = i < firstCol ? mx : mx + colW + between;
        if (i == firstCol) my = top;
        UiRect badgeRect = { x, my, x + 148.0f, my + keyH };
        fillRoundRect(badgeRect, 6.0f, COL_BG_SUBTLE);
        drawText(r.key, badgeRect, ui::FontRole::Mono, COL_TEXT_PRIMARY, ui::HAlign::Center);

        UiRect descRect = narrow ? UiRect{ x, my + keyH, x + colW, my + keyH + 16.0f } : UiRect{ x + 160.0f, my, x + colW, my + 24.0f };
        drawText(r.desc, descRect, narrow ? ui::FontRole::Small : ui::FontRole::Body, COL_TEXT_PRIMARY, ui::HAlign::Leading);

        my += rowH;
    }

    my = top + rowH * static_cast<float>(firstCol) + 8.0f;   // below the longer column
    drawText("In full screen, move the pointer to the top edge to show the session bar.",
             { mx, my, mrx, my + (narrow ? 34.0f : 20.0f) }, narrow ? ui::FontRole::Tooltip : ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::addForwardRule() {
    try {
        int lp = std::stoi(forwardLocalPortEdit_);
        int tp = std::stoi(forwardTargetPortEdit_);
        if (lp > 0 && lp <= 65535 && tp > 0 && tp <= 65535) {
            network_.addPortForwardRule(static_cast<uint16_t>(lp), static_cast<uint16_t>(tp), forwardDescEdit_, true);
            showToast("Rule added: " + std::to_string(lp) + " -> " + std::to_string(tp));
            forwardLocalPortEdit_.clear();
            forwardTargetPortEdit_.clear();
            forwardDescEdit_.clear();
            focusedField_ = FocusedField::ForwardLocal;
        } else {
            showToast("Ports must be between 1 and 65535", true);
        }
    } catch (...) {
        showToast("Enter a valid port number", true);
    }
}

void AppUi::drawPortForwardModal(float width, float height, float modalProgress) {
    if (!showPortForwardModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // Clicking scrim closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_pf_scrim", [this]() {
        showPortForwardModal_ = false;
    }, false });

    float mw = std::min(620.0f, width - 24.0f);
    float mh = 510.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_pf_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 20.0f, 1.0f);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    drawText("Port forwarding", { mx, my, mrx - 40.0f, my + 28.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 28.0f, my, mrx, my + 28.0f };
    drawButton("modal_pf_close", closeBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
               [this]() { showPortForwardModal_ = false; }, ui::FontRole::Heading);
    my += 34.0f;

    drawText("Access a service on the remote desk through a port on this one.",
             { mx, my, mrx, my + 20.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 26.0f;

    // Presets Row
    drawText("Presets", { mx, my, mrx, my + 16.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    my += 20.0f;

    float preW = (mrx - mx - 18.0f) / 4.0f;
    UiRect p1 = { mx, my, mx + preW, my + 28.0f };
    UiRect p2 = { p1.right + 6.0f, my, p1.right + 6.0f + preW, my + 28.0f };
    UiRect p3 = { p2.right + 6.0f, my, p2.right + 6.0f + preW, my + 28.0f };
    UiRect p4 = { p3.right + 6.0f, my, mrx, my + 28.0f };

    drawButton("pre_rdp", p1, "RDP (33890->3389)", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.5f, [this]() {
        forwardLocalPortEdit_ = "33890";
        forwardTargetPortEdit_ = "3389";
        forwardDescEdit_ = "Remote Desktop (RDP)";
    }, ui::FontRole::Small);

    drawButton("pre_ssh", p2, "SSH (2222->22)", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.5f, [this]() {
        forwardLocalPortEdit_ = "2222";
        forwardTargetPortEdit_ = "22";
        forwardDescEdit_ = "SSH terminal";
    }, ui::FontRole::Small);

    drawButton("pre_web", p3, "Web (8080->80)", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.5f, [this]() {
        forwardLocalPortEdit_ = "8080";
        forwardTargetPortEdit_ = "80";
        forwardDescEdit_ = "Web server";
    }, ui::FontRole::Small);

    drawButton("pre_vnc", p4, "VNC (5901->5900)", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.5f, [this]() {
        forwardLocalPortEdit_ = "5901";
        forwardTargetPortEdit_ = "5900";
        forwardDescEdit_ = "VNC server";
    }, ui::FontRole::Small);

    my += 36.0f;

    // Add Rule Inputs Row
    drawText("New rule", { mx, my, mrx, my + 16.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    my += 20.0f;

    float fLocalW = 100.0f;
    float fTargetW = 100.0f;
    float fAddW = 76.0f;
    float fDescW = mrx - mx - fLocalW - fTargetW - fAddW - 24.0f;

    UiRect rLocal = { mx, my, mx + fLocalW, my + 32.0f };
    drawTextField("field_fwd_local", FocusedField::ForwardLocal, rLocal, forwardLocalPortEdit_, "Local port", false);

    UiRect rTarget = { rLocal.right + 8.0f, my, rLocal.right + 8.0f + fTargetW, my + 32.0f };
    drawTextField("field_fwd_target", FocusedField::ForwardTarget, rTarget, forwardTargetPortEdit_, "Remote port", false);

    UiRect rDesc = { rTarget.right + 8.0f, my, rTarget.right + 8.0f + fDescW, my + 32.0f };
    drawTextField("field_fwd_desc", FocusedField::ForwardDesc, rDesc, forwardDescEdit_, "Description (optional)", false);

    UiRect rAdd = { rDesc.right + 8.0f, my, mrx, my + 32.0f };
    drawButton("btn_add_fwd_rule", rAdd, "Add", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.5f,
               [this]() { addForwardRule(); }, ui::FontRole::Small);

    my += 44.0f;

    // Active Rules Table
    drawText("Rules", { mx, my, mrx, my + 16.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    my += 20.0f;

    UiRect tableBox = { mx, my, mrx, modal.bottom - 22.0f };
    fillRoundRect(tableBox, 10.0f, COL_BG_SUBTLE);
    strokeRoundRect(tableBox, 10.0f, COL_BORDER);

    auto rules = network_.portForwardRules();
    if (rules.empty()) {
        drawText("No rules yet. Add one above or start from a preset.",
                 { tableBox.left + 16.0f, tableBox.centerY() - 14.0f, tableBox.right - 16.0f, tableBox.centerY() + 14.0f },
                 ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);
    } else {
        float rTop = tableBox.top + 8.0f;
        float itemH = 46.0f;

        for (size_t i = 0; i < rules.size() && (rTop + itemH <= tableBox.bottom - 6.0f); ++i) {
            const auto& r = rules[i];
            UiRect cardR = { tableBox.left + 8.0f, rTop, tableBox.right - 8.0f, rTop + itemH - 4.0f };
            fillRoundRect(cardR, 8.0f, COL_BG_CARD);
            strokeRoundRect(cardR, 8.0f, COL_BORDER);
            const std::string localAddr = "127.0.0.1:" + std::to_string(r.localPort);
            clickRegions_.push_back({ cardR, "rule_copy_" + std::to_string(r.ruleId), [this, localAddr]() { copyText(localAddr, "Address copied"); }, false });

            drawPulseDot(cardR.left + 14.0f, cardR.centerY(), 3.5f, r.active ? COL_SUCCESS : COL_TEXT_MUTED);

            std::string routeStr = localAddr + "  ➔  Remote :" + std::to_string(r.targetPort);
            drawText(routeStr, { cardR.left + 26.0f, cardR.top + 4.0f, cardR.right - 140.0f, cardR.top + 22.0f },
                     ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

            std::string sub = r.description.empty() ? "TCP" : r.description;
            char statsBuf[96];
            std::snprintf(statsBuf, sizeof(statsBuf), " • In: %.1f KB  Out: %.1f KB",
                          r.bytesTransferredIn / 1024.0f, r.bytesTransferredOut / 1024.0f);
            sub += statsBuf;
            drawText(sub, { cardR.left + 26.0f, cardR.top + 22.0f, cardR.right - 140.0f, cardR.bottom - 4.0f },
                     ui::FontRole::Small, COL_TEXT_SECONDARY);

            uint32_t rid = r.ruleId;
            bool isAct = r.active;
            UiRect toggleBtn = { cardR.right - 130.0f, cardR.top + 7.0f, cardR.right - 66.0f, cardR.bottom - 7.0f };
            drawButton("rule_tog_" + std::to_string(rid), toggleBtn, isAct ? "Pause" : "Resume",
                       isAct ? COL_SEC_BTN_BG : COL_PRIMARY_ACCENT,
                       isAct ? COL_SEC_BTN_HV : COL_PRIMARY_ACCENT_HV,
                       isAct ? COL_TEXT_PRIMARY : COL_TEXT_ON_ACCENT,
                       6.0f, [this, rid, isAct]() {
                           network_.setPortForwardRuleActive(rid, !isAct);
                       }, ui::FontRole::Small);

            UiRect delBtn = { cardR.right - 60.0f, cardR.top + 7.0f, cardR.right - 8.0f, cardR.bottom - 7.0f };
            drawButton("rule_del_" + std::to_string(rid), delBtn, "Remove",
                       COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_SECONDARY,
                       6.0f, [this, rid]() {
                           network_.removePortForwardRule(rid);
                           showToast("Rule removed");
                       }, ui::FontRole::Small, COL_TEXT_ON_ACCENT);

            rTop += itemH;
        }
    }

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawAddressBookModal(float width, float height, float modalProgress) {
    if (!showAddressBookEditModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // Clicking scrim closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_ab_scrim", [this]() {
        closeDeskEdit();
    }, false });

    float mw = std::min(480.0f, width - 24.0f);
    float mh = 330.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_ab_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 20.0f, 1.0f);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    drawText("Edit desk", { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 28.0f, my, mrx, my + 28.0f };
    drawButton("modal_ab_close", closeBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
               [this]() { closeDeskEdit(); }, ui::FontRole::Heading);
    my += 34.0f;

    std::string idText = "Desk " + CryptoUtils::formatDeskId(editingDesk_.deskId);
    drawText(idText, { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 24.0f;

    // Alias Field
    drawText("Name", { mx, my, mrx, my + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 18.0f;
    UiRect aliasField = { mx, my, mrx, my + 34.0f };
    drawTextField("field_edit_alias", FocusedField::EditAlias, aliasField,
                  editAliasInput_, "Office PC", false);
    my += 44.0f;

    // Tag Field
    drawText("Group", { mx, my, mrx, my + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 18.0f;
    UiRect tagField = { mx, my, mrx, my + 34.0f };
    drawTextField("field_edit_tag", FocusedField::EditTag, tagField,
                  editTagInput_, "Work, Servers, Home", false);
    my += 44.0f;

    // Notes Field
    drawText("Notes", { mx, my, mrx, my + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 18.0f;
    UiRect notesField = { mx, my, mrx, my + 34.0f };
    drawTextField("field_edit_notes", FocusedField::EditNotes, notesField,
                  editNotesInput_, "Optional", false);
    my += 48.0f;

    // Action Buttons
    const float btnW = 100.0f;
    UiRect cancelBtn = { mrx - btnW * 2.0f - 10.0f, my, mrx - btnW - 10.0f, my + 36.0f };
    drawButton("modal_ab_cancel", cancelBtn, "Cancel",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   closeDeskEdit();
               }, ui::FontRole::Small);

    UiRect saveBtn = { mrx - btnW, my, mrx, my + 36.0f };
    drawButton("modal_ab_save", saveBtn, "Save",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                   saveDeskEdit();
               }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawPairOfferModal(float width, float height, float modalProgress) {
    if (!showPairOfferModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // The scrim swallows clicks but does not dismiss: closing is an explicit "Not now"
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_pair_scrim", []() {}, false });

    float mw = 440.0f;
    float mh = 190.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_pair_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, modal.centerX(), modal.centerY()));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 20.0f, 1.0f);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    drawText("Pair with this desk?", { mx, my, mrx, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    my += 38.0f;

    // Body text does not wrap, so a long line was cut off at "no passw"; the tooltip format wraps.
    const std::string offerText = "Next time you connect to " + pairOfferName_ + ", you won't need a password.";
    const float offerH = canvas_->measureTextBlock(offerText, ui::FontRole::Tooltip, mrx - mx).y;
    drawText(offerText, { mx, my, mrx, my + offerH }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
    my += 66.0f;

    float btnW = (mrx - mx - 12.0f) * 0.5f;
    UiRect notNowBtn = { mx, my, mx + btnW, my + 36.0f };
    drawButton("pair_not_now", notNowBtn, "Not now",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   showPairOfferModal_ = false;
               }, ui::FontRole::Small);

    UiRect pairBtn = { notNowBtn.right + 12.0f, my, mrx, my + 36.0f };
    drawButton("pair_yes", pairBtn, "Pair",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                   network_.requestPairing();
                   showPairOfferModal_ = false;
               }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawLinkConnectModal(float width, float height, float modalProgress) {
    if (!showLinkConnectModal_ && modalProgress <= 0.01f) return;
    if (linkConnectShownMs_ == 0) linkConnectShownMs_ = shell_->nowMs();

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // The scrim swallows clicks but does not dismiss: closing is an explicit "Cancel"
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_link_scrim", []() {}, false });

    float mw = 440.0f;
    float mh = 190.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, modal.centerX(), modal.centerY()));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 20.0f, 1.0f);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    drawText("Connect to " + CryptoUtils::formatDeskId(CryptoUtils::parseDeskId(linkConnectId_)) + "?",
             { mx, my, mrx, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    my += 38.0f;

    const std::string text = "A link or shortcut asked CppDesk to connect to this desk. Continue only if you opened it yourself.";
    const float textH = canvas_->measureTextBlock(text, ui::FontRole::Tooltip, mrx - mx).y;
    drawText(text, { mx, my, mrx, my + textH }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
    my += 66.0f;

    float btnW = (mrx - mx - 12.0f) * 0.5f;
    UiRect cancelBtn = { mx, my, mx + btnW, my + 36.0f };
    drawButton("link_connect_cancel", cancelBtn, "Cancel",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   showLinkConnectModal_ = false;
               }, ui::FontRole::Small);

    UiRect connectBtn = { cancelBtn.right + 12.0f, my, mrx, my + 36.0f };
    drawButton("link_connect_yes", connectBtn, "Connect to desk",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                   if (!showLinkConnectModal_) return;   // still fading out after an answer
                   if (shell_->nowMs() - linkConnectShownMs_ < 500) return;   // a click meant for what was here before
                   showLinkConnectModal_ = false;
                   connectTo(linkConnectId_);
               }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

std::vector<UiRect> fleetGridLayout(size_t count, const UiRect& area, float gap) {
    std::vector<UiRect> out;
    if (count == 0) return out;
    const size_t cols = static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(count))));
    const size_t rows = (count + cols - 1) / cols;
    const float fc = static_cast<float>(cols), fr = static_cast<float>(rows);
    const float w = std::max(0.0f, std::min((area.width() - gap * (fc - 1.0f)) / fc,
                                            (area.height() - gap * (fr - 1.0f)) / fr * 16.0f / 9.0f));
    const float h = w * 9.0f / 16.0f;
    const float left = area.left + (area.width() - (w * fc + gap * (fc - 1.0f))) * 0.5f;
    const float top = area.top + (area.height() - (h * fr + gap * (fr - 1.0f))) * 0.5f;
    for (size_t i = 0; i < count; ++i) {
        const float x = left + static_cast<float>(i % cols) * (w + gap);
        const float y = top + static_cast<float>(i / cols) * (h + gap);
        out.push_back({ x, y, x + w, y + h });
    }
    return out;
}

int fleetTileAt(const std::vector<UiRect>& tiles, float x, float y) {
    for (size_t i = 0; i < tiles.size(); ++i)
        if (tiles[i].contains(x, y)) return static_cast<int>(i);
    return -1;
}

void AppUi::openFleetGrid(const std::vector<FleetMember>& members) {
    fleet_.open(members);
    fleetFocused_ = members.empty() ? 0 : members.front().deskId;
    focusedField_ = FocusedField::None;   // keys belong to the PCs now, not a text field
    switchTab(ActiveTab::Fleet);
}

void AppUi::closeFleetGrid() {
    // shortcut: closeAll() runs on the UI thread and can hold it a few seconds per PC still dialling an unreachable
    // address; move it to a worker thread if that shows up in use.
    fleet_.closeAll();
    for (auto& [id, img] : fleetImages_) releaseImage(img.image);
    fleetImages_.clear();
    fleetTileIds_.clear();
    fleetTileRects_.clear();
    fleetFrameRects_.clear();
    fleetFocused_ = 0;
    fleetPressedDesk_ = 0;
    fleetOpenDesk_ = 0;
    fleetOpenAtMs_ = 0;
    fleetTypeAll_ = false;
}

void AppUi::drawFleetView(const UiRect& bounds, float alpha) {
    if (alpha <= 0.01f) return;
    const float pad = 24.0f;
    const float lx = bounds.left + pad, rx = bounds.right - pad, y = bounds.top + 4.0f;

    // status() also keeps each live PC on the low-bandwidth preset, so it is asked every frame.
    auto tiles = fleet_.status();
    if (snapshotFleetTiles_) snapshotFleetTiles_(tiles);

    // Toolbar
    const bool narrow = bounds.width() < 620.0f;   // the switch stands without its words
    const float headR = narrow ? rx - 270.0f : rx - 460.0f;
    drawText("Group control", { lx, y, headR, y + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    const char* typing = fleetTypeAll_ ? "Typing goes to every desk." : "Typing goes to the highlighted desk. Click a desk to select it.";
    if (canvas_->measureTextWidth(typing, ui::FontRole::Small) > headR - lx) typing = "Click a desk to type in it.";
    const auto live = std::count_if(tiles.begin(), tiles.end(), [](const FleetTileStatus& t) { return t.state == ViewerConnectionState::Connected; });
    const std::string count = std::to_string(live) + " of " + std::to_string(tiles.size()) + " live";
    const float countX = lx + canvas_->measureTextWidth("Group control", ui::FontRole::Heading) + 12.0f;
    const bool beside = countX + canvas_->measureTextWidth(count, ui::FontRole::Small) <= (narrow ? headR - 6.0f : rx - 376.0f);   // up to "Type on all"
    if (beside) drawText(count, { countX, y + 2.0f, narrow ? headR : rx - 372.0f, y + 26.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    drawText(beside ? std::string(typing) : count, { lx, y + 26.0f, headR, y + 44.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    UiRect closeBtn = { rx - 80.0f, y + 4.0f, rx, y + 36.0f };
    drawButton("fleet_close", closeBtn, "Close",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.5f, [this]() {
                   switchTab(ActiveTab::Dashboard);   // closes every PC in the grid on the way out
               }, ui::FontRole::Small);
    UiRect sendBtn = { closeBtn.left - 120.0f, y + 4.0f, closeBtn.left - 10.0f, y + 36.0f };
    drawButton("fleet_send", sendBtn, "Send file\xE2\x80\xA6",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.5f, [this]() {
                   shell_->chooseOpenFile("Send a file to all desks", "All files", "*.*", [this](std::optional<std::string> path) {
                       if (!path) return;
                       const size_t n = fleet_.sendFileToAll(*path);
                       if (n > 0) showToast("Sending to " + std::to_string(n) + " desk(s)");
                       else showToast("No desk in the grid is live yet", true);
                   });
               }, ui::FontRole::Small);
    drawToggleSwitch("fleet_type_all", { sendBtn.left - (narrow ? 58.0f : 170.0f), y + 8.0f, sendBtn.left - 20.0f, y + 32.0f },
                     fleetTypeAll_, narrow ? "" : "Type on all", [this]() {
                         fleetTypeAll_ = !fleetTypeAll_;
                         if (!fleetTypeAll_) fleet_.releaseModifiers(0);   // no PC keeps a held Ctrl or Shift
                     }, narrow ? "Type on all" : "");

    // Grid
    const UiRect area = { lx, y + 58.0f, rx, bounds.bottom - pad };
    fleetTileRects_ = fleetGridLayout(tiles.size(), area, 12.0f);
    if (!tiles.empty() && std::none_of(tiles.begin(), tiles.end(), [&](const FleetTileStatus& t) { return t.deskId == fleetFocused_; }))
        fleetFocused_ = tiles.front().deskId;   // the focused PC was handed to a session tab
    fleetTileIds_.clear();
    fleetFrameRects_.clear();
    const float barH = 40.0f;
    for (size_t i = 0; i < tiles.size(); ++i) {
        const FleetTileStatus& t = tiles[i];
        const UiRect& tr = fleetTileRects_[i];
        fleetTileIds_.push_back(t.deskId);
        fillRoundRect(tr, 10.0f, COL_BG_CARD);

        // The PC's screen, fitted into the space above the bar
        UiRect fa = { tr.left + 1.0f, tr.top + 1.0f, tr.right - 1.0f, tr.bottom - barH };
        fillRoundRect(fa, 9.0f, COL_BG_SUBTLE);
        UiRect fr = fa;
        FleetTileImage& img = fleetImages_[t.deskId];
        if (canvas_ && !drawingAgain_ && fleet_.copyFrame(t.deskId, img.seq, img.bgra, img.w, img.h, img.cursor) && img.w > 0 && img.h > 0) {
            if (!img.image.valid() || img.imageW != img.w || img.imageH != img.h) {
                releaseImage(img.image);
                img.image = canvas_->createImage(img.w, img.h, true);
                img.imageW = img.w;
                img.imageH = img.h;
            }
            canvas_->updateImage(img.image, img.bgra.data(), img.w * 4,
                                 ui::Rect{ 0.0f, 0.0f, static_cast<float>(img.w), static_cast<float>(img.h) });
        }
        if (img.image.valid() && img.imageW > 0 && img.imageH > 0) {
            const float sc = std::min(fa.width() / static_cast<float>(img.imageW), fa.height() / static_cast<float>(img.imageH));
            const float dw = static_cast<float>(img.imageW) * sc * 0.5f, dh = static_cast<float>(img.imageH) * sc * 0.5f;
            fr = { fa.centerX() - dw, fa.centerY() - dh, fa.centerX() + dw, fa.centerY() + dh };
            canvas_->drawImage(img.image, fr, alpha);
        }
        fleetFrameRects_.push_back(fr);

        const bool focused = (t.deskId == fleetFocused_);
        strokeRoundRect(tr, 10.0f, focused ? COL_PRIMARY_ACCENT : COL_BORDER, focused ? 2.0f : 1.0f);

        // Name, state and the newest send; Open hands the PC to a normal session tab
        const float bx = tr.left + 10.0f, by = tr.bottom - barH;
        UiRect openBtn = { tr.right - 64.0f, by + 8.0f, tr.right - 10.0f, by + 32.0f };
        const std::string tileName = t.name.empty() ? CryptoUtils::formatDeskId(t.deskId) : profile::splitWireName(t.name).name;
        const float tx = bx + 22.0f;
        drawAvatar(bx + 9.0f, by + 20.0f, 9.0f, t.deskId, tileName, alpha);
        drawText(tileName, { tx, by + 3.0f, openBtn.left - 6.0f, by + 20.0f },
                 ui::FontRole::Small, COL_TEXT_PRIMARY);
        std::string state = "Connecting\xE2\x80\xA6";
        ui::Color stateCol = COL_TEXT_SECONDARY;
        if (t.state == ViewerConnectionState::Connected) {
            state = "Live";
            stateCol = COL_SUCCESS;
        } else if (t.state == ViewerConnectionState::Error) {
            const bool busy = t.statusMessage.find("already in an active remote session") != std::string::npos;   // HostBusy
            state = busy ? "Busy" : "Failed: " + t.statusMessage;
            stateCol = busy ? COL_WARNING : COL_DANGER_TEXT;
        }
        const UiRect stateR = { tx, by + 20.0f, openBtn.left - 6.0f, by + 37.0f };
        std::string shown = state;
        if (canvas_->measureTextWidth(shown, ui::FontRole::Small) > stateR.width()) {   // never cut in a word: dots, and all of it on hover
            while (!shown.empty() && canvas_->measureTextWidth(shown + "\xE2\x80\xA6", ui::FontRole::Small) > stateR.width()) textinput::popLastCodePoint(shown);
            shown += "\xE2\x80\xA6";
            const std::string id = "fleet_state_" + std::to_string(t.deskId);
            clickRegions_.push_back({ stateR, id, []() {}, false });
            activeTooltips_.push_back({ stateR, state, id });
        }
        const float stateW = canvas_->measureTextBlock(shown, ui::FontRole::Small, stateR.width()).x;
        drawText(shown, stateR, ui::FontRole::Small, stateCol);
        if (t.lastOutgoing && tx + stateW + 10.0f < openBtn.left - 6.0f) {
            std::string sent;
            ui::Color sentCol = COL_TEXT_SECONDARY;
            switch (t.lastOutgoing->status) {
                case TransferStatus::InProgress:
                    sent = "Sending " + std::to_string(static_cast<int>(t.lastOutgoing->progressFraction() * 100.0f)) + "%";
                    break;
                case TransferStatus::Completed: sent = "\xE2\x9C\x93 Sent"; sentCol = COL_SUCCESS; break;
                default: sent = "\xE2\x9C\x97 Failed"; sentCol = COL_DANGER_TEXT; break;
            }
            drawText(sent, { tx + stateW + 10.0f, by + 20.0f, openBtn.left - 6.0f, by + 37.0f }, ui::FontRole::Small, sentCol);
        }
        drawButton("fleet_open_" + std::to_string(t.deskId), openBtn, "Open",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this, deskId = t.deskId]() {
                       if (fleetOpenDesk_ != 0) return;   // one hand-over at a time
                       fleet_.close(deskId);
                       // The host frees its session ~125 ms after the hang-up; onTick dials once it has
                       fleetOpenDesk_ = deskId;
                       fleetOpenAtMs_ = shell_->nowMs() + 300;
                   }, ui::FontRole::Small);
    }
    // Images of PCs no longer in the grid
    for (auto it = fleetImages_.begin(); it != fleetImages_.end();) {
        if (std::find(fleetTileIds_.begin(), fleetTileIds_.end(), it->first) == fleetTileIds_.end()) {
            releaseImage(it->second.image);
            it = fleetImages_.erase(it);
        } else {
            ++it;
        }
    }
}

void AppUi::navigateFilePane(int pane, const std::string& path) {
    if (pane == 0) {
        std::vector<FileBrowserItemEntry> entries;
        std::string canon, err;
        if (!RemoteFileBrowserManager::listLocalDirectory(path, entries, canon, err)) {
            localFilePane_.statusMessage = err;
            showToast(err, true);
            return;
        }
        if (canon != localFilePane_.currentPath) localFilePane_.scrollOffset = 0.0f;
        localFilePane_.entries = std::move(entries);
        localFilePane_.currentPath = canon;
        localFilePane_.selectedIndex = -1;
        localFilePane_.lastClickIndex = -1;
        localFilePane_.statusMessage.clear();
        fileBrowserInputLocalPath_ = (canon == "$DRIVES$") ? std::string() : canon;
    } else {
        remoteFilePane_.beginLoading(shell_->nowMs());
        network_.requestRemoteFileList(path.empty() ? "$DRIVES$" : path);
    }
    shell_->invalidate();
}

void AppUi::activateFilePaneEntry(int pane, int index) {
    FileBrowserPaneState& st = (pane == 0) ? localFilePane_ : remoteFilePane_;
    focusFilePane(pane);
    if (index < 0 || index >= static_cast<int>(st.entries.size())) return;

    const uint64_t now = shell_->nowMs();
    const bool doubleClick = (st.lastClickIndex == index && now - st.lastClickTick < 450);
    st.lastClickIndex = index;
    st.lastClickTick = now;
    st.selectedIndex = index;
    if (!doubleClick) return;
    st.lastClickIndex = -1;   // a third click does not send the file again
    openFilePaneEntry(pane, index);
}

void AppUi::openFilePaneEntry(int pane, int index) {
    const FileBrowserPaneState& st = (pane == 0) ? localFilePane_ : remoteFilePane_;
    const FileBrowserItemEntry entry = st.entries[index];  // copy: navigating replaces the entry list
    if (!entry.isDirectory) {
        sendPaneFile(pane);
        return;
    }
    if (entry.name == "..") filePaneUp(pane);
    else navigateFilePane(pane, RemoteFileBrowserManager::joinPath(st.currentPath, entry.name));
}

void AppUi::sendPaneFile(int pane) {
    const FileBrowserPaneState& st = (pane == 0) ? localFilePane_ : remoteFilePane_;
    const FileBrowserItemEntry* sel = st.selectedEntry();
    if (!sel || sel->isDirectory) {
        showToast(pane == 0 ? "Select a file on this desk to upload" : "Select a file on the remote desk to download", true);
        return;
    }
    const std::string name = sel->name;
    const std::string full = RemoteFileBrowserManager::joinPath(st.currentPath, name);
    if (pane == 1) {
        network_.sendRemoteFileDownload(full, name);
        showToast("Requested " + name + ". Progress is in the Files tab.");
    } else if (network_.sendFilePath(std::filesystem::path(std::u8string(full.begin(), full.end()))) > 0) {
        showToast("Uploading " + name);
    } else {
        showToast("Couldn't send " + name, true);
    }
}

void AppUi::focusFilePane(int pane) {
    if (focusedField_ == FocusedField::RemoteCanvas) network_.sendReleaseAllModifiers();   // the key-ups stay here from now on
    activeFilePane_ = pane;
    focusedField_ = FocusedField::None;
}

void AppUi::refreshFilePane(int pane) {
    const std::string cur = ((pane == 0) ? localFilePane_ : remoteFilePane_).currentPath;
    navigateFilePane(pane, cur.empty() ? "$DRIVES$" : cur);
}

void AppUi::loadOpenPage() {
    if (!showFileDrawer_) return;
    if (drawerTab_ == DrawerTab::FileManager) refreshFilePane(1);
    if (drawerTab_ == DrawerTab::Diagnostics) network_.setDiagnosticsActive(true);
}

void AppUi::filePaneUp(int pane) {
    navigateFilePane(pane, RemoteFileBrowserManager::getParentDirectory(((pane == 0) ? localFilePane_ : remoteFilePane_).currentPath));
}

bool AppUi::explorerKey(uint16_t vk) {
    if (!showFileDrawer_ || drawerTab_ != DrawerTab::FileManager || activeTab_ == ActiveTab::Fleet || focusedField_ != FocusedField::None ||
        anyModalActive() || showFileBrowserDeleteModal_ || deskPopover_ || userMenu_ || sessMore_ || sideOpen_) return false;
    const bool ctrl = shell_->isKeyDown(VK_CONTROL);
    if (shell_->isKeyDown(VK_SHIFT) || shell_->isKeyDown(VK_MENU) || (ctrl && vk != 'C')) return false;

    FileBrowserPaneState& st = (activeFilePane_ == 0) ? localFilePane_ : remoteFilePane_;
    const int last = static_cast<int>(st.entries.size()) - 1;
    int to = st.selectedIndex;
    switch (vk) {
    case VK_UP:   to = std::max(0, to - 1); break;
    case VK_DOWN: to = std::min(last, to + 1); break;
    case VK_HOME: to = 0; break;
    case VK_END:  to = last; break;
    case VK_RETURN:
        guideKeyHeld_ = VK_RETURN;   // held, it opens or sends one thing
        if (!st.isLoading && st.selectedEntry()) openFilePaneEntry(activeFilePane_, st.selectedIndex);
        return true;
    case VK_BACK:
        if (!st.isLoading) filePaneUp(activeFilePane_);
        return true;
    case VK_F5:
        if (!st.isLoading) refreshFilePane(activeFilePane_);
        return true;
    case VK_F2:
    case VK_DELETE:
        if (!st.isLoading) openFileBrowserModal(activeFilePane_, vk == VK_F2 ? 1 : 2);
        return true;
    case 'C':
        if (!ctrl) return false;
        if (const FileBrowserItemEntry* sel = st.selectedEntry(); sel && sel->name != "..")
            copyText(RemoteFileBrowserManager::joinPath(st.currentPath, sel->name), "Path copied");
        return true;
    default:
        return false;
    }
    if (st.isLoading || last < 0) return true;
    st.selectedIndex = to;
    if (static_cast<float>(to) < st.scrollOffset) st.scrollOffset = static_cast<float>(to);
    else if (static_cast<float>(to) >= st.scrollOffset + static_cast<float>(filePaneRows_)) st.scrollOffset = static_cast<float>(to - filePaneRows_ + 1);
    shell_->invalidate();
    return true;
}

void AppUi::openFileBrowserModal(int pane, int action) {
    FileBrowserPaneState& st = (pane == 0) ? localFilePane_ : remoteFilePane_;
    if (action == 0) {
        if (st.currentPath.empty() || st.currentPath == "$DRIVES$") {
            showToast("Open a folder first", true);
            return;
        }
        fileBrowserModalTargetPath_ = st.currentPath;
        fileBrowserModalTargetName_.clear();
    } else {
        const FileBrowserItemEntry* sel = st.selectedEntry();
        if (!sel || sel->name == ".." || st.currentPath.empty() || st.currentPath == "$DRIVES$") {
            showToast("Select a file or folder first", true);
            return;
        }
        fileBrowserModalTargetPath_ = RemoteFileBrowserManager::joinPath(st.currentPath, sel->name);
        fileBrowserModalTargetName_ = sel->name;
    }

    fileBrowserModalPane_ = pane;
    fileBrowserModalKind_ = action;
    showFileBrowserNewDirModal_ = (action == 0);
    showFileBrowserRenameModal_ = (action == 1);
    showFileBrowserDeleteModal_ = (action == 2);
    if (action == 0) {
        fileBrowserNewDirName_.clear();
        focusedField_ = FocusedField::FileBrowserNewDir;
    } else if (action == 1) {
        fileBrowserRenameName_ = fileBrowserModalTargetName_;
        focusedField_ = FocusedField::FileBrowserRename;
    } else {
        focusedField_ = FocusedField::None;
    }
    shell_->invalidate();
}

void AppUi::closeFileBrowserModal() {
    showFileBrowserNewDirModal_ = false;
    showFileBrowserRenameModal_ = false;
    showFileBrowserDeleteModal_ = false;
    focusedField_ = FocusedField::None;
    shell_->invalidate();
}

void AppUi::submitFileBrowserModal() {
    const bool local = (fileBrowserModalPane_ == 0);
    const std::string dir = local ? localFilePane_.currentPath : remoteFilePane_.currentPath;
    std::string err;

    if (showFileBrowserNewDirModal_ || showFileBrowserRenameModal_) {
        const std::string& name = showFileBrowserNewDirModal_ ? fileBrowserNewDirName_ : fileBrowserRenameName_;
        if (name.empty() || name == "." || name == ".." || name.find_first_of("\\/") != std::string::npos) {
            showToast("Enter a name without slashes", true);
            return;
        }
    }

    if (showFileBrowserNewDirModal_) {
        const std::string& targetDir = fileBrowserModalTargetPath_.empty() ? dir : fileBrowserModalTargetPath_;
        const std::string path = RemoteFileBrowserManager::joinPath(targetDir, fileBrowserNewDirName_);
        if (local) {
            if (RemoteFileBrowserManager::createLocalDirectory(path, err)) showToast("Folder created");
            else showToast(err, true);
            navigateFilePane(0, targetDir);
        } else {
            network_.sendRemoteFileAction(static_cast<uint8_t>(FileBrowserActionType::CreateDir), path, "");
        }
    } else if (showFileBrowserRenameModal_) {
        if (local) {
            if (RemoteFileBrowserManager::renameLocalItem(fileBrowserModalTargetPath_, fileBrowserRenameName_, err)) showToast("Renamed");
            else showToast(err, true);
            navigateFilePane(0, dir);
        } else {
            network_.sendRemoteFileAction(static_cast<uint8_t>(FileBrowserActionType::Rename),
                                          fileBrowserModalTargetPath_, fileBrowserRenameName_);
        }
    } else if (showFileBrowserDeleteModal_) {
        if (local) {
            if (RemoteFileBrowserManager::deleteLocalItem(fileBrowserModalTargetPath_, err)) showToast("Deleted");
            else showToast(err, true);
            navigateFilePane(0, dir);
        } else {
            network_.sendRemoteFileAction(static_cast<uint8_t>(FileBrowserActionType::Delete),
                                          fileBrowserModalTargetPath_, "");
        }
    }
    closeFileBrowserModal();
}

void AppUi::submitRunTask() {
    size_t b = runTaskCommandInput_.find_first_not_of(" \t");
    size_t e = runTaskCommandInput_.find_last_not_of(" \t");
    if (b == std::string::npos) {
        showToast("Enter a command to run", true);
        return;
    }
    network_.sendProcessLaunch(runTaskCommandInput_.substr(b, e - b + 1), runTaskWorkingDirInput_);
    showRunTaskModal_ = false;
    focusedField_ = FocusedField::None;
    showToast("Start requested");
    shell_->invalidate();
}

void AppUi::drawFileManagerDrawer(const UiRect& contentRect) {
    using RFB = RemoteFileBrowserManager;
    const float gap = 8.0f;
    const float actionBarH = 34.0f;

    UiRect panesArea = { contentRect.left, contentRect.top, contentRect.right, contentRect.bottom - actionBarH - 8.0f };
    const float paneW = (panesArea.width() - gap) * 0.5f;
    filePaneSplitX_ = panesArea.left + paneW + gap * 0.5f;

    auto drawPane = [&](int paneIdx, const UiRect& area) {
        FileBrowserPaneState& st = (paneIdx == 0) ? localFilePane_ : remoteFilePane_;
        const bool active = (activeFilePane_ == paneIdx);
        const std::string idp = (paneIdx == 0) ? "fm_l_" : "fm_r_";

        fillRoundRect(area, 10.0f, COL_BG_SUBTLE);
        strokeRoundRect(area, 10.0f, active ? COL_PRIMARY_ACCENT : COL_BORDER, active ? 1.4f : 1.0f);
        // Registered first so rows and buttons drawn after it win the hit test.
        clickRegions_.push_back({ area, idp + "area", [this, paneIdx]() { focusFilePane(paneIdx); }, false });

        const float px = area.left + 8.0f;
        const float prx = area.right - 8.0f;
        float py = area.top + 6.0f;
        drawText(paneIdx == 0 ? "This desk" : "Remote desk", { px, py, prx, py + 16.0f }, ui::FontRole::Small,
                 active ? COL_TEXT_ACCENT : COL_TEXT_SECONDARY);
        py += 18.0f;

        UiRect upBtn = { px, py, px + 26.0f, py + 28.0f };
        drawButton(idp + "up", upBtn, "↑", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this, paneIdx]() {
            activeFilePane_ = paneIdx;
            filePaneUp(paneIdx);
        }, ui::FontRole::Small);

        UiRect refreshBtn = { prx - 26.0f, py, prx, py + 28.0f };
        drawButton(idp + "refresh", refreshBtn, "↺", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this, paneIdx]() {
            activeFilePane_ = paneIdx;
            refreshFilePane(paneIdx);
        }, ui::FontRole::Small);

        UiRect pathField = { upBtn.right + 4.0f, py, refreshBtn.left - 4.0f, py + 28.0f };
        drawTextField(idp + "path", paneIdx == 0 ? FocusedField::FileBrowserLocalPath : FocusedField::FileBrowserRemotePath,
                      pathField, paneIdx == 0 ? fileBrowserInputLocalPath_ : fileBrowserInputRemotePath_,
                      pathField.width() >= 180.0f ? "Type a path, press Enter" : "Type a path", false);
        py += 34.0f;

        UiRect listBox = { px, py, prx, area.bottom - 22.0f };
        fillRoundRect(listBox, 7.0f, COL_BG_CARD);

        const float rowH = 24.0f;
        const int visible = std::max(1, static_cast<int>((listBox.height() - 4.0f) / rowH));
        filePaneRows_ = visible;
        const int total = static_cast<int>(st.entries.size());
        const int maxScroll = std::max(0, total - visible);
        st.scrollOffset = std::clamp(st.scrollOffset, 0.0f, static_cast<float>(maxScroll));
        const int first = static_cast<int>(st.scrollOffset);

        if (st.isLoading) {
            drawText("Loading\xE2\x80\xA6", listBox, ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);
        } else if (total == 0) {
            std::string msg = !st.statusMessage.empty() ? st.statusMessage
                              : (st.currentPath.empty() ? "Not loaded" : "Empty");
            drawText(msg, { listBox.left + 8.0f, listBox.top, listBox.right - 8.0f, listBox.bottom }, ui::FontRole::Small,
                     st.statusMessage.empty() ? COL_TEXT_MUTED : COL_DANGER_TEXT, ui::HAlign::Center);
        } else {
            float ry = listBox.top + 2.0f;
            for (int i = first; i < total && (i - first) < visible; ++i) {
                const FileBrowserItemEntry& e = st.entries[i];
                UiRect row = { listBox.left + 3.0f, ry, listBox.right - (maxScroll > 0 ? 10.0f : 3.0f), ry + rowH - 2.0f };

                if (st.selectedIndex == i) {
                    fillRoundRect(row, 5.0f, withAlpha(COL_PRIMARY_ACCENT, 0.22f));
                } else if (row.contains(mouseX_, mouseY_)) {
                    fillRoundRect(row, 5.0f, withAlpha(COL_PRIMARY_ACCENT, 0.10f));
                }

                const float sizeW = e.isDirectory ? 0.0f : 64.0f;
                drawText(e.isDirectory ? std::string("▸ ") + e.name : e.name,
                         { row.left + 6.0f, row.top, row.right - sizeW - 6.0f, row.bottom },
                         e.isDirectory ? ui::FontRole::BodyBold : ui::FontRole::Body, COL_TEXT_PRIMARY);
                if (!e.isDirectory) {
                    drawText(RFB::formatFileSize(e.sizeBytes), { row.right - sizeW - 4.0f, row.top, row.right - 4.0f, row.bottom },
                             ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Trailing);
                }
                clickRegions_.push_back({ row, idp + "row_" + std::to_string(i), [this, paneIdx, i]() {
                    activateFilePaneEntry(paneIdx, i);
                }, false });
                ry += rowH;
            }

            if (maxScroll > 0) {
                UiRect track = { listBox.right - 7.0f, listBox.top + 4.0f, listBox.right - 4.0f, listBox.bottom - 4.0f };
                fillRoundRect(track, 1.5f, withAlpha(COL_BORDER, 0.5f));
                float thumbH = std::max(18.0f, track.height() * static_cast<float>(visible) / static_cast<float>(total));
                float thumbTop = track.top + (track.height() - thumbH) * (st.scrollOffset / static_cast<float>(maxScroll));
                fillRoundRect({ track.left, thumbTop, track.right, thumbTop + thumbH }, 1.5f, COL_TEXT_MUTED);
            }
        }

        std::string footer;
        if (const FileBrowserItemEntry* sel = st.selectedEntry(); sel && sel->name != "..") {
            footer = sel->isDirectory ? sel->name : sel->name + "  " + RFB::formatFileSize(sel->sizeBytes);
            if (sel->mtimeSec != 0) footer += "  " + RFB::formatFileTimestamp(sel->mtimeSec);
        } else if (total > 0) {
            const int count = (!st.entries.empty() && st.entries[0].name == "..") ? (total - 1) : total;
            footer = std::to_string(count) + (count == 1 ? " item" : " items");
        }
        drawText(footer, { px, listBox.bottom + 2.0f, prx, area.bottom - 2.0f }, ui::FontRole::Small, COL_TEXT_MUTED);
    };

    drawPane(0, { panesArea.left, panesArea.top, panesArea.left + paneW, panesArea.bottom });
    drawPane(1, { panesArea.right - paneW, panesArea.top, panesArea.right, panesArea.bottom });

    // Action bar
    const float by = panesArea.bottom + 8.0f;
    const float btnGap = 6.0f;
    const float bw = (contentRect.width() - btnGap * 4.0f) / 5.0f;
    auto btnRect = [&](int i) { return UiRect{ contentRect.left + i * (bw + btnGap), by, contentRect.left + i * (bw + btnGap) + bw, by + actionBarH }; };

    const bool arrows = bw >= 88.0f;   // a narrow window has room for the word only
    drawButton("fm_upload", btnRect(0), arrows ? "Upload \xE2\x86\x92" : "Upload", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
               [this]() { sendPaneFile(0); }, ui::FontRole::Small);

    drawButton("fm_download", btnRect(1), arrows ? "← Download" : "Download", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
               [this]() { sendPaneFile(1); }, ui::FontRole::Small);

    drawButton("fm_newdir", btnRect(2), "New folder", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
               [this]() { openFileBrowserModal(activeFilePane_, 0); }, ui::FontRole::Small);
    drawButton("fm_rename", btnRect(3), "Rename", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
               [this]() { openFileBrowserModal(activeFilePane_, 1); }, ui::FontRole::Small);
    drawButton("fm_delete", btnRect(4), "Delete", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_DANGER_TEXT, 8.0f,
               [this]() { openFileBrowserModal(activeFilePane_, 2); }, ui::FontRole::Small, COL_DANGER_TEXT);
}

void AppUi::drawRunTaskModal(float width, float height, float modalProgress) {
    if (!showRunTaskModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_runtask_scrim", [this]() {
        showRunTaskModal_ = false;
        focusedField_ = FocusedField::None;
    }, false });

    float mw = std::min(500.0f, width - 24.0f);
    float mh = 280.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };
    clickRegions_.push_back({ modal, "modal_runtask_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one
    drawCardSurface(modal, 18.0f, 1.0f);

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 22.0f;

    drawText("Run program", { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_runtask_close", closeBtn, kCross, COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f, [this]() {
        showRunTaskModal_ = false;
        focusedField_ = FocusedField::None;
    }, ui::FontRole::Heading);
    my += 34.0f;

    drawText("Starts a program on the remote desk. You need permission to control it.",
             { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 26.0f;

    drawText("Command line", { mx, my, mrx, my + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 18.0f;
    drawTextField("field_runtask_cmd", FocusedField::RunTaskCommand, { mx, my, mrx, my + 34.0f },
                  runTaskCommandInput_, "e.g. notepad.exe C:\\notes.txt", false);
    my += 44.0f;

    drawText("Working directory (optional)", { mx, my, mrx, my + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 18.0f;
    drawTextField("field_runtask_dir", FocusedField::RunTaskWorkingDir, { mx, my, mrx, my + 34.0f },
                  runTaskWorkingDirInput_, "e.g. C:\\Users", false);
    my += 50.0f;

    float btnW = 130.0f;
    float btnH = 34.0f;
    drawButton("modal_runtask_cancel", { mrx - btnW * 2.0f - 10.0f, my, mrx - btnW - 10.0f, my + btnH }, "Cancel",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   showRunTaskModal_ = false;
                   focusedField_ = FocusedField::None;
               }, ui::FontRole::Small);
    drawButton("modal_runtask_run", { mrx - btnW, my, mrx, my + btnH }, "Run",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
               [this]() { submitRunTask(); }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawFileBrowserActionModal(float width, float height, float modalProgress) {
    const bool anyOpen = showFileBrowserNewDirModal_ || showFileBrowserRenameModal_ || showFileBrowserDeleteModal_;
    if (!anyOpen && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_fileaction_scrim", [this]() {
        closeFileBrowserModal();
    }, false });

    const int kind = fileBrowserModalKind_;
    const bool isDelete = (kind == 2);
    const bool local = (fileBrowserModalPane_ == 0);

    float mw = std::min(460.0f, width - 24.0f);
    float mh = isDelete ? 210.0f : 232.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };
    clickRegions_.push_back({ modal, "modal_fileaction_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one
    drawCardSurface(modal, 18.0f, 1.0f);

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 22.0f;

    const char* title = (kind == 0) ? "New folder" : (kind == 1 ? "Rename" : "Delete");
    drawText(title, { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_fileaction_close", closeBtn, kCross, COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f,
               [this]() { closeFileBrowserModal(); }, ui::FontRole::Heading);
    my += 36.0f;

    const std::string where = local ? "this desk" : "the remote desk";
    if (kind == 0) {
        const std::string& dir = local ? localFilePane_.currentPath : remoteFilePane_.currentPath;
        drawText("Create in " + dir, { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        my += 24.0f;
        drawTextField("field_fileaction_newdir", FocusedField::FileBrowserNewDir, { mx, my, mrx, my + 34.0f },
                      fileBrowserNewDirName_, "Folder name", false);
        my += 54.0f;
    } else if (kind == 1) {
        drawText("Rename \"" + fileBrowserModalTargetName_ + "\" on " + where, { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        my += 24.0f;
        drawTextField("field_fileaction_rename", FocusedField::FileBrowserRename, { mx, my, mrx, my + 34.0f },
                      fileBrowserRenameName_, "New name", false);
        my += 54.0f;
    } else {
        drawText("Permanently delete \"" + fileBrowserModalTargetName_ + "\" from " + where + "?",
                 { mx, my, mrx, my + 22.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        my += 26.0f;
        drawText("This cannot be undone. A folder is deleted with everything inside it.",
                 { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        my += 40.0f;
    }

    float btnW = 130.0f;
    float btnH = 34.0f;
    drawButton("modal_fileaction_cancel", { mrx - btnW * 2.0f - 10.0f, my, mrx - btnW - 10.0f, my + btnH }, "Cancel",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() { closeFileBrowserModal(); },
               ui::FontRole::Small);
    drawButton("modal_fileaction_confirm", { mrx - btnW, my, mrx, my + btnH }, isDelete ? "Delete" : (kind == 1 ? "Rename" : "Create"),
               isDelete ? COL_DANGER : COL_PRIMARY_ACCENT, isDelete ? COL_DANGER_HV : COL_PRIMARY_ACCENT_HV,
               COL_TEXT_ON_ACCENT, 8.0f, [this]() { submitFileBrowserModal(); }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawUpdateRequiredModal(float width, float height, float modalProgress) {
    if (!showUpdateRequiredModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.45f * alpha));

    float mw = std::min(520.0f, width - 24.0f);
    float mh = isDownloadingUpdate_ ? 360.0f : 330.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardShadow(modal, 24.0f, 1.5f * alpha);
    drawCardSurface(modal, 20.0f, 1.0f);

    float mx = modal.left + 32.0f;
    float mrx = modal.right - 32.0f;
    float my = modal.top + 28.0f;

    // Warning Badge & Heading
    if (showPeerMismatchModal_) {
        UiRect badgeRect = { mx, my, mx + 160.0f, my + 24.0f };
        fillRoundRect(badgeRect, 6.0f, withAlpha(COL_WARNING, 0.14f));
        drawText("Version mismatch", badgeRect, ui::FontRole::Small, COL_WARNING, ui::HAlign::Center);
        my += 34.0f;

        drawText("The other desk has a newer version", { mx, my, mrx, my + 30.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        my += 34.0f;

        std::string verText = "It runs v" + peerMismatchHostVer_ + ". You have v" + peerMismatchViewerVer_ + ".";
        drawText(verText, { mx, my, mrx, my + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        my += 28.0f;
    } else {
        UiRect badgeRect = { mx, my, mx + 160.0f, my + 24.0f };
        fillRoundRect(badgeRect, 6.0f, withAlpha(COL_DANGER, 0.12f));
        drawText("Update required", badgeRect, ui::FontRole::Small, COL_DANGER_TEXT, ui::HAlign::Center);
        my += 34.0f;

        drawText("Update CppDesk to continue", { mx, my, mrx, my + 30.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        my += 34.0f;

        std::string latestVerClean = latestUpdateInfo_.latestVersion;
        if (!latestVerClean.empty() && (latestVerClean[0] == 'v' || latestVerClean[0] == 'V')) {
            latestVerClean = latestVerClean.substr(1);
        }
        std::string verText = "Version " + latestVerClean + " is available. You have v" + std::string(CPP_DESK_VERSION) + ".";
        drawText(verText, { mx, my, mrx, my + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        my += 28.0f;
    }

    // Description text box
    UiRect infoBox = { mx, my, mrx, my + (isDownloadingUpdate_ ? 60.0f : 88.0f) };
    fillRoundRect(infoBox, 10.0f, COL_BG_SUBTLE);
    strokeRoundRect(infoBox, 10.0f, COL_BORDER);

    std::string descText = showPeerMismatchModal_
        ? "You can continue. Update to v" + peerMismatchHostVer_ + " so every feature works on both desks."
        : "This update fixes an important problem.\n\nYou can't use CppDesk on this PC until you update.";
    drawText(descText, { infoBox.left + 14.0f, infoBox.top + 8.0f, infoBox.right - 14.0f, infoBox.bottom - 8.0f },
             ui::FontRole::Small, COL_TEXT_SECONDARY);
    my = infoBox.bottom + 16.0f;

    // Live Download Progress Bar and telemetry if downloading
    if (isDownloadingUpdate_) {
        UiRect progTrack = { mx, my, mrx, my + 10.0f };
        fillRoundRect(progTrack, 5.0f, COL_STAGE_BG);
        strokeRoundRect(progTrack, 5.0f, COL_BORDER, 1.0f);

        float progFrac = std::clamp(updateDownloadProgress_, 0.0f, 1.0f);
        if (progFrac > 0.005f) {
            UiRect progFill = { progTrack.left, progTrack.top, progTrack.left + progTrack.width() * progFrac, progTrack.bottom };
            fillRoundRect(progFill, 5.0f, COL_PRIMARY_ACCENT);
        }
        my += 16.0f;

        char statBuf[160];
        if (updateTotalBytes_ > 0) {
            double mbDone = static_cast<double>(updateDownloadedBytes_) / (1024.0 * 1024.0);
            double mbTot  = static_cast<double>(updateTotalBytes_) / (1024.0 * 1024.0);
            double mbSpd  = updateSpeedBps_ / (1024.0 * 1024.0);
            std::snprintf(statBuf, sizeof(statBuf), "%.1f / %.1f MB (%.2f MB/s)  •  %s",
                          mbDone, mbTot, mbSpd, updateStatusMsg_.c_str());
        } else {
            std::snprintf(statBuf, sizeof(statBuf), "%s", updateStatusMsg_.c_str());
        }
        drawText(statBuf, { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        my += 26.0f;
    } else {
        my += 10.0f;
    }

    // Action buttons
    float btnW = (mrx - mx - 14.0f) * 0.5f;

    UiRect leftBtn = { mx, my, mx + btnW, my + 40.0f };
    if (showPeerMismatchModal_) {
        drawButton("update_modal_dismiss", leftBtn, "Dismiss",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 9.0f, [this]() {
                       showUpdateRequiredModal_ = false;
                       showPeerMismatchModal_ = false;
                       shell_->invalidate();
                   }, ui::FontRole::Small);
    } else {
        drawButton("update_modal_exit", leftBtn, "Exit CppDesk",
                   COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY, 9.0f, [this]() {
                       shell_->quitApp();
                   }, ui::FontRole::Small, COL_TEXT_ON_ACCENT);
    }

    UiRect dlBtn = { leftBtn.right + 14.0f, my, mrx, my + 40.0f };
    std::string dlBtnLabel = isDownloadingUpdate_
        ? ("Downloading " + std::to_string(static_cast<int>(updateDownloadProgress_ * 100.0f)) + "%")
        : (shell_->has(ui::Capability::AutoUpdate) ? "Download and update" : "View release");

    drawButton("update_modal_download", dlBtn, dlBtnLabel,
               isDownloadingUpdate_ ? COL_SEC_BTN_BG : COL_PRIMARY_ACCENT,
               isDownloadingUpdate_ ? COL_SEC_BTN_BG : COL_PRIMARY_ACCENT_HV,
               isDownloadingUpdate_ ? COL_TEXT_MUTED : COL_TEXT_ON_ACCENT,
               9.0f, [this]() { startUpdate(); }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawRebootConfirmModal(float width, float height, float modalProgress) {
    if (!showRebootConfirmModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // Scrim click closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_reboot_scrim", [this]() {
        showRebootConfirmModal_ = false;
    }, false });

    float mw = std::min(480.0f, width - 24.0f);
    float mh = 250.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_reboot_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 18.0f, 1.0f);

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 22.0f;

    drawText(rebootIsEmergency_ ? "Force restart the remote desk" : "Restart the remote desk",
             { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_reboot_close", closeBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f,
               [this]() { showRebootConfirmModal_ = false; }, ui::FontRole::Heading);
    my += 34.0f;

    drawText(rebootIsEmergency_
                 ? "The remote desk restarts immediately and unsaved work is lost.\nCppDesk won't reconnect by itself."
                 : "The remote desk restarts. CppDesk reconnects without a password\nonce Windows is running again.",
             { mx, my, mrx, my + 44.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 52.0f;

    // Safe mode toggle (only for graceful Reboot & Reconnect)
    if (!rebootIsEmergency_) {
        UiRect toggleR = { mx, my, mrx, my + 26.0f };
        drawToggleSwitch("modal_reboot_safemode", toggleR, rebootSafeModeChoice_,
                         "Start in Safe Mode with Networking", [this]() {
                             rebootSafeModeChoice_ = !rebootSafeModeChoice_;
                         });
    }
    my += 40.0f;

    // Action buttons
    float btnW = 140.0f;
    float btnH = 34.0f;
    UiRect cancelBtn = { mrx - btnW * 2.0f - 10.0f, my, mrx - btnW - 10.0f, my + btnH };
    UiRect rebootBtn = { mrx - btnW, my, mrx, my + btnH };

    drawButton("modal_reboot_cancel", cancelBtn, "Cancel",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
               [this]() { showRebootConfirmModal_ = false; }, ui::FontRole::Small);

    drawButton("modal_reboot_confirm", rebootBtn,
               rebootIsEmergency_ ? "Force restart" : "Restart",
               rebootIsEmergency_ ? COL_DANGER : COL_PRIMARY_ACCENT,
               rebootIsEmergency_ ? COL_DANGER_HV : COL_PRIMARY_ACCENT_HV,
               COL_TEXT_ON_ACCENT, 8.0f,
               [this]() {
                   showRebootConfirmModal_ = false;
                   if (rebootIsEmergency_) {
                       network_.sendSystemAction(SystemActionType::EmergencyReboot);
                       showToast("Force restart sent", true);
                   } else if (network_.requestRemoteReboot(rebootSafeModeChoice_, 5)) {
                       showToast("Restart requested. CppDesk will reconnect when it's back online.");
                   } else {
                       showToast("Couldn't request a restart", true);
                   }
               }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawHwAccelRestartModal(float width, float height, float modalProgress) {
    if (!showHwAccelRestartModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // Scrim click closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_hwaccel_scrim", [this]() {
        showHwAccelRestartModal_ = false;
        showToast("Setting saved. Restart CppDesk to apply it.");
    }, false });

    float mw = std::min(490.0f, width - 24.0f);
    float mh = 220.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_hwaccel_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 18.0f, 1.0f);

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 22.0f;

    drawText("Restart CppDesk", { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_hwaccel_close", closeBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f,
               [this]() {
                   showHwAccelRestartModal_ = false;
                   showToast("Setting saved. Restart CppDesk to apply it.");
               }, ui::FontRole::Heading);
    my += 34.0f;

    std::string promptMsg = pendingHwAccelChoice_
        ? "Hardware acceleration will turn on when CppDesk restarts."
        : "Hardware acceleration will turn off when CppDesk restarts.";

    drawText(promptMsg + "\nRestart now?",
             { mx, my, mrx, my + 54.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 66.0f;

    // Action buttons
    float btnW = 135.0f;
    float btnH = 34.0f;
    UiRect laterBtn = { mrx - btnW * 2.0f - 10.0f, my, mrx - btnW - 10.0f, my + btnH };
    UiRect nowBtn   = { mrx - btnW, my, mrx, my + btnH };

    drawButton("modal_hwaccel_later", laterBtn, "Later",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
               [this]() {
                   showHwAccelRestartModal_ = false;
                   showToast("Setting saved. Restart CppDesk to apply it.");
               }, ui::FontRole::Small);

    drawButton("modal_hwaccel_now", nowBtn, "Restart now",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
               [this]() {
                   showHwAccelRestartModal_ = false;
                   shell_->relaunchApp();
               }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawAppIcon(const UiRect& r) {
    ensureAppIconImage();
    if (appIconBitmap_.valid()) {
        canvas_->drawImage(appIconBitmap_, { r.left, r.top, r.right, r.bottom }, 1.0f);
    } else {
        fillRoundRect(r, 10.0f, COL_PRIMARY_ACCENT);
        drawText("CD", r, ui::FontRole::Subheading, COL_TEXT_ON_ACCENT, ui::HAlign::Center);
    }
}

// ---------------- The welcome card and the guided tour ----------------

bool AppUi::sessionRunning() const {
    return network_.viewerStats().state != ViewerConnectionState::Disconnected || sessionTabs_.tabCount() > 0 || fleet_.size() > 0 || someoneOnThisDesk();
}

bool AppUi::answerNeeded() const {
    return !autoConnectTarget_.empty() || showUpdateRequiredModal_ || showLinkConnectModal_ || showPairOfferModal_ || showTotpModal_ ||
           network_.pendingIncomingRequest().active;
}

bool AppUi::guideMustWait() const { return sessionRunning() || answerNeeded(); }

bool AppUi::homeFree() const {
    return activeTab_ == ActiveTab::Dashboard && !anyModalActive() && !showFileDrawer_ && !homeGridSelect_ &&
           !homeMenu_ && !homeMore_ && !userMenu_ && !deskPopover_;
}

bool AppUi::homeIdle() const { return homeFree() && !guideMustWait(); }

void AppUi::showWelcome() {
    showWelcome_ = true;
    shell_->invalidate();
}

void AppUi::answerWelcome(bool tour) {
    showWelcome_ = false;
    changeSettings([](AppSettings& s) { s.welcomeSeen = true; });
    if (tour) startTour();
    shell_->invalidate();
}

void AppUi::startTour() {
    if (tourStep_ >= 0 || guideMustWait()) return;
    tourReturn_ = { activeTab_, settingsBack_, settingsPage_, focusedField_, settingsScrollOffset_, sideScroll_, showFileDrawer_, homeGridSelect_, panelOpen_ };
    if (panelOpen_) closePanel();
    showFileDrawer_ = homeGridSelect_ = false;
    focusedField_ = FocusedField::None;
    tourW_ = 0.0f;
    helpPlace_ = nullptr;
    goToTourStep(0);
}

void AppUi::goToTourStep(int step) {
    if (step < 0) return;
    if (helpPlace_ || step >= static_cast<int>(tourSteps().size())) {
        endTour();
        return;
    }
    tourBefore_ = tourStep_;
    tourPosBefore_ = tourPos_;
    tourStep_ = tourDrawn_ = step;
    tourStepT_ = tourStepVel_ = 0.0f;
    const TourStep& s = tourSteps()[static_cast<size_t>(step)];
    tourSample_ = s.tab == ActiveTab::RemoteSession;
    switchTab(tourSample_ ? ActiveTab::Dashboard : s.tab);
    sessMore_ = s.regions.front() == "sess_more";   // that step explains the open menu
    widgetAnims_["side_page"].toggleT = tourSample_ ? 0.0f : theme::sidebarWidth;   // no slide: the opening goes where things are
    if (s.tab == ActiveTab::Settings) {
        openSettingsPage(s.page);
        settingsJump_ = s.page == SettingsPage::Access ? "Incoming connections" : "Picture";   // the group it explains
    }
    sideScroll_ = 1.0e6f;   // the tools are the last rows of the sidebar
    shell_->invalidate();
}

void AppUi::endTour() {
    if (tourStep_ < 0) return;
    tourStep_ = -1;
    shell_->invalidate();
    if (helpPlace_) {   // the person goes on from there
        if (tourSample_) tourSample_ = sessMore_ = false;
        return;
    }
    tourSample_ = sessMore_ = false;
    settingsJump_.clear();
    switchTab(tourReturn_.tab);
    openSettingsPage(tourReturn_.page);
    settingsBack_ = tourReturn_.settingsBack;
    settingsMaxScroll_ = settingsScrollOffset_ = settingsScrollTarget_ = tourReturn_.settingsScroll;   // the limit was the last step's page's
    sideScroll_ = tourReturn_.sideScroll;
    showFileDrawer_ = tourReturn_.drawer;
    homeGridSelect_ = tourReturn_.gridSelect;
    if (tourReturn_.panelOpen && !panelOpen_) togglePanel();
    focusedField_ = tourReturn_.focus;
}

UiRect AppUi::tourTarget() const {
    if (tourStep_ < 0) return {};
    std::optional<UiRect> lit;
    auto add = [&](const UiRect& r) {
        if (r.width() < 1.0f || r.height() < 1.0f || r.right <= 0.0f || r.bottom <= 0.0f) return;   // folded away or scrolled out
        lit = lit ? UiRect{ std::min(lit->left, r.left), std::min(lit->top, r.top), std::max(lit->right, r.right), std::max(lit->bottom, r.bottom) } : r;
    };
    for (const std::string& id : helpPlace_ ? helpPlace_->regions : tourSteps()[static_cast<size_t>(tourStep_)].regions) {
        if (id == "home_list") add(homeListRect_);
        if (id == "stage") add(stageRect_);
        for (const ClickRegion& c : clickRegions_) if (c.id == id) add(c.rect);
    }
    if (!lit) return {};
    const UiRect r = lit->inflate(6.0f, 4.0f);
    const float right = helpPlace_ && helpPlace_->group == ai::kDeskpal ? frameWidth_ : contentWidth();
    return { std::max(r.left, 0.0f), std::max(r.top, 0.0f), std::min(r.right, right), std::min(r.bottom, frameHeight_) };
}

// The real session bar over a drawing of somebody's desktop
void AppUi::drawTourSample(const UiRect& bounds) {
    ViewerSessionStats stats;
    stats.state = ViewerConnectionState::Connected;
    stats.remoteHostname = "Sample computer";
    stats.fps = 30.0f;
    stats.monitorCount = 2;   // the menu shows its row for them
    drawSessionBar({ bounds.left, bounds.top, bounds.right, bounds.top + theme::barHeight }, stats);
    stageRect_ = { bounds.left, bounds.top + theme::barHeight, bounds.right, bounds.bottom };
    fillRoundRect(stageRect_, 0.0f, COL_STAGE_BG);

    // Drawn on a screen of 160 by 90
    const float s = std::min(stageRect_.width() / 160.0f, stageRect_.height() / 90.0f);
    const float ox = stageRect_.centerX() - 80.0f * s, oy = stageRect_.centerY() - 45.0f * s;
    auto box = [&](float x, float y, float w, float h, float r, ui::Color c) { fillRoundRect({ ox + x * s, oy + y * s, ox + (x + w) * s, oy + (y + h) * s }, r * s, c); };
    const ui::Color paper = rgba(255, 255, 255), line = rgba(214, 219, 228), frame = rgba(236, 239, 244), accent = rgba(74, 124, 201);
    box(0, 0, 160, 90, 0, rgba(58, 92, 138));
    for (int i = 0; i < 3; ++i) box(5, 6.0f + 12.0f * i, 7, 7, 1.2f, i == 1 ? rgba(240, 196, 92) : rgba(226, 233, 243));   // icons
    box(24, 9, 76, 56, 1.6f, frame);   // a document
    box(24, 14, 76, 51, 1.6f, paper);
    box(30, 20, 30, 3, 0.6f, accent);
    for (int i = 0; i < 7; ++i) box(30, 28.0f + 5.0f * i, i % 3 == 2 ? 42.0f : 62.0f, 1.8f, 0.6f, line);
    box(88, 30, 56, 44, 1.6f, frame);   // a chart in front of it
    box(88, 35, 56, 39, 1.6f, paper);
    for (int i = 0; i < 5; ++i) box(95.0f + 9.0f * i, 66.0f - 5.0f * (i + 1), 5, 5.0f * (i + 1), 0.6f, i == 4 ? accent : line);
    box(0, 83, 160, 7, 0, rgba(30, 41, 59));   // the taskbar
    for (int i = 0; i < 4; ++i) box(6.0f + 7.5f * i, 84.5f, 4, 4, 0.8f, i == 0 ? accent : rgba(148, 163, 184));
}

// The app stays in view, dimmed around the part a step explains; the opening and the box glide there on one spring
void AppUi::drawTour(float width, float height) {
    const bool live = tourStep_ >= 0;
    if (live) {
        const UiRect lit = tourTarget();
        const bool none = lit.width() < 1.0f;
        if (helpPlace_) helpHow_ = (tourSample_ ? "Connect first. " : "") + helpPlace_->how + (none ? " Not available right now." : "");
        const float boxH = 104.0f + canvas_->measureTextBlock(helpPlace_ ? helpHow_ : tourSteps()[static_cast<size_t>(tourStep_)].text, ui::FontRole::Tooltip, kTourBoxW - 36.0f).y;
        const float gap = 12.0f, edge = 12.0f, under = helpPlace_ ? 44.0f : gap;   // room for the pointer and its tag
        float x = (width - kTourBoxW) * 0.5f, y = (height - boxH) * 0.5f;
        if (!none) {
            // Beside a tall thing, under or over a wide one; inside only what fills the window
            const float midX = lit.centerX() - kTourBoxW * 0.5f, midY = lit.centerY() - boxH * 0.5f;
            const std::array<ui::Point, 4> spots = { { { lit.right + gap, midY }, { lit.left - gap - kTourBoxW, midY }, { midX, lit.bottom + under }, { midX, lit.top - gap - boxH } } };
            const std::array<bool, 4> fits = { spots[0].x + kTourBoxW <= width - edge, spots[1].x >= edge, spots[2].y + boxH <= height - edge, spots[3].y >= edge };
            const bool beside = lit.width() < kTourBoxW && lit.height() > 60.0f;
            x = midX;
            y = lit.bottom - boxH - 2.0f * gap;
            for (size_t i : beside ? std::array<size_t, 4>{ 0, 1, 2, 3 } : std::array<size_t, 4>{ 2, 3, 0, 1 }) {
                if (!fits[i]) continue;
                x = spots[i].x;
                y = spots[i].y;
                break;
            }
        }
        x = std::max(edge, std::min(x, width - kTourBoxW - edge));
        y = std::max(edge, std::min(y, height - boxH - edge));
        const float cx = x + kTourBoxW * 0.5f, cy = y + boxH * 0.5f;   // nothing to light: the opening closes behind the box
        const TourPlace to = { none ? cx : lit.left, none ? cy : lit.top, none ? cx : lit.right, none ? cy : lit.bottom, x, y, boxH };
        const bool jump = g_reduceMotion || tourW_ != width || tourH_ != height;   // a resized window takes it along
        tourW_ = width;
        tourH_ = height;
        for (size_t i = 0; i < to.size(); ++i)
            if (UiPlatform::stepMotion(tourPos_[i], tourVel_[i], to[i], theme::motion::panel.omega, theme::motion::panel.zeta, lastDt_, 0.1f, jump)) inlineAnimActive_ = true;
        auto cover = [this](const UiRect& r) { clickRegions_.push_back({ r, "tour_scrim", []() {}, false }); };
        if (helpPlace_ && !tourSample_ && !none) {   // all but the lit control: the person clicks that
            cover({ 0.0f, 0.0f, width, lit.top });
            cover({ 0.0f, lit.bottom, width, height });
            cover({ 0.0f, lit.top, lit.left, lit.bottom });
            cover({ lit.right, lit.top, width, lit.bottom });
            cover(tourBox(tourPos_));
        } else {
            cover({ 0.0f, 0.0f, width, height });
        }
    }

    const float alpha = std::clamp(tourAnimT_, 0.0f, 1.0f), t = std::clamp(tourStepT_, 0.0f, 1.0f);
    auto dimAround = [&](const UiRect& o, float a) {
        ui::Path p;
        p.moveTo(0.0f, 0.0f);
        p.lineTo(width, 0.0f);
        p.lineTo(width, height);
        p.lineTo(0.0f, height);
        p.close();
        const float r = std::min({ 12.0f, o.width() * 0.5f, o.height() * 0.5f });
        if (r > 0.5f) {   // drawn the other way round, so it is a hole in every canvas
            p.moveTo(o.left + r, o.top);
            p.arcTo(o.left, o.top + r, r, false, false);
            p.lineTo(o.left, o.bottom - r);
            p.arcTo(o.left + r, o.bottom, r, false, false);
            p.lineTo(o.right - r, o.bottom);
            p.arcTo(o.right, o.bottom - r, r, false, false);
            p.lineTo(o.right, o.top + r);
            p.arcTo(o.right - r, o.top, r, false, false);
            p.close();
        }
        canvas_->fillPath(p, rgba(0, 0, 0, 0.55f * a));
    };
    if (g_reduceMotion && tourBefore_ >= 0 && t < 1.0f) {   // nothing moves: the old place fades into the new one
        dimAround(tourOpening(tourPosBefore_), alpha * (1.0f - t));
        dimAround(tourOpening(tourPos_), alpha * t);
        drawTourBox(tourBox(tourPosBefore_), tourBefore_, alpha * (1.0f - t), 1.0f, false);
        drawTourBox(tourBox(tourPos_), tourDrawn_, alpha * t, 1.0f, live);
    } else {
        dimAround(tourOpening(tourPos_), alpha);
        drawTourBox(tourBox(tourPos_), tourDrawn_, alpha, t, live);
    }
    if (const UiRect o = tourOpening(tourPos_); helpPlace_ && o.width() > 1.0f) {
        const std::string tag = "Choose this";
        const float tagW = 28.0f + std::ceil(canvas_->measureTextWidth(tag, ui::FontRole::Small));
        canvas_->pushOpacity(alpha);
        drawPointerTag(std::min(o.left + std::min(o.width() * 0.5f, 40.0f), width - tagW - 4.0f), std::min(o.bottom - 6.0f, height - 40.0f), tag, 1.0f);
        canvas_->popOpacity();
    }
}

void AppUi::drawTourBox(const UiRect& box, int step, float alpha, float wordsAlpha, bool live) {
    const TourStep& s = tourSteps()[static_cast<size_t>(step)];
    const int count = static_cast<int>(tourSteps().size());
    const size_t regions = clickRegions_.size();
    canvas_->pushOpacity(alpha);
    drawCardSurface(box, 14.0f, 1.0f);
    const float x = box.left + 18.0f, rx = box.right - 18.0f, by = box.bottom - 46.0f;
    canvas_->pushOpacity(wordsAlpha);
    drawText(helpPlace_ ? helpPlace_->title : s.title, { x, box.top + 14.0f, rx, box.top + 36.0f }, ui::FontRole::Subheading, COL_TEXT_PRIMARY);
    drawText(helpPlace_ ? helpHow_ : s.text, { x, box.top + 40.0f, rx, by - 12.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
    canvas_->popOpacity();
    if (!helpPlace_) drawText(std::to_string(step + 1) + " of " + std::to_string(count), { x, by, x + 70.0f, by + 30.0f }, ui::FontRole::Small, COL_TEXT_MUTED);
    const bool last = helpPlace_ || step + 1 == count;
    float right = rx;
    auto place = [&](float w) {
        const UiRect r = { right - w, by, right, by + 30.0f };
        right = r.left - 8.0f;
        return r;
    };
    drawButton("tour_next", place(60.0f), last ? "Done" : "Next", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f,
               [this]() { goToTourStep(tourStep_ + 1); }, ui::FontRole::Small);
    if (step > 0) drawButton("tour_back", place(56.0f), "Back", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() { goToTourStep(tourStep_ - 1); }, ui::FontRole::Small);
    if (!last) drawButton("tour_skip", place(50.0f), "Skip", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 7.0f, [this]() { endTour(); }, ui::FontRole::Small);
    canvas_->popOpacity();
    if (!live) clickRegions_.erase(clickRegions_.begin() + static_cast<std::ptrdiff_t>(regions), clickRegions_.end());   // fading away
}

void AppUi::drawWelcomeCard(float width, float height, float progress) {
    const float alpha = std::clamp(progress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    const float mw = 400.0f, mh = 244.0f;
    const UiRect card = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };
    if (showWelcome_) clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "tour_scrim", []() {}, false });

    const float scale = g_reduceMotion ? 1.0f : 0.96f + 0.04f * progress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, card.centerX(), card.centerY()));
    canvas_->pushOpacity(alpha);   // the card and its words fade as one
    drawCardSurface(card, 18.0f, 1.0f);

    const float mx = card.left + 28.0f, mrx = card.right - 28.0f;
    float my = card.top + 28.0f;
    drawAppIcon({ card.centerX() - 28.0f, my, card.centerX() + 28.0f, my + 56.0f });
    my += 72.0f;
    drawText("Welcome to CppDesk", { mx, my, mrx, my + 28.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY, ui::HAlign::Center);
    my += 32.0f;
    drawText("Want a quick tour? It takes about a minute.", { mx, my, mrx, my + 22.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY, ui::HAlign::Center);
    my += 48.0f;
    const float btnW = (mrx - mx - 12.0f) * 0.5f;
    const size_t regions = clickRegions_.size();
    drawButton("tour_welcome_skip", { mx, my, mx + btnW, my + 36.0f }, "Skip", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
               [this]() { answerWelcome(false); }, ui::FontRole::Small);
    drawButton("tour_welcome_start", { mrx - btnW, my, mrx, my + 36.0f }, "Take the tour", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
               [this]() { answerWelcome(true); }, ui::FontRole::Small);
    if (!showWelcome_) clickRegions_.erase(clickRegions_.begin() + static_cast<std::ptrdiff_t>(regions), clickRegions_.end());   // fading away

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::openRecordingPlayer(const std::string& filePath) {
    if (!recordingPlayer_) {
        recordingPlayer_ = std::make_unique<SessionRecordingPlayer>();
        recordingPlayer_->setOnFrameReady([this]() {
            shell_->invalidate();
        });
    }

    if (!filePath.empty()) {
        if (!recordingPlayer_->open(filePath)) {
            showToast("Couldn't open the recording", true);
        }
    }
    trimInFrame_ = 0;
    trimOutFrame_ = 0;
    hasTrimIn_ = false;
    hasTrimOut_ = false;
    showRecordingPlayer_ = true;
    if (focusedField_ != FocusedField::RemoteCanvas) focusedField_ = FocusedField::None;   // its keys are not for a box behind it
    shell_->invalidate();
}

void AppUi::closeRecordingPlayer() {
    showRecordingPlayer_ = false;
    if (recordingPlayer_) {
        recordingPlayer_->pause();
    }
    shell_->invalidate();
}

void AppUi::drawRecordingPlayerModal(float width, float height, float modalProgress) {
    if (!showRecordingPlayer_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // Scrim click closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "player_scrim", [this]() {
        closeRecordingPlayer();
    }, false });

    float mw = std::min(860.0f, width - 32.0f);
    float mh = std::min(640.0f, height - 32.0f);
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "player_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 18.0f, 1.0f);

    float mx = modal.left + 24.0f;
    float mrx = modal.right - 24.0f;
    float my = modal.top + 20.0f;

    // Header bar
    drawText("Recordings", { mx, my, mrx - 120.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    // "Open\xE2\x80\xA6" button
    UiRect openBtnRect = { mrx - 110.0f, my, mrx - 40.0f, my + 28.0f };
    drawButton("player_open_btn", openBtnRect, "Open\xE2\x80\xA6",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
               [this]() {
                   shell_->chooseOpenFile("Open a recording", "AVI recordings", "*.avi",
                                          [this](std::optional<std::string> path) {
                                              if (path) openRecordingPlayer(*path);
                                          });
               }, ui::FontRole::Small);

    // Close button
    UiRect closeBtn = { mrx - 30.0f, my, mrx, my + 28.0f };
    drawButton("player_modal_close", closeBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
               [this]() { closeRecordingPlayer(); }, ui::FontRole::Heading);

    my += 34.0f;

    // Subtitle / filename badge
    std::string subtitle;
    if (recordingPlayer_ && recordingPlayer_->isOpen()) {
        std::string fname = std::filesystem::path(recordingPlayer_->filePath()).filename().string();
        subtitle = fname + " (" + std::to_string(recordingPlayer_->frameWidth()) + "x" +
                   std::to_string(recordingPlayer_->frameHeight()) + " @ " +
                   std::to_string(recordingPlayer_->fps()) + " fps)";
    } else {
        subtitle = "Open a recording (.avi) to play it here.";
    }
    drawText(subtitle, { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 24.0f;

    // Viewport canvas
    float bottomReserved = 110.0f;
    UiRect viewport = { mx, my, mrx, modal.bottom - bottomReserved };
    fillRoundRect(viewport, 8.0f, rgba(12, 14, 18, 0.95f * alpha));
    strokeRoundRect(viewport, 8.0f, COL_BORDER, 1.0f);

    // Frame presentation
    if (recordingPlayer_ && recordingPlayer_->isOpen()) {
        if (!drawingAgain_ && recordingPlayer_->hasNewFrame()) {
            std::vector<uint8_t> frameBgra;
            int fw = 0, fh = 0;
            recordingPlayer_->copyCurrentFrameBgra(frameBgra, fw, fh);
            recordingPlayer_->clearNewFrameFlag();

            if (!frameBgra.empty() && fw > 0 && fh > 0) {
                if (!recordingPlayerBitmap_.valid() || recordingPlayerBitmapW_ != fw || recordingPlayerBitmapH_ != fh) {
                    releaseImage(recordingPlayerBitmap_);
                    recordingPlayerBitmap_ = canvas_->createImage(fw, fh);
                    if (recordingPlayerBitmap_.valid()) {
                        recordingPlayerBitmapW_ = fw;
                        recordingPlayerBitmapH_ = fh;
                    }
                }
                if (recordingPlayerBitmap_.valid()) {
                    canvas_->updateImage(recordingPlayerBitmap_, frameBgra.data(), fw * 4,
                                         ui::Rect{0.0f, 0.0f, static_cast<float>(fw), static_cast<float>(fh)});
                }
            }
        }

        if (recordingPlayerBitmap_.valid() && recordingPlayerBitmapW_ > 0 && recordingPlayerBitmapH_ > 0) {
            float vW = viewport.width() - 8.0f;
            float vH = viewport.height() - 8.0f;
            float aspect = static_cast<float>(recordingPlayerBitmapW_) / static_cast<float>(recordingPlayerBitmapH_);
            float fitW = vW;
            float fitH = vW / aspect;
            if (fitH > vH) {
                fitH = vH;
                fitW = vH * aspect;
            }
            UiRect fitRect = {
                viewport.centerX() - fitW * 0.5f,
                viewport.centerY() - fitH * 0.5f,
                viewport.centerX() + fitW * 0.5f,
                viewport.centerY() + fitH * 0.5f
            };
            canvas_->drawImage(recordingPlayerBitmap_, fitRect, 1.0f);
        }
    } else {
        drawText("Open a recording to play it or save a clip.",
                 viewport, ui::FontRole::Body, rgba(174, 174, 180, alpha),
                 ui::HAlign::Center, ui::VAlign::Center);
    }

    // Timeline Scrubber Bar
    float scrubY = viewport.bottom + 8.0f;
    playerScrubberTrackRect_ = { mx, scrubY + 4.0f, mrx, scrubY + 12.0f };
    fillRoundRect(playerScrubberTrackRect_, 4.0f, COL_BG_SUBTLE);
    strokeRoundRect(playerScrubberTrackRect_, 4.0f, COL_BORDER, 1.0f);

    uint32_t totFrames = (recordingPlayer_ && recordingPlayer_->isOpen()) ? recordingPlayer_->totalFrames() : 0;
    uint32_t curFrame = (recordingPlayer_ && recordingPlayer_->isOpen()) ? recordingPlayer_->currentFrameIndex() : 0;

    if (totFrames > 1) {
        // Trim selection highlight
        if (hasTrimIn_ || hasTrimOut_) {
            uint32_t tIn = hasTrimIn_ ? trimInFrame_ : 0;
            uint32_t tOut = hasTrimOut_ ? trimOutFrame_ : (totFrames - 1);
            float xIn = playerScrubberTrackRect_.left + (static_cast<float>(tIn) / (totFrames - 1)) * playerScrubberTrackRect_.width();
            float xOut = playerScrubberTrackRect_.left + (static_cast<float>(tOut) / (totFrames - 1)) * playerScrubberTrackRect_.width();
            UiRect trimR = { xIn, playerScrubberTrackRect_.top - 3.0f, xOut, playerScrubberTrackRect_.bottom + 3.0f };
            fillRoundRect(trimR, 3.0f, withAlpha(COL_PRIMARY_ACCENT, 0.45f));
        }

        // Progress fill
        float frac = static_cast<float>(curFrame) / (totFrames - 1);
        frac = std::clamp(frac, 0.0f, 1.0f);
        float thumbX = playerScrubberTrackRect_.left + frac * playerScrubberTrackRect_.width();
        UiRect progR = { playerScrubberTrackRect_.left, playerScrubberTrackRect_.top, thumbX, playerScrubberTrackRect_.bottom };
        fillRoundRect(progR, 4.0f, COL_PRIMARY_ACCENT);

        // Thumb handle
        UiRect thumbRect = { thumbX - 6.0f, scrubY + 2.0f, thumbX + 6.0f, scrubY + 14.0f };
        fillRoundRect(thumbRect, 6.0f, ui::Color{1.0f, 1.0f, 1.0f, 1.0f});
        strokeRoundRect(thumbRect, 6.0f, COL_PRIMARY_ACCENT, 1.5f);
    }

    // Scrubber click region
    clickRegions_.push_back({
        { playerScrubberTrackRect_.left - 8.0f, scrubY - 4.0f, playerScrubberTrackRect_.right + 8.0f, scrubY + 20.0f },
        "player_scrubber_track",
        [this]() {
            if (recordingPlayer_ && recordingPlayer_->isOpen() && recordingPlayer_->totalFrames() > 1) {
                draggingPlayerScrubber_ = true;
                shell_->setMouseCapture(true);
                float trackW = playerScrubberTrackRect_.width();
                if (trackW > 1.0f) {
                    float frac = std::clamp((mouseX_ - playerScrubberTrackRect_.left) / trackW, 0.0f, 1.0f);
                    uint32_t targetFrame = static_cast<uint32_t>(frac * (recordingPlayer_->totalFrames() - 1));
                    recordingPlayer_->seekToFrame(targetFrame);
                    shell_->invalidate();
                }
            }
        },
        false
    });

    // Time & Frame Counter Text
    float timeY = scrubY + 18.0f;
    if (totFrames > 0) {
        uint64_t curSec = recordingPlayer_->currentTimestampUs() / 1000000ULL;
        uint64_t durSec = recordingPlayer_->durationUs() / 1000000ULL;
        char timeBuf[128];
        std::snprintf(timeBuf, sizeof(timeBuf),
                      "%02llu:%02llu / %02llu:%02llu   •   Frame %u / %u",
                      static_cast<unsigned long long>(curSec / 60),
                      static_cast<unsigned long long>(curSec % 60),
                      static_cast<unsigned long long>(durSec / 60),
                      static_cast<unsigned long long>(durSec % 60),
                      curFrame + 1, totFrames);
        drawText(timeBuf, { mx, timeY, mrx, timeY + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    } else {
        drawText("00:00 / 00:00, frame 0 / 0", { mx, timeY, mrx, timeY + 16.0f }, ui::FontRole::Small, COL_TEXT_MUTED);
    }

    // Transport Controls Bar
    float ctlY = timeY + 22.0f;
    float btnH = 30.0f;
    float cx = mx;

    // Step Prev |<
    UiRect prevBtn = { cx, ctlY, cx + 36.0f, ctlY + btnH };
    drawButton("player_step_prev", prevBtn, "",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (recordingPlayer_) recordingPlayer_->stepFrame(-1);
               }, ui::FontRole::Small);
    drawIcon(UiIcon::StepBack, prevBtn.centerX(), prevBtn.centerY(), COL_TEXT_PRIMARY);
    cx = prevBtn.right + 6.0f;

    // Play/Pause Toggle
    bool playing = (recordingPlayer_ && recordingPlayer_->isPlaying());
    UiRect playBtn = { cx, ctlY, cx + 44.0f, ctlY + btnH };
    drawButton("player_play_toggle", playBtn, "",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 6.0f,
               [this]() {
                   if (recordingPlayer_) recordingPlayer_->togglePlayPause();
               }, ui::FontRole::Small);
    drawIcon(playing ? UiIcon::Pause : UiIcon::Play, playBtn.centerX(), playBtn.centerY(), COL_TEXT_ON_ACCENT);
    cx = playBtn.right + 6.0f;

    // Step Next >|
    UiRect nextBtn = { cx, ctlY, cx + 36.0f, ctlY + btnH };
    drawButton("player_step_next", nextBtn, "",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (recordingPlayer_) recordingPlayer_->stepFrame(+1);
               }, ui::FontRole::Small);
    drawIcon(UiIcon::StepForward, nextBtn.centerX(), nextBtn.centerY(), COL_TEXT_PRIMARY);
    cx = nextBtn.right + 14.0f;

    // Speed chips: 0.5x, 1x, 2x, 4x
    float curSpd = recordingPlayer_ ? recordingPlayer_->speed() : 1.0f;
    auto drawSpeedChip = [this, &cx, ctlY, btnH, curSpd](const std::string& id, const std::string& label, float spd) {
        bool active = (std::abs(curSpd - spd) < 0.05f);
        UiRect r = { cx, ctlY, cx + 42.0f, ctlY + btnH };
        drawButton(id, r, label,
                   active ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   active ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   active ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   6.0f,
                   [this, spd]() {
                       if (recordingPlayer_) recordingPlayer_->setSpeed(spd);
                   }, ui::FontRole::Small);
        cx = r.right + 6.0f;
    };

    drawSpeedChip("player_spd_05", "0.5x", 0.5f);
    drawSpeedChip("player_spd_10", "1x", 1.0f);
    drawSpeedChip("player_spd_20", "2x", 2.0f);
    drawSpeedChip("player_spd_40", "4x", 4.0f);
    cx += 8.0f;

    // Mark In
    UiRect markInBtn = { cx, ctlY, cx + 52.0f, ctlY + btnH };
    drawButton("player_mark_in", markInBtn, "Start",
               hasTrimIn_ ? withAlpha(COL_PRIMARY_ACCENT, 0.35f) : COL_SEC_BTN_BG,
               COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (recordingPlayer_ && recordingPlayer_->isOpen()) {
                       trimInFrame_ = recordingPlayer_->currentFrameIndex();
                       hasTrimIn_ = true;
                       if (hasTrimOut_ && trimInFrame_ > trimOutFrame_) trimOutFrame_ = trimInFrame_;
                       showToast("Clip starts at frame " + std::to_string(trimInFrame_ + 1));
                   }
               }, ui::FontRole::Small);
    cx = markInBtn.right + 6.0f;

    // Mark Out
    UiRect markOutBtn = { cx, ctlY, cx + 54.0f, ctlY + btnH };
    drawButton("player_mark_out", markOutBtn, "End",
               hasTrimOut_ ? withAlpha(COL_PRIMARY_ACCENT, 0.35f) : COL_SEC_BTN_BG,
               COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (recordingPlayer_ && recordingPlayer_->isOpen()) {
                       trimOutFrame_ = recordingPlayer_->currentFrameIndex();
                       hasTrimOut_ = true;
                       if (hasTrimIn_ && trimOutFrame_ < trimInFrame_) trimInFrame_ = trimOutFrame_;
                       showToast("Clip ends at frame " + std::to_string(trimOutFrame_ + 1));
                   }
               }, ui::FontRole::Small);
    cx = markOutBtn.right + 6.0f;

    // Reset Trim
    if (hasTrimIn_ || hasTrimOut_) {
        UiRect resetTrimBtn = { cx, ctlY, cx + 48.0f, ctlY + btnH };
        drawButton("player_mark_reset", resetTrimBtn, "Reset",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 6.0f,
                   [this]() {
                       hasTrimIn_ = false;
                       hasTrimOut_ = false;
                       trimInFrame_ = 0;
                       trimOutFrame_ = 0;
                       showToast("Clip range reset");
                   }, ui::FontRole::Small);
        cx = resetTrimBtn.right + 6.0f;
    }

    // Right-aligned Export action buttons: Snapshot & Trim Clip
    float rx = mrx;
    UiRect trimBtn = { rx - 80.0f, ctlY, rx, ctlY + btnH };
    drawButton("player_trim_export", trimBtn, "Save clip",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 6.0f,
               [this]() {
                   if (!recordingPlayer_ || !recordingPlayer_->isOpen() || recordingPlayer_->totalFrames() == 0) {
                       showToast("Open a recording first", true);
                       return;
                   }
                   const std::string outPath = newReceivedFile("Clip", ".avi").string();
                   uint32_t sF = hasTrimIn_ ? trimInFrame_ : 0;
                   uint32_t eF = hasTrimOut_ ? trimOutFrame_ : (recordingPlayer_->totalFrames() - 1);
                   if (recordingPlayer_->trimClip(outPath, sF, eF)) {
                       std::string fname = std::filesystem::path(outPath).filename().string();
                       showToast("Clip saved: " + fname, false, 6000);
                       toastAction_ = { "Open folder", [this, dir = std::filesystem::absolute(outPath).parent_path()]() { shell_->openFolder(dir); } };
                   } else {
                       showToast("Couldn't save the clip", true);
                   }
               }, ui::FontRole::Small);
    rx = trimBtn.left - 8.0f;

    UiRect snapBtn = { rx - 76.0f, ctlY, rx, ctlY + btnH };
    drawButton("player_snapshot", snapBtn, "Snapshot",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (!recordingPlayer_ || !recordingPlayer_->isOpen()) {
                       showToast("Open a recording first", true);
                       return;
                   }
#if defined(_WIN32)
                   const char* snapExt = ".png";
#else
                   const char* snapExt = ".bmp";
#endif
                   const std::string outPath = newReceivedFile("Snapshot", snapExt).string();
                   if (recordingPlayer_->exportSnapshot(outPath)) {
                       std::string fname = std::filesystem::path(outPath).filename().string();
                       showToast("Snapshot saved: " + fname, false, 6000);
                       toastAction_ = { "Open folder", [this, dir = std::filesystem::absolute(outPath).parent_path()]() { shell_->openFolder(dir); } };
                   } else {
                       showToast("Couldn't save the snapshot", true);
                   }
               }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::renderQrCodeDirect2D(
    const UiRect& rect,
    const std::vector<uint8_t>& matrix,
    int matrixSize,
    float alpha)
{
    if (!canvas_ || alpha <= 0.01f) return;

    fillRoundRect(rect, 8.0f, withAlpha(rgba(255, 255, 255), alpha));
    strokeRoundRect(rect, 8.0f, withAlpha(COL_BORDER, alpha), 1.0f);

    if (matrix.empty() || matrixSize <= 0) return;

    float pad = 8.0f;
    float availW = rect.width() - pad * 2.0f;
    float availH = rect.height() - pad * 2.0f;
    if (availW <= 0.0f || availH <= 0.0f) return;

    float moduleSize = std::floor(std::min(availW, availH) / static_cast<float>(matrixSize));
    if (moduleSize < 1.0f) moduleSize = 1.0f;

    float qrTotal = moduleSize * static_cast<float>(matrixSize);
    float startX = rect.left + (rect.width() - qrTotal) * 0.5f;
    float startY = rect.top + (rect.height() - qrTotal) * 0.5f;

    brushColor_ = withAlpha(rgba(18, 18, 18), alpha);

    for (int y = 0; y < matrixSize; ++y) {
        for (int x = 0; x < matrixSize; ++x) {
            if (matrix[static_cast<size_t>(y * matrixSize + x)] != 0) {
                ui::Rect modRect = ui::Rect{startX + static_cast<float>(x) * moduleSize, startY + static_cast<float>(y) * moduleSize, startX + static_cast<float>(x + 1) * moduleSize, startY + static_cast<float>(y + 1) * moduleSize};
                canvas_->fillRect(modRect, brushColor_);
            }
        }
    }
}

void AppUi::updateTotpQrMatrix() {
    const auto& s = identity_.settings();
    std::string secret = s.totpSecret;
    if (secret.empty()) {
        secret = identity_.totpManager().getSecretBase32();
        if (secret.empty()) {
            identity_.totpManager().generateNewSecret();
            secret = identity_.totpManager().getSecretBase32();
            AppSettings ns = s;
            ns.totpSecret = secret;
            identity_.updateSettings(ns);
        }
    } else {
        identity_.totpManager().setSecret(secret, (s.totpAlgorithm == "SHA256") ? TotpAlgorithm::Sha256 : TotpAlgorithm::Sha1);
    }
    std::string uri = identity_.totpManager().buildOtpAuthUri(identity_.deskId(), "CppDesk");
    QrMatrix qr = QrMatrix::generate(uri);
    totpQrMatrix_ = qr.modules();
    totpQrMatrixSize_ = qr.size();
}

void AppUi::submitTotpCode() {
    if (totpSent_) return;   // the sixth digit sent it, and Enter often follows
    if (totpModalInput_.size() == 6) {
        totpSent_ = true;
        totpModalError_.clear();
        network_.submitViewerTotpCode(totpModalInput_);
    } else if (!totpModalInput_.empty() || totpModalError_.empty()) {   // an empty box after a wrong code: that message stays
        totpModalError_ = "Enter all 6 digits.";
    }
}

void AppUi::drawTotpChallengeModal(float clientW, float clientH) {
    if (!showTotpModal_ && totpModalAnimT_ <= 0.004f) return;

    float alpha = std::clamp(totpModalAnimT_, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, clientW, clientH }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    // Scrim click cancels TOTP and closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, clientW, clientH }, "modal_totp_scrim", [this]() {
        network_.cancelViewerTotp();
        showTotpModal_ = false;
    }, false });

    float mw = 440.0f;
    float mh = 208.0f;
    UiRect modal = { (clientW - mw) * 0.5f, (clientH - mh) * 0.5f, (clientW + mw) * 0.5f, (clientH + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_totp_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * totpModalAnimT_;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardShadow(modal, 24.0f, 1.4f * alpha);
    drawCardSurface(modal, 20.0f, 1.0f);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_totp_close", closeBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f, [this]() {
                   network_.cancelViewerTotp();
                   showTotpModal_ = false;
               }, ui::FontRole::Heading);

    drawText("Enter the verification code", { mx, my, mrx - 30.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    my += 28.0f;

    drawText("Enter the 6-digit code from your authenticator app.", { mx, my, mrx, my + 20.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 28.0f;

    UiRect codeField = { mx, my, mrx, my + 36.0f };
    drawTextField("field_totp_modal_code", FocusedField::TotpModalCode, codeField,
                  totpModalInput_, "000000", false);
    my += 42.0f;

    if (!totpModalError_.empty()) {
        drawText(totpModalError_, { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_DANGER_TEXT, ui::HAlign::Center);
    }
    my += 20.0f;

    float btnW = (mrx - mx - 12.0f) * 0.5f;
    UiRect cancelBtn = { mx, my, mx + btnW, my + 36.0f };
    drawButton("modal_totp_cancel", cancelBtn, "Cancel",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   network_.cancelViewerTotp();
                   showTotpModal_ = false;
               }, ui::FontRole::Small);

    UiRect verifyBtn = { cancelBtn.right + 12.0f, my, mrx, my + 36.0f };
    drawButton("modal_totp_submit", verifyBtn, "Connect",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() { submitTotpCode(); }, ui::FontRole::Small);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::triggerUpdateCheck(bool manual) {
    if (isCheckingUpdates_) return;
    isCheckingUpdates_ = true;
    updateStatusText_ = "Checking for updates...";
    if (manual) {
        showToast("Checking for updates...");
    }

    shell_->checkForUpdates(manual);
}

void AppUi::drawWhiteboardOverlay(const UiRect& canvasRect) {
    if (canvasRect.width() <= 1.0f || canvasRect.height() <= 1.0f) return;

    auto strokes = network_.whiteboardManager().snapshotStrokes();
    for (const auto& s : strokes) {
        if (s.points.size() < 2 && s.tool != WhiteboardTool::LaserPointer) continue;

        float alpha = ((s.argbColor >> 24) & 0xFF) / 255.0f;
        if (s.tool == WhiteboardTool::Highlighter) {
            alpha = 0.35f;
        }
        ui::Color col = rgba(
            (s.argbColor >> 16) & 0xFF,
            (s.argbColor >> 8) & 0xFF,
            s.argbColor & 0xFF,
            alpha
        );
        brushColor_ = col;

        float strokeThick = (s.tool == WhiteboardTool::Highlighter) ? (s.thickness * 2.5f) : s.thickness;

        if (s.tool == WhiteboardTool::Arrow && s.points.size() >= 2) {
            const auto& p0 = s.points.front();
            const auto& p1 = s.points.back();
            float x0 = canvasRect.left + p0.x * canvasRect.width();
            float y0 = canvasRect.top + p0.y * canvasRect.height();
            float x1 = canvasRect.left + p1.x * canvasRect.width();
            float y1 = canvasRect.top + p1.y * canvasRect.height();

            canvas_->drawLine((ui::Point{x0, y0}).x, (ui::Point{x0, y0}).y, (ui::Point{x1, y1}).x, (ui::Point{x1, y1}).y, brushColor_, strokeThick);

            float dx = x1 - x0;
            float dy = y1 - y0;
            float len = std::sqrt(dx * dx + dy * dy);
            if (len > 4.0f) {
                float angle = std::atan2(dy, dx);
                constexpr float headAngle = 0.45f;
                float headLen = std::min(18.0f, len * 0.35f);
                float a1x = x1 - headLen * std::cos(angle - headAngle);
                float a1y = y1 - headLen * std::sin(angle - headAngle);
                float a2x = x1 - headLen * std::cos(angle + headAngle);
                float a2y = y1 - headLen * std::sin(angle + headAngle);
                canvas_->drawLine((ui::Point{x1, y1}).x, (ui::Point{x1, y1}).y, (ui::Point{a1x, a1y}).x, (ui::Point{a1x, a1y}).y, brushColor_, strokeThick);
                canvas_->drawLine((ui::Point{x1, y1}).x, (ui::Point{x1, y1}).y, (ui::Point{a2x, a2y}).x, (ui::Point{a2x, a2y}).y, brushColor_, strokeThick);
            }
        } else if (s.points.size() >= 2) {
            for (size_t i = 1; i < s.points.size(); ++i) {
                const auto& pt0 = s.points[i - 1];
                const auto& pt1 = s.points[i];
                float x0 = canvasRect.left + pt0.x * canvasRect.width();
                float y0 = canvasRect.top + pt0.y * canvasRect.height();
                float x1 = canvasRect.left + pt1.x * canvasRect.width();
                float y1 = canvasRect.top + pt1.y * canvasRect.height();
                canvas_->drawLine((ui::Point{x0, y0}).x, (ui::Point{x0, y0}).y, (ui::Point{x1, y1}).x, (ui::Point{x1, y1}).y, brushColor_, strokeThick);
            }
        }
    }

    // Laser pointer glowing dot
    float lx = -1.0f, ly = -1.0f, lalpha = 0.0f;
    if (network_.whiteboardManager().getLaserPointer(lx, ly, lalpha)) {
        float lpx = canvasRect.left + lx * canvasRect.width();
        float lpy = canvasRect.top + ly * canvasRect.height();
        brushColor_ = rgba(255, 59, 48, 0.28f * lalpha);
        canvas_->fillEllipse((ui::Point{lpx, lpy}).x, (ui::Point{lpx, lpy}).y, 14.0f, 14.0f, brushColor_);
        brushColor_ = rgba(255, 59, 48, 0.95f * lalpha);
        canvas_->fillEllipse((ui::Point{lpx, lpy}).x, (ui::Point{lpx, lpy}).y, 5.5f, 5.5f, brushColor_);
        brushColor_ = rgba(255, 255, 255, 0.98f * lalpha);
        canvas_->fillEllipse((ui::Point{lpx, lpy}).x, (ui::Point{lpx, lpy}).y, 2.2f, 2.2f, brushColor_);
    }

    if (!whiteboardActive_) return;

    // Floating Whiteboard Toolbar Palette at bottom of canvas
    float palW = 460.0f;
    float palH = 42.0f;
    float palLeft = canvasRect.centerX() - palW * 0.5f;
    float palTop = canvasRect.bottom - palH - 16.0f - 76.0f * std::clamp(rewindScrubberAnimT_, 0.0f, 1.0f);   // above the rewind bar
    float palRight = palLeft + palW;
    float palBottom = palTop + palH;
    UiRect palRect = { palLeft, palTop, palRight, palBottom };

    drawCardShadow(palRect, 21.0f, 0.95f);
    fillRoundRect(palRect, 21.0f, withAlpha(COL_BG_CARD, 0.96f));
    strokeRoundRect(palRect, 21.0f, withAlpha(COL_BORDER_FOCUS, 0.40f), 1.2f);
    clickRegions_.push_back({ palRect, "wb_palette_bg", []() {}, false });

    float curX = palLeft + 12.0f;

    auto addToolBtn = [&](const std::string& id, const std::string& label, WhiteboardTool tool) {
        bool isSel = (whiteboardTool_ == tool);
        UiRect tr = { curX, palTop + 6.0f, curX + 52.0f, palBottom - 6.0f };
        drawButton(id, tr, label,
                   isSel ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   isSel ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   isSel ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   8.0f, [this, tool]() {
                       whiteboardTool_ = tool;
                       network_.whiteboardManager().setActiveTool(tool);
                   }, ui::FontRole::Small);
        curX = tr.right + 5.0f;
    };

    addToolBtn("wb_tool_pen", "Pen", WhiteboardTool::Pen);
    addToolBtn("wb_tool_high", "Marker", WhiteboardTool::Highlighter);
    addToolBtn("wb_tool_arrow", "Arrow", WhiteboardTool::Arrow);
    addToolBtn("wb_tool_laser", "Laser", WhiteboardTool::LaserPointer);

    // Clear All button
    UiRect clearBtn = { curX, palTop + 6.0f, curX + 48.0f, palBottom - 6.0f };
    drawButton("wb_clear_btn", clearBtn, "Clear",
               COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   network_.whiteboardManager().clearAllStrokes();
                   network_.sendWhiteboardClear();
                   showToast("Whiteboard cleared");
               }, ui::FontRole::Small, COL_TEXT_ON_ACCENT);
    curX = clearBtn.right + 10.0f;

    // Vertical separator
    fillRoundRect({ curX, palTop + 10.0f, curX + 1.0f, palBottom - 10.0f }, 0.5f, COL_BORDER);
    curX += 8.0f;

    // Color Swatches: Red, Green, Blue, Yellow, White
    struct ColorSwatch { uint32_t argb; const char* id; };
    ColorSwatch swatches[] = {
        { 0xFFFF3B30, "wb_col_red" },
        { 0xFF34C759, "wb_col_green" },
        { 0xFF007AFF, "wb_col_blue" },
        { 0xFFFFCC00, "wb_col_yellow" },
        { 0xFFFFFFFF, "wb_col_white" }
    };

    for (const auto& sw : swatches) {
        bool isSel = (whiteboardColor_ == sw.argb);
        UiRect cr = { curX, palTop + 11.0f, curX + 20.0f, palBottom - 11.0f };
        ui::Color c = rgba(
            (sw.argb >> 16) & 0xFF,
            (sw.argb >> 8) & 0xFF,
            sw.argb & 0xFF
        );
        fillRoundRect(cr, 10.0f, c);
        if (isSel) {
            strokeRoundRect(cr.inflate(2.0f, 2.0f), 12.0f, COL_PRIMARY_ACCENT, 2.0f);
        } else {
            strokeRoundRect(cr, 10.0f, rgba(0, 0, 0, 0.25f), 1.0f);
        }
        clickRegions_.push_back({ cr, sw.id, [this, argb = sw.argb]() {
            whiteboardColor_ = argb;
            network_.whiteboardManager().setActiveColor(argb);
        }, false });
        curX = cr.right + 6.0f;
    }

    curX += 4.0f;

    // Close whiteboard palette
    UiRect closePalBtn = { curX, palTop + 6.0f, palRight - 8.0f, palBottom - 6.0f };
    drawButton("wb_close_palette", closePalBtn, kCross,
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_SECONDARY,
               8.0f, [this]() {
                   whiteboardActive_ = false;
                   showToast("Whiteboard closed");
               }, ui::FontRole::BodyBold);
}

bool frameRateLow(float fps, uint8_t chosen) { return fps < static_cast<float>(chosen) * 25.0f / 30.0f; }

std::string formatElapsed(uint64_t ms) {
    const unsigned long long sec = ms / 1000;
    char buf[40];
    if (sec >= 3600) std::snprintf(buf, sizeof(buf), "%llu:%02llu:%02llu", sec / 3600, sec / 60 % 60, sec % 60);
    else std::snprintf(buf, sizeof(buf), "%llu:%02llu", sec / 60, sec % 60);
    return buf;
}

void AppUi::drawPerformanceHud(const UiRect& stageRect, float alpha) {
    if (hudAnimT_ <= 0.01f || alpha <= 0.01f) return;
    const float t = std::clamp(hudAnimT_, 0.0f, 1.0f) * std::clamp(alpha, 0.0f, 1.0f);
    const ViewerSessionStats stats = network_.viewerStats();

    const UiRect card = { stageRect.right - 264.0f, stageRect.top + 14.0f, stageRect.right - 14.0f, stageRect.top + 227.0f };
    const float s = 0.96f + 0.04f * t;
    canvas_->setTransform(ui::Transform2D::scale(s, s, card.right, card.top));
    canvas_->pushOpacity(t);
    fillRoundRect(card, 12.0f, COL_HUD_BG);

    const float x = card.left + 16.0f, rx = card.right - 16.0f;
    float y = card.top + 12.0f;
    drawText("Statistics", { x, y, rx - 30.0f, y + 20.0f }, ui::FontRole::BodyBold, COL_HUD_TEXT);
    drawButton("hud_close_btn", { rx - 16.0f, y - 2.0f, rx + 8.0f, y + 22.0f }, kCross, ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_HUD_TEXT, 0.14f), COL_HUD_TEXT_SECONDARY,
               6.0f, [this]() { showPerformanceHud_ = false; }, ui::FontRole::Small);
    y += 28.0f;

    // A value keeps the quiet colour while it is fine, and stands out when it hurts
    auto row = [&](const char* label, const std::string& value, bool bad = false) {
        drawText(label, { x, y, x + 90.0f, y + 20.0f }, ui::FontRole::Small, COL_HUD_TEXT_MUTED);
        drawText(value, { x + 70.0f, y, rx, y + 20.0f }, ui::FontRole::Small, bad ? COL_HUD_TEXT_ACCENT : COL_HUD_TEXT, ui::HAlign::Trailing);
        y += 21.0f;
    };
    char buf[96];
    const SessionTab* tab = sessionTabs_.activeTab();
    row("Connected", tab && stats.state == ViewerConnectionState::Connected && tab->connectedSinceTickMs != 0
                         ? formatElapsed(shell_->nowMs() - tab->connectedSinceTickMs) : "-");
    std::snprintf(buf, sizeof(buf), "%.0f of %u FPS", stats.fps, static_cast<unsigned>(stats.targetFps));
    row("Frame rate", buf, stats.frameWidth > 0 && frameRateLow(stats.fps, stats.targetFps));
    std::snprintf(buf, sizeof(buf), "%d x %d", stats.frameWidth, stats.frameHeight);
    row("Picture", buf);
    std::snprintf(buf, sizeof(buf), "%u ms", stats.rttMs);
    row("Latency", buf, stats.rttMs >= 85);
    std::snprintf(buf, sizeof(buf), "%.1f / %.1f / %.1f ms", stats.captureLatencyMs, stats.encodeLatencyMs, stats.decodeLatencyMs);
    row("Processing", buf);
    std::snprintf(buf, sizeof(buf), "%.0f kbps, %.1f:1", stats.kbps,
                  (std::isfinite(stats.compressionRatio) && stats.compressionRatio > 0.1f) ? stats.compressionRatio : 1.0f);
    row("Data", buf);

    const UiRect graph = { x, y + 6.0f, rx, y + 34.0f };
    if (stats.rttHistory.size() >= 2) {
        drawSparkline(graph, stats.rttHistory.data(), stats.rttHistory.size(), 120.0f, COL_PRIMARY_ACCENT, 1.0f);
    } else {
        drawText("Measuring latency\xE2\x80\xA6", graph, ui::FontRole::Small, COL_HUD_TEXT_MUTED, ui::HAlign::Center);
    }
    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawToastBanner(float width, float height, float toastProgress) {
    if (toastText_.empty() || toastProgress <= 0.01f) {
        return;
    }
    float alpha = std::clamp(toastProgress, 0.0f, 1.0f);
    const float actionW = toastActionWidth();
    float hiBw = std::max(220.0f, std::min(640.0f + actionW, width - 40.0f));
    float bw = std::min(std::max(toastWidth_, 220.0f), hiBw);
    float bh = 40.0f;
    float slideY = (1.0f - toastProgress) * 26.0f;
    float cx = width * 0.5f, lift = 0.0f;
    if (drawerAnimT_ > 0.004f) {   // beside the open drawer, not on its message field
        const float drawerW = drawerShown(width), beside = width - drawerW - 14.0f;
        if (bw + 24.0f > beside) lift = 52.0f * drawerAnimT_;   // no room there: above its input row
        else cx = std::min(width, beside + (drawerW + 24.0f) * (1.0f - drawerAnimT_)) * 0.5f;
    }
    UiRect r = UiRect{ cx - bw * 0.5f, height - bh - 22.0f - lift, cx + bw * 0.5f, height - 22.0f - lift }.offset(0.0f, slideY);
    if (shell_->nowMs() <= toastExpireTick_) clickRegions_.push_back({ r, "toast", [this]() { if (!toastAction_ || toastAction_->label != "Undo") toastExpireTick_ = 0; }, false });   // a click closes it, but an Undo is not lost

    canvas_->pushOpacity(alpha);
    drawCardShadow(r, bh * 0.5f, 1.2f);
    fillRoundRect(r, bh * 0.5f, COL_BG_CARD);
    strokeRoundRect(r, bh * 0.5f, COL_BORDER, 1.0f);
    // A tick for done, an exclamation mark for failed
    const float mx = r.left + 21.0f, my = r.centerY();
    canvas_->fillEllipse(mx, my, 8.0f, 8.0f, toastIsError_ ? COL_DANGER : COL_SUCCESS);
    if (toastIsError_) {
        fillRoundRect({ mx - 0.8f, my - 4.2f, mx + 0.8f, my + 1.2f }, 0.8f, COL_TEXT_ON_ACCENT);
        canvas_->fillEllipse(mx, my + 3.6f, 1.0f, 1.0f, COL_TEXT_ON_ACCENT);
    } else {
        drawIcon(UiIcon::Check, mx, my, COL_TEXT_ON_ACCENT, 0.72f);
    }
    drawText(toastText_, { r.left + 28.0f, r.top, r.right - 18.0f - actionW, r.bottom },
             ui::FontRole::BodyBold, COL_TEXT_PRIMARY, ui::HAlign::Center);
    if (toastAction_) {
        drawButton("toast_action", { r.right - 6.0f - actionW, r.top + 6.0f, r.right - 6.0f, r.bottom - 6.0f }, toastAction_->label,
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_ACCENT, 14.0f, [this, run = toastAction_->run]() {
                       toastAction_.reset();
                       toastExpireTick_ = 0;
                       run();
                       shell_->invalidate();
                   }, ui::FontRole::Small);
    }
    canvas_->popOpacity();
}

float AppUi::toastActionWidth() const {
    return toastAction_ ? std::max(76.0f, static_cast<float>(toastAction_->label.size()) * 7.6f + 24.0f) : 0.0f;
}

int AppUi::sliderPercent(const UiRect& track) const {
    return std::clamp(static_cast<int>((mouseX_ - track.left) / std::max(1.0f, track.width()) * 100.0f + 0.5f), 0, 100);
}

void AppUi::startVolumeDrag(std::function<void()> follow) {
    volumeDrag_ = std::move(follow);
    shell_->setMouseCapture(true);
    volumeDrag_();
}

void AppUi::endVolumeDrag() {
    volumeDrag_ = nullptr;
    if (defaultVolumeEdit_) changeSettings([this](AppSettings& ns) { ns.defaultAudioVolume = static_cast<uint8_t>(*defaultVolumeEdit_); });
    defaultVolumeEdit_.reset();
}

void AppUi::drawAudioVolumePopup(float anchorX, float anchorY) {
    if (audioPopAnimT_ <= 0.005f) return;
    const float t = std::clamp(audioPopAnimT_, 0.0f, 1.0f);
    const DipSize win = clientSizeDips();
    const bool muted = network_.isAudioMuted();
    const int vol = network_.audioVolume();
    const float w = 240.0f, h = 92.0f;
    const float left = std::clamp(anchorX - w * 0.5f, 12.0f, std::max(12.0f, win.width - w - 12.0f)), top = std::min(anchorY, win.height - h - 12.0f);
    const UiRect pop = { left, top, left + w, top + h };

    // Scrim/click outside to dismiss, plus popup-body absorb region so clicking padding does not dismiss
    if (showAudioVolumePopup_) {
        clickRegions_.push_back({ { 0.0f, 0.0f, win.width, win.height }, "audio_pop_scrim", [this]() { showAudioVolumePopup_ = false; }, false });
        clickRegions_.push_back({ pop, "audio_pop_body", []() {}, false });
    }
    const ui::Transform2D prev = canvas_->transform();
    const float s = 0.95f + 0.05f * t;
    canvas_->setTransform(ui::Transform2D::scale(s, s, std::clamp(anchorX, pop.left, pop.right), pop.top) * prev);
    canvas_->pushOpacity(t);
    drawCardShadow(pop, 12.0f, 1.2f);
    fillRoundRect(pop, 12.0f, COL_BG_CARD);
    strokeRoundRect(pop, 12.0f, COL_BORDER, 1.0f);

    const float x = pop.left + 16.0f, rx = pop.right - 16.0f, cy = pop.top + 32.0f;
    drawIcon(muted ? UiIcon::SoundOff : UiIcon::Sound, x + 8.0f, cy, COL_TEXT_SECONDARY);
    const UiRect track = { x + 32.0f, cy - 2.0f, rx - 50.0f, cy + 2.0f };
    const float at = track.left + track.width() * (muted ? 0.0f : static_cast<float>(vol) / 100.0f);
    fillRoundRect(track, 2.0f, COL_SEC_BTN_HV);
    fillRoundRect({ track.left, track.top, at, track.bottom }, 2.0f, COL_PRIMARY_ACCENT);
    canvas_->fillEllipse(at, cy + 1.0f, 8.5f, 8.5f, rgba(0, 0, 0, 0.16f));
    canvas_->fillEllipse(at, cy, 8.0f, 8.0f, rgba(255, 255, 255));
    drawText(muted ? "Off" : std::to_string(vol) + "%", { rx - 44.0f, cy - 10.0f, rx, cy + 10.0f }, ui::FontRole::Small, COL_TEXT_PRIMARY, ui::HAlign::Trailing);
    if (showAudioVolumePopup_) {
        clickRegions_.push_back({ track.inflate(8.0f, 12.0f), "audio_pop_slider", [this, track]() {
            startVolumeDrag([this, track]() {
                const int v = sliderPercent(track);
                network_.setAudioVolume(v);
                if (network_.isAudioMuted() && v > 0) network_.setAudioMuted(false);
            });
        }, false });
    }
    drawToggleSwitch("audio_pop_mute_btn", { x, pop.top + 54.0f, rx, pop.bottom - 10.0f }, muted, "Mute", [this, muted]() { network_.setAudioMuted(!muted); });
    canvas_->popOpacity();
    canvas_->setTransform(prev);
}

float AppUi::drawerShown(float width) const {   // 395 beside the panel too, where 48 percent would cut its words
    return std::min(drawerWidth_, std::max(width * 0.48f, std::min(395.0f, width - 28.0f)));
}

bool AppUi::anyModalActive(bool besidesPlayer) const {
    return modalAnimT_ > 0.004f || shortcutsModalAnimT_ > 0.004f || showHelp_ || helpAnimT_ > 0.004f || portForwardModalAnimT_ > 0.004f ||
           showAddressBookEditModal_ || addressBookModalAnimT_ > 0.004f || pairOfferModalAnimT_ > 0.004f || linkConnectModalAnimT_ > 0.004f ||
           totpModalAnimT_ > 0.004f || omnibarModalAnimT_ > 0.004f ||
           (!besidesPlayer && recordingPlayerModalAnimT_ > 0.004f) || updateModalAnimT_ > 0.004f ||
           rebootModalAnimT_ > 0.004f || hwAccelModalAnimT_ > 0.004f || showPeerMismatchModal_ ||
           runTaskModalAnimT_ > 0.004f || fileBrowserModalAnimT_ > 0.004f || aiSwitchAsk_.has_value() ||
           planWindowOpen() || showUpdateRequiredModal_ || guiding() || welcomeAnimT_ > 0.004f || tourAnimT_ > 0.004f;
}

bool AppUi::mapCanvasPointToNormalized(float x, float y, float& outNormX, float& outNormY) const {
    if (renderedCanvasRect_.width() <= 1.0f || renderedCanvasRect_.height() <= 1.0f) {
        return false;
    }
    if (!renderedCanvasRect_.contains(x, y)) {
        return false;
    }
    if (scaleMode_ == ScaleMode::FillAspect && stageRect_.width() > 1.0f && stageRect_.height() > 1.0f) {
        if (!stageRect_.contains(x, y)) {
            return false;
        }
    }

    if (anyModalActive() || sideOpen_ || sessMore_) {
        return false;
    }
    if (isFullscreen_ && floatingToolbarY_ > -50.0f) {
        float winW = clientSizeDips().width;
        float pillLeft = (winW * 0.5f) - islandHalfW_;
        float pillRight = (winW * 0.5f) + islandHalfW_;
        if (x >= pillLeft && x <= pillRight && y >= 0.0f && y <= (floatingToolbarY_ + 48.0f)) {
            return false;
        }
    }
    if (showDisplayMenu_ || showAdminMenu_ || showQualityMenu_ ||
        displayMenuAnimT_ > 0.005f || adminMenuAnimT_ > 0.005f || qualityMenuAnimT_ > 0.005f || audioPopAnimT_ > 0.005f) {
        return false;
    }

    if (drawerAnimT_ > 0.004f) {
        float w = contentWidth();
        float drawerW = drawerShown(w);
        if (x >= (w - drawerW - 14.0f)) {
            return false;
        }
    }

    outNormX = std::clamp((x - renderedCanvasRect_.left) / renderedCanvasRect_.width(), 0.0f, 1.0f);
    outNormY = std::clamp((y - renderedCanvasRect_.top) / renderedCanvasRect_.height(), 0.0f, 1.0f);
    return true;
}

std::string* AppUi::activeFocusedTextBuffer() {
    if (focusedField_ == FocusedField::RemoteId) return &remoteIdInput_;
    if (focusedField_ == FocusedField::RemotePassword) return &remotePasswordInput_;
    if (focusedField_ == FocusedField::LocalPassword) return &localPasswordEdit_;
    if (focusedField_ == FocusedField::RelayServer) return &relayServerEdit_;
    if (focusedField_ == FocusedField::RelayAuthKey) return &relayAuthKeyEdit_;
    if (focusedField_ == FocusedField::StunServer) return &stunServerEdit_;
    if (focusedField_ == FocusedField::ChatInput) return &chatInput_;
    if (focusedField_ == FocusedField::TerminalInput) return &terminalInputText_;
    if (focusedField_ == FocusedField::ForwardLocal) return &forwardLocalPortEdit_;
    if (focusedField_ == FocusedField::ForwardTarget) return &forwardTargetPortEdit_;
    if (focusedField_ == FocusedField::ForwardDesc) return &forwardDescEdit_;
    if (focusedField_ == FocusedField::EditAlias) return &editAliasInput_;
    if (focusedField_ == FocusedField::EditTag) return &editTagInput_;
    if (focusedField_ == FocusedField::EditNotes) return &editNotesInput_;
    if (focusedField_ == FocusedField::ClipboardSearch) return &clipSearchQuery_;
    if (focusedField_ == FocusedField::DisplayName) return &displayNameEdit_;
    if (focusedField_ == FocusedField::PrivacyBrand) return &privacyBrandEdit_;
    if (focusedField_ == FocusedField::PrivacyNotice) return &privacyNoticeEdit_;
    if (focusedField_ == FocusedField::TotpEnrollTestCode) return &totpEnrollCodeEdit_;
    if (focusedField_ == FocusedField::TotpModalCode) return &totpModalInput_;
    if (focusedField_ == FocusedField::SyncLocalPath) return &syncLocalPathEdit_;
    if (focusedField_ == FocusedField::SyncRemotePath) return &syncRemotePathEdit_;
    if (focusedField_ == FocusedField::ScratchpadText) return &scratchpadTextEdit_;
    if (focusedField_ == FocusedField::OmnibarInput) return &omnibarQuery_;
    if (focusedField_ == FocusedField::HelpSearch) return &helpQuery_;
    if (askTyping()) {   // only while the page is there to see
        AskTalk& t = panelTalk();
        if (focusedField_ == FocusedField::AiMark) return t.shot.mark ? &t.shot.mark->note : nullptr;
        return focusedField_ == FocusedField::AiQuestion ? &t.question : focusedField_ == FocusedField::AiMessage ? &t.message : &t.drafts[t.noteOf];
    }
    if (focusedField_ == FocusedField::PrivacyKeywords) return &privacyKeywordsEdit_;
    if (focusedField_ == FocusedField::ProcessSearch) return &processSearchQuery_;
    if (focusedField_ == FocusedField::RunTaskCommand) return &runTaskCommandInput_;
    if (focusedField_ == FocusedField::RunTaskWorkingDir) return &runTaskWorkingDirInput_;
    if (focusedField_ == FocusedField::FileBrowserLocalPath) return &fileBrowserInputLocalPath_;
    if (focusedField_ == FocusedField::FileBrowserRemotePath) return &fileBrowserInputRemotePath_;
    if (focusedField_ == FocusedField::FileBrowserNewDir) return &fileBrowserNewDirName_;
    if (focusedField_ == FocusedField::FileBrowserRename) return &fileBrowserRenameName_;
    return nullptr;
}

void AppUi::flushPendingMouseMove() {
    if (hasPendingMouseMove_) {
        hasPendingMouseMove_ = false;
        lastMouseSendTick_ = shell_->nowMs();
        if (remoteInputEnabled_ && activeTab_ == ActiveTab::RemoteSession) {
            network_.sendMouseMove(coalescedMouseNormX_, coalescedMouseNormY_);
        }
    }
}

void AppUi::onMouseMove(float x, float y) {
    mouseX_ = x;
    mouseY_ = y;
    mouseInsideClient_ = true;

    if (!trackingMouseLeave_) {
        shell_->trackMouseLeave();
        trackingMouseLeave_ = true;
    }

    if (askChoosing_) {
        askMove(x, y);
        return;
    }
    if (askPictureMove(x, y)) return;
    if (draggingPanelEdge_) {
        if (!mouseLeftDown_ || !shell_->isKeyDown(VK_LBUTTON)) {
            commitPanelDrag();
            shell_->setMouseCapture(false);
            shell_->invalidate();
        } else {
            const float maxW = std::min(560.0f, frameWidth_ * 0.48f);
            panelDragW_ = std::clamp(frameWidth_ - x, std::min(320.0f, maxW), maxW);
            shell_->invalidate();
            return;
        }
    }
    if (draggingSettingsScrollbar_) {
        if (!mouseLeftDown_ || !shell_->isKeyDown(VK_LBUTTON)) {
            draggingSettingsScrollbar_ = false;
            shell_->setMouseCapture(false);
            shell_->invalidate();
        } else if (activeTab_ == ActiveTab::Settings && settingsMaxScroll_ > 0.5f) {
            float thumbH = settingsScrollThumbRect_.height();
            float availTrack = std::max(1.0f, settingsScrollTrackRect_.height() - thumbH);
            float newThumbTop = std::clamp(y - settingsScrollbarGrabOffset_, settingsScrollTrackRect_.top, settingsScrollTrackRect_.bottom - thumbH);
            float frac = (newThumbTop - settingsScrollTrackRect_.top) / availTrack;
            settingsScrollTarget_ = frac * settingsMaxScroll_;
            settingsScrollOffset_ = settingsScrollTarget_;
            settingsScrollVel_ = 0.0f;
            shell_->invalidate();
            return;
        }
    }

    if (volumeDrag_) {
        if (!mouseLeftDown_ || !shell_->isKeyDown(VK_LBUTTON)) {
            endVolumeDrag();
            shell_->setMouseCapture(false);
            shell_->invalidate();
        } else {
            volumeDrag_();
            shell_->invalidate();
            return;
        }
    }

    if (draggingPlayerScrubber_) {
        if (!mouseLeftDown_ || !shell_->isKeyDown(VK_LBUTTON)) {
            draggingPlayerScrubber_ = false;
            shell_->setMouseCapture(false);
            shell_->invalidate();
        } else if (recordingPlayer_ && recordingPlayer_->isOpen() && recordingPlayer_->totalFrames() > 1) {
            float trackW = playerScrubberTrackRect_.width();
            if (trackW > 1.0f) {
                float frac = std::clamp((x - playerScrubberTrackRect_.left) / trackW, 0.0f, 1.0f);
                uint32_t targetFrame = static_cast<uint32_t>(frac * (recordingPlayer_->totalFrames() - 1));
                recordingPlayer_->seekToFrame(targetFrame);
                shell_->invalidate();
                return;
            }
        }
    }

    if (draggingRewindScrubber_) {
        if (!mouseLeftDown_ || !shell_->isKeyDown(VK_LBUTTON)) {
            draggingRewindScrubber_ = false;
            shell_->setMouseCapture(false);
            shell_->invalidate();
        } else {
            float trackW = rewindScrubberTrackRect_.width();
            if (trackW > 1.0f) {
                float frac = std::clamp((x - rewindScrubberTrackRect_.left) / trackW, 0.0f, 1.0f);
                rewindOffsetMs_ = static_cast<int64_t>((1.0f - frac) * 60000.0f);
                rewindFrozen_ = (rewindOffsetMs_ > 0);
                if (rewindFrozen_) {
                    uint64_t actualTs = 0;
                    rewindBuffer_.getFrameAtOffset(rewindOffsetMs_, rewindCachedFrameBgra_, rewindCachedW_, rewindCachedH_, actualTs);
                    ++rewindShown_;
                }
                shell_->invalidate();
                return;
            }
        }
    }

    std::string newHover;
    bool newIsText = false;
    for (auto it = clickRegions_.rbegin(); it != clickRegions_.rend(); ++it) {
        if (it->rect.contains(x, y)) {
            newHover = it->id;
            newIsText = it->isTextInput;
            break;
        }
    }

    bool hoverChanged = (newHover != hoveredWidgetId_) || (newIsText != hoveredIsTextInput_);
    hoveredWidgetId_ = newHover;
    hoveredIsTextInput_ = newIsText;

    if (activeTab_ == ActiveTab::RemoteSession && !showFileDrawer_ &&
        !network_.pendingIncomingRequest().active) {
        float nx = 0.0f, ny = 0.0f;
        if (mapCanvasPointToNormalized(x, y, nx, ny)) {
            if (AskTalk* t = sessionTalk()) t->lastMouseNorm = ui::Point{ nx, ny };
            if (whiteboardActive_) {
                if (mouseLeftDown_) {
                    network_.whiteboardManager().addStrokePoint(nx, ny);
                    if (whiteboardTool_ == WhiteboardTool::LaserPointer) {
                        network_.sendWhiteboardLaser(nx, ny);
                    }
                    shell_->invalidate();
                }
            } else if (remoteInputEnabled_) {
                coalescedMouseNormX_ = nx;
                coalescedMouseNormY_ = ny;
                hasPendingMouseMove_ = true;
                uint64_t now = shell_->nowMs();
                if (now - lastMouseSendTick_ >= 8) {
                    flushPendingMouseMove();
                }
            }
        }
    }

    if (hoverChanged) {
        shell_->invalidate();
    }
}

void AppUi::onMouseButton(MouseButtonId btn, bool isDown, float x, float y) {
    mouseX_ = x;
    mouseY_ = y;
    mouseInsideClient_ = true;

    if (askMouse(btn, isDown, x, y)) return;
    if (btn == MouseButtonId::Left && !isDown && draggingPanelEdge_) {
        mouseLeftDown_ = false;
        commitPanelDrag();
        shell_->setMouseCapture(false);
        shell_->invalidate();
        return;
    }
    if (btn == MouseButtonId::Left && isDown && panelOpen_ && !anyModalActive() && !askChoosing_ && !guiding()) {
        const auto edge = regionRect("deskpal_edge");
        if (edge && edge->contains(x, y)) {
            mouseLeftDown_ = true;
            draggingPanelEdge_ = true;
            panelDragW_ = panelWidth();
            askTab_ = "deskpal_edge";
            focusedField_ = FocusedField::None;
            shell_->setMouseCapture(true);
            shell_->invalidate();
            return;
        }
    }
    askTab_.clear();
    if (btn == MouseButtonId::Left && !isDown && draggingSettingsScrollbar_) {
        mouseLeftDown_ = false;
        draggingSettingsScrollbar_ = false;
        shell_->setMouseCapture(false);
        shell_->invalidate();
        return;
    }

    if (btn == MouseButtonId::Left && !isDown && volumeDrag_) {
        mouseLeftDown_ = false;
        pressedWidgetId_.clear();
        endVolumeDrag();
        shell_->setMouseCapture(false);
        shell_->invalidate();
        return;
    }

    if (btn == MouseButtonId::Left && !isDown && draggingPlayerScrubber_) {
        mouseLeftDown_ = false;
        draggingPlayerScrubber_ = false;
        shell_->setMouseCapture(false);
        shell_->invalidate();
        return;
    }

    if (btn == MouseButtonId::Left && !isDown && draggingRewindScrubber_) {
        mouseLeftDown_ = false;
        draggingRewindScrubber_ = false;
        shell_->setMouseCapture(false);
        shell_->invalidate();
        return;
    }

    // If Mandatory Update Modal is active, intercept clicks and only allow update_modal_* buttons
    if (showUpdateRequiredModal_) {
        if (btn == MouseButtonId::Left) {
            mouseLeftDown_ = isDown;
            if (isDown) {
                for (auto it = clickRegions_.rbegin(); it != clickRegions_.rend(); ++it) {
                    if (it->rect.contains(x, y) && it->id.rfind("update_modal_", 0) == 0) {
                        std::function<void()> cb = it->onClick;
                        pressedWidgetId_ = it->id;
                        if (cb) cb();
                        shell_->invalidate();
                        return;
                    }
                }
            } else {
                pressedWidgetId_.clear();
                shell_->invalidate();
            }
        }
        return; // Block all other interaction while mandatory update is pending
    }

    // The welcome card and the tour take every click: only their own buttons and the window's answer
    if (guiding()) {
        const auto hit = std::find_if(clickRegions_.rbegin(), clickRegions_.rend(), [&](const ClickRegion& r) { return r.rect.contains(x, y); });
        const bool own = hit != clickRegions_.rend() && (hit->id.starts_with("tour_") || hit->id.starts_with("win_"));
        if (!isDown || own || hit == clickRegions_.rend() || !helpPlace_) {
            if (btn != MouseButtonId::Left) return;
            mouseLeftDown_ = isDown;
            pressedWidgetId_.clear();
            if (isDown && own) {
                pressedWidgetId_ = hit->id;
                const std::function<void()> cb = hit->onClick;
                cb();
            }
            shell_->invalidate();
            return;
        }
        leavePlace();   // the control a place lights up, clicked without "Done" first
    }

    if (isDown && planCardOpen_) {
        const auto hit = std::find_if(clickRegions_.rbegin(), clickRegions_.rend(), [&](const ClickRegion& r) { return r.rect.contains(x, y); });
        if (hit == clickRegions_.rend() || (hit->id != "ask_plan_ring" && hit->id != "ask_plan_card")) {
            planCardOpen_ = false;
            shell_->invalidate();
        }
    }
    if (isDown && panelOpen_ && !anyModalActive()) {   // the keys go where the last click went
        const auto hit = std::find_if(clickRegions_.rbegin(), clickRegions_.rend(), [&](const ClickRegion& r) { return r.rect.contains(x, y); });
        if (hit != clickRegions_.rend() && (hit->id.starts_with("deskpal_") || hit->id.starts_with("ask_") || hit->id.starts_with("field_ask_") || hit->id.starts_with("askm_") || hit->id.starts_with("queue_"))) {
            panelTalk().speechSay.clear();
            if (!panelFocus()) focusPanel();
        } else if (panelField()) {
            focusedField_ = FocusedField::None;
        }
    }

    // Release active whiteboard stroke or remote canvas button even if released outside the canvas
    if (!isDown) {
        if (whiteboardStrokeActive_ && btn == MouseButtonId::Left) {
            whiteboardStrokeActive_ = false;
            auto finished = network_.whiteboardManager().finishStroke();
            if (!finished.points.empty()) {
                network_.sendWhiteboardStroke(finished);
            }
            shell_->invalidate();
        }
        const uint8_t btnBit = static_cast<uint8_t>(1u << static_cast<uint8_t>(btn));
        if ((remoteCanvasPressedMask_ & btnBit) != 0) {
            remoteCanvasPressedMask_ &= static_cast<uint8_t>(~btnBit);
            if (activeTab_ == ActiveTab::RemoteSession && remoteInputEnabled_ &&
                renderedCanvasRect_.width() > 1.0f && renderedCanvasRect_.height() > 1.0f) {
                float nx = std::clamp((x - renderedCanvasRect_.left) / renderedCanvasRect_.width(), 0.0f, 1.0f);
                float ny = std::clamp((y - renderedCanvasRect_.top) / renderedCanvasRect_.height(), 0.0f, 1.0f);
                flushPendingMouseMove();
                network_.sendMouseButton(btn, false, nx, ny);
            }
        }
    }

    // Grid tiles: a press goes to the PC under it only, and its release to that same PC, wherever the pointer is now
    auto fleetPoint = [&](uint64_t desk, float& nx, float& ny) {
        auto it = std::find(fleetTileIds_.begin(), fleetTileIds_.end(), desk);
        if (it == fleetTileIds_.end()) return false;
        const UiRect& r = fleetFrameRects_[static_cast<size_t>(it - fleetTileIds_.begin())];
        nx = std::clamp((x - r.left) / std::max(1.0f, r.width()), 0.0f, 1.0f);
        ny = std::clamp((y - r.top) / std::max(1.0f, r.height()), 0.0f, 1.0f);
        return true;
    };
    if (!isDown && fleetPressedDesk_ != 0) {
        float nx = 0.0f, ny = 0.0f;
        if (fleetPoint(fleetPressedDesk_, nx, ny)) fleet_.sendMouseButtonTo(fleetPressedDesk_, btn, false, nx, ny);
        fleetPressedDesk_ = 0;
        if (btn == MouseButtonId::Left) mouseLeftDown_ = false;
        return;
    }

    if (btn == MouseButtonId::Middle && isDown) {   // on a session tab: closes it
        const auto hit = std::find_if(clickRegions_.rbegin(), clickRegions_.rend(), [&](const ClickRegion& c) { return c.rect.contains(x, y); });
        if (hit != clickRegions_.rend() && (hit->id.starts_with("tab_chip_") || hit->id.starts_with("tab_close_"))) {
            closeSessionTab(static_cast<uint32_t>(std::stoul(hit->id.substr(hit->id.rfind('_') + 1))));
            return;
        }
    }

    bool insideDrawer = false;
    if (drawerAnimT_ > 0.004f) {
        float w = contentWidth();
        float drawerW = drawerShown(w);
        if (x >= (w - drawerW - 14.0f)) {
            insideDrawer = true;
        }
    }

    if (btn == MouseButtonId::Left) {
        mouseLeftDown_ = isDown;
        if (isDown) {
            if (activeTab_ == ActiveTab::Settings && settingsMaxScroll_ > 0.5f && !insideDrawer &&
                settingsScrollTrackRect_.inflate(5.0f, 2.0f).contains(x, y)) {
                float thumbH = settingsScrollThumbRect_.height();
                float availTrack = std::max(1.0f, settingsScrollTrackRect_.height() - thumbH);
                if (settingsScrollThumbRect_.inflate(5.0f, 2.0f).contains(x, y)) {
                    settingsScrollbarGrabOffset_ = y - settingsScrollThumbRect_.top;
                } else {
                    float newThumbTop = std::clamp(y - thumbH * 0.5f, settingsScrollTrackRect_.top, settingsScrollTrackRect_.bottom - thumbH);
                    float frac = (newThumbTop - settingsScrollTrackRect_.top) / availTrack;
                    settingsScrollTarget_ = frac * settingsMaxScroll_;
                    settingsScrollOffset_ = settingsScrollTarget_;
                    settingsScrollVel_ = 0.0f;
                    settingsScrollbarGrabOffset_ = thumbH * 0.5f;
                }
                draggingSettingsScrollbar_ = true;
                shell_->setMouseCapture(true);
                shell_->invalidate();
                return;
            }

            for (auto it = clickRegions_.rbegin(); it != clickRegions_.rend(); ++it) {
                if (it->rect.contains(x, y)) {
                    std::function<void()> cb = it->onClick;
                    pressedWidgetId_ = it->id;
                    if (cb) cb();
                    shell_->invalidate();
                    return;
                }
            }
            pressedWidgetId_.clear();
            if (insideDrawer) {
                shell_->invalidate();
                return;
            }
        } else {
            if (!pressedWidgetId_.empty()) {
                pressedWidgetId_.clear();
                shell_->invalidate();
            }
            if (insideDrawer) {
                return;
            }
            for (auto it = clickRegions_.rbegin(); it != clickRegions_.rend(); ++it) {
                if (it->rect.contains(x, y)) {
                    return;
                }
            }
        }
    } else if (insideDrawer || drawerAnimT_ > 0.004f) {
        return;
    }

    if (btn == MouseButtonId::Right && isDown && activeTab_ == ActiveTab::Dashboard && !anyModalActive()) {
        for (size_t i = 0; i < homeRowRects_.size() && i < homeRows_.size(); ++i) {
            if (homeRowRects_[i].contains(x, y) && homeListRect_.contains(x, y)) {
                homeSel_ = static_cast<int>(i);
                openHomeMenu(homeRows_[i], x, y);
                return;
            }
        }
        homeMenu_ = false;
        shell_->invalidate();
        return;
    }

    if (activeTab_ == ActiveTab::Fleet && isDown && !anyModalActive()) {
        const int i = fleetTileAt(fleetFrameRects_, x, y);
        float nx = 0.0f, ny = 0.0f;
        if (i >= 0 && fleetPoint(fleetTileIds_[static_cast<size_t>(i)], nx, ny)) {
            const uint64_t desk = fleetTileIds_[static_cast<size_t>(i)];
            if (desk != fleetFocused_) {
                if (fleetFocused_ != 0) fleet_.releaseModifiers(fleetFocused_);
                fleetFocused_ = desk;
            }
            fleet_.sendMouseMoveTo(desk, nx, ny);
            fleet_.sendMouseButtonTo(desk, btn, true, nx, ny);
            fleetPressedDesk_ = desk;
            shell_->invalidate();
        }
        return;
    }

    if (activeTab_ == ActiveTab::RemoteSession && !network_.pendingIncomingRequest().active) {
        float nx = 0.0f, ny = 0.0f;
        if (mapCanvasPointToNormalized(x, y, nx, ny)) {
            if (AskTalk* t = sessionTalk()) t->lastMouseNorm = ui::Point{ nx, ny };
            if (isDown) onRemoteCanvasClickForPoint(nx, ny);
            if (focusedField_ != FocusedField::ChatInput || !insideDrawer) {
                focusedField_ = FocusedField::RemoteCanvas;
            }
            if (whiteboardActive_) {
                if (btn == MouseButtonId::Left) {
                    if (isDown) {
                        network_.whiteboardManager().setActiveTool(whiteboardTool_);
                        network_.whiteboardManager().setActiveColor(whiteboardColor_);
                        network_.whiteboardManager().setActiveThickness(whiteboardThickness_);
                        network_.whiteboardManager().startStroke(nx, ny);
                        whiteboardStrokeActive_ = true;
                        if (whiteboardTool_ == WhiteboardTool::LaserPointer) {
                            network_.sendWhiteboardLaser(nx, ny);
                        }
                    } else if (whiteboardStrokeActive_) {
                        whiteboardStrokeActive_ = false;
                        auto finished = network_.whiteboardManager().finishStroke();
                        if (!finished.points.empty()) {
                            network_.sendWhiteboardStroke(finished);
                        }
                    }
                    shell_->invalidate();
                }
                return;
            }
            if (remoteInputEnabled_ && shell_->nowMs() >= retryClickUntilMs_) {
                if (isDown) {
                    remoteCanvasPressedMask_ |= static_cast<uint8_t>(1u << static_cast<uint8_t>(btn));
                    flushPendingMouseMove();
                    network_.sendMouseButton(btn, true, nx, ny);
                }
            }
        }
    }
}

void AppUi::onMouseWheel(int delta) {
    if (askChoosing_) return;
    if (anyModalActive()) return;
    if (panelOpen_ && mouseX_ >= contentWidth()) {
        askWheel(delta);
        return;
    }
    // Over the sound button or its open slider: the volume. The cover behind the open slider does not count.
    const auto under = std::find_if(clickRegions_.rbegin(), clickRegions_.rend(),
                                    [this](const ClickRegion& c) { return c.id != "audio_pop_scrim" && c.rect.contains(mouseX_, mouseY_); });
    if (under != clickRegions_.rend() && (under->id == "sess_audio_btn" || under->id == "island_audio_btn" || under->id.starts_with("audio_pop_"))) {
        volumeWheel_ += delta;
        const int steps = volumeWheel_ / 120;   // a touchpad sends parts of a step
        volumeWheel_ %= 120;
        if (steps != 0) network_.setAudioVolume(network_.audioVolume() + steps * 5);
        if (steps > 0 && network_.isAudioMuted()) network_.setAudioMuted(false);
        shell_->invalidate();
        return;
    }
    if (showAudioInputMenu_ || showAudioOutputMenu_ || pickOpen_) {
        showAudioInputMenu_ = false;
        showAudioOutputMenu_ = false;
        pickOpen_ = false;
        shell_->invalidate();
    }
    if (drawerAnimT_ > 0.004f) {
        float w = contentWidth();
        float drawerW = drawerShown(w);
        if (mouseX_ >= (w - drawerW - 14.0f)) {
            if (drawerTab_ == DrawerTab::FilesAndClip) {   // the upper bound is clamped while drawing
                transferScroll_ = std::max(0, transferScroll_ + (delta > 0 ? -1 : 1));
                shell_->invalidate();
            } else if (drawerTab_ == DrawerTab::LiveChat) {
                chatScrollOffset_ += (delta > 0 ? 1 : -1);
                if (chatScrollOffset_ < 0) chatScrollOffset_ = 0;
                shell_->invalidate();
            } else if (drawerTab_ == DrawerTab::RemoteTerminal) {
                terminalScrollOffset_ += (delta > 0 ? -1.0f : 1.0f);
                if (terminalScrollOffset_ < 0.0f) terminalScrollOffset_ = 0.0f;
                shell_->invalidate();
            } else if (drawerTab_ == DrawerTab::Diagnostics) {
                diagnosticsScrollOffset_ += (delta > 0 ? -1.0f : 1.0f);
                if (diagnosticsScrollOffset_ < 0.0f) diagnosticsScrollOffset_ = 0.0f;
                shell_->invalidate();
            } else if (drawerTab_ == DrawerTab::ClipboardHistory) {
                clipHistoryScrollOffset_ += (delta > 0 ? -1 : 1);
                if (clipHistoryScrollOffset_ < 0) clipHistoryScrollOffset_ = 0;
                shell_->invalidate();
            } else if (drawerTab_ == DrawerTab::Sync) {
                syncDiffScrollOffset_ += (delta > 0 ? -1.0f : 1.0f);
                if (syncDiffScrollOffset_ < 0.0f) syncDiffScrollOffset_ = 0.0f;
                shell_->invalidate();
            } else if (drawerTab_ == DrawerTab::FileManager) {
                // The upper bound is clamped while drawing, when the visible row count is known.
                FileBrowserPaneState& pane = (mouseX_ < filePaneSplitX_) ? localFilePane_ : remoteFilePane_;
                pane.scrollOffset = std::max(0.0f, pane.scrollOffset + (delta > 0 ? -3.0f : 3.0f));
                shell_->invalidate();
            }
            return;
        }
    }

    if (sideShown_ >= theme::sidebarWidth - 1.0f && sideMaxScroll_ > 0.5f && sideListRect_.contains(mouseX_, mouseY_)) {
        sideScroll_ = std::clamp(sideScroll_ - (static_cast<float>(delta) / 120.0f) * 64.0f, 0.0f, sideMaxScroll_);
        shell_->invalidate();
        return;
    }

    if (activeTab_ == ActiveTab::Dashboard && homeMaxScroll_ > 0.5f && homeListRect_.contains(mouseX_, mouseY_)) {
        homeMenu_ = false;
        homeScroll_ = std::clamp(homeScroll_ - (static_cast<float>(delta) / 120.0f) * 62.0f, 0.0f, homeMaxScroll_);
        shell_->invalidate();
        return;
    }

    if (activeTab_ == ActiveTab::Settings && settingsMaxScroll_ > 0.5f) {
        float step = (static_cast<float>(delta) / 120.0f) * 84.0f;
        settingsScrollTarget_ = std::clamp(settingsScrollTarget_ - step, 0.0f, settingsMaxScroll_);
        shell_->invalidate();
        return;
    }

    if (activeTab_ == ActiveTab::RemoteSession && remoteInputEnabled_ &&
        renderedCanvasRect_.contains(mouseX_, mouseY_)) {
        float nx = 0.0f, ny = 0.0f;
        if (mapCanvasPointToNormalized(mouseX_, mouseY_, nx, ny)) {
            flushPendingMouseMove();
            network_.sendMouseWheel(delta, 0);
        }
    }
}

void AppUi::onCharInput(char16_t ch) {
    if (shortcutHeld_ != 0 || askChoosing_) return;   // the letter of Ctrl+Alt+C, where the layout has one, is not for the chat box
    if (showUpdateRequiredModal_ || aiSwitchAsk_ || guiding() || (guideKeyHeld_ == VK_RETURN && (ch == u'\r' || ch == u'\n'))) {
        return;
    }
    if (activeTab_ == ActiveTab::RemoteSession && focusedField_ == FocusedField::RemoteCanvas) {
        return;
    }

    if (focusedField_ == FocusedField::AiKey) {
        aiKeyChar(ch);
        return;
    }
    std::string* target = activeFocusedTextBuffer();
    if (!target) return;

    bool isTotp = (focusedField_ == FocusedField::TotpEnrollTestCode || focusedField_ == FocusedField::TotpModalCode);
    size_t maxLen = 64;
    if (focusedField_ == FocusedField::ScratchpadText || focusedField_ == FocusedField::AiMessage || focusedField_ == FocusedField::AiNote) {
        maxLen = 16384;
    } else if (focusedField_ == FocusedField::AiQuestion) {
        maxLen = 4000;
    } else if (focusedField_ == FocusedField::AiMark) {
        maxLen = 200;
    } else if (focusedField_ == FocusedField::HelpSearch) {
        maxLen = 500;
    } else if (focusedField_ == FocusedField::ChatInput || focusedField_ == FocusedField::TerminalInput || focusedField_ == FocusedField::EditNotes) {
        maxLen = 240;
    } else if (focusedField_ == FocusedField::PrivacyNotice || focusedField_ == FocusedField::PrivacyKeywords) {
        maxLen = 256;
    } else if (focusedField_ == FocusedField::OmnibarInput) {
        maxLen = 128;
    } else if (focusedField_ == FocusedField::FileBrowserLocalPath || focusedField_ == FocusedField::FileBrowserRemotePath ||
               focusedField_ == FocusedField::RunTaskWorkingDir) {
        maxLen = 260;
    } else if (focusedField_ == FocusedField::RunTaskCommand) {
        maxLen = 512;
    } else if (focusedField_ == FocusedField::FileBrowserNewDir || focusedField_ == FocusedField::FileBrowserRename) {
        maxLen = 128;
    } else if (focusedField_ == FocusedField::DisplayName) {
        maxLen = 128;   // commitDisplayName caps at 32 code points
    } else if (focusedField_ == FocusedField::PrivacyBrand) {
        maxLen = 63;
    } else if (isTotp) {
        maxLen = 6;
    }

    const bool secret = focusedField_ == FocusedField::RemotePassword || focusedField_ == FocusedField::LocalPassword || focusedField_ == FocusedField::RelayAuthKey;
    bool bufferModified = false;
    if (ch == L'\b') {
        textinput::popLastCodePoint(*target);
        bufferModified = true;
    } else if (ch == 127) {   // Ctrl+Backspace
        if (secret || isTotp) target->clear();   // never shows where the words in a password end
        else textinput::popLastWord(*target);
        bufferModified = true;
    } else if (ch == 1) {
        target->clear();
        bufferModified = true;
    } else if (ch == 3) {
        if (!target->empty() && !secret) {
            copyText(*target, "Copied to clipboard");
        }
    } else if (ch == L'\r' || ch == L'\n') {
        // Dictation brings line breaks with no Enter key held: a new line in the question, never a send or a command that runs
        const bool dictated = (focusedField_ == FocusedField::AiQuestion || focusedField_ == FocusedField::ChatInput || focusedField_ == FocusedField::TerminalInput)
                              && shell_->has(ui::Capability::Dictation) && !shell_->isKeyDown(VK_RETURN);
        if (focusedField_ == FocusedField::RemoteId || focusedField_ == FocusedField::RemotePassword) {
            if (activeTab_ == ActiveTab::Dashboard) connectFromHomeBar();
            else initiateConnection();
        } else if (focusedField_ == FocusedField::LocalPassword && !localPasswordEdit_.empty()) {
            identity_.setUnattendedPassword(localPasswordEdit_);
            showToast("Password saved");
            endPasswordEdit();
            return;   // the edited text is gone
        } else if (focusedField_ == FocusedField::RelayServer || focusedField_ == FocusedField::RelayAuthKey || focusedField_ == FocusedField::StunServer) {
            saveNetworkSettings();
            if (shell_->isKeyDown(VK_RETURN)) guideKeyHeld_ = VK_RETURN;   // held, it must not reconnect again and again
        } else if (focusedField_ == FocusedField::DisplayName) {
            commitDisplayName();
        } else if (focusedField_ == FocusedField::ChatInput) {
            if (!dictated) sendChatFromInput();
        } else if (focusedField_ == FocusedField::TerminalInput) {
            if (!dictated) sendTerminalFromInput();
        } else if (focusedField_ == FocusedField::AiMark) {
            focusedField_ = FocusedField::None;
            askTab_ = "ask_pic_done";
            if (shell_->isKeyDown(VK_RETURN)) guideKeyHeld_ = VK_RETURN;
        } else if (focusedField_ == FocusedField::AiQuestion && !dictated && shell_->isKeyDown(VK_CONTROL) && !shell_->isKeyDown(VK_MENU)) {
            sendNowFromBox(panelKey());
            if (shell_->isKeyDown(VK_RETURN)) guideKeyHeld_ = VK_RETURN;
        } else if (focusedField_ == FocusedField::AiQuestion && !dictated && !shell_->isKeyDown(VK_SHIFT)) {
            sendTyped(panelKey());
            if (shell_->isKeyDown(VK_RETURN)) guideKeyHeld_ = VK_RETURN;   // held, it must not send again what came back at once
        } else if (focusedField_ == FocusedField::ScratchpadText || focusedField_ == FocusedField::AiQuestion || focusedField_ == FocusedField::AiMessage || focusedField_ == FocusedField::AiNote) {
            if (target->size() < maxLen) {
                target->push_back('\n');
                bufferModified = true;
            }
        } else if (focusedField_ == FocusedField::OmnibarInput) {
            // Executed once in onKeyEvent(VK_RETURN); skip duplicate execution and selection reset.
            return;
        } else if (focusedField_ == FocusedField::FileBrowserLocalPath) {
            navigateFilePane(0, fileBrowserInputLocalPath_);
        } else if (focusedField_ == FocusedField::FileBrowserRemotePath) {
            navigateFilePane(1, fileBrowserInputRemotePath_);
        } else if (focusedField_ == FocusedField::FileBrowserNewDir || focusedField_ == FocusedField::FileBrowserRename) {
            submitFileBrowserModal();
            if (shell_->isKeyDown(VK_RETURN)) guideKeyHeld_ = VK_RETURN;   // held, it must not go on to send the selected file
            return;
        } else if (focusedField_ == FocusedField::RunTaskCommand || focusedField_ == FocusedField::RunTaskWorkingDir) {
            submitRunTask();
            return;
        } else if (focusedField_ == FocusedField::PrivacyBrand || focusedField_ == FocusedField::PrivacyNotice) {
            AppSettings ns = identity_.settings();
            ns.privacyBrandName = privacyBrandEdit_.empty() ? "CppDesk" : privacyBrandEdit_;
            ns.privacyCustomNotice = privacyNoticeEdit_.empty() ? "Privacy screen is on. Move the mouse or press a key on this PC to end it." : privacyNoticeEdit_;
            identity_.updateSettings(ns);
            network_.configurePrivacyCurtain(ns.privacyCustomNotice, ns.privacyBrandName, ns.privacyShowDeskId);
            showToast("Privacy screen updated");
        } else if (focusedField_ == FocusedField::PrivacyKeywords) {
            saveWindowTitles();
        } else if (focusedField_ == FocusedField::TotpEnrollTestCode) {
            if (totpEnrollCodeEdit_.size() == 6) {
                if (identity_.totpManager().verifyCode(totpEnrollCodeEdit_)) {
                    AppSettings ns = identity_.settings();
                    ns.totpEnabled = true;
                    identity_.updateSettings(ns);
                    totpEnrollSuccess_ = true;
                    totpEnrollFeedback_ = "Code accepted. Two-factor authentication is on.";
                    showToast("Two-factor authentication is on");
                } else {
                    totpEnrollSuccess_ = false;
                    totpEnrollFeedback_ = "Incorrect code. Check your phone's clock.";
                    showToast("Incorrect code", true);
                }
            } else {
                totpEnrollFeedback_ = "Enter all 6 digits.";
            }
        } else if (focusedField_ == FocusedField::TotpModalCode) {
            submitTotpCode();
        } else if (showPortForwardModal_) {
            addForwardRule();
            if (shell_->isKeyDown(VK_RETURN)) guideKeyHeld_ = VK_RETURN;   // held, it adds one rule
            return;
        } else if (showAddressBookEditModal_) {
            saveDeskEdit();
            if (shell_->isKeyDown(VK_RETURN)) guideKeyHeld_ = VK_RETURN;   // held, it must not go on to connect to the selected desk
            return;
        }
    } else if (ch == L'\t') {
        if (showTotpModal_) {
            focusedField_ = FocusedField::TotpModalCode;
        } else if (showOmnibarModal_) {
            focusedField_ = FocusedField::OmnibarInput;
        } else if (showRunTaskModal_) {
            focusedField_ = (focusedField_ == FocusedField::RunTaskCommand) ? FocusedField::RunTaskWorkingDir : FocusedField::RunTaskCommand;
        } else if (focusedField_ == FocusedField::PrivacyBrand) focusedField_ = FocusedField::PrivacyNotice;
        else if (focusedField_ == FocusedField::PrivacyNotice) focusedField_ = FocusedField::PrivacyBrand;
        else if (activeTab_ == ActiveTab::Dashboard && !showFileDrawer_ && !deskPopover_ && !panelFocus() && !anyModalActive())   // never into a box you cannot see
            focusedField_ = focusedField_ == FocusedField::RemoteId ? FocusedField::RemotePassword : FocusedField::RemoteId;
    } else if (ch == 22) {
        if (focusedField_ == FocusedField::ChatInput) {
            std::vector<uint8_t> jpeg;
            uint32_t w = 0, h = 0;
            if (ClipboardManager::getClipboardImageJpeg(jpeg, w, h)) {
                if (network_.sendChatImage(jpeg, w, h, chatInput_)) {
                    chatInput_.clear();
                    showToast("Image sent");
                } else {
                    showChatNotSent();
                }
                shell_->invalidate();
                return;
            }
        }
        if (focusedField_ == FocusedField::AiQuestion && askTyping()) {   // files copied in the file manager go in as files
            const std::vector<std::string> files = shell_->clipboardFiles();
            if (!files.empty()) {
                const uint32_t key = panelKey();
                askTalk(key).ownSay.clear();
                for (const std::string& file : files) addOwnPictureFile(key, file);
                return;
            }
        }
        std::string clip = ClipboardManager::getClipboardUtf8();
        if (isTotp) {
            for (char c : clip) {
                if (c >= '0' && c <= '9' && target->size() < maxLen) target->push_back(c);
            }
        } else if (focusedField_ == FocusedField::AiQuestion && clip.empty() && askTyping()) {
            addOwnPictureClipboard(panelKey());
            return;
        } else {
            if (askTyping()) askPaste(*target, clip, maxLen);
            else textinput::appendUtf8Text(*target, clip, maxLen, true);
        }
        bufferModified = true;
    } else {
        char32_t cp = 0;
        if (charAssembler_.push(static_cast<char16_t>(ch), cp)) {
            if (!isTotp || (cp >= U'0' && cp <= U'9')) {
                textinput::appendCodePoint(*target, cp, maxLen);
                bufferModified = true;
            }
        }
    }

    if (focusedField_ == FocusedField::ScratchpadText && bufferModified) {
        network_.sendScratchpadText(notesDesk_, *target);
    } else if (focusedField_ == FocusedField::OmnibarInput && bufferModified) {
        omnibarFiltered_ = network_.commandPaletteManager().search(omnibarQuery_);
        omnibarSelectedIndex_ = 0;
    } else if (focusedField_ == FocusedField::HelpSearch && bufferModified) {
        helpSel_ = !placesFor(helpQuery_).empty() ? 0 : helpQuery_.find_first_not_of(' ') != std::string::npos ? 1 : -1;   // 1: "Ask Deskpal"
    } else if (focusedField_ == FocusedField::TotpModalCode && bufferModified && totpModalInput_.size() == 6) {
        submitTotpCode();
    }

    shell_->invalidate();
}

void AppUi::onKeyEvent(uint16_t vk, uint16_t scan, bool isDown, bool isExtended) {
    if (shortcutHeld_ != 0 && vk == shortcutHeld_) {
        if (isDown) return;   // the key repeats while it is down, also once Ctrl and Alt are up
        shortcutHeld_ = 0;
    }
    if (guideKeyHeld_ != 0 && vk == guideKeyHeld_) {   // still down from the welcome card or the tour, or let go
        if (!isDown) guideKeyHeld_ = 0;
        if (isDown || vk != VK_SPACE) return;   // the remote desk may have seen Space go down before the player did
    }
    if (showUpdateRequiredModal_) {
        if (isDown && vk == VK_ESCAPE && showPeerMismatchModal_) {
            showUpdateRequiredModal_ = false;
            showPeerMismatchModal_ = false;
            shell_->invalidate();
        }
        return;
    }
    if (aiSwitchAsk_) {
        if (!isDown) return;
        if (vk == VK_ESCAPE) {
            aiSwitchAsk_.reset();
            guideKeyHeld_ = VK_ESCAPE;
            shell_->invalidate();
        } else if (vk == VK_TAB && !shell_->isKeyDown(VK_CONTROL) && !shell_->isKeyDown(VK_MENU)) {
            aiSwitchAsk_->focusGo = !aiSwitchAsk_->focusGo;
            shell_->invalidate();
        } else if (vk == VK_RETURN && !shell_->isKeyDown(VK_CONTROL) && !shell_->isKeyDown(VK_MENU)) {
            guideKeyHeld_ = VK_RETURN;
            if (aiSwitchAsk_->focusGo) {
                auto go = std::move(aiSwitchAsk_->go);
                aiSwitchAsk_.reset();
                if (go) go();
            } else {
                aiSwitchAsk_.reset();
            }
            shell_->invalidate();
        }
        return;
    }
    if (askChoosing_) {   // Esc ends it, and no other key does anything, here or there
        if (isDown && vk == VK_ESCAPE) endChoosing();
        return;
    }
    if (guiding()) {
        if (!isDown) return;
        if (vk == VK_RETURN || vk == VK_ESCAPE) guideKeyHeld_ = vk;
        if (showWelcome_) {
            if (vk == VK_RETURN) answerWelcome(true);
            else if (vk == VK_ESCAPE) answerWelcome(false);
        } else if (vk == VK_RETURN || vk == VK_RIGHT) {
            goToTourStep(tourStep_ + 1);
        } else if (vk == VK_LEFT) {
            goToTourStep(tourStep_ - 1);
        } else if (vk == VK_ESCAPE) {
            endTour();
        }
        return;
    }
    if (showHelp_ && isDown) {
        helpKey(vk);
        return;
    }
    // Not the right Alt: AltGr is Ctrl+Alt to Windows, and it types letters
    const bool ctrlAlt = shell_->isKeyDown(VK_CONTROL) && shell_->isKeyDown(VK_MENU) && !shell_->isKeyDown(VK_RMENU);
    if (isDown && showRecordingPlayer_ && recordingPlayer_ && recordingPlayer_->isOpen() && !anyModalActive(true) && !activeFocusedTextBuffer() &&
        !shell_->isKeyDown(VK_CONTROL) && !shell_->isKeyDown(VK_MENU) && !shell_->isKeyDown(VK_SHIFT)) {
        bool used = true;
        if (vk == VK_SPACE) {
            recordingPlayer_->togglePlayPause();
            guideKeyHeld_ = VK_SPACE;   // held down it is one press
        }
        else if (vk == VK_LEFT) recordingPlayer_->stepFrame(-1);
        else if (vk == VK_RIGHT) recordingPlayer_->stepFrame(+1);
        else if (vk == VK_HOME) recordingPlayer_->seekToFrame(0);
        else if (vk == VK_END && recordingPlayer_->totalFrames() > 0) recordingPlayer_->seekToFrame(recordingPlayer_->totalFrames() - 1);
        else used = false;
        if (used) {
            shell_->invalidate();
            return;
        }
    }
    // While you control the other PC its shortcuts go there; Esc, F8 and Ctrl+Alt stay here
    if (isDown && (vk == VK_ESCAPE || vk == VK_F8 || ctrlAlt || !controllingRemote())) {
        if (activeTab_ == ActiveTab::Settings && settingsMaxScroll_ > 0.5f && !showFileDrawer_ && !panelFocus()) {
            float scrollDelta = (vk == VK_NEXT) ? 320.0f : (vk == VK_PRIOR) ? -320.0f : 0.0f;
            if (focusedField_ == FocusedField::None && scrollDelta == 0.0f) {
                if (vk == VK_DOWN) scrollDelta = 84.0f;
                else if (vk == VK_UP) scrollDelta = -84.0f;
                else if (vk == VK_HOME) scrollDelta = -settingsMaxScroll_;
                else if (vk == VK_END) scrollDelta = settingsMaxScroll_;
            }
            if (scrollDelta != 0.0f) {
                settingsScrollTarget_ = std::clamp(settingsScrollTarget_ + scrollDelta, 0.0f, settingsMaxScroll_);
                shell_->invalidate();
                return;
            }
        }
        if (!panelFocus() && explorerKey(vk)) return;
        if (focusedField_ == FocusedField::TerminalInput && (vk == VK_UP || vk == VK_DOWN)) {
            stepTerminalHistory(vk == VK_UP);
            return;
        }
        if ((vk == 'P' || vk == 'p') && shell_->isKeyDown(VK_CONTROL) && shell_->isKeyDown(VK_SHIFT)) {
            showOmnibarModal_ = !showOmnibarModal_;
            if (showOmnibarModal_) {
                focusedField_ = FocusedField::OmnibarInput;
                omnibarQuery_.clear();
                omnibarSelectedIndex_ = 0;
                omnibarFiltered_ = network_.commandPaletteManager().getCatalog();
                omnibarHasOutput_ = false;
            } else {
                focusedField_ = FocusedField::None;
            }
            shell_->invalidate();
            return;
        }

        if (activeTab_ == ActiveTab::Dashboard && !anyModalActive() && !homeGridSelect_ && !homeRows_.empty() && !panelFocus() &&
            (vk == VK_UP || vk == VK_DOWN) &&
            (focusedField_ == FocusedField::RemoteId || focusedField_ == FocusedField::RemotePassword || focusedField_ == FocusedField::None)) {
            const int last = static_cast<int>(homeRows_.size()) - 1;
            homeSel_ = (vk == VK_DOWN) ? std::min(homeSel_ + 1, last) : std::max(homeSel_ - 1, -1);
            homeMenu_ = false;
            if (homeSel_ >= 0 && static_cast<size_t>(homeSel_) < homeRowTops_.size()) {   // keep the row in view
                const float top = homeRowTops_[static_cast<size_t>(homeSel_)];
                const float viewH = homeListRect_.height();
                if (top < homeScroll_) homeScroll_ = top;
                else if (top + 60.0f > homeScroll_ + viewH) homeScroll_ = top + 60.0f - viewH;
            }
            shell_->invalidate();
            return;
        }

        if (homeFree() && !panelFocus()) {
            const bool ctrl = shell_->isKeyDown(VK_CONTROL), other = shell_->isKeyDown(VK_SHIFT) || shell_->isKeyDown(VK_MENU);
            const HomeRow* sel = homeSel_ >= 0 && homeSel_ < static_cast<int>(homeRows_.size()) ? &homeRows_[static_cast<size_t>(homeSel_)] : nullptr;
            if (!ctrl && !other && sel && sel->deskId > 0) {
                if (vk == VK_F2) {
                    openDeskEdit(*sel);
                    shell_->invalidate();
                    return;
                }
                if (vk == VK_DELETE && sel->saved && remoteIdInput_.empty() && remotePasswordInput_.empty()) {   // with text in a box, Delete is about the text
                    removeHomeDesk(*sel);
                    return;
                }
            }
            if (vk == VK_F5) {
                const bool wait = shell_->nowMs() <= toastExpireTick_ && (toastText_ == kLookingForDesks || (toastAction_ && toastAction_->label == "Undo"));
                if (!wait) refreshNearby();   // held F5 asks once, and an Undo is not lost
                return;
            }
            if (vk == 'F' && ctrl && !other) {
                focusedField_ = FocusedField::RemoteId;
                shell_->invalidate();
                return;
            }
        }
        if (showAddressBookEditModal_ && vk == VK_TAB && !shell_->isKeyDown(VK_CONTROL)) {   // here, not as text: X11 types nothing for Shift+Tab
            const bool back = shell_->isKeyDown(VK_SHIFT);
            if (focusedField_ == FocusedField::EditAlias) focusedField_ = back ? FocusedField::EditNotes : FocusedField::EditTag;
            else if (focusedField_ == FocusedField::EditTag) focusedField_ = back ? FocusedField::EditAlias : FocusedField::EditNotes;
            else focusedField_ = back ? FocusedField::EditTag : FocusedField::EditAlias;
            shell_->invalidate();
            return;
        }

        if (showPortForwardModal_ && vk == VK_TAB && !shell_->isKeyDown(VK_CONTROL)) {
            const bool back = shell_->isKeyDown(VK_SHIFT);
            if (focusedField_ == FocusedField::ForwardLocal) focusedField_ = back ? FocusedField::ForwardDesc : FocusedField::ForwardTarget;
            else if (focusedField_ == FocusedField::ForwardTarget) focusedField_ = back ? FocusedField::ForwardLocal : FocusedField::ForwardDesc;
            else focusedField_ = back ? FocusedField::ForwardTarget : FocusedField::ForwardLocal;
            shell_->invalidate();
            return;
        }

        if (showOmnibarModal_) {
            if (vk == VK_UP) {
                if (omnibarSelectedIndex_ > 0) omnibarSelectedIndex_--;
                shell_->invalidate();
                return;
            } else if (vk == VK_DOWN) {
                if (!omnibarFiltered_.empty() && omnibarSelectedIndex_ < (int)omnibarFiltered_.size() - 1) {
                    omnibarSelectedIndex_++;
                }
                shell_->invalidate();
                return;
            } else if (vk == VK_RETURN) {
                if (!omnibarFiltered_.empty() && omnibarSelectedIndex_ >= 0 && omnibarSelectedIndex_ < (int)omnibarFiltered_.size()) {
                    const auto& cmd = omnibarFiltered_[omnibarSelectedIndex_];
                    network_.sendCommandPaletteExec(cmd.commandLine);
                    omnibarLastOutput_ = "Running: " + cmd.commandLine + "...";
                    omnibarHasOutput_ = true;
                    shell_->invalidate();
                    return;
                }
            }
        }

        if (vk == VK_RETURN && shell_->isKeyDown(VK_CONTROL) && !shell_->isKeyDown(VK_MENU) && focusedField_ == FocusedField::AiQuestion && askTyping()) {
            sendNowFromBox(panelKey());
            guideKeyHeld_ = VK_RETURN;
            return;
        }
        if (panelFocus()) panelTalk().speechSay.clear();
        if (!ctrlAlt && !shell_->isKeyDown(VK_CONTROL) && !shell_->isKeyDown(VK_MENU) && askKey(vk)) return;
        if (vk == VK_F1 && !ctrlAlt) {
            if (!anyModalActive()) openHelp();
            guideKeyHeld_ = VK_F1;   // held, it must not close it again
            return;
        }
        if (vk == 0xBF /* VK_OEM_2 /? */ && shell_->isKeyDown(VK_SHIFT) &&
            focusedField_ == FocusedField::None && !anyModalActive() &&
            activeTab_ != ActiveTab::RemoteSession && activeTab_ != ActiveTab::Fleet) {
            toggleShortcutsModal();
            return;
        }
        if (vk == VK_F11) {
            toggleFullscreen();
            return;
        }
        if (vk == VK_ESCAPE) {
            if (showLinkConnectModal_) {
                showLinkConnectModal_ = false;
                shell_->invalidate();
                return;
            }
            if (!settingsAsk_.empty()) {
                settingsAsk_.clear();
                shell_->invalidate();
                return;
            }
            if (endAsk_.first != 0 && showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics && !anyModalActive()) {
                endAsk_ = {};
                shell_->invalidate();
                return;
            }
            if (showAudioInputMenu_ || showAudioOutputMenu_ || pickOpen_) {
                showAudioInputMenu_ = false;
                showAudioOutputMenu_ = false;
                pickOpen_ = false;
                shell_->invalidate();
                return;
            }
            if (showOmnibarModal_) {
                showOmnibarModal_ = false;
                focusedField_ = FocusedField::None;
                shell_->invalidate();
                return;
            }
            if (showTotpModal_) {
                showTotpModal_ = false;
                network_.cancelViewerTotp();
                showToast("Connection cancelled", true);
                shell_->invalidate();
                return;
            }
            if (showAudioVolumePopup_) {
                showAudioVolumePopup_ = false;
                shell_->invalidate();
                return;
            }
            if (showPortForwardModal_) {
                showPortForwardModal_ = false;
                shell_->invalidate();
                return;
            }
            if (showShortcutsModal_) {
                showShortcutsModal_ = false;
                shell_->invalidate();
                return;
            }
            if (showAddressBookEditModal_) {
                closeDeskEdit();
                shell_->invalidate();
                return;
            }
            if (showPairOfferModal_) {
                showPairOfferModal_ = false;
                shell_->invalidate();
                return;
            }
            if (deskPopover_) {
                closeDeskPopover();
                shell_->invalidate();
                return;
            }
            if (userMenu_) {
                userMenu_ = false;
                shell_->invalidate();
                return;
            }
            if (homeMenu_ || homeMore_ || sessMore_ || sideOpen_) {
                sideOpen_ = false;
                homeMenu_ = false;
                homeMore_ = false;
                sessMore_ = false;
                shell_->invalidate();
                return;
            }
            if (dismissAskPointOnEsc()) return;
            if (homeGridSelect_ && activeTab_ == ActiveTab::Dashboard) {
                homeGridSelect_ = false;
                fleetPicked_.clear();
                shell_->invalidate();
                return;
            }
            if (showFileBrowserNewDirModal_ || showFileBrowserRenameModal_ || showFileBrowserDeleteModal_) {
                closeFileBrowserModal();
                return;
            }
            if (showRunTaskModal_) {
                showRunTaskModal_ = false;
                focusedField_ = FocusedField::None;
                shell_->invalidate();
                return;
            }
            if (showRebootConfirmModal_) {
                showRebootConfirmModal_ = false;
                shell_->invalidate();
                return;
            }
            if (showHwAccelRestartModal_) {
                showHwAccelRestartModal_ = false;
                shell_->invalidate();
                return;
            }
            if (planWindowOpen()) {
                closePlanWindow();
                return;
            }
            if (showRecordingPlayer_) {
                closeRecordingPlayer();
                shell_->invalidate();
                return;
            }
            if (showDisplayMenu_ || showAdminMenu_ || showQualityMenu_) {
                showDisplayMenu_ = false;
                showAdminMenu_ = false;
                showQualityMenu_ = false;
                shell_->invalidate();
                return;
            }
            // Under every dialog and menu: what stays on the picture
            if (showRewindScrubber_) {
                showRewindScrubber_ = false;
                rewindFrozen_ = false;
                rewindOffsetMs_ = 0;
                displayedFrameSeq_ = 0;
                { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
                shell_->invalidate();
                return;
            }
            if (showPerformanceHud_) {
                showPerformanceHud_ = false;
                shell_->invalidate();
                return;
            }
            if (focusedField_ == FocusedField::ChatInput) {
                focusedField_ = FocusedField::None;
                shell_->invalidate();
                return;
            }
            if (showFileDrawer_) {
                endAsk_ = {};
                showFileDrawer_ = false;
                shell_->invalidate();
                return;
            }
            if (isFullscreen_ && !(glide_ && glide_->inside)) {   // in a glide, Esc goes to the remote PC
                toggleFullscreen();
                return;
            }
            if (focusedField_ != FocusedField::None && focusedField_ != FocusedField::RemoteCanvas) {
                focusedField_ = FocusedField::None;
                shell_->invalidate();
                return;
            }
        }
        // Ctrl+Shift+O: Toggle Real-time Performance & Diagnostics HUD Overlay
        if (shell_->isKeyDown(VK_CONTROL) && shell_->isKeyDown(VK_SHIFT) && (vk == 'O' || vk == 'o')) {
            showPerformanceHud_ = !showPerformanceHud_;
            showToast(showPerformanceHud_ ? "Statistics on" : "Statistics off");
            shell_->invalidate();
            return;
        }
        // Ctrl+Shift+M: In-Session Audio Mute Hotkey
        if (shell_->isKeyDown(VK_CONTROL) && shell_->isKeyDown(VK_SHIFT) && (vk == 'M' || vk == 'm')) {
            bool nowMuted = !network_.isAudioMuted();
            network_.setAudioMuted(nowMuted);
            showToast(nowMuted ? "Sound muted (Ctrl+Shift+M)" : "Sound on (Ctrl+Shift+M)");
            shell_->invalidate();
            return;
        }
        // Remote Hotkeys: Ctrl+Alt+[1-9], Ctrl+Alt+0, Ctrl+Alt+G, Ctrl+Alt+L, Ctrl+Alt+D, Ctrl+Alt+Del
        if (activeTab_ == ActiveTab::RemoteSession && ctrlAlt) {
            if (vk == 'S' || (vk == 'C' && !anyModalActive())) {
                shortcutHeld_ = vk;
                if (vk == 'S') saveRemoteScreenshot();
                else toggleChat();
                return;
            }
            if (panelFocus() && vk != VK_RETURN) return;   // a letter typed with Alt must not lock the other computer
            if (vk == '0' || vk == 'G' || vk == 'g') {
                network_.selectRemoteMonitor(-1);
                showToast("Showing all displays");
                return;
            }
            if (vk >= '1' && vk <= '9') {
                int monIdx = (vk - '1');
                network_.selectRemoteMonitor(monIdx);
                showToast("Showing display " + std::to_string(monIdx + 1));
                return;
            }
            if (vk == 'L') {
                sendSystemAction(SystemActionType::LockWorkstation, "Lock command sent");
                return;
            }
            if (vk == 'D') {
                sendSystemAction(SystemActionType::ShowDesktop, "Show desktop command sent");
                return;
            }
            if (vk == VK_DELETE) {
                sendSystemAction(SystemActionType::SendCtrlAltDel, "Ctrl+Alt+Del sent");
                return;
            }
            if (vk == VK_RETURN) {
                toggleFullscreen();
                return;
            }
        }
        // Multi-Session Tab Navigation Hotkeys:
        if (shell_->isKeyDown(VK_CONTROL) && !shell_->isKeyDown(VK_MENU)) {
            if (vk == VK_TAB) {
                stepSessionTab(shell_->isKeyDown(VK_SHIFT));
                return;
            }
            if (vk == 'W' && activeTab_ == ActiveTab::RemoteSession && sessionTabs_.tabCount() > 0) {
                closeSessionTab(sessionTabs_.activeTabId());
                return;
            }
            if (vk == 'T' && activeTab_ == ActiveTab::RemoteSession) {
                switchTab(ActiveTab::Dashboard);
                focusedField_ = FocusedField::RemoteId;
                return;
            }
            if (vk >= '1' && vk <= '9' && !shell_->isKeyDown(VK_SHIFT) && sessionTabs_.tabCount() > 1 &&
                activeTab_ == ActiveTab::RemoteSession) {
                size_t tabIdx = static_cast<size_t>(vk - '1');
                if (tabIdx < sessionTabs_.tabCount()) {
                    switchToSessionTab(sessionTabs_.tabs()[tabIdx].id);
                    return;
                }
            }
            if (vk >= '1' && vk <= '4' && !shell_->isKeyDown(VK_SHIFT) && !anyModalActive()) {
                selectRailItem(vk - '1');
                return;
            }
        }

        if (vk == VK_F8 && activeTab_ == ActiveTab::RemoteSession) {
            remoteInputEnabled_ = !remoteInputEnabled_;
            if (!remoteInputEnabled_) network_.sendReleaseAllModifiers();
            showToast(remoteInputEnabled_ ? "Control on (F8)" : "View only (F8)");
            return;
        }
    }

    // Key-ups always reach the PCs, so a modal opening mid-keystroke never leaves a key held on them
    if (activeTab_ == ActiveTab::RemoteSession && focusedField_ == FocusedField::RemoteCanvas && remoteInputEnabled_ && (!isDown || !anyModalActive())) {
        flushPendingMouseMove();
        network_.sendKeyEvent(vk, scan, isDown, isExtended);
    }

    if (activeTab_ == ActiveTab::Fleet && (!isDown || (!anyModalActive() && !panelFocus()))) {
        if (fleetTypeAll_) {
            if (isDown && vk == 'V' && shell_->isKeyDown(VK_CONTROL)) {
                if (!fleet_.pasteToAll(scan, isExtended)) showToast("Couldn't paste. Another app is using the clipboard. Try again.", true);
            } else fleet_.sendKeyToAll(vk, scan, isDown, isExtended);
        } else if (fleetFocused_ != 0) {
            fleet_.sendKeyTo(fleetFocused_, vk, scan, isDown, isExtended);
        }
    }
}

// The other PC has the keyboard: its picture is up and nothing of CppDesk's is taking keys
bool AppUi::controllingRemote() const {
    if (activeTab_ != ActiveTab::RemoteSession || focusedField_ != FocusedField::RemoteCanvas || !remoteInputEnabled_ || whiteboardActive_ ||
        sessMore_ || sideOpen_ || deskPopover_ || showDisplayMenu_ || showAdminMenu_ || showQualityMenu_ || showAudioVolumePopup_ || anyModalActive()) {
        return false;
    }
    const ViewerSessionStats stats = network_.viewerStats();
    return stats.state == ViewerConnectionState::Connected && (stats.grantedPermissions & PERM_INPUT) != 0;
}

void AppUi::stepSessionTab(bool back) {
    const auto& tabs = sessionTabs_.tabs();
    if (tabs.size() < 2) return;
    size_t cur = 0;
    for (size_t i = 0; i < tabs.size(); ++i) {
        if (tabs[i].id == sessionTabs_.activeTabId()) cur = i;
    }
    switchToSessionTab(tabs[(cur + (back ? tabs.size() - 1 : 1)) % tabs.size()].id);
}

void AppUi::switchToSessionTab(uint32_t tabId, bool force, bool silent) {
    if (tabId == 0) return;
    if (!force && tabId == sessionTabs_.activeTabId()) return;
    clearShownAskPoints();

    // 1. Cache current active tab state and frame
    SessionTab* curTab = sessionTabs_.activeTab();
    if (curTab && curTab->id != tabId) {
        curTab->scaleMode = scaleMode_;
        curTab->remoteInputEnabled = remoteInputEnabled_;
        if (!frameBufferBgra_.empty()) {
            sessionTabs_.cacheActiveTabFrame(frameBufferBgra_.data(), frameBufferW_, frameBufferH_, displayedFrameSeq_, remoteCursor_);
        }
    }

    // 2. Select new tab
    if (!sessionTabs_.selectTab(tabId)) return;
    SessionTab* newTab = sessionTabs_.activeTab();
    if (!newTab) return;

    // 3. Restore per-tab state
    scaleMode_ = newTab->scaleMode;
    remoteInputEnabled_ = newTab->remoteInputEnabled;

    // 4. Switch network connection first so hardResetViewerUiState() does not wipe the restored frame
    auto vStats = network_.viewerStats();
    bool isSameDesk = (newTab->deskId != 0 && vStats.remoteDeskId == newTab->deskId &&
                       vStats.state == ViewerConnectionState::Connected && network_.isViewerActive());
    if (!isSameDesk) {
        if (sessionRecorder_.isRecording()) {
            sessionRecorder_.stopRecording();
        }
        if (network_.isVoiceIntercomActive()) {
            network_.stopVoiceIntercom();
        }
        prevViewerState_ = ViewerConnectionState::Disconnected;
        network_.disconnectViewer();
    }
    // What the PC of the session being left proved stays with its tab, for going back to it
    SessionTab* left = sessionTabs_.getTab(dialedTabId_);
    if (left) left->hostKey = network_.viewerHostKey();
    if (dialedTabId_ != newTab->id) {   // a command in the terminal box never goes along to another desk
        terminalInputText_.clear();
        for (SessionTab* tab : { left, newTab }) {
            if (!tab) continue;
            tab->termAt = tab->termHistory.size();
            tab->termDraft.clear();
        }
    }
    dialedTabId_ = newTab->id;
    if (!isSameDesk) {
        hardResetViewerUiState();
        if (!newTab->targetInput.empty()) {
            network_.connectToRemote(newTab->targetInput, newTab->password, newTab->requirePairedDeskId, newTab->hostKey);
        }
    }

    // 5. Restore cached frame buffer
    if (!newTab->cachedFrameBgra.empty() && newTab->cachedW > 0 && newTab->cachedH > 0) {
        frameBufferBgra_ = newTab->cachedFrameBgra;
        frameBufferW_ = newTab->cachedW;
        frameBufferH_ = newTab->cachedH;
        displayedFrameSeq_ = newTab->lastFrameSeq;
        remoteCursor_ = newTab->cursor;

        if (canvas_) {
            releaseImage(remoteBitmap_);
            remoteBitmap_ = canvas_->createImage(frameBufferW_, frameBufferH_, true);
            canvas_->updateImage(remoteBitmap_, frameBufferBgra_.data(), frameBufferW_ * 4,
                                 ui::Rect{0.0f, 0.0f, static_cast<float>(frameBufferW_), static_cast<float>(frameBufferH_)});
            bitmapW_ = frameBufferW_;
            bitmapH_ = frameBufferH_;
        }
    } else if (isSameDesk) {
        frameBufferBgra_.clear();
        frameBufferW_ = 0;
        frameBufferH_ = 0;
        displayedFrameSeq_ = 0;
        releaseImage(remoteBitmap_);
        bitmapW_ = 0;
        bitmapH_ = 0;
    }

    switchTab(ActiveTab::RemoteSession);
    std::string toastTitle = newTab->title.empty() ? (newTab->targetInput.empty() ? ("Desk " + std::to_string(newTab->deskId)) : newTab->targetInput) : newTab->title;
    if (!silent) showToast("Switched to tab: " + toastTitle);
    shell_->invalidate();
}

void AppUi::closeSessionTab(uint32_t tabId, bool quiet) {
    if (tabId == 0) return;
    clearShownAskPoints();

    bool wasActive = (tabId == sessionTabs_.activeTabId());
    SessionTab* tab = sessionTabs_.getTab(tabId);
    std::string tabName = tab ? (tab->title.empty() ? tab->targetInput : tab->title) : "Session";

    if (wasActive) {
        if (sessionRecorder_.isRecording()) {
            sessionRecorder_.stopRecording();
        }
        if (network_.isVoiceIntercomActive()) {
            network_.stopVoiceIntercom();
        }
        clearRewind();
        showRewindScrubber_ = false;
        rewindFrozen_ = false;
        rewindOffsetMs_ = 0;
        prevViewerState_ = ViewerConnectionState::Disconnected;
        network_.disconnectViewer();
        hardResetViewerUiState();
        terminalInputText_.clear();
    }

    sessionTabs_.closeTab(tabId);

    if (sessionTabs_.tabCount() > 0) {
        if (wasActive && !quiet) {
            switchToSessionTab(sessionTabs_.activeTabId(), true);
        }
        if (!quiet) showToast("Closed tab: " + tabName);
    } else {
        network_.forgetClipboardHistory();
        frameBufferBgra_.clear();
        frameBufferW_ = 0;
        frameBufferH_ = 0;
        displayedFrameSeq_ = 0;
        releaseImage(remoteBitmap_);
        bitmapW_ = 0;
        bitmapH_ = 0;
        if (!quiet) {
            switchTab(ActiveTab::Dashboard);
            showToast("Session closed");
        }
    }

    shell_->invalidate();
}

void AppUi::initiateConnection() {
    if (showUpdateRequiredModal_) {
        showToast("Update CppDesk to connect", true);
        return;
    }
    // A pasted cppdesk:// link or padded text dials what it names; parseDeskId already takes spaces and dashes
    if (remoteIdInput_.rfind("cppdesk://", 0) == 0) {
        remoteIdInput_.erase(0, 10);
        while (!remoteIdInput_.empty() && (remoteIdInput_.back() == '/' || remoteIdInput_.back() == '\\')) remoteIdInput_.pop_back();
    }
    remoteIdInput_.erase(0, remoteIdInput_.find_first_not_of(" \t"));
    remoteIdInput_.erase(remoteIdInput_.find_last_not_of(" \t") + 1);
    if (remoteIdInput_.empty()) {
        showToast("Enter a 9-digit desk ID", true);
        return;
    }

    if (glide_) {   // a glide never turns into a normal session: drop it before looking for a tab to reuse
        closeSessionTab(glide_->tabId);
        glide_.reset();
    }

    uint64_t targetDeskId = CryptoUtils::parseDeskId(remoteIdInput_);
    SessionTab* existing = (targetDeskId != 0) ? sessionTabs_.findTabByDeskId(targetDeskId) : sessionTabs_.findTabByTarget(remoteIdInput_);
    uint32_t targetTabId = 0;
    if (!existing) {
        targetTabId = sessionTabs_.createTab(targetDeskId, remoteIdInput_, "Desk " + remoteIdInput_);
        SessionTab* tab = sessionTabs_.getTab(targetTabId);
        if (tab) {
            tab->password = remotePasswordInput_;
            tab->state = ViewerConnectionState::ConnectingTcp;
        }
    } else {
        targetTabId = existing->id;
        existing->password = remotePasswordInput_;
        existing->state = ViewerConnectionState::ConnectingTcp;
        // A connection the user starts takes whoever answers (a reinstalled PC has a new key)
        existing->hostKey.reset();
        const ViewerSessionStats live = network_.viewerStats();
        if (live.state != ViewerConnectionState::Connected || live.remoteDeskId != existing->deskId) dropTalk(existing->id);   // else it only goes back to it
        if (dialedTabId_ == existing->id) dialedTabId_ = 0;
    }
    remotePasswordInput_.clear();

    switchToSessionTab(targetTabId, true);
}

void AppUi::openSendFileDialog() {
    shell_->chooseOpenFile("Send a file", "All files", "*.*", [this](std::optional<std::string> path) {
        if (!path) return;
        if (network_.sendFile(*path) > 0) {
            drawerTab_ = DrawerTab::FilesAndClip;
            showFileDrawer_ = true;
            showToast("Sending file...");
        } else {
            showToast("Connect to a remote desk first", true);
        }
    });
}

void AppUi::openPickFolderDialog(std::string& outPath) {
    // outPath is a member of this AppUi, so it outlives a dialog that answers later
    shell_->chooseFolder("Choose a folder to sync", [&outPath](std::optional<std::string> path) {
        if (path) outPath = *path;
    });
}

// 2026-12-25_12-03-10, for file names
std::string AppUi::fileTimeStamp() const {
    const std::string now = localTime(std::time(nullptr), "%Y-%m-%d_%H-%M-%S");
    return now.empty() ? std::to_string(shell_->nowMs()) : now;
}

// A name by date and time in the folder for received files that no file has yet
std::filesystem::path AppUi::newReceivedFile(const std::string& prefix, const std::string& ext) const {
    const std::filesystem::path dir = network_.fileTransferManager().receiveDirectory();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string stem = prefix + "_" + fileTimeStamp();
    std::filesystem::path path = dir / (stem + ext);
    for (int n = 2; std::filesystem::exists(path, ec); ++n) path = dir / (stem + "_" + std::to_string(n) + ext);   // another one in the same second
    return path;
}

bool AppUi::saveBgraSnapshotToBmp(const uint8_t* bgra, size_t bgraSize, int w, int h,
                                  const std::string& prefix, std::string& outFileName) {
    if (!bgra || w <= 0 || h <= 0) return false;
    const uint64_t rowStride = static_cast<uint64_t>(w) * 4ULL;
    const uint64_t imgSize64 = rowStride * static_cast<uint64_t>(h);
    if (imgSize64 == 0 || imgSize64 > UINT32_MAX - (sizeof(BmpFileHeader) + sizeof(BmpInfoHeader))) return false;
    if (bgraSize < imgSize64) return false;
    const uint32_t imgSize = static_cast<uint32_t>(imgSize64);

    const std::filesystem::path fullPath = newReceivedFile(prefix, ".bmp");
    outFileName = fullPath.filename().string();

    BmpFileHeader bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BmpFileHeader) + sizeof(BmpInfoHeader);
    bfh.bfSize = bfh.bfOffBits + imgSize;

    BmpInfoHeader bih{};
    bih.biSize = sizeof(BmpInfoHeader);
    bih.biWidth = w;
    bih.biHeight = -h;
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = 0;
    bih.biSizeImage = imgSize;

    std::ofstream out(fullPath, std::ios::binary);
    if (!out.is_open()) return false;
    out.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    out.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
    out.write(reinterpret_cast<const char*>(bgra), static_cast<std::streamsize>(imgSize));
    out.flush();
    const bool ok = out.good();
    out.close();
    return ok && !out.fail();
}

void AppUi::saveRemoteScreenshot() {
    if (frameBufferBgra_.empty() || frameBufferW_ <= 0 || frameBufferH_ <= 0) {
        showToast("No picture to capture yet", true);
        return;
    }

    std::string fileName;
    if (saveBgraSnapshotToBmp(frameBufferBgra_.data(), frameBufferBgra_.size(), frameBufferW_, frameBufferH_, "Screenshot", fileName)) {
        showToast("Saved " + fileName, false, 6000);
        toastAction_ = { "Open folder", [this, dir = std::filesystem::absolute(network_.fileTransferManager().receiveDirectory())]() { shell_->openFolder(dir); } };
    } else {
        showToast("Couldn't save the screenshot", true);
    }
}

void AppUi::refreshSystemServiceCache() {
    if (shell_->has(ui::Capability::WindowsService)) {
        cachedServiceState_ = shell_->serviceState();
    } else {
        cachedServiceState_ = ui::ServiceState::NotInstalled;
    }
    cachedUriProtocolReg_ = onWindowsShell() ? ShortcutManager::isUriProtocolRegistered() : false;
    systemServiceCacheValid_ = true;
    lastSystemServicePollMs_ = shell_->nowMs();
}

void AppUi::toggleScreenRecording() {
    if (sessionRecorder_.isRecording()) {
        std::string path = sessionRecorder_.currentFilePath();
        sessionRecorder_.stopRecording();
        if (sessionRecorder_.writeFailed()) return;   // onTick reports it

        std::error_code ec;
        uint64_t fsz = std::filesystem::file_size(path, ec);
        std::string fname = std::filesystem::path(path).filename().string();
        if (!ec) {
            char szBuf[64];
            if (fsz > 1024 * 1024) {
                std::snprintf(szBuf, sizeof(szBuf), "%.1f MB", static_cast<double>(fsz) / (1024.0 * 1024.0));
            } else {
                std::snprintf(szBuf, sizeof(szBuf), "%.1f KB", static_cast<double>(fsz) / 1024.0);
            }
            showToast("Recording saved: " + fname + " (" + szBuf + ")", false, 6000);
        } else {
            showToast("Recording saved: " + fname + "", false, 6000);
        }
        toastAction_ = { "Open folder", [this, dir = std::filesystem::absolute(path).parent_path()]() { shell_->openFolder(dir); } };
        shell_->invalidate();
    } else {
        if (frameBufferBgra_.empty() || frameBufferW_ <= 0 || frameBufferH_ <= 0) {
            showToast("No picture to record yet", true);
            return;
        }

        std::string dir = network_.fileTransferManager().receiveDirectory();
        std::filesystem::path recDir = std::filesystem::path(dir) / "Recordings";
        std::error_code ec;
        std::filesystem::create_directories(recDir, ec);

        std::filesystem::path fullPath = recDir / ("Recording_" + fileTimeStamp() + ".avi");
        if (sessionRecorder_.startRecording(fullPath.string(), frameBufferW_, frameBufferH_, 30,
                                            &SessionRecorder::steadyNowMs)) {
            sessionRecorder_.pushFrame(frameBufferBgra_.data(), frameBufferW_, frameBufferH_);
            showToast("Recording started");
            shell_->invalidate();
        } else {
            showToast("Couldn't start recording", true);
        }
    }
}

void AppUi::sendChatFromInput() {
    if (chatInput_.empty()) return;
    if (network_.sendChatMessage(chatInput_)) {
        chatInput_.clear();
        shell_->invalidate();
    } else {
        showChatNotSent();
    }
}

void AppUi::showChatNotSent() {
    showToast(network_.isCallerWaiting() ? "Not sent. Accept the connection first." : "Connect to a remote desk first", true);
}

void AppUi::toggleChat() {
    if (showFileDrawer_ && drawerTab_ == DrawerTab::LiveChat) {
        showFileDrawer_ = false;
        if (focusedField_ == FocusedField::ChatInput) focusedField_ = FocusedField::RemoteCanvas;   // not a box out of sight
    } else {
        if (focusedField_ == FocusedField::RemoteCanvas) network_.sendReleaseAllModifiers();   // the key-ups go to the chat box from here
        if (drawerTab_ == DrawerTab::Diagnostics) network_.setDiagnosticsActive(false);
        showFileDrawer_ = true;
        drawerTab_ = DrawerTab::LiveChat;
        network_.markChatRead();
        focusedField_ = FocusedField::ChatInput;
    }
    shell_->invalidate();
}

void AppUi::sendTerminalFromInput() {
    if (terminalInputText_.empty()) return;
    runTerminalCommand(terminalInputText_);
    terminalInputText_.clear();
    shell_->invalidate();
}

void AppUi::runTerminalCommand(const std::string& cmd) {
    network_.sendTerminalCommand(cmd);
    SessionTab* tab = sessionTabs_.activeTab();
    if (!tab) return;
    if (tab->termHistory.empty() || tab->termHistory.back() != cmd) tab->termHistory.push_back(cmd);
    if (tab->termHistory.size() > 100) tab->termHistory.erase(tab->termHistory.begin());
    tab->termAt = tab->termHistory.size();
}

void AppUi::stepTerminalHistory(bool older) {
    SessionTab* tab = sessionTabs_.activeTab();
    if (!tab || (older ? tab->termAt == 0 : tab->termAt >= tab->termHistory.size())) return;
    if (tab->termAt == tab->termHistory.size()) tab->termDraft = terminalInputText_;
    tab->termAt += older ? -1 : 1;
    terminalInputText_ = tab->termAt == tab->termHistory.size() ? tab->termDraft : tab->termHistory[tab->termAt];
    shell_->invalidate();
}

void AppUi::toggleShortcutsModal() {
    showShortcutsModal_ = !showShortcutsModal_;
    shell_->invalidate();
}

void AppUi::showToast(const std::string& message, bool isError, uint32_t durationMs) {
    toastAction_.reset();
    toastText_ = message;
    toastIsError_ = isError;
    toastExpireTick_ = shell_->nowMs() + (durationMs != 0 ? durationMs : isError ? 5000 : 3000);
    shell_->invalidate();
}

void AppUi::drawRewindScrubberBar(const UiRect& stage) {
    if (rewindScrubberAnimT_ <= 0.005f) return;
    float animAlpha = std::clamp(rewindScrubberAnimT_, 0.0f, 1.0f);
    float slideY = (1.0f - rewindScrubberAnimT_) * 48.0f;

    float barW = std::min(700.0f, stage.width() - 40.0f);
    float barH = 58.0f;
    float barLeft = stage.centerX() - barW * 0.5f;
    float barRight = barLeft + barW;
    float barTop = stage.bottom - barH - 18.0f + slideY;
    float barBottom = barTop + barH;
    UiRect barRect = { barLeft, barTop, barRight, barBottom };

    drawCardShadow(barRect, 14.0f, 1.2f * animAlpha);
    fillRoundRect(barRect, 14.0f, withAlpha(COL_BG_CARD, animAlpha));
    strokeRoundRect(barRect, 14.0f, withAlpha(COL_BORDER, animAlpha), 1.0f);

    float bx = barLeft + 14.0f;
    float by = barTop + 8.0f;

    std::string timeLbl;
    if (rewindOffsetMs_ == 0) {
        timeLbl = "Live. Drag to go back up to 60 seconds.";
    } else {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.1f seconds ago", static_cast<double>(rewindOffsetMs_) / 1000.0);
        timeLbl = buf;
    }
    drawText(timeLbl, { bx, by, bx + 240.0f, by + 16.0f }, ui::FontRole::Small, withAlpha((rewindOffsetMs_ > 0) ? COL_TEXT_ACCENT : COL_TEXT_SECONDARY, animAlpha));

    float trackY = by + 24.0f;
    float trackLeft = bx;
    float trackRight = barRight - 240.0f;
    UiRect trackRect = { trackLeft, trackY - 2.0f, trackRight, trackY + 2.0f };
    fillRoundRect(trackRect, 3.0f, withAlpha(COL_SEC_BTN_HV, animAlpha));

    float frac = std::clamp(1.0f - static_cast<float>(rewindOffsetMs_) / 60000.0f, 0.0f, 1.0f);
    float thumbX = trackLeft + frac * (trackRight - trackLeft);

    UiRect activeTrack = { trackLeft, trackY - 2.0f, thumbX, trackY + 2.0f };
    fillRoundRect(activeTrack, 3.0f, withAlpha(COL_PRIMARY_ACCENT, animAlpha));

    canvas_->fillEllipse(thumbX, trackY + 1.0f, 8.5f, 8.5f, rgba(0, 0, 0, 0.16f * animAlpha));
    canvas_->fillEllipse(thumbX, trackY, 8.0f, 8.0f, rgba(255, 255, 255, animAlpha));

    if (showRewindScrubber_) {
        rewindScrubberTrackRect_ = { trackLeft, trackY - 12.0f, trackRight, trackY + 12.0f };
        clickRegions_.push_back({ { trackLeft - 6.0f, trackY - 12.0f, trackRight + 6.0f, trackY + 12.0f }, "rewind_scrubber_track", [this, trackLeft, trackRight]() {
            draggingRewindScrubber_ = true;
            shell_->setMouseCapture(true);
            float trackW = trackRight - trackLeft;
            if (trackW <= 1.0f) return;
            float f = std::clamp((mouseX_ - trackLeft) / trackW, 0.0f, 1.0f);
            if (!std::isfinite(f)) return;
            rewindOffsetMs_ = static_cast<int64_t>((1.0f - f) * 60000.0f);
            rewindFrozen_ = (rewindOffsetMs_ > 0);
            if (rewindFrozen_) {
                uint64_t actualTs = 0;
                rewindBuffer_.getFrameAtOffset(rewindOffsetMs_, rewindCachedFrameBgra_, rewindCachedW_, rewindCachedH_, actualTs);
                ++rewindShown_;
            }
            shell_->invalidate();
        }});
    }

    float btnX = trackRight + 12.0f;
    float btnY = by + 10.0f;
    float btnH = 26.0f;

    UiRect stepPrevBtn = { btnX, btnY, btnX + 32.0f, btnY + btnH };
    drawButton("btn_rewind_prev", stepPrevBtn, "-1s",
               withAlpha(COL_SEC_BTN_BG, animAlpha), withAlpha(COL_SEC_BTN_HV, animAlpha), withAlpha(COL_TEXT_PRIMARY, animAlpha),
               7.0f, [this]() {
                   rewindOffsetMs_ = std::min<int64_t>(60000, rewindOffsetMs_ + 1000);
                   rewindFrozen_ = true;
                   uint64_t actualTs = 0;
                   rewindBuffer_.getFrameAtOffset(rewindOffsetMs_, rewindCachedFrameBgra_, rewindCachedW_, rewindCachedH_, actualTs);
                   ++rewindShown_;
                   shell_->invalidate();
               }, ui::FontRole::Small);

    UiRect stepNextBtn = { stepPrevBtn.right + 4.0f, btnY, stepPrevBtn.right + 36.0f, btnY + btnH };
    drawButton("btn_rewind_next", stepNextBtn, "+1s",
               withAlpha(COL_SEC_BTN_BG, animAlpha), withAlpha(COL_SEC_BTN_HV, animAlpha), withAlpha(COL_TEXT_PRIMARY, animAlpha),
               7.0f, [this]() {
                   rewindOffsetMs_ = std::max<int64_t>(0, rewindOffsetMs_ - 1000);
                   rewindFrozen_ = (rewindOffsetMs_ > 0);
                   if (rewindFrozen_) {
                       uint64_t actualTs = 0;
                       rewindBuffer_.getFrameAtOffset(rewindOffsetMs_, rewindCachedFrameBgra_, rewindCachedW_, rewindCachedH_, actualTs);
                       ++rewindShown_;
                   }
                   shell_->invalidate();
               }, ui::FontRole::Small);

    UiRect copyBtn = { stepNextBtn.right + 6.0f, btnY, stepNextBtn.right + 76.0f, btnY + btnH };
    drawButton("btn_rewind_copy", copyBtn, "Snapshot",
               withAlpha(COL_SEC_BTN_BG, animAlpha), withAlpha(COL_SEC_BTN_HV, animAlpha), withAlpha(COL_TEXT_PRIMARY, animAlpha),
               7.0f, [this]() {
                   const auto& buf = rewindFrozen_ ? rewindCachedFrameBgra_ : frameBufferBgra_;
                   int sw = rewindFrozen_ ? rewindCachedW_ : frameBufferW_;
                   int sh = rewindFrozen_ ? rewindCachedH_ : frameBufferH_;
                   std::string fileName;
                   if (saveBgraSnapshotToBmp(buf.data(), buf.size(), sw, sh, "RewindSnapshot", fileName)) {
                       showToast("Snapshot saved: " + fileName);
                   } else {
                       showToast("Couldn't save the snapshot", true);
                   }
               }, ui::FontRole::Small, withAlpha(COL_TEXT_ACCENT, animAlpha));

    UiRect liveBtn = { copyBtn.right + 6.0f, btnY, copyBtn.right + 58.0f, btnY + btnH };
    drawButton("btn_rewind_live", liveBtn, "Live",
               withAlpha(COL_PRIMARY_ACCENT, animAlpha),
               withAlpha(COL_PRIMARY_ACCENT_HV, animAlpha),
               withAlpha(COL_TEXT_ON_ACCENT, animAlpha), 7.0f, [this]() {
                   rewindOffsetMs_ = 0;
                   rewindFrozen_ = false;
                   showRewindScrubber_ = false;
                   displayedFrameSeq_ = 0;
                   { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
                   showToast("Back to live");
                   shell_->invalidate();
               }, ui::FontRole::Small);
}

void AppUi::drawOmnibarModal(float width, float height, float modalProgress) {
    if (!showOmnibarModal_ && modalProgress <= 0.005f) return;
    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));

    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_omni_scrim", [this]() {
        showOmnibarModal_ = false;
        focusedField_ = FocusedField::None;
    }, false });

    float mw = std::min(640.0f, width - 24.0f);
    float mh = omnibarHasOutput_ ? 460.0f : 288.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_omni_absorb", []() {}, false });

    float scale = 0.96f + 0.04f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one

    drawCardSurface(modal, 16.0f, 1.0f);

    float mx = modal.left + 20.0f;
    float mrx = modal.right - 20.0f;
    float my = modal.top + 16.0f;

    UiRect searchBox = { mx, my, mrx - 36.0f, my + 38.0f };
    drawTextField("field_omni_search", FocusedField::OmnibarInput, searchBox,
                  omnibarQuery_, "Search commands, like ipconfig or ping", false);

    UiRect closeBtn = { mrx - 30.0f, my + 4.0f, mrx, my + 34.0f };
    drawButton("modal_omni_close", closeBtn, kCross, ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 8.0f, [this]() {
        showOmnibarModal_ = false;
        focusedField_ = FocusedField::None;
    }, ui::FontRole::Small);

    my += 46.0f;

    if (omnibarSelectedIndex_ >= (int)omnibarFiltered_.size()) {
        omnibarSelectedIndex_ = std::max(0, (int)omnibarFiltered_.size() - 1);
    }

    float listH = 200.0f;
    UiRect listBox = { mx, my, mrx, my + listH };
    fillRoundRect(listBox, 8.0f, COL_BG_SUBTLE);
    strokeRoundRect(listBox, 8.0f, COL_BORDER, 1.0f);

    if (omnibarFiltered_.empty()) {
        drawText("No matching commands.", listBox,
                 ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center, ui::VAlign::Center);
    } else {
        float itemH = 36.0f;
        const int totalItems = static_cast<int>(omnibarFiltered_.size());
        const int maxItems = std::min(totalItems, 5);
        const int startIdx = std::clamp(omnibarSelectedIndex_ - maxItems + 1, 0, std::max(0, totalItems - maxItems));
        for (int row = 0; row < maxItems; ++row) {
            const int i = startIdx + row;
            const auto& cmd = omnibarFiltered_[i];
            bool isSel = (i == omnibarSelectedIndex_);
            UiRect itemR = { listBox.left + 4.0f, listBox.top + 4.0f + row * itemH, listBox.right - 4.0f, listBox.top + 4.0f + (row + 1) * itemH - 2.0f };

            // Instant highlight: the palette is used too often to animate (frequency of use)
            if (isSel) fillRoundRect(itemR, 6.0f, COL_BG_RAISED);

            UiRect catBadge = { itemR.left + 8.0f, itemR.top + 7.0f, itemR.left + 74.0f, itemR.bottom - 7.0f };
            fillRoundRect(catBadge, 4.0f, isSel ? COL_BG_SUBTLE : COL_BG_CARD);
            drawText(cmd.category, catBadge, ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Center, ui::VAlign::Center);

            // In the narrower card the command takes only what it needs, so the title stays whole
            const float cmdW = mw < 640.0f ? std::min(156.0f, std::ceil(canvas_->measureTextWidth(cmd.commandLine, ui::FontRole::Small)) + 4.0f) : 156.0f;
            drawText(cmd.title, { catBadge.right + 10.0f, itemR.top + 6.0f, itemR.right - 14.0f - cmdW, itemR.bottom - 6.0f },
                     isSel ? ui::FontRole::BodyBold : ui::FontRole::Body, COL_TEXT_PRIMARY, ui::HAlign::Leading, ui::VAlign::Center);
            drawText(cmd.commandLine, { itemR.right - 10.0f - cmdW, itemR.top + 6.0f, itemR.right - 10.0f, itemR.bottom - 6.0f },
                     ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Trailing, ui::VAlign::Center);

            clickRegions_.push_back({ itemR, "omni_item_" + std::to_string(i), [this, i, cmd]() {
                omnibarSelectedIndex_ = i;
                network_.sendCommandPaletteExec(cmd.commandLine);
                omnibarLastOutput_ = "Running: " + cmd.commandLine + "...";
                omnibarHasOutput_ = true;
            }});
        }
    }

    my += listH + 10.0f;

    if (omnibarHasOutput_) {
        UiRect outBox = { mx, my, mrx, modal.bottom - 16.0f };
        // Same console colours as the drawer terminal, in both themes
        fillRoundRect(outBox, 8.0f, rgba(28, 28, 30));

        std::string outHdr = "Output \xC2\xB7 exit code " + std::to_string(omnibarLastExitCode_);
        drawText(outHdr, { outBox.left + 10.0f, outBox.top + 8.0f, outBox.right - 10.0f, outBox.top + 22.0f },
                 ui::FontRole::Small, rgba(174, 174, 180));

        const std::string displayOut = omnibarLastOutput_.empty() ? "No output." : shorten(omnibarLastOutput_, 503);
        drawText(displayOut, { outBox.left + 10.0f, outBox.top + 26.0f, outBox.right - 10.0f, outBox.bottom - 8.0f },
                 ui::FontRole::Mono, rgba(229, 229, 234), ui::HAlign::Leading, ui::VAlign::Top);
    }

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::toggleFullscreen() {
    if (glide_ && glide_->inside) {   // in a glide, leaving full screen and going home are the same thing
        glideHomeNow(shell_->nowMs());
        return;
    }
    if (shell_->setFullscreen(!isFullscreen_)) {
        isFullscreen_ = !isFullscreen_;
        // What floats belongs to the bar that is going away; left open unseen it would hold the mouse
        sessMore_ = sideOpen_ = showDisplayMenu_ = showAdminMenu_ = showQualityMenu_ = showAudioVolumePopup_ = false;
        if (deskPopover_) closeDeskPopover();
    }
}

void AppUi::glideTick(uint64_t nowMs, const ViewerSessionStats& viewer, bool hosting) {
    if (glide_ && glide_->inside) {
        const SessionTab* tab = sessionTabs_.getTab(glide_->tabId);
        // Failed or ended (Error can come before any frame): slide home. Reconnecting and connecting are left alone.
        if (!tab || viewer.state == ViewerConnectionState::Error || viewer.state == ViewerConnectionState::Disconnected) {
            const auto host = identity_.findPairedHost(glide_->deskId);
            const std::string name = host ? peerName(host->hostname) : CryptoUtils::formatDeskId(glide_->deskId);
            std::string toast = name + ": " + viewer.statusMessage;
            if (viewer.statusMessage.find("already in an active remote session") != std::string::npos)   // HostBusy
                toast = name + " is in use by someone else";
            else if (viewer.statusMessage.find("not paired with the host") != std::string::npos)
                toast = name + " no longer accepts this pairing. Connect to pair again.";
            if (tab) closeSessionTab(glide_->tabId);   // no live session left to release modifiers on
            glideHomeNow(nowMs, toast);
            glide_.reset();
            return;
        }
        // Minimised or hidden (tray, Win+D) mid-glide: go home and leave the window as the user put it. Only once the
        // window has been seen shown, since a shell may report the restore after glideOut late.
        const ui::WindowPresence presence = shell_->windowPresence();
        if (presence == ui::WindowPresence::Shown) glide_->seenShown = true;
        if (presence != ui::WindowPresence::Shown && glide_->seenShown) {
            glide_->prevPresence = presence;
            glideHomeNow(nowMs);
        } else if (const std::optional<ui::Point> c = shell_->cursorScreenPos()) {
            // The window fills one monitor, so its home edge may be a seam the cursor crosses: a point past the edge
            // counts as on it. Polled, since a warp sends no motion event.
            const ui::Rect& m = glide_->monitor;
            const ui::Point p{std::clamp(c->x, m.left, m.right - 1), std::clamp(c->y, m.top, m.bottom - 1)};
            if (glideHome_.update(m, p, nowMs)) glideHomeNow(nowMs);
        }
        return;
    }
    if (glide_ && !sessionTabs_.getTab(glide_->tabId)) glide_.reset();   // its tab was closed
    // Looking at the live session from the tab bar is not idle.
    if (glide_ && activeTab_ == ActiveTab::RemoteSession && sessionTabs_.activeTabId() == glide_->tabId) glide_->homeSinceMs = nowMs;
    if (glide_ && nowMs - glide_->homeSinceMs >= 60000) {   // home and idle for a minute: disconnect
        closeSessionTab(glide_->tabId, activeTab_ != ActiveTab::RemoteSession);   // never yank someone out of Settings
        glide_.reset();
    }
    const AppSettings& gs = identity_.settings();
    if (!glide_ && !gs.glideLeft && !gs.glideRight && !gs.glideTop && !gs.glideBottom) return;   // nothing placed
    const std::optional<ui::Point> cursor = shell_->cursorScreenPos();
    const uint32_t glideTab = glide_ ? glide_->tabId : 0;
    const auto& tabs = sessionTabs_.tabs();
    const bool otherSession = std::any_of(tabs.begin(), tabs.end(), [&](const SessionTab& t) { return t.id != glideTab; }) ||
                              (network_.isViewerActive() && !glide_);
    if (glidePaused(otherSession, fleet_.size() > 0, hosting, cursor.has_value())) {
        glideDwell_.reset();
        return;
    }
    const ui::Rect desk = shell_->desktopBounds();
    GlideEdge edge = GlideEdge::Off;
    // glideEdgeAt has no outer bound: a stale or off-desktop position (beyond 1 px) must never count as an edge.
    if (cursor->x >= desk.left - 1 && cursor->x <= desk.right && cursor->y >= desk.top - 1 && cursor->y <= desk.bottom)
        edge = glideEdgeAt(desk, *cursor);
    if (glidePcAt(identity_.settings(), edge) == 0) edge = GlideEdge::Off;
    if (const GlideEdge fired = glideDwell_.update(edge, nowMs); fired != GlideEdge::Off) glideOut(fired, *cursor, nowMs);
}

void AppUi::glideOut(GlideEdge edge, ui::Point cursor, uint64_t nowMs) {
    const uint64_t deskId = glidePcAt(identity_.settings(), edge);
    // Discovery's address is spoofable: only a paired PC seen directly, dialled with its desk ID required.
    const auto members = FleetManager::eligibleMembers(identity_, network_.discoveredPeers());
    const auto target = std::find_if(members.begin(), members.end(), [&](const FleetMember& m) { return m.deskId == deskId; });
    if (target == members.end()) {
        const auto said = glideOfflineNotifiedMs_.find(deskId);
        if (said != glideOfflineNotifiedMs_.end() && nowMs - said->second < 60000) return;
        glideOfflineNotifiedMs_[deskId] = nowMs;
        const auto host = identity_.findPairedHost(deskId);
        const std::string name = host ? peerName(host->hostname) : CryptoUtils::formatDeskId(deskId);
        if (notificationMgr_) notificationMgr_->notify(NotificationType::GeneralInfo, "Glide", name + " is offline", identity_.settings());
        return;
    }
    if (glide_ && glide_->deskId != deskId) {   // the window holds one connection
        closeSessionTab(glide_->tabId);
        glide_.reset();
    }

    const ui::WindowPresence prevPresence = shell_->windowPresence();
    shell_->setWindowPresence(ui::WindowPresence::Shown);
    // shortcut: the shell cannot say which monitor the window is on, so a windowed window always moves to the cursor's
    // monitor's top-left (also where it returns to); add a window-monitor query to the shell if that bothers people.
    if (!isFullscreen_) {   // macOS: a full-screen window must never be moved
        shell_->moveWindowToMonitorAt(cursor);
        toggleFullscreen();
    }
    shell_->bringToFront();
    const ui::Rect monitor = shell_->monitorBoundsAt(cursor);
    shell_->warpCursor(glideEntryPoint(monitor, edge, glideAlong(monitor, edge, cursor)));

    const SessionTab* open = glide_ ? sessionTabs_.getTab(glide_->tabId) : nullptr;
    const uint32_t tabId = open ? open->id : sessionTabs_.createTab(deskId, target->address, target->name);
    if (!open) sessionTabs_.getTab(tabId)->requirePairedDeskId = deskId;   // empty password: never a password fallback
    switchToSessionTab(tabId, true, true);   // skips the reconnect when still connected to this PC

    glideHome_.arrive(glideOpposite(edge));
    glideSlideT_ = 0.0f;
    glideSlideVel_ = 0.0f;
    glide_ = GlideState{ deskId, edge, tabId, true, 0, prevPresence, glideAlong(shell_->desktopBounds(), edge, cursor), false, monitor };
    shell_->invalidate();
}

void AppUi::glideHomeNow(uint64_t nowMs, const std::string& toast) {
    network_.sendReleaseAllModifiers();   // first: no key stays held on the PC left behind
    switchTab(ActiveTab::Dashboard);      // the remote picture slides out
    if (isFullscreen_ && shell_->setFullscreen(false)) isFullscreen_ = false;   // macOS: before minimising or hiding
    shell_->setWindowPresence(glide_->prevPresence);
    shell_->warpCursor(glideReturnPoint(shell_->desktopBounds(), glide_->edge, glide_->along));
    glide_->inside = false;
    glide_->homeSinceMs = nowMs;
    glideDwell_.reset();
    if (!toast.empty()) showToast(toast, true);
    shell_->invalidate();
}

void AppUi::applyWindowThemeAttribute() {
    shell_->setDarkTitleBar(identity_.settings().darkTheme);
}

// ---------------- Shell-facing input and window events ----------------

void AppUi::onWheel(float /*dx*/, float dy, float x, float y) {
    mouseX_ = x;
    mouseY_ = y;
    onMouseWheel(static_cast<int>(std::lround(dy)));
}

void AppUi::onKey(const KeyEvent& e) {
    onKeyEvent(e.vk, e.scan, e.down, e.extended);
}

void AppUi::onText(const std::string& utf8) {
    // The text handler takes UTF-16 units (it joins surrogate pairs itself), so decode and re-split.
    const auto* s = reinterpret_cast<const unsigned char*>(utf8.data());
    const size_t n = utf8.size();
    for (size_t i = 0; i < n;) {
        unsigned char b = s[i];
        int len = (b < 0x80) ? 1 : ((b >> 5) == 0x6) ? 2 : ((b >> 4) == 0xE) ? 3 : ((b >> 3) == 0x1E) ? 4 : 0;
        if (len == 0 || i + len > n) { ++i; continue; }   // invalid lead byte or truncated sequence
        char32_t cp = (len == 1) ? b : (b & (0x7F >> len));
        bool ok = true;
        for (int k = 1; k < len; ++k) {
            if ((s[i + k] & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if (!ok) { ++i; continue; }
        i += len;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            onCharInput(static_cast<char16_t>(0xD800 + (cp >> 10)));
            onCharInput(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
        } else {
            onCharInput(static_cast<char16_t>(cp));
        }
    }
}

void AppUi::refreshHostPermissions() {
    hostPermsPolledMs_ = shell_->nowMs();
    if (snapshotHostPerms_) {
        hostPerms_ = *snapshotHostPerms_;
        return;
    }
    if (!shell_->has(ui::Capability::HostPermissions)) {
        hostPerms_ = {};
        return;
    }
    hostPerms_ = shell_->hostPermissions();
    if (hostPerms_.screenRecording) {   // granted: nothing to restart for
        hostPermsOpenedSettings_ = false;
        hostPermsReturned_ = false;
    }
}

void AppUi::openHostPermission(ui::HostPermission which) {
    shell_->requestHostPermission(which);
    shell_->openHostPermissionSettings(which);
    if (which == ui::HostPermission::ScreenRecording) hostPermsOpenedSettings_ = true;
    shell_->invalidate();
}

// The "allow screen sharing" card that replaces "Ready for connections" while a macOS permission is missing.
float AppUi::drawHostPermissionCard(float x, float rx, float y, const ui::HostPermissionCard& card, bool draw) {
    const float top = y;
    auto wrapped = [&](const std::string& s, ui::Color c) {
        const float h = canvas_->measureTextBlock(s, ui::FontRole::Tooltip, rx - x).y;
        if (draw) drawText(s, { x, y, rx, y + h }, ui::FontRole::Tooltip, c);
        y += h;
    };
    if (draw) drawText(card.title, { x, y, rx, y + 22.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    y += 24.0f;
    wrapped(card.body, COL_TEXT_SECONDARY);
    for (const auto& row : card.rows) {
        y += 10.0f;
        const size_t colon = row.label.find(": ");
        if (draw) {
            const float btnW = 56.0f;
            drawText(row.label.substr(0, colon), { x, y, rx - btnW - 2.0f, y + 28.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            drawButton(row.which == ui::HostPermission::ScreenRecording ? "btn_perm_screen" : "btn_perm_access",
                       { rx - btnW, y, rx, y + 28.0f }, "Allow...",
                       COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f,
                       [this, which = row.which]() { openHostPermission(which); }, ui::FontRole::Small);
        }
        y += 30.0f;
        if (colon != std::string::npos) wrapped(row.label.substr(colon + 2), COL_TEXT_SECONDARY);
    }
    if (card.needsRestart) {
        y += 12.0f;
        if (draw) drawButton("btn_perm_restart", { x, y, rx, y + 32.0f }, "Restart CppDesk",
                             COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f,
                             [this]() { shell_->relaunchApp(); }, ui::FontRole::Small);
        y += 32.0f;
    }
    return y - top;
}

void AppUi::onFocusChanged(bool focused) {
    if (focused) systemReducedMotion_ = shell_->systemPrefersReducedMotion();
    if (!focused) {
        guideKeyHeld_ = 0;
        shortcutHeld_ = 0;
        mouseLeftDown_ = false;
        askDrag_ = askSwallowUp_ = false;
        endVolumeDrag();
        draggingRewindScrubber_ = false;
        draggingPlayerScrubber_ = false;
        draggingSettingsScrollbar_ = false;
        pressedWidgetId_.clear();
        if (fleetPressedDesk_ != 0) {
            fleet_.sendMouseButtonTo(fleetPressedDesk_, MouseButtonId::Left, false, 0.5f, 0.5f);
            fleetPressedDesk_ = 0;
        }
        if (whiteboardStrokeActive_) {
            whiteboardStrokeActive_ = false;
            auto finished = network_.whiteboardManager().finishStroke();
            if (!finished.points.empty()) network_.sendWhiteboardStroke(finished);
        }
        remoteCanvasPressedMask_ = 0;
        shell_->setMouseCapture(false);
        network_.sendReleaseAllModifiers();
        fleet_.releaseModifiers(0);
        shell_->invalidate();
        return;
    }
    if (notificationMgr_) {
        notificationMgr_->stopFlash();
    }
    if (hostPermissionsActive()) {   // back from System Settings, perhaps: look again at once
        refreshHostPermissions();
        if (hostPermsOpenedSettings_ && !hostPerms_.screenRecording) hostPermsReturned_ = true;
        shell_->invalidate();
    }
    if (activeTab_ == ActiveTab::RemoteSession) {
        network_.markViewerCanvasFullDirty();
        displayedFrameSeq_ = 0;
        shell_->invalidate();
    }
}

void AppUi::onMouseLeave() {
    mouseInsideClient_ = false;
    trackingMouseLeave_ = false;
    hoveredWidgetId_.clear();
    hoveredIsTextInput_ = false;
    shell_->invalidate();
}

void AppUi::onCaptureLost() {
    mouseLeftDown_ = false;
    askDrag_ = false;
    if (draggingPanelEdge_) commitPanelDrag();
    endVolumeDrag();
    draggingRewindScrubber_ = false;
    draggingPlayerScrubber_ = false;
    draggingSettingsScrollbar_ = false;
    pressedWidgetId_.clear();
    if (fleetPressedDesk_ != 0) {
        fleet_.sendMouseButtonTo(fleetPressedDesk_, MouseButtonId::Left, false, 0.5f, 0.5f);
        fleetPressedDesk_ = 0;
    }
    if (whiteboardStrokeActive_) {
        whiteboardStrokeActive_ = false;
        auto finished = network_.whiteboardManager().finishStroke();
        if (!finished.points.empty()) network_.sendWhiteboardStroke(finished);
    }
    remoteCanvasPressedMask_ = 0;
    shell_->invalidate();
}

ui::CursorShape AppUi::cursorShape() const {
    if (draggingPanelEdge_ || hoveredWidgetId_ == "deskpal_edge") return ui::CursorShape::ResizeH;
    if (hoveredIsTextInput_) return ui::CursorShape::IBeam;
    if (!hoveredWidgetId_.empty() && hoveredWidgetId_ != "tour_scrim") return ui::CursorShape::Hand;
    return ui::CursorShape::Arrow;
}

void AppUi::onResized() {
    activeTooltipText_.clear();
    tooltipAnimT_ = 0.0f;
    tooltipAnimVel_ = 0.0f;
    shell_->invalidate();
}

void AppUi::onTick() {
    uint64_t tickNow = shell_->nowMs();
    tickAi();
    askTick();
    givePanelWidth();
    // Only the window locks, and not during a session. An unattended PC still answers, so it can be updated from afar.
    if (latestUpdateInfo_.mandatory && !updateLockLifted_ && !showUpdateRequiredModal_ && !network_.isViewerActive() && fleet_.size() == 0) {
        showUpdateRequiredModal_ = true;
        shell_->invalidate();
    }
    if (sessionRecorder_.writeFailed()) {
        if (!recordingFailureReported_) {
            recordingFailureReported_ = true;
            showToast("Recording stopped. Couldn't write the file. Check the free disk space.", true);
        }
    } else {
        recordingFailureReported_ = false;
    }
    {
        bool doneReady = false;
        bool doneOk = false;
        std::string doneMsg;
        {
            std::lock_guard<std::mutex> lk(downloadDoneBox_->mtx);
            if (downloadDoneBox_->ready) {
                doneReady = true;
                doneOk = downloadDoneBox_->ok;
                doneMsg = std::move(downloadDoneBox_->message);
                downloadDoneBox_->ready = false;
            }
        }
        if (doneReady) {
            updateStatusMsg_ = doneMsg;
            if (!doneOk) {
                isDownloadingUpdate_ = false;
                const bool notVerified = doneMsg == AutoUpdater::kNotVerified;
                showToast(doneMsg, true, notVerified ? 20000 : 0);
                if (notVerified) {   // pressing again will hardly help, so nobody may be locked out by it
                    updateLockLifted_ = true;
                    showUpdateRequiredModal_ = false;
                    showPeerMismatchModal_ = false;
                    updateStatusText_ = "The update could not be verified";
                    toastAction_ = { "Open page", [this]() { shell_->openUrl("https://github.com/oocsng/cppdesk/releases/latest"); } };
                }
            }
            shell_->invalidate();
        }
    }
    {
        PendingPeerMismatch mismatch;
        std::vector<std::string> notices;
        {
            std::lock_guard<std::mutex> lk(pendingNetEventsMutex_);
            if (pendingPeerMismatch_.pending) {
                mismatch = std::move(pendingPeerMismatch_);
                pendingPeerMismatch_ = {};
            }
            if (!pendingUpgradeNotices_.empty()) {
                notices = std::move(pendingUpgradeNotices_);
                pendingUpgradeNotices_.clear();
            }
        }
        if (mismatch.pending) {
            peerMismatchHostVer_ = mismatch.hostVer;
            peerMismatchViewerVer_ = mismatch.viewerVer;
            showPeerMismatchModal_ = true;
            showUpdateRequiredModal_ = true;
            triggerUpdateCheck(false);
            shell_->invalidate();
        }
        for (const auto& senderVersion : notices) {
            showToast("The connected desk runs CppDesk v" + senderVersion + ". Update recommended.");
        }
    }
    if (const wayland::ShareNotice notice = currentShareNotice();
        notice.state != shareNoticeSeen_.state || notice.reason != shareNoticeSeen_.reason) {
        shareNoticeSeen_ = notice;
        if (wayland::isShareEnd(notice.state) && !snapshotShareNotice_) {   // the host ended the session: say why
            showToast(wayland::describeShareNotice(notice).title + ", so the other person was disconnected.", true);
        }
        shell_->invalidate();
    }
    if (currentHostMicLive() != hostMicLiveSeen_) {
        hostMicLiveSeen_ = currentHostMicLive();
        shell_->invalidate();
    }
    if (std::string token; !snapshotShareNotice_ && network_.takeRestoreTokenForSave(token)) {
        AppSettings ns = identity_.settings();
        ns.waylandRestoreToken = token;   // the desktop's remembered answer, kept with the other settings
        identity_.updateSettings(ns);
    }
    if (hostPermissionsActive() && !snapshotHostPerms_ && tickNow - hostPermsPolledMs_ >= 1000) {
        const ui::HostPermissionStatus before = hostPerms_;
        refreshHostPermissions();
        if (before.screenRecording != hostPerms_.screenRecording || before.accessibility != hostPerms_.accessibility) {
            shell_->invalidate();
        }
    }
    if (activeTab_ == ActiveTab::Settings && settingsPage_ == SettingsPage::General &&
        tickNow - lastSystemServicePollMs_ >= 1000) {
        const ui::ServiceState prevSvc = cachedServiceState_;
        const bool prevUri = cachedUriProtocolReg_;
        refreshSystemServiceCache();
        if (prevSvc != cachedServiceState_ || prevUri != cachedUriProtocolReg_) {
            shell_->invalidate();
        }
    }
    if (fleetOpenDesk_ != 0 && tickNow >= fleetOpenAtMs_) {   // a tile's Open: dial it in a session tab, keep the rest
        remoteIdInput_ = CryptoUtils::formatDeskId(fleetOpenDesk_);
        fleetOpenDesk_ = 0;
        fleetKeepOnLeave_ = true;
        initiateConnection();
        fleetKeepOnLeave_ = false;
    }
    if (remoteFilePane_.expireLoading(tickNow)) {
        showToast(remoteFilePane_.statusMessage, true);
        shell_->invalidate();
    }
    // Poll remote file/process responses regardless of drawer visibility
    if (network_.hasNewRemoteFileList()) {
        auto resp = network_.latestRemoteFileList();
        remoteFilePane_.isLoading = false;
        if (resp.statusCode == 0) {
            if (resp.currentPath != remoteFilePane_.currentPath) remoteFilePane_.scrollOffset = 0.0f;
            remoteFilePane_.selectedIndex = -1;
            remoteFilePane_.lastClickIndex = -1;
            remoteFilePane_.currentPath = resp.currentPath;
            remoteFilePane_.entries = std::move(resp.entries);
            fileBrowserInputRemotePath_ = (resp.currentPath == "$DRIVES$") ? std::string() : resp.currentPath;
            remoteFilePane_.statusMessage.clear();
        } else {
            remoteFilePane_.statusMessage = resp.errorMessage;
            showToast("Remote file error: " + resp.errorMessage, true);
        }
        shell_->invalidate();
    }
    if (network_.hasNewRemoteFileAction()) {
        auto resp = network_.latestRemoteFileAction();
        showToast(resp.message, resp.statusCode != 0);
        network_.requestRemoteFileList(remoteFilePane_.currentPath.empty() ? "$DRIVES$" : remoteFilePane_.currentPath);
        shell_->invalidate();
    }
    if (network_.hasNewProcessLaunchResp()) {
        auto resp = network_.latestProcessLaunchResp();
        showToast(resp.statusMessage, resp.success == 0);
        if (showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics) {
            network_.setDiagnosticsActive(true);
        }
        shell_->invalidate();
    }
    auto vStats = network_.viewerStats();
    if (vStats.state == ViewerConnectionState::Connected &&
        prevViewerState_ != ViewerConnectionState::Connected) {
        const bool glideHome = glide_ && !glide_->inside;   // sent home before it connected: stay where the user is
        if (!glideHome) switchTab(ActiveTab::RemoteSession);
        // A new connection gets its own pairing offer, even when no tick saw the old one end
        pairOfferShown_ = showPairOfferModal_ = false;
        loadOpenPage();
        scaleMode_ = static_cast<ScaleMode>(std::clamp<int>(identity_.settings().defaultScaleMode, 0, 3));
        if (vStats.remoteAddress.find("127.0.0.1") != std::string::npos ||
            vStats.remoteDeskId == identity_.deskId()) {
            remoteInputEnabled_ = false;
            if (!glideHome) showToast("Connected to this PC in view only. Press F8 to take control.");
        } else {
            remoteInputEnabled_ = true;
            if (!glideHome) showToast("Connected to " + profile::splitWireName(vStats.remoteHostname).name);
        }

        SessionTab* activeTab = sessionTabs_.activeTab();
        if (activeTab) {
            activeTab->state = ViewerConnectionState::Connected;
            activeTab->deskId = vStats.remoteDeskId;
            activeTab->remoteHostname = vStats.remoteHostname;
            if (!vStats.remoteHostname.empty()) {
                activeTab->title = profile::splitWireName(vStats.remoteHostname).name;
            }
            activeTab->connectedSinceTickMs = tickNow;
        }
    } else if (vStats.state == ViewerConnectionState::Error &&
               prevViewerState_ != ViewerConnectionState::Error) {
        SessionTab* activeTab = sessionTabs_.activeTab();
        if (activeTab) {
            activeTab->state = ViewerConnectionState::Error;
            activeTab->statusMessage = vStats.statusMessage;
        }
        showToast(vStats.statusMessage, true);
        if (sessionTabs_.tabCount() <= 1) {
            if (activeTab && vStats.retryHelps && !activeTab->targetInput.empty() && !glide_) {
                toastAction_ = { "Try again", [this, id = activeTab->id]() { retryTab(id); } };
            }
            switchTab(ActiveTab::Dashboard);
        }
    } else if (prevViewerState_ == ViewerConnectionState::Connected &&
               vStats.state == ViewerConnectionState::Disconnected) {
        if (sessionRecorder_.isRecording()) {
            sessionRecorder_.stopRecording();
        }
        if (network_.isVoiceIntercomActive()) {
            network_.stopVoiceIntercom();
        }
        clearRewind();
        showRewindScrubber_ = false;
        rewindFrozen_ = false;
        rewindOffsetMs_ = 0;
        const std::string hName = prevViewerHostname_.empty() ? "the remote desk" : peerName(prevViewerHostname_);
        showToast("The session with " + hName + " ended");   // this side did not end it
        if (notificationMgr_) {
            notificationMgr_->notify(NotificationType::SessionDropped, "Session ended",
                                     "The session with " + hName + " ended.", identity_.settings());
        }
        SessionTab* activeTab = sessionTabs_.activeTab();
        if (activeTab) {
            activeTab->state = ViewerConnectionState::Disconnected;
        }
        if (sessionTabs_.tabCount() <= 1) {
            hardResetViewerUiState();
            sessionTabs_.closeAllTabs();
            network_.forgetClipboardHistory();
            switchTab(ActiveTab::Dashboard);
        }
    }
    if (vStats.state == ViewerConnectionState::Connected) {
        prevViewerHostname_ = vStats.remoteHostname;
        SessionTab* curTab = sessionTabs_.activeTab();
        if (curTab) {
            curTab->fps = vStats.fps;
            curTab->rttMs = vStats.rttMs;
            curTab->activeMonitorIndex = vStats.activeMonitorIndex;
            curTab->monitorCount = vStats.monitorCount;
            curTab->qualityPreset = vStats.qualityPreset;
            curTab->privacyModeEngaged = vStats.privacyModeEngaged;
            if (!vStats.remoteHostname.empty() && curTab->remoteHostname != vStats.remoteHostname) {
                curTab->remoteHostname = vStats.remoteHostname;
                curTab->title = profile::splitWireName(vStats.remoteHostname).name;
            }
        }
    } else if (vStats.state == ViewerConnectionState::Disconnected || vStats.state == ViewerConnectionState::Error) {
        if (prevViewerState_ != vStats.state) {
            terminalInputText_.clear();
            forgetRemoteSide();
        }
        if (SessionTab* ended = sessionTabs_.activeTab()) {   // what was typed goes with the session
            ended->termHistory.clear();
            ended->termAt = 0;
            ended->termDraft.clear();
        }
    }
    prevViewerState_ = vStats.state;

    // The privacy screen is on or off once the host says so, not when it is asked
    if (vStats.state != ViewerConnectionState::Connected) {
        privacyShown_ = false;
        privacyAskedMs_ = 0;
    } else if (vStats.privacyModeEngaged != privacyShown_) {
        privacyShown_ = vStats.privacyModeEngaged;
        privacyAskedMs_ = 0;
        showToast(privacyShown_ ? "Privacy screen is on" : "Privacy screen is off");
    } else if (privacyAskedMs_ != 0 && vStats.privacyAnswers != privacyAnswersAtAsk_) {
        privacyAskedMs_ = 0;
        showToast(privacyShown_ ? "Couldn't turn off the privacy screen" : "Couldn't turn on the privacy screen", true);
    } else if (privacyAskedMs_ != 0 && shell_->nowMs() - privacyAskedMs_ >= 8000) {
        privacyAskedMs_ = 0;
        showToast("The remote desk didn't answer the privacy screen request", true);
    }

    // Pairing: offer it once per connection, then report the host's answer
    if (vStats.state != ViewerConnectionState::Connected) {
        if (pairOfferShown_) {
            pairOfferShown_ = false;
            showPairOfferModal_ = false;
        }
    } else if (vStats.offerPairing && !pairOfferShown_) {
        pairOfferShown_ = showPairOfferModal_ = true;
        pairOfferName_ = vStats.remoteHostname.empty() ? CryptoUtils::formatDeskId(vStats.remoteDeskId) : peerName(vStats.remoteHostname);
        shell_->invalidate();
    }
    const PairingRequestState pairState = network_.pairingRequestState();
    if (pairState != prevPairingState_) {
        if (pairState == PairingRequestState::Paired) showToast("Paired with " + pairOfferName_);
        else if (pairState == PairingRequestState::Refused) showToast(pairOfferName_ + " didn't allow pairing", true);
        prevPairingState_ = pairState;
    }

    // Host session disconnect detection
    auto hostStatus = network_.hostSessionStatus();
    if (hostStatus.active && !prevHostActive_ && hostStatus.paired && notificationMgr_) {
        std::string caller = hostStatus.viewerHostname.empty() ? "Remote user" : peerName(hostStatus.viewerHostname);
        notificationMgr_->notify(NotificationType::IncomingConnection, "Paired desk connected",
                                 caller + " (" + CryptoUtils::formatDeskId(hostStatus.viewerDeskId) + ") connected without a password (paired).",
                                 identity_.settings());
    }
    if (prevHostActive_ && !hostStatus.active) {
        if (notificationMgr_) {
            std::string cName = prevHostClientName_.empty() ? "Remote user" : prevHostClientName_;
            notificationMgr_->notify(NotificationType::SessionDropped, "Session ended",
                                     cName + " disconnected from this desk.", identity_.settings());
        }
    }
    if (hostStatus.active) {
        prevHostClientName_ = peerName(hostStatus.viewerHostname);
    }
    prevHostActive_ = hostStatus.active;
    followNotesDesk();

    // Chat message notifications
    uint32_t unreadChat = network_.unreadChatCount();
    if (showFileDrawer_ && drawerTab_ == DrawerTab::LiveChat && unreadChat > 0) {
        network_.markChatRead();
        unreadChat = 0;
    }
    if (unreadChat > lastSeenUnreadChat_) {
        auto msgs = network_.chatMessages();
        if (!msgs.empty() && !msgs.back().fromLocal) {
            showToast(profile::splitWireName(msgs.back().senderName).name + ": " + msgs.back().text);
            bool isUnfocused = !shell_->isWindowForeground();
            bool drawerClosed = (!showFileDrawer_ || drawerTab_ != DrawerTab::LiveChat);
            if ((isUnfocused || drawerClosed) && notificationMgr_) {
                notificationMgr_->notify(
                    NotificationType::ChatMessage,
                    msgs.back().senderName.empty() ? "New chat message" : profile::splitWireName(msgs.back().senderName).name,
                    msgs.back().text,
                    identity_.settings()
                );
            }
        }
    }
    lastSeenUnreadChat_ = unreadChat;

    if (network_.clipboardFileTransferManager().takeCopiedBefore()) network_.clipboardManager().noteTextNotSent(TextNotSent::CopiedBefore);
    const TextNotSent ownTextNotSent = network_.clipboardManager().takeTextNotSent();
    const TextNotSent fleetTextNotSent = fleet_.takeTextNotSent();
    const TextNotSent textNotSent = ownTextNotSent != TextNotSent::No ? ownTextNotSent : fleetTextNotSent;
    if (textNotSent != TextNotSent::No) {
        showToast(textNotSent == TextNotSent::Key
                      ? "Looks like a key, so CppDesk did not send it"
                  : textNotSent == TextNotSent::Private
                      ? "Marked as private, so CppDesk did not send it. Use Send clipboard to send it."
                  : textNotSent == TextNotSent::CopiedBefore
                      ? "Copied before the session. Use Send clipboard to send it."
                  : textNotSent == TextNotSent::TooLong
                      ? "The copied text is over 1 MB, so it was not sent"
                      : "The copied text is over 64 KB. Update CppDesk on the other desk to send it", true);
    }

    // Completed file transfer notifications (tracked by transfer ID so newest-first order works)
    auto transfers = network_.fileTransferManager().snapshotTransfers();
    for (const auto& item : transfers) {
        if (item.status == TransferStatus::Completed &&
            notifiedCompletedTransferIds_.insert(item.transferId).second) {
            if (!item.isOutgoing && notificationMgr_) {
                notificationMgr_->notify(
                    NotificationType::FileTransferDone,
                    "File transfer complete",
                    "File '" + item.fileName + "' received.",
                    identity_.settings()
                );
            }
        }
    }

    // Incoming connection request notification
    auto pending = network_.pendingIncomingRequest();
    if (pending.active && !prevHasPendingIncoming_) {
        modalPermissions_ = identity_.settings().defaultPermissions;
        shell_->bringToFront();
        if (notificationMgr_) {
            std::string title = "Connection request";
            std::string caller = pending.callerHostname.empty() ? "Remote user" : profile::splitWireName(pending.callerHostname).name;
            std::string msg = caller + " (" + CryptoUtils::formatDeskId(pending.callerDeskId) + ") wants to connect to this desk.";
            notificationMgr_->notify(NotificationType::IncomingConnection, title, msg, identity_.settings());
        }
        shell_->invalidate();
    }
    prevHasPendingIncoming_ = pending.active;

    bool toastActive = (!toastText_.empty() && tickNow <= toastExpireTick_ + 500);
    // Pictures and the remote pointer ask for their own redraw (onFrameReady); this is what moves by itself
    float lx = 0.0f, ly = 0.0f, laser = 0.0f;
    const bool connecting = vStats.state != ViewerConnectionState::Disconnected && vStats.state != ViewerConnectionState::Connected;
    const bool sessionMoves = connecting || network_.isVoiceIntercomActive() || (network_.whiteboardManager().getLaserPointer(lx, ly, laser) && laser > 0.0f);

    if (hasPendingMouseMove_) {
        flushPendingMouseMove();
    }

    if (!guiding()) glideTick(tickNow, vStats, hostStatus.active);   // the pointer at an edge must not connect now
    if (!guiding() && !snapshotFrozen_ && !identity_.settings().welcomeSeen && homeIdle()) showWelcome();

    bool micMonitoringActive = (activeTab_ == ActiveTab::Settings && network_.isVoiceMonitoring());
    const uint64_t rest = shell_->isWindowForeground() ? 125 : 1000;   // the caret and the breathing dot; behind other windows only the facts
    if (sessionMoves || pending.active || toastActive || micMonitoringActive || activeTab_ == ActiveTab::Fleet || tickNow - restDrawnMs_ >= rest) {
        restDrawnMs_ = tickNow;
        shell_->invalidate();
    }
}

void AppUi::onFrameReady() {
    frameRedrawPending_.store(false);
    if (hasPendingMouseMove_) {
        flushPendingMouseMove();
    }
    shell_->invalidate();
}

void AppUi::onGraphicsLost() {
    appIconBitmap_ = {};
    remoteBitmap_ = {};
    recordingPlayerBitmap_ = {};
    askImages_.clear();
    askLargeImage_ = {};
    askLargeNo_ = 0;
    bitmapW_ = 0;
    bitmapH_ = 0;
    recordingPlayerBitmapW_ = 0;
    recordingPlayerBitmapH_ = 0;
    for (auto& [id, img] : fleetImages_) img = {};   // seq 0 fetches the frame again for a new image
}

void AppUi::onCloseRequested() {
    settlePanel();
    if (glide_ && glide_->inside) glideHomeNow(shell_->nowMs());   // leave full screen and restore the window first
    network_.disconnectViewer();
    hardResetViewerUiState();
}

void AppUi::onWindowDestroyed() {
    if (sessionRecorder_.isRecording()) {
        sessionRecorder_.stopRecording();
    }
    if (notificationMgr_) {
        notificationMgr_->shutdown();
    }
    fleet_.closeAll();
    network_.disconnectViewer();
    hardResetViewerUiState();
}

void AppUi::startAutoConnect() {
    if (!autoConnectTarget_.empty()) connectTo(std::exchange(autoConnectTarget_, {}));
}

void AppUi::connectTo(const std::string& deskId) {
    remoteIdInput_ = deskId;
    // Whatever is typed there was meant for another desk; an open tab for this one knows its password
    const SessionTab* tab = sessionTabs_.findTabByDeskId(CryptoUtils::parseDeskId(deskId));
    remotePasswordInput_ = tab ? tab->password : "";
    initiateConnection();
}

void AppUi::askToConnect(const std::string& deskId) {
    if (deskId.size() != 9 || deskId != std::to_string(CryptoUtils::parseDeskId(deskId))) return;
    if (showLinkConnectModal_) return;   // a second request must not change the ID the user is about to accept
    linkConnectId_ = deskId;
    linkConnectShownMs_ = 0;
    showLinkConnectModal_ = true;
    shell_->invalidate();
}

void AppUi::restoreFromTray(NotificationType contextType) {
    if (notificationMgr_) {
        notificationMgr_->stopFlash();
    }
    if (contextType == NotificationType::ChatMessage || contextType == NotificationType::FileTransferDone) {   // they asked for the panel
        showWelcome_ = false;
        endTour();
        closeHelp();
    }
    if (contextType == NotificationType::ChatMessage) {
        showFileDrawer_ = true;
        drawerTab_ = DrawerTab::LiveChat;
        network_.markChatRead();
        focusedField_ = FocusedField::ChatInput;
    } else if (contextType == NotificationType::FileTransferDone) {
        showFileDrawer_ = true;
        drawerTab_ = DrawerTab::FilesAndClip;
    } else if (contextType == NotificationType::IncomingConnection) {
        auto pending = network_.pendingIncomingRequest();
        if (pending.active) {
            shell_->bringToFront();
        }
    }
    shell_->invalidate();
}

void AppUi::toggleNotificationsMuted() {
    if (notificationMgr_) {
        notificationMgr_->setMuted(!notificationMgr_->isMuted());
        showToast(notificationMgr_->isMuted() ? "Notifications muted" : "Notifications unmuted");
    }
}

std::string AppUi::trayStatusText() const {
    auto vStats = network_.viewerStats();
    if (vStats.state == ViewerConnectionState::Connected) {
        return "Controlling " + peerName(vStats.remoteHostname);
    }
    if (network_.hostSessionStatus().active) {
        return "Someone is connected";
    }
    return "Online";
}

void AppUi::onUpdateCheckDone(const UpdateInfo& info, bool manual) {
    latestUpdateInfo_ = info;
    isCheckingUpdates_ = false;
    if (!info.success) {
        updateStatusText_ = "Couldn't check for updates. Try again later.";
        if (manual) showToast("Couldn't check for updates", true);
    } else if (info.updateRequired) {
        std::string cleanVer = info.latestVersion;
        if (!cleanVer.empty() && (cleanVer[0] == 'v' || cleanVer[0] == 'V')) {
            cleanVer = cleanVer.substr(1);
        }
        // A newer release is advice, not a lock, unless its notes say so (AutoUpdater::mustUpdate)
        updateStatusText_ = "Update available: v" + cleanVer;
        if (manual) showToast("Update v" + cleanVer + " available");
    } else {
        updateStatusText_ = "CppDesk is up to date (v" + std::string(CPP_DESK_VERSION) + ")";
        if (manual) showToast("You have the latest version (v" + std::string(CPP_DESK_VERSION) + ")");
    }
    shell_->invalidate();
}

void AppUi::onScratchpadUpdate(const ScratchpadUpdatePayload&) {
    // Read again, not taken from the packet: it may be from the other session's desk, or older than what was typed since
    scratchpadTextEdit_ = network_.scratchpadManager(notesDesk_).getText();
    shell_->invalidate();
}

void AppUi::onCommandPaletteOutput(const CommandPaletteOutputPayload& p) {
    omnibarLastOutput_ = p.stdoutData.empty() ? p.errorMessage : p.stdoutData;
    omnibarLastExitCode_ = p.exitCode;
    omnibarHasOutput_ = true;
    shell_->invalidate();
}

void AppUi::onUpdateProgress(const UpdateProgressData& p) {
    updateDownloadedBytes_ = p.downloaded;
    updateTotalBytes_ = p.total;
    updateSpeedBps_ = p.speed;
    if (p.total > 0) {
        updateDownloadProgress_ = static_cast<float>(p.downloaded) / static_cast<float>(p.total);
    }
    shell_->invalidate();
}

void AppUi::onPeerVersionMismatch(const std::string& hostVer, const std::string& viewerVer) {
    {
        std::lock_guard<std::mutex> lk(pendingNetEventsMutex_);
        pendingPeerMismatch_.pending = true;
        pendingPeerMismatch_.hostVer = hostVer;
        pendingPeerMismatch_.viewerVer = viewerVer;
    }
}

void AppUi::onVersionUpgradeNotice(const std::string& senderVersion) {
    {
        std::lock_guard<std::mutex> lk(pendingNetEventsMutex_);
        pendingUpgradeNotices_.push_back(senderVersion);
    }
}

// ---------------- Construction & frame loop ----------------

AppUi::AppUi(IdentityManager& identity, NetworkEngine& network, ui::PlatformShell& shell, const std::string& autoConnectTarget)
    : identity_(identity)
    , network_(network)
    , autoConnectTarget_(autoConnectTarget)
    , fleet_(identity)
{
    shell_ = &shell;
    const auto& s = identity_.settings();
    relayServerEdit_ = s.relayServer.empty() ? identity_.relayServerAddress() : s.relayServer;
    relayAuthKeyEdit_ = s.relayAuthKey;
    stunServerEdit_ = s.stunServer;
    relayModeEdit_ = s.relayMode;
    privacyBrandEdit_ = s.privacyBrandName;
    privacyNoticeEdit_ = s.privacyCustomNotice;
    displayNameEdit_ = identity_.displayName();
    themeAnimT_ = s.darkTheme ? 1.0f : 0.0f;
    scaleMode_ = static_cast<ScaleMode>(std::clamp<int>(s.defaultScaleMode, 0, 3));
    network_.setAudioVolume(s.defaultAudioVolume);
    network_.setAudioMuted(s.audioMutedDefault);
    network_.setVoiceInputDevice(s.audioInputDeviceId);
    network_.setVoiceOutputDevice(s.audioOutputDeviceId);
    network_.setWaylandRestoreToken(s.waylandRestoreToken);
    network_.configurePrivacyCurtain(s.privacyCustomNotice, s.privacyBrandName, s.privacyShowDeskId);
    network_.configurePrivacyCloak(s.privacyCloakEnabled, s.privacyCloakStyle, s.privacyCloakKeywords);
    updateActivePalette(themeAnimT_);
    updateTotpQrMatrix();
    privacyKeywordsEdit_ = s.privacyCloakKeywords;
    refreshHostPermissions();
    systemReducedMotion_ = shell_->systemPrefersReducedMotion();

    // Unit star (outer radius 1), scaled and translated when drawn.
    std::vector<ui::Point> star;
    for (int i = 0; i < 10; ++i) {
        const float angle = 3.14159265f * (0.2f * static_cast<float>(i) - 0.5f), r = i % 2 == 0 ? 1.0f : 0.42f;
        star.push_back({ r * std::cos(angle), r * std::sin(angle) });
    }
    unitStar_ = softShape(star, 0.05f);
}

AppUi::~AppUi() {
    {
        std::lock_guard<std::mutex> lk(downloadDoneBox_->mtx);
        downloadDoneBox_->alive = false;
    }
    if (sessionRecorder_.isRecording()) {
        sessionRecorder_.stopRecording();
    }
    if (recordingPlayer_) {
        recordingPlayer_->close();
    }
    if (notificationMgr_) {
        notificationMgr_->shutdown();
    }
    fleet_.closeAll();
    for (auto& j : askMakingJobs_) if (j.done.valid()) j.done.wait();
    askMakingJobs_.clear();
    for (auto& r : askOwnReading_) *r.stop = true;
    for (auto& r : askOwnReading_) if (r.done.valid()) r.done.wait();
    askOwnReading_.clear();
}

unsigned AppUi::uiDpi() const {
    return static_cast<unsigned>(std::lround(shell_->dpiScale() * 96.0f));
}

void AppUi::render(ui::Canvas& canvas, float widthDip, float heightDip, double dtSec) {
    canvas_ = &canvas;
    frameWidth_ = widthDip;
    frameHeight_ = heightDip;
    if (panelOpen_ && panelWide_ && !shell_->windowMaximized() && frameWidth_ > panelWideW_) panelWideW_ = frameWidth_;
    if (dtSec > 0.0) {
        // After a still moment the time since the last frame is only waiting, and counting it would make a move start with a jump
        lastDt_ = std::clamp(static_cast<float>(dtSec), 0.001f, wantsAnimationFrame() ? 0.04f : 1.0f / 60.0f);
        inlineAnimActive_ = false;
        lastAnimMoving_ = stepAnimations(lastDt_);
        if (stepPanel(lastDt_)) lastAnimMoving_ = true;
        widthDip = frameWidth_;   // the window's edge may have moved
        // Idle frames are sparse (the step above is capped): keep the caret and pulse on wall-clock time
        animTimeSec_ += std::min(0.5f, std::max(0.0f, static_cast<float>(dtSec) - lastDt_));
    }
    if (snapshotPerFrame_) snapshotPerFrame_(*this);
    if (snapshotFrozen_) animTimeSec_ = 10.0f;
    activeTooltips_.clear();
    updateActivePalette(smoothStepEase(themeAnimT_));
    canvas.beginFrame(widthDip, heightDip, COL_BG_MAIN);
    askCaret_.reset();
    drawFrame(widthDip, heightDip);
    if (themeSpread_) {   // the same frame again in light, inside the circle; nothing moves in between
        const float outside = std::exchange(themeAnimT_, 1.0f - themeAnimT_), dt = std::exchange(lastDt_, 0.0f);
        const ui::Point c = themeSpreadFrom_;
        const float corner = std::hypot(std::max(c.x, widthDip - c.x), std::max(c.y, heightDip - c.y));
        drawingAgain_ = true;
        activeTooltips_.clear();
        updateActivePalette(themeAnimT_);
        canvas.pushClipCircle(c.x, c.y, corner * std::clamp(themeSpreadT_, 0.0f, 1.0f));
        canvas.fillRect({ 0.0f, 0.0f, widthDip, heightDip }, COL_BG_MAIN);
        drawFrame(widthDip, heightDip);
        canvas.popClip();
        drawingAgain_ = false;
        themeAnimT_ = outside;
        lastDt_ = dt;
    }
    canvas.endFrame();
    shell_->setTextCaret(askCaret_);
    if (std::exchange(speakDue_, false) && askCaret_) {   // voice typing finds the box only once its caret is there
        startSpeaking();
        shell_->invalidate();
    }
}

void AppUi::ensureAppIconImage() {
    if (appIconBitmap_.valid() || !canvas_) return;
    std::vector<uint8_t> bgra;
    int w = 0, h = 0;
    if (!shell_->loadAppIcon(bgra, w, h) || w <= 0 || h <= 0) return;
    appIconBitmap_ = canvas_->createImage(w, h);
    canvas_->updateImage(appIconBitmap_, bgra.data(), w * 4, ui::Rect{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)});
}

// ---------------- Snapshot states (offscreen regression checks and headless tests) ----------------

std::vector<std::string> AppUi::snapshotStateNames() {
    return { "dashboard_light", "dashboard_dark", "theme_mid_blend", "theme_circle", "settings_appearance", "settings_display",
             "settings_audio", "settings_permissions", "settings_2fa", "settings_network", "settings_privacy",
             "settings_system", "settings_about", "settings_glide", "settings_profile", "session_view", "session_more_menu", "session_tabs_3", "session_busy", "session_waiting", "session_error", "session_reconnecting", "session_fullscreen", "session_tools", "drawer_file_transfer", "drawer_terminal", "drawer_notes",
             "drawer_file_manager", "drawer_sync", "chat_long_text", "modal_approval", "modal_approval_picture", "modal_totp", "modal_run_task",
             "modal_address_book", "modal_recording_player", "modal_omnibar", "toast", "tooltip",
             "modal_pair_offer", "settings_permissions_paired", "home_grid_select", "fleet_grid",
             "home_desks", "home_desks_pictures", "home_menu", "home_more_menu", "home_typed", "desk_popover", "user_menu", "user_menu_dark", "sidebar_collapsed", "sessions_empty", "welcome", "tour_home", "tour_session", "tour_last", "help", "help_none", "help_place", "help_dark",
             // Dark twins of the screens the redesign touched (light and dark are both first-class)
             "ask_picture", "ask_notes", "ask_answer", "ask_error", "help_ask", "ask_picture_dark", "ask_answer_dark", "help_ask_dark", "ask_notes_dark",
             "ask_plan", "ask_plan_limit", "ask_sign_in", "help_ask_plan", "ask_plan_dark", "ask_plan_limit_dark",
             "settings_claude_code", "settings_claude_code_on", "ask_claude_code", "ask_claude_code_again", "settings_claude_code_dark", "settings_claude_code_on_dark",
             "deskpal_home", "deskpal_home_dark", "deskpal_home_ready", "deskpal_home_ready_dark", "deskpal_session", "deskpal_session_dark",
             "deskpal_menu_maker", "deskpal_menu_maker_dark", "deskpal_menu_plus", "deskpal_menu_plus_dark", "deskpal_menu_model", "deskpal_menu_model_dark",
             "deskpal_queue", "deskpal_queue_dark", "deskpal_own_pictures", "deskpal_own_pictures_dark",
             "deskpal_files", "deskpal_files_dark", "deskpal_files_sent", "deskpal_files_sent_dark", "deskpal_files_narrow", "deskpal_files_narrow_dark",
             "deskpal_large_view", "deskpal_large_view_dark", "deskpal_next_questions", "deskpal_next_questions_dark",
             "deskpal_one_ai", "deskpal_one_ai_dark",
             "deskpal_point", "deskpal_point_dark", "deskpal_mark_spot", "deskpal_mark_spot_dark", "deskpal_spot_chip", "deskpal_spot_chip_dark",
             "deskpal_plan_45", "deskpal_plan_45_dark", "deskpal_plan_92", "deskpal_plan_92_dark",
             "deskpal_width_320", "deskpal_width_320_dark", "deskpal_width_560", "deskpal_width_560_dark",
             "deskpal_hidden_side", "deskpal_hidden_side_dark", "deskpal_fullscreen", "deskpal_fullscreen_dark", "deskpal_locked", "deskpal_locked_dark",
             "deskpal_speak_note", "deskpal_speak_note_dark", "deskpal_speak_off", "deskpal_speak_off_dark",
             "settings_appearance_dark", "settings_display_dark", "settings_profile_dark", "settings_privacy_dark", "drawer_file_transfer_dark", "drawer_terminal_dark", "drawer_sync_dark", "chat_long_text_dark", "modal_approval_dark", "modal_address_book_dark", "modal_omnibar_dark", "session_more_menu_dark", "home_menu_dark", "home_update_available", "home_update_available_dark", "home_updating",
             "dashboard_mac_permissions", "dashboard_mac_restart", "dashboard_wayland_denied", "dashboard_wayland_view_only",
             "dashboard_mic_on" };
}

void AppUi::applySnapshotState(const std::string& name) {
    // "<state>_dark" is <state> in the dark theme
    if (name.size() > 5 && name.compare(name.size() - 5, 5, "_dark") == 0 && name != "dashboard_dark") {
        applySnapshotState(name.substr(0, name.size() - 5));
        AppSettings s = identity_.settings();
        s.darkTheme = true;
        identity_.updateSettings(s);
        return;
    }
    snapshotFrozen_ = true;
    startupCheckTriggered_ = true;   // no update check: a snapshot must not touch the network
    snapshotPerFrame_ = nullptr;
    themeSpread_ = false;
    snapshotHostPerms_.reset();
    snapshotHostPermsReturned_ = false;
    snapshotShareNotice_.reset();
    snapshotHostStatus_.reset();
    snapshotViewerState_.reset();
    snapshotSessionBusy_ = false;
    sideOpen_ = false;
    showWelcome_ = name == "welcome";
    showHelp_ = false;
    helpAnimT_ = helpAnimVel_ = 0.0f;
    tourStep_ = -1;
    tourSample_ = false;
    welcomeAnimT_ = welcomeAnimVel_ = tourAnimT_ = tourAnimVel_ = 0.0f;
    isFullscreen_ = floatingToolbarPinned_ = false;
    floatingToolbarY_ = -64.0f;
    showPerformanceHud_ = showRewindScrubber_ = showAudioVolumePopup_ = whiteboardActive_ = false;
    snapshotHostMicLive_.reset();
    settingsScrollOffset_ = settingsScrollTarget_ = settingsScrollVel_ = 0.0f;
    settingsJump_.clear();
    pickOpen_ = false;
    pickAnimT_ = 0.0f;
    totpSetupOpen_ = false;
    askTalks_.clear();
    askChoosing_ = panelOpen_ = panelWide_ = panelCloseDeferred_ = askMenuOpen_ = draggingPanelEdge_ = planCardOpen_ = planCardDismissedHover_ = panelGlides_ = false;
    panelT_ = panelVel_ = panelStretched_ = 0.0f;
    planRingRect_ = {};
    panelWideW_ = 0.0f;
    panelGivenW_ = 384.0f;
    panelDragW_ = 384.0f;
    changeSettings([](AppSettings& s) { s.deskpalPanelWidth = 384; });
    askMenuT_ = askMenuVel_ = 0.0f;
    askDownOf_ = 0;
    askTab_.clear();
    sendCard_.reset();
    aiSwitchAsk_.reset();
    aiReplaceOk_.reset();
    ai_.reset();   // a state shows no AI unless it brings one

    auto setDark = [this](bool dark) {
        AppSettings s = identity_.settings();
        s.darkTheme = dark;
        identity_.updateSettings(s);
    };
    auto remoteFrame = []() {
        // A 1920x1080 gradient stands in for a remote desktop frame.
        std::vector<uint8_t> f(1920u * 1080u * 4u);
        for (int y = 0; y < 1080; ++y) {
            for (int x = 0; x < 1920; ++x) {
                uint8_t* p = &f[(static_cast<size_t>(y) * 1920 + x) * 4];
                p[0] = static_cast<uint8_t>(x * 255 / 1919);
                p[1] = static_cast<uint8_t>(y * 255 / 1079);
                p[2] = 96;
                p[3] = 255;
            }
        }
        return f;
    };
    // The page each state opens, and the block it scrolls to
    struct SettingsState { const char* name; SettingsPage page; const char* block; };
    const SettingsState settingsStates[] = {
        { "settings_profile", SettingsPage::General, "" },          { "settings_appearance", SettingsPage::General, "Appearance" },
        { "settings_system", SettingsPage::General, "Notifications" }, { "settings_about", SettingsPage::General, "About" },
        { "settings_display", SettingsPage::PictureSound, "" },     { "settings_audio", SettingsPage::PictureSound, "Sound" },
        { "settings_permissions", SettingsPage::Access, "" },       { "settings_2fa", SettingsPage::Access, "Two-factor authentication" },
        { "settings_privacy", SettingsPage::Access, "Privacy screen" },
        { "settings_network", SettingsPage::Network, "" },          { "settings_glide", SettingsPage::Glide, "" },
    };

    // Pairing states seed these two peers; clear them so no other state shows them
    constexpr uint64_t kSeedViewer = 555000111, kSeedHost = 555000222;
    identity_.removePairedViewer(kSeedViewer);
    identity_.removePairedHost(kSeedHost);
    showPairOfferModal_ = false;
    pairOfferShown_ = false;
    homeGridSelect_ = false;
    homeMenu_ = false;
    homeMenuAnimT_ = 0.0f;
    homeMore_ = false;
    homeMoreAnimT_ = 0.0f;
    deskPopover_ = false;
    deskPopoverT_ = 0.0f;
    userMenu_ = false;
    userMenuT_ = 0.0f;
    dashboardFilterTag_ = "All";
    sessMore_ = false;
    sessMoreAnimT_ = 0.0f;
    homeIntroT_ = 1.0f;   // no row cascade in a still
    latestUpdateInfo_ = {};
    isDownloadingUpdate_ = false;
    updateDownloadProgress_ = 0.0f;
    updatePillT_ = 1.0f;
    fleetPicked_.clear();
    constexpr uint64_t kSeedDesks[] = { 555000401, 555000402, 555000403 };   // home_desks and home_menu seed these
    for (uint64_t d : kSeedDesks) identity_.removeRecentSession(d);
    for (uint64_t d : kSeedDesks) network_.injectPeerPictureForTest(d, {});
    snapshotCallerPicture_.clear();
    // A 96x96 gradient stands in for a profile picture
    auto syntheticPicture = [](uint8_t tint) {
        std::vector<uint8_t> px(96u * 96u * 4u);
        for (int y = 0; y < 96; ++y) {
            for (int x = 0; x < 96; ++x) {
                uint8_t* p = &px[(static_cast<size_t>(y) * 96 + x) * 4];
                p[0] = static_cast<uint8_t>(x * 255 / 95);
                p[1] = static_cast<uint8_t>(y * 255 / 95);
                p[2] = tint;
                p[3] = 255;
            }
        }
        return TileCodec::encodeJpeg(px.data(), 96, 96, 85);
    };
    fleet_.closeAll();
    snapshotFleetTiles_ = nullptr;

    setDark(false);
    {   // A fixed username: the profile page would otherwise show this machine's computer name
        AppSettings s = identity_.settings();
        s.displayName = "Jane";
        s.sidebarCollapsed = name == "sidebar_collapsed";
        identity_.updateSettings(s);
        displayNameEdit_ = "Jane";
    }
    network_.injectViewerFrameForTest({}, 0, 0);
    if (name == "dashboard_light" || name == "welcome") {
        activeTab_ = ActiveTab::Dashboard;
    } else if (name.starts_with("tour_")) {
        activeTab_ = ActiveTab::Dashboard;
        startTour();
        goToTourStep(name == "tour_home" ? 1 : name == "tour_session" ? 5 : static_cast<int>(tourSteps().size()) - 1);
    } else if (name == "help" || name == "help_none") {
        activeTab_ = ActiveTab::Dashboard;
        openHelp();
        onText(name == "help" ? "send a file" : "qwxzv");
    } else if (name == "help_place") {
        activeTab_ = ActiveTab::Dashboard;
        showPlace("theme");
    } else if (name == "desk_popover") {
        activeTab_ = ActiveTab::Dashboard;
        deskPopover_ = true;
    } else if (name == "user_menu") {
        activeTab_ = ActiveTab::Dashboard;
        userMenu_ = true;
    } else if (name == "sidebar_collapsed") {
        activeTab_ = ActiveTab::Dashboard;
    } else if (name.starts_with("ask_") || name.starts_with("help_ask") || name.starts_with("settings_claude_code") || name.starts_with("deskpal_")) {
        applyAskSnapshot(name);
    } else if (name == "home_more_menu") {
        activeTab_ = ActiveTab::Dashboard;
        homeMore_ = true;
    } else if (name == "dashboard_dark") {
        setDark(true);
        activeTab_ = ActiveTab::Dashboard;
    } else if (name == "theme_mid_blend") {
        setDark(true);
        activeTab_ = ActiveTab::Dashboard;
        snapshotPerFrame_ = [](AppUi& a) { a.themeAnimT_ = 0.5f; a.themeAnimVel_ = 0.0f; };
    } else if (name == "theme_circle") {   // the light window, half of it sucked in
        setDark(true);
        activeTab_ = ActiveTab::Dashboard;
        snapshotPerFrame_ = [](AppUi& a) {
            if (const auto r = a.regionRect("btn_theme")) a.themeSpreadFrom_ = { r->centerX(), r->centerY() };
            a.themeSpread_ = true;
            a.themeSpreadT_ = 0.5f;
            a.themeSpreadVel_ = 0.0f;
        };
    } else if (name == "session_view" || name == "session_more_menu") {
        if (name == "session_more_menu") { sessMore_ = true; sessMoreAnimT_ = 1.0f; }
        sessionTabs_.createTab(111222333, "111222333", "Office");   // a live session, else Sessions shows its empty state
        activeTab_ = ActiveTab::RemoteSession;
        snapshotViewerState_ = ViewerConnectionState::Connected;
        network_.injectViewerFrameForTest(remoteFrame(), 1920, 1080);
    } else if (name == "session_fullscreen" || name == "session_tools") {
        sessionTabs_.createTab(111222333, "111222333", "Office");
        activeTab_ = ActiveTab::RemoteSession;
        snapshotViewerState_ = ViewerConnectionState::Connected;
        network_.injectViewerFrameForTest(remoteFrame(), 1920, 1080);
        isFullscreen_ = floatingToolbarPinned_ = true;
        floatingToolbarY_ = 14.0f;
        showPerformanceHud_ = showRewindScrubber_ = showAudioVolumePopup_ = whiteboardActive_ = name == "session_tools";
    } else if (name == "session_waiting" || name == "session_error" || name == "session_reconnecting") {
        sessionTabs_.createTab(111222333, "111222333", "Office");
        activeTab_ = ActiveTab::RemoteSession;
        snapshotViewerState_ = name == "session_waiting" ? ViewerConnectionState::WaitingApproval
                             : name == "session_error" ? ViewerConnectionState::Error : ViewerConnectionState::Reconnecting;
        if (name == "session_reconnecting") network_.injectViewerFrameForTest(remoteFrame(), 1920, 1080);   // the last picture stays, dimmed
    } else if (name == "session_busy") {   // ten tabs, a recording, the intercom, and someone connected to this desk
        for (int i = 1; i <= 10; ++i) {
            sessionTabs_.createTab(111222300 + static_cast<uint64_t>(i), "", "Office " + std::to_string(i));
            sessionTabs_.activeTab()->state = ViewerConnectionState::Connected;
        }
        activeTab_ = ActiveTab::RemoteSession;
        snapshotViewerState_ = ViewerConnectionState::Connected;
        snapshotSessionBusy_ = true;
        snapshotHostStatus_.emplace();
        snapshotHostStatus_->active = true;
        network_.injectViewerFrameForTest(remoteFrame(), 1920, 1080);
    } else if (name == "session_tabs_3") {
        for (const auto& [desk, title] : { std::pair<uint64_t, const char*>{ 111222333, "Office" }, { 444555666, "Build Server" }, { 777888999, "Home" } }) {
            sessionTabs_.createTab(desk, std::to_string(desk), title);
            sessionTabs_.activeTab()->state = ViewerConnectionState::Connected;
        }
        activeTab_ = ActiveTab::RemoteSession;
        snapshotViewerState_ = ViewerConnectionState::Connected;
        network_.injectViewerFrameForTest(remoteFrame(), 1920, 1080);
    } else if (name == "drawer_file_transfer" || name == "drawer_file_manager" || name == "drawer_sync" ||
               name == "drawer_terminal" || name == "drawer_notes") {
        showFileDrawer_ = true;
        drawerTab_ = (name == "drawer_file_transfer") ? DrawerTab::FilesAndClip
                   : (name == "drawer_file_manager") ? DrawerTab::FileManager
                   : (name == "drawer_terminal") ? DrawerTab::RemoteTerminal
                   : (name == "drawer_notes") ? DrawerTab::Notes : DrawerTab::Sync;
    } else if (name == "chat_long_text") {
        showFileDrawer_ = true;
        drawerTab_ = DrawerTab::LiveChat;
        chatInput_ = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x96\xA5 " + std::string(700, 'x');
        focusedField_ = FocusedField::ChatInput;
    } else if (name == "dashboard_mac_permissions") {
        activeTab_ = ActiveTab::Dashboard;
        snapshotHostPerms_ = ui::HostPermissionStatus{ false, false };
        refreshHostPermissions();
    } else if (name == "dashboard_mac_restart") {
        activeTab_ = ActiveTab::Dashboard;
        snapshotHostPerms_ = ui::HostPermissionStatus{ false, true };
        snapshotHostPermsReturned_ = true;
        refreshHostPermissions();
    } else if (name == "dashboard_wayland_denied" || name == "dashboard_wayland_view_only") {
        activeTab_ = ActiveTab::Dashboard;
        HostSessionStatus viewer;
        viewer.active = true;
        viewer.viewerDeskId = 123456789;
        viewer.viewerHostname = "Office";
        viewer.viewerIp = "192.168.1.20";
        snapshotHostStatus_ = viewer;
        snapshotShareNotice_ = wayland::ShareNotice{ name == "dashboard_wayland_denied" ? wayland::ShareState::Denied
                                                                                        : wayland::ShareState::ViewOnly, "" };
    } else if (name == "dashboard_mic_on") {
        activeTab_ = ActiveTab::Dashboard;
        HostSessionStatus viewer;
        viewer.active = true;
        viewer.viewerDeskId = 123456789;
        viewer.viewerHostname = "Dana \xC2\xB7 Office";   // the sidebar shows the username only
        viewer.viewerIp = "192.168.1.20";
        snapshotHostStatus_ = viewer;
        snapshotHostMicLive_ = true;
    } else if (name == "modal_approval" || name == "modal_approval_picture") {
        activeTab_ = ActiveTab::Dashboard;
        if (name == "modal_approval_picture") snapshotCallerPicture_ = syntheticPicture(60);
        snapshotPerFrame_ = [](AppUi& a) { a.modalAnimT_ = 1.0f; a.modalAnimVel_ = 0.0f; };
    } else if (name == "modal_totp") {
        snapshotPerFrame_ = [](AppUi& a) { a.showTotpModal_ = true; a.totpModalAnimT_ = 1.0f; };   // no session is asking, so hold it open
    } else if (name == "modal_run_task") {
        showRunTaskModal_ = true;
    } else if (name == "modal_address_book") {
        showAddressBookEditModal_ = true;
        editingDesk_.deskId = 111222333;
        editAliasInput_ = "Office Workstation";
    } else if (name == "modal_pair_offer") {
        showPairOfferModal_ = true;
        pairOfferName_ = "Office";
    } else if (name == "settings_permissions_paired") {
        activeTab_ = ActiveTab::Settings;
        settingsPage_ = SettingsPage::Access;
        settingsJump_ = "Pairing";
        PairedPeer p;
        p.hostname = "Office";
        p.pairedAtUnix = 1700000000;   // 2023-11-14, fixed so the render is stable
        p.deskId = kSeedViewer;
        identity_.addPairedViewer(p);
        p.hostname = "Build Server";
        p.deskId = kSeedHost;
        identity_.addPairedHost(p);
    } else if (name == "home_desks" || name == "home_desks_pictures" || name == "home_menu" || name == "home_typed") {
        activeTab_ = ActiveTab::Dashboard;
        const bool pics = name == "home_desks_pictures";
        identity_.addOrUpdateRecentSession(kSeedDesks[2], "mums-laptop", "", "Mum's laptop");
        identity_.addOrUpdateRecentSession(kSeedDesks[1], pics ? "Sam \xC2\xB7 build-01" : "build-01", "", "", "Servers");
        identity_.addOrUpdateRecentSession(kSeedDesks[0], "OFFICE-PC", "", "Office", "Work");
        if (pics) {   // the middle row keeps its initial
            network_.injectPeerPictureForTest(kSeedDesks[0], syntheticPicture(200));
            network_.injectPeerPictureForTest(kSeedDesks[2], syntheticPicture(120));
        }
        identity_.toggleFavoriteSession(kSeedDesks[0]);
        if (name == "home_typed") remoteIdInput_ = "555";
        if (name == "home_menu") {
            snapshotPerFrame_ = [](AppUi& a) {
                if (!a.homeRows_.empty() && !a.homeMenu_) {
                    a.homeSel_ = 0;
                    a.openHomeMenu(a.homeRows_.front(), 640.0f, 240.0f);
                }
                a.homeMenuAnimT_ = 1.0f;
                a.homeMenuAnimVel_ = 0.0f;
            };
        }
    } else if (name == "home_update_available" || name == "home_updating") {
        activeTab_ = ActiveTab::Dashboard;
        latestUpdateInfo_.success = latestUpdateInfo_.checkSucceeded = latestUpdateInfo_.updateRequired = true;
        latestUpdateInfo_.latestVersion = "1.0.2";
        latestUpdateInfo_.directDownloadUrl = "https://github.com/oocsng/cppdesk/releases/download/v1.0.2/CppDesk.exe";
        if (name == "home_updating") {
            isDownloadingUpdate_ = true;
            updateDownloadProgress_ = 0.4f;
        }
    } else if (name == "sessions_empty") {
        activeTab_ = ActiveTab::RemoteSession;
    } else if (name == "home_grid_select") {
        activeTab_ = ActiveTab::Dashboard;
        homeGridSelect_ = true;
        PairedPeer p;   // paired, but discovery does not see it: listed as offline
        p.hostname = "Build Server";
        p.pairedAtUnix = 1700000000;
        p.deskId = kSeedHost;
        identity_.addPairedHost(p);
    } else if (name == "fleet_grid") {
        activeTab_ = ActiveTab::Fleet;
        fleet_.addPlaceholderForSnapshot(555000301, "Office", ViewerConnectionState::Connected);
        fleet_.addPlaceholderForSnapshot(555000302, "Reception", ViewerConnectionState::ConnectingTcp);
        fleet_.addPlaceholderForSnapshot(555000303, "Lab 1", ViewerConnectionState::Error);
        fleet_.addPlaceholderForSnapshot(555000304, "Lab 2", ViewerConnectionState::Connected);
        fleetFocused_ = 555000301;
        // Placeholders have no engine, so the details a live grid would show are filled in here
        snapshotFleetTiles_ = [](std::vector<FleetTileStatus>& tiles) {
            for (auto& t : tiles) {
                FileTransferItem item;
                item.isOutgoing = true;
                item.fileName = "setup.exe";
                item.totalBytes = 100;
                if (t.deskId == 555000301) {
                    item.transferredBytes = 42;
                    t.lastOutgoing = item;
                } else if (t.deskId == 555000303) {
                    t.statusMessage = "Connection timed out";
                } else if (t.deskId == 555000304) {
                    item.transferredBytes = 100;
                    item.status = TransferStatus::Completed;
                    t.lastOutgoing = item;
                }
            }
        };
    } else if (name == "modal_recording_player") {
        showRecordingPlayer_ = true;
    } else if (name == "modal_omnibar") {
        showOmnibarModal_ = true;
        // Fixed list: the real catalog differs per OS, and goldens are shared across platforms.
        omnibarFiltered_ = {
            { "net.ipconfig", "Show IP configuration", "Network", "ipconfig /all", false },
            { "net.ping", "Ping public DNS (8.8.8.8)", "Network", "ping 8.8.8.8", false },
            { "sys.tasks", "List running processes", "System", "tasklist", false },
            { "act.reboot", "Restart the remote desk", "Actions", "shutdown /r /t 0", true },
        };
    } else if (name == "toast") {
        showToast("Desk saved");
        toastExpireTick_ = UINT64_MAX;
    } else if (name == "tooltip") {
        activeTab_ = ActiveTab::Settings;
        settingsPage_ = SettingsPage::General;
        snapshotPerFrame_ = [](AppUi& a) {
            a.activeTooltipText_ = "Blend the interface between the light and dark palettes.";
            a.activeTooltipTargetRect_ = { 600.0f, 300.0f, 640.0f, 320.0f };
            a.tooltipAnimT_ = 1.0f;
            a.tooltipAnimVel_ = 0.0f;
        };
    } else {
        for (const SettingsState& st : settingsStates) {
            if (name != st.name) continue;
            activeTab_ = ActiveTab::Settings;
            settingsPage_ = st.page;
            settingsJump_ = st.block;
            if (name == "settings_profile") focusedField_ = FocusedField::DisplayName;
            if (name == "settings_2fa") totpSetupOpen_ = true;
        }
    }
}

void AppUi::onFilesDropped(const std::vector<std::string>& paths, float dropX, float dropY) {
    if (showUpdateRequiredModal_ || (guiding() && !placeOpen())) {
        return;
    }
    if (placeOpen()) leavePlace();
    // The whole panel, its top strip too; while it moves, what is to be seen of it and what it will take
    if (dropX >= std::min(contentWidth(), besideWidth())) {
        if (!askLocked() && askSet() && !askOver()) {
            const uint32_t key = panelKey();
            askTalk(key).ownSay.clear();
            for (const std::string& path : paths) addOwnPictureFile(key, path);
        }
        return;   // a drop on the panel never sends the file to the other computer
    }
    if (activeTab_ == ActiveTab::Fleet) {   // onto a tile: that PC only; anywhere else in the grid: every PC
        const int i = fleetTileAt(fleetTileRects_, dropX, dropY);
        size_t sent = 0;
        for (const auto& path : paths)
            sent += (i >= 0) ? (fleet_.sendFileTo(fleetTileIds_[static_cast<size_t>(i)], path) ? 1 : 0) : fleet_.sendFileToAll(path);
        if (sent > 0) showToast("Sending " + std::to_string(paths.size()) + " file(s) to " + (i >= 0 ? "1 desk" : "every live desk"));
        else showToast("No desk in the grid is live yet", true);
        return;
    }
    float nx = 0.0f, ny = 0.0f;
    bool droppedOnCanvas = (activeTab_ == ActiveTab::RemoteSession &&
                            renderedCanvasRect_.contains(dropX, dropY) &&
                            mapCanvasPointToNormalized(dropX, dropY, nx, ny));

    FileOfferTarget targetHint = droppedOnCanvas ? FileOfferTarget::Desktop : FileOfferTarget::DefaultDownloads;

    int sentCount = 0;
    for (const auto& path : paths) {
        sentCount += network_.sendDropPath(path, targetHint, nx, ny);
    }

    if (sentCount > 0) {
        if (droppedOnCanvas) {
            canvasDropEffectActive_ = true;
            // Already in DIPs (matching renderedCanvasRect_ and drawRemoteSessionView).
            canvasDropPos_ = { dropX, dropY };
            canvasDropTick_ = shell_->nowMs();
            canvasDropCount_ = sentCount;
            showToast("Dropped " + std::to_string(sentCount) + " file(s) on the remote desktop");
            shell_->invalidate();
        } else {
            drawerTab_ = DrawerTab::FilesAndClip;
            showFileDrawer_ = true;
            showToast("Sending " + std::to_string(sentCount) + " file(s) to Downloads");
        }
    } else {
        showToast("Connect to a remote desk first", true);
    }
}

} // namespace cppdesk
