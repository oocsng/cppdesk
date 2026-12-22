#include "app_ui.hpp"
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

float smoothStepEase(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

void AppUi::hardResetViewerUiState() {
    frameBufferBgra_.clear();
    frameBufferBgra_.shrink_to_fit();
    frameBufferW_ = 0;
    frameBufferH_ = 0;
    displayedFrameSeq_ = 0;

    releaseImage(remoteBitmap_);
    bitmapW_ = 0;
    bitmapH_ = 0;

    rewindBuffer_.clear();
    rewindCachedFrameBgra_.clear();
    rewindCachedFrameBgra_.shrink_to_fit();
    rewindCachedW_ = 0;
    rewindCachedH_ = 0;
    rewindFrozen_ = false;
    rewindOffsetMs_ = 0;
    showRewindScrubber_ = false;
    remoteCanvasPressedMask_ = 0;
    whiteboardStrokeActive_ = false;

    // Drain any stale remote file/process responses so they never bleed into the next session
    if (network_.hasNewRemoteFileList()) (void)network_.latestRemoteFileList();
    if (network_.hasNewRemoteFileAction()) (void)network_.latestRemoteFileAction();
    if (network_.hasNewProcessLaunchResp()) (void)network_.latestProcessLaunchResp();
}

void AppUi::switchTab(ActiveTab newTab) {
    if (activeTab_ == newTab) return;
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
        voiceMonitorAttempted_ = false;
        systemServiceCacheValid_ = false;
        showAudioInputMenu_ = false;
        showAudioOutputMenu_ = false;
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

    // 2. Rail page indicator, the Home row menu, and Home's one-time row cascade
    if (railIndInit_ && stepSpring(railIndY_, railIndVel_, railIndTarget_, theme::motion::standard.omega, theme::motion::standard.zeta, dt, 0.15f)) active = true;
    if (stepSpring(homeMenuAnimT_, homeMenuAnimVel_, homeMenu_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
    if (stepSpring(sessMoreAnimT_, sessMoreAnimVel_, sessMore_ ? 1.0f : 0.0f, theme::motion::menu.omega, theme::motion::menu.zeta, dt)) active = true;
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
    if (UiPlatform::stepMotion(themeAnimT_, themeAnimVel_, wantTheme, theme::motion::themeBlend.omega, theme::motion::themeBlend.zeta, dt, 0.0012f, false)) active = true;

    // 4. Floating Side Sheet Drawer Spring
    float targetDrawer = showFileDrawer_ ? 1.0f : 0.0f;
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
    float estTextW = static_cast<float>(toastText_.size()) * 7.6f + 64.0f + (undoRemoved_ ? 76.0f : 0.0f);
    float hiToast = std::max(220.0f, std::min(560.0f, winW - 40.0f));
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

    // 7. Fullscreen macOS Dynamic Island Floating Top Bar Spring
    float pillHalfW = 665.0f;
    float centerX = winW * 0.5f;
    bool inIslandX = std::fabs(mouseX_ - centerX) <= pillHalfW + 16.0f;
    bool islandHovered = (mouseInsideClient_ && inIslandX && (mouseY_ <= (floatingToolbarY_ + 54.0f) || (floatingToolbarY_ <= -50.0f && mouseY_ <= 24.0f)));
    bool islandDropdownOpen = (showDisplayMenu_ || showAdminMenu_ || showQualityMenu_ || showAudioVolumePopup_ ||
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

    // 15. Session Recording Player Modal Spring
    float targetPlayerModal = showRecordingPlayer_ ? 1.0f : 0.0f;
    if (stepSpring(recordingPlayerModalAnimT_, recordingPlayerModalAnimVel_, targetPlayerModal, theme::motion::standard.omega, theme::motion::standard.zeta, dt)) active = true;

    // 16. Viewer TOTP Challenge Modal Spring
    bool waitingTotp = network_.isWaitingForTotp();
    if (waitingTotp && !showTotpModal_) {
        showTotpModal_ = true;
        totpModalInput_.clear();
        totpModalError_.clear();
        focusedField_ = FocusedField::TotpModalCode;
    } else if (!waitingTotp && showTotpModal_) {
        showTotpModal_ = false;
    } else if (waitingTotp && showTotpModal_) {
        const auto& vs = network_.viewerStats();
        if (!vs.statusMessage.empty() && vs.statusMessage.find("TOTP") != std::string::npos && totpModalError_ != vs.statusMessage) {
            totpModalError_ = vs.statusMessage;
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

        if (st.rippleT < 1.0f) {
            st.rippleT = std::min(1.0f, st.rippleT + dt * 3.6f);
            stActive = true;
        }
        if (stActive) active = true;

        if (!stActive && !st.toggleInitialized &&
            id != hoveredWidgetId_ && id != pressedWidgetId_ &&
            std::fabs(st.hoverT) <= 0.001f && std::fabs(st.pressT) <= 0.001f &&
            std::fabs(st.focusT) <= 0.001f && st.rippleT >= 1.0f) {
            it = widgetAnims_.erase(it);
        } else {
            ++it;
        }
    }

    // A focused text box does not ask for continuous frames: the idle tick repaints it for the caret blink.
    // 8. Settings Hover Tooltip Spring
    bool hasTooltipHover = false;
    for (const auto& tr : activeTooltips_) {
        if (tr.rect.contains(mouseX_, mouseY_)) {
            hasTooltipHover = true;
            activeTooltipText_ = tr.text;
            activeTooltipTargetRect_ = tr.rect;
            break;
        }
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
    float shadowScale = 1.0f + 2.4f * std::clamp(themeAnimT_, 0.0f, 1.0f);
    fillRoundRect(r.offset(0.0f, 5.0f).inflate(2.5f, 2.5f), radius + 2.5f, rgba(38, 30, 20, 0.022f * shadowScale * intensity));
    fillRoundRect(r.offset(0.0f, 2.5f).inflate(1.0f, 1.0f), radius + 1.0f, rgba(38, 30, 20, 0.032f * shadowScale * intensity));
    fillRoundRect(r.offset(0.0f, 1.0f), radius, rgba(38, 30, 20, 0.028f * shadowScale * intensity));
}

void AppUi::drawCardSurface(const UiRect& r, float radius, float alpha, bool /*accentHeader*/) {
    drawCardShadow(r, radius, alpha);
    fillRoundRect(r, radius, withAlpha(COL_BG_CARD, alpha));
    strokeRoundRect(r, radius, withAlpha(COL_BORDER, alpha), 1.0f);

    // Subtle macOS top inner specular highlight
    float specAlpha = lerpColor(rgba(255, 255, 255, 0.75f), rgba(255, 255, 255, 0.05f), themeAnimT_).a * alpha;
    fillRoundRect({ r.left + 14.0f, r.top + 0.8f, r.right - 14.0f, r.top + 1.8f }, 0.5f, rgba(255, 255, 255, specAlpha));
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
    fillRoundRect(r, 4.0f, withAlpha(COL_BG_SUBTLE, alpha * 0.85f));
    strokeRoundRect(r, 4.0f, withAlpha(COL_BORDER, alpha * 0.85f), 1.0f);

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

void AppUi::drawIconStar(float cx, float cy, float radius, bool filled, ui::Color color) {
    if (!canvas_) return;
    ui::Transform2D oldXform = canvas_->transform();
    canvas_->setTransform(ui::Transform2D::scale(radius, radius, 0.0f, 0.0f) *
                          ui::Transform2D::translation(cx, cy) *
                          oldXform);
    if (filled) {
        canvas_->fillPath(unitStar_, color);
    }
    float strokeThick = (radius > 0.001f) ? (1.3f / radius) : 1.3f;
    canvas_->strokePath(unitStar_, color, strokeThick);
    canvas_->setTransform(oldXform);
}

void AppUi::drawIconClose(float cx, float cy, float halfSize, ui::Color color, float strokeWidth) {
    if (!canvas_) return;
    brushColor_ = color;
    canvas_->drawLine((ui::Point{cx - halfSize, cy - halfSize}).x, (ui::Point{cx - halfSize, cy - halfSize}).y, (ui::Point{cx + halfSize, cy + halfSize}).x, (ui::Point{cx + halfSize, cy + halfSize}).y, brushColor_, strokeWidth);
    canvas_->drawLine((ui::Point{cx + halfSize, cy - halfSize}).x, (ui::Point{cx + halfSize, cy - halfSize}).y, (ui::Point{cx - halfSize, cy + halfSize}).x, (ui::Point{cx - halfSize, cy + halfSize}).y, brushColor_, strokeWidth);
}

void AppUi::drawIconTheme(float cx, float cy, float radius, bool isDark, ui::Color color) {
    if (!canvas_) return;
    brushColor_ = color;
    if (!isDark) {
        // Sun icon (circle + 8 rays)
        float coreR = radius * 0.52f;
        canvas_->strokeEllipse((ui::Point{cx, cy}).x, (ui::Point{cx, cy}).y, coreR, coreR, brushColor_, 1.5f);
        constexpr float PI = 3.14159265f;
        for (int i = 0; i < 8; ++i) {
            float a = i * (PI * 0.25f);
            float r0 = radius * 0.74f;
            float r1 = radius * 1.02f;
            canvas_->drawLine((ui::Point{cx + r0 * std::cos(a), cy + r0 * std::sin(a)}).x, (ui::Point{cx + r0 * std::cos(a), cy + r0 * std::sin(a)}).y, (ui::Point{cx + r1 * std::cos(a), cy + r1 * std::sin(a)}).x, (ui::Point{cx + r1 * std::cos(a), cy + r1 * std::sin(a)}).y, brushColor_, 1.4f);
        }
    } else {
        // Crescent indicator (outer ring + inner offset circle)
        canvas_->fillEllipse((ui::Point{cx, cy}).x, (ui::Point{cx, cy}).y, radius * 0.78f, radius * 0.78f, brushColor_);
        brushColor_ = COL_SEC_BTN_BG;
        canvas_->fillEllipse((ui::Point{cx + radius * 0.32f, cy - radius * 0.24f}).x, (ui::Point{cx + radius * 0.32f, cy - radius * 0.24f}).y, radius * 0.62f, radius * 0.62f, brushColor_);
    }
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
    bool hasBorder,
    ui::Color borderColor,
    ui::Color hoverTextColor)
{
    WidgetAnimState& anim = widgetAnims_[id];

    // Hover changes colour only; a press shrinks to 97%
    float hT = std::clamp(anim.hoverT, 0.0f, 1.0f);
    float pT = std::clamp(anim.pressT, 0.0f, 1.0f);
    UiRect animRect = cppdesk::UiPlatform::computeSpringRect(r, anim.pressT);

    ui::Color curBg = lerpColor(bgColor, hoverColor, std::clamp(hT, 0.0f, 1.0f));
    if (pT > 0.01f) {
        curBg = lerpColor(curBg, rgba(20, 18, 16, curBg.a), 0.15f * std::clamp(pT, 0.0f, 1.0f));
    }
    if (curBg.a > 0.005f) {
        fillRoundRect(animRect, radius, curBg);
    }

    // Glassmorphic specular top rim highlight (macOS glass rim)
    if (radius >= 3.0f && bgColor.a > 0.05f && curBg.a > 0.1f) {
        float rimAlpha = (0.16f + 0.22f * std::clamp(hT, 0.0f, 1.0f)) * (1.0f - std::clamp(pT, 0.0f, 1.0f));
        UiRect rimRect = { animRect.left + radius * 0.4f, animRect.top + 0.8f, animRect.right - radius * 0.4f, animRect.top + 1.8f };
        fillRoundRect(rimRect, 0.5f, rgba(255, 255, 255, rimAlpha));
    }

    // Tactile click feedback with 100% curved geometry (zero straight-edge clipping artifacts)
    if (anim.rippleT < 1.0f && canvas_) {
        float fade = 1.0f - anim.rippleT;
        if (bgColor.a <= 0.01f) {
            // Transparent segmented tabs (e.g. tab_dash, tab_settings, tab_session):
            // Eliminate harsh white flash over segmented track; sliding spring pill provides
            // primary selection motion, with soft rounded tint for tactile response.
            float tintAlpha = 0.06f * fade;
            fillRoundRect(animRect, radius, rgba(255, 255, 255, tintAlpha));
        } else {
            // Standard rounded buttons: 100% curved feedback matching button geometry exactly
            float flashAlpha = 0.20f * fade;
            fillRoundRect(animRect, radius, rgba(255, 255, 255, flashAlpha));
        }
    }

    if (hasBorder) {
        ui::Color bCol = lerpColor(borderColor, COL_BORDER_FOCUS, std::clamp(hT, 0.0f, 1.0f) * 0.65f);
        strokeRoundRect(animRect, radius, bCol, 1.0f + 0.35f * std::clamp(hT, 0.0f, 1.0f));
    }

    ui::Color targetTxtCol = (hoverTextColor.a >= 0.0f) ? hoverTextColor : textColor;
    ui::Color curTxtCol = lerpColor(textColor, targetTxtCol, std::clamp(hT, 0.0f, 1.0f));

    if (!label.empty()) {
        drawText(label, animRect, font, curTxtCol,
                 ui::HAlign::Center, ui::VAlign::Center);
    }

    if (onClick) {
        clickRegions_.push_back({ r, id, std::move(onClick), false });
    }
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
    bool focused = (focusedField_ == fieldType);

    float targetFocus = focused ? 1.0f : 0.0f;
    if (stepSpring(anim.focusT, anim.focusVel, targetFocus, 30.0f, 0.76f, lastDt_)) {
        inlineAnimActive_ = true;
    }

    float fT = std::clamp(anim.focusT, 0.0f, 1.2f);
    float hT = std::clamp(anim.hoverT, 0.0f, 1.0f);

    UiRect animField = r;

    if (fT > 0.01f) {
        // macOS Monterey / Sonoma dual-ring focus halo
        UiRect glowOuter = animField.inflate(3.8f * fT, 3.8f * fT);
        fillRoundRect(glowOuter, 12.0f, withAlpha(COL_PRIMARY_ACCENT, 0.12f * fT));
        UiRect glowInner = animField.inflate(1.6f * fT, 1.6f * fT);
        fillRoundRect(glowInner, 10.0f, withAlpha(COL_PRIMARY_ACCENT, 0.22f * fT));
    } else if (hT > 0.01f) {
        fillRoundRect(animField.offset(0.0f, 1.5f).inflate(1.0f, 1.0f), 10.0f, rgba(38, 30, 20, 0.04f * hT));
    }

    ui::Color bg = lerpColor(COL_BG_INPUT, COL_BG_INPUT_FOCUS, std::max(fT, hT * 0.4f));
    fillRoundRect(animField, 9.0f, bg);

    ui::Color bdr = lerpColor(
        lerpColor(COL_BORDER, COL_BORDER_ALT, hT * 0.75f),
        COL_BORDER_FOCUS,
        fT
    );
    strokeRoundRect(animField, 9.0f, bdr, 1.0f + 0.8f * fT);

    UiRect textR = { animField.left + 13.0f, animField.top + 2.0f, animField.right - 13.0f, animField.bottom - 2.0f };
    if (value.empty() && !focused) {
        drawText(placeholder, textR, ui::FontRole::Body, COL_TEXT_MUTED, ui::HAlign::Leading);
    } else {
        std::string display = maskPassword ? std::string(value.size(), '*') : value;
        if (focused) {
            float caretWave = 0.5f + 0.5f * std::sin(animTimeSec_ * 5.8f);
            if (caretWave > 0.35f) {
                display.push_back('|');
            }
        }
        // Text wider than the field scrolls so its end (where typing happens) stays in view
        const float textW = canvas_->measureTextWidth(display, ui::FontRole::Mono);
        const UiRect shown = textW > textR.width() ? UiRect{ textR.right - textW - 2.0f, textR.top, textR.right, textR.bottom } : textR;
        canvas_->pushClip(ui::Rect{ textR.left, textR.top, textR.right, textR.bottom });
        drawText(display, shown, ui::FontRole::Mono, COL_TEXT_PRIMARY, ui::HAlign::Leading);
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
    float targetToggle = checked ? 1.0f : 0.0f;
    if (!anim.toggleInitialized) {
        anim.toggleT = targetToggle;
        anim.toggleVel = 0.0f;
        anim.toggleInitialized = true;
    } else {
        if (stepSpring(anim.toggleT, anim.toggleVel, targetToggle, 30.0f, 0.72f, lastDt_)) {
            inlineAnimActive_ = true;
        }
    }

    // macOS System Settings style: label on the left, capsule switch on the right
    float swW = 42.0f;
    float swH = 24.0f;
    float swTop = r.top + (r.height() - swH) * 0.5f;
    UiRect pill = { r.right - swW, swTop, r.right, swTop + swH };

    float hT = std::clamp(anim.hoverT, 0.0f, 1.0f);
    float pT = std::clamp(anim.pressT, 0.0f, 1.0f);

    // Dynamic hover expansion on the switch pill
    UiRect animPill = pill.inflate(1.2f * hT, 0.8f * hT).offset(0.0f, -0.8f * hT + 0.8f * pT);

    UiRect baseBadgeRect{};
    bool hasBadge = !tooltip.empty();
    if (hasBadge) {
        float labelW = 0.0f;
        if (canvas_ && !label.empty()) {
            labelW = canvas_->measureTextBlock(label, ui::FontRole::Body, r.width()).x;
        }
        if (labelW <= 0.0f) {
            labelW = static_cast<float>(label.size()) * 7.2f;
        }

        float badgeSize = 15.0f;
        float badgeX = std::clamp(r.left + labelW + 7.0f, r.left, pill.left - 25.0f);
        float badgeY = r.top + (r.height() - badgeSize) * 0.5f;
        baseBadgeRect = { badgeX, badgeY, badgeX + badgeSize, badgeY + badgeSize };

        std::string helpId = id + "_help";
        WidgetAnimState& helpAnim = widgetAnims_[helpId];
        float bHoverT = std::clamp(helpAnim.hoverT, 0.0f, 1.0f);

        UiRect animBadgeRect = baseBadgeRect.inflate(1.2f * bHoverT, 1.2f * bHoverT);
        float badgeRadius = animBadgeRect.height() * 0.5f;

        ui::Color restBg = COL_SEC_BTN_HV;   // opaque, so the badge reads on the subtle boxes in both themes
        ui::Color hoverBg = lerpColor(rgba(240, 235, 228, 0.88f), rgba(68, 64, 58, 0.90f), themeAnimT_);
        hoverBg = lerpColor(hoverBg, withAlpha(COL_PRIMARY_ACCENT, 0.22f), 0.5f);
        ui::Color badgeBg = lerpColor(restBg, hoverBg, bHoverT);

        ui::Color restBorder = COL_BORDER;
        ui::Color hoverBorder = COL_PRIMARY_ACCENT;
        ui::Color badgeBorder = lerpColor(restBorder, hoverBorder, bHoverT);

        ui::Color restGlyph = COL_TEXT_SECONDARY;
        ui::Color hoverGlyph = lerpColor(COL_TEXT_PRIMARY, COL_PRIMARY_ACCENT, 0.55f);
        ui::Color badgeGlyph = lerpColor(restGlyph, hoverGlyph, bHoverT);

        fillRoundRect(animBadgeRect, badgeRadius, badgeBg);
        strokeRoundRect(animBadgeRect, badgeRadius, badgeBorder, 1.0f);
        drawText("?", animBadgeRect, ui::FontRole::Small, badgeGlyph, ui::HAlign::Center, ui::VAlign::Center);
    }

    UiRect lblRect = { r.left, r.top, hasBadge ? (baseBadgeRect.left - 4.0f) : (pill.left - 12.0f), r.bottom };
    drawText(label, lblRect, ui::FontRole::Body, lerpColor(COL_TEXT_PRIMARY, COL_TEXT_ACCENT, hT * 0.6f), ui::HAlign::Leading);

    float tClamped = std::clamp(anim.toggleT, 0.0f, 1.0f);
    ui::Color offBase = lerpColor(rgba(220, 213, 202), rgba(55, 52, 47), themeAnimT_);
    ui::Color offHover = lerpColor(rgba(205, 196, 184), rgba(70, 66, 60), themeAnimT_);
    ui::Color offCol = lerpColor(offBase, offHover, hT);
    ui::Color onCol  = lerpColor(COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, hT);
    ui::Color switchBg = lerpColor(offCol, onCol, tClamped);

    // Ambient glow on active toggle
    if (tClamped > 0.05f) {
        fillRoundRect(animPill.offset(0.0f, 1.8f), swH * 0.5f, withAlpha(COL_PRIMARY_ACCENT, 0.24f * tClamped * (1.0f + 0.4f * hT)));
    }
    fillRoundRect(animPill, swH * 0.5f, switchBg);

    // Subtle macOS switch track rim
    strokeRoundRect(animPill, swH * 0.5f, withAlpha(COL_BORDER, 0.6f * (1.0f - tClamped)), 1.0f);

    // macOS liquid thumb stretch when pressed or moving at high velocity
    float knobR = 9.2f;
    float stretch = (2.2f * pT) + std::min(3.2f, std::fabs(anim.toggleVel) * 0.38f);
    float knobLeftX  = animPill.left + 12.0f;
    float knobRightX = animPill.right - 12.0f;
    float knobCx = knobLeftX + (knobRightX - knobLeftX) * anim.toggleT;
    float knobCy = animPill.centerY();

    UiRect knobRect = { knobCx - knobR - stretch * 0.5f, knobCy - knobR + (0.5f * pT), knobCx + knobR + stretch * 0.5f, knobCy + knobR - (0.5f * pT) };
    fillRoundRect(knobRect.offset(0.0f, 1.5f), knobR, rgba(38, 35, 32, 0.22f));
    fillRoundRect(knobRect, knobR, rgba(255, 255, 255));

    // Specular shine on knob
    fillRoundRect({ knobRect.left + 2.0f, knobRect.top + 1.0f, knobRect.right - 2.0f, knobRect.top + 2.5f }, 0.5f, rgba(255, 255, 255, 0.65f));

    if (onToggle) {
        clickRegions_.push_back({ r, id, std::move(onToggle), false });
    }
    if (hasBadge) {
        clickRegions_.push_back({ baseBadgeRect, id + "_help", []() {}, false });
        activeTooltips_.push_back({ baseBadgeRect, tooltip });
    }
}

void AppUi::drawFrame(float width, float height) {
    clickRegions_.clear();
    // Blur saves the name: focus moved on, or the Profile page was left with the field still focused
    const bool nameFocused = focusedField_ == FocusedField::DisplayName && activeTab_ == ActiveTab::Settings &&
                             settingsSection_ == SettingsSection::Profile;
    if (displayNameWasFocused_ && !nameFocused) {
        commitDisplayName();
        if (focusedField_ == FocusedField::DisplayName) focusedField_ = FocusedField::None;
    }
    displayNameWasFocused_ = nameFocused;
    canvas_->beginFrame(width, height, COL_BG_MAIN);

    const float topOffset = 0.0f;
    const float railW = isFullscreen_ ? 0.0f : theme::railWidth;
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

    const bool hasSession = network_.viewerStats().state != ViewerConnectionState::Disconnected || sessionTabs_.tabCount() > 0;
    if (activeTab_ == ActiveTab::Dashboard) {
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

    // The rail draws after the page so its buttons win any overlap
    if (!isFullscreen_) {
        drawNavRail(height);
    }

    // Floating macOS Side Sheet Drawer
    if (drawerAnimT_ > 0.004f) {
        float scrimAlpha = std::clamp(drawerAnimT_, 0.0f, 1.0f) * 0.18f;
        fillRoundRect(contentBounds, 0.0f, rgba(28, 24, 20, scrimAlpha));

        float drawerW = std::min(drawerWidth_, width * 0.48f);
        UiRect drawerBounds = { width - drawerW - 14.0f, topOffset + 12.0f, width - 14.0f, height - 14.0f };

        // Interactive scrim dismiss region outside the drawer
        if (drawerAnimT_ > 0.01f) {
            UiRect scrimRect = { railW, topOffset, std::max(railW, width - drawerW - 14.0f), height };
            clickRegions_.push_back({ scrimRect, "drawer_scrim_dismiss", [this]() {
                if (drawerTab_ == DrawerTab::Diagnostics) {
                    network_.setDiagnosticsActive(false);
                }
                showFileDrawer_ = false;
            }, false });
        }

        drawFileTransferDrawer(drawerBounds, drawerAnimT_);
    }

    if (activeTab_ == ActiveTab::RemoteSession && !isFullscreen_ && (sessMore_ || sessMoreAnimT_ > 0.004f)) {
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

    // Floating Capsule Toast
    if (toastAnimT_ > 0.004f) {
        drawToastBanner(width, height, toastAnimT_);
    }

    // Live hover detection
    std::string newHoverId;
    bool newIsText = false;
    for (auto it = clickRegions_.rbegin(); it != clickRegions_.rend(); ++it) {
        if (it->rect.contains(mouseX_, mouseY_)) {
            newHoverId = it->id;
            newIsText = it->isTextInput;
            break;
        }
    }
    hoveredWidgetId_ = newHoverId;
    hoveredIsTextInput_ = newIsText;

    // Floating Settings Hover Tooltip (Acrylic Glassmorphic Card)
    if (activeTab_ == ActiveTab::Settings && tooltipAnimT_ > 0.005f && !activeTooltipText_.empty() && canvas_) {
        float alpha = std::clamp(tooltipAnimT_, 0.0f, 1.0f);

        float maxCardW = std::min(320.0f, width - 32.0f);
        float maxTextW = std::max(40.0f, maxCardW - 24.0f);

        {
            ui::Point textSize = canvas_->measureTextBlock(activeTooltipText_, ui::FontRole::Tooltip, maxTextW);
            float textW = std::ceil(textSize.x);
            float textH = std::ceil(textSize.y);

            // Layout card dimensions with 12px horizontal and 8px vertical padding, clamped width (max 320px)
            float cardW = std::clamp(textW + 24.0f, 60.0f, maxCardW);
            float cardH = textH + 16.0f;

            // Compute position anchored above badge center (or below if close to window top)
            float anchorX = activeTooltipTargetRect_.centerX();
            float minX = 16.0f;
            float maxX = width - cardW - 16.0f;
            float cardLeft = (maxX < minX) ? minX : std::clamp(anchorX - cardW * 0.5f, minX, maxX);
            float cardRight = cardLeft + cardW;

            float beakH = 5.0f;
            float totalGap = beakH + 3.0f;

            bool placeBelow = (activeTooltipTargetRect_.top - cardH - totalGap < 60.0f);
            float cardTop = placeBelow
                ? (activeTooltipTargetRect_.bottom + totalGap)
                : (activeTooltipTargetRect_.top - cardH - totalGap);
            if (cardTop + cardH > height - 12.0f) {
                cardTop = std::max(12.0f, height - cardH - 12.0f);
            }
            float cardBottom = cardTop + cardH;
            UiRect cardRect = { cardLeft, cardTop, cardRight, cardBottom };

            // Scales from 95% and floats 6px toward its target as it appears
            float scale = 0.95f + 0.05f * alpha;
            float floatY = (1.0f - alpha) * 6.0f;
            float translateY = placeBelow ? -floatY : floatY;

            ui::Point transformOrigin = ui::Point{anchorX, placeBelow ? cardTop : cardBottom};
            ui::Transform2D prevXform{};
            prevXform = canvas_->transform();

            ui::Transform2D tooltipXform =
                ui::Transform2D::scale(scale, scale, (transformOrigin).x, (transformOrigin).y) *
                ui::Transform2D::translation(0.0f, translateY) *
                prevXform;

            canvas_->setTransform(tooltipXform);

            // Double-drop shadow
            // Shadow 1: Deep ambient soft spread
            fillRoundRect(cardRect.offset(0.0f, 5.0f).inflate(2.5f, 2.5f), 9.0f, rgba(0, 0, 0, 0.26f * alpha));
            // Shadow 2: Crisp proximity contact shadow
            fillRoundRect(cardRect.offset(0.0f, 2.0f).inflate(1.0f, 1.0f), 7.5f, rgba(0, 0, 0, 0.18f * alpha));

            // Dynamic triangle pointer beak pointing toward badge center
            float beakHalfW = 5.0f;
            float beakX = std::clamp(anchorX, cardLeft + 12.0f, cardRight - 12.0f);
            ui::Point beakPts[3];
            if (placeBelow) {
                beakPts[0] = ui::Point{beakX - beakHalfW, cardTop + 0.5f};
                beakPts[1] = ui::Point{beakX, cardTop - beakH};
                beakPts[2] = ui::Point{beakX + beakHalfW, cardTop + 0.5f};
            } else {
                beakPts[0] = ui::Point{beakX - beakHalfW, cardBottom - 0.5f};
                beakPts[1] = ui::Point{beakX, cardBottom + beakH};
                beakPts[2] = ui::Point{beakX + beakHalfW, cardBottom - 0.5f};
            }

            {
                ui::Path beak;
                beak.moveTo(beakPts[0].x, beakPts[0].y);
                beak.lineTo(beakPts[1].x, beakPts[1].y);
                beak.lineTo(beakPts[2].x, beakPts[2].y);
                beak.close();
                // Fill beak with dark acrylic
                canvas_->fillPath(beak, rgba(18, 17, 16, 0.96f * alpha));
            }

            // Dark acrylic fill (rgba(18, 17, 16, 0.96 * alpha))
            fillRoundRect(cardRect, 7.0f, rgba(18, 17, 16, 0.96f * alpha));

            // Top specular highlight
            fillRoundRect({ cardRect.left + 8.0f, cardRect.top + 0.8f, cardRect.right - 8.0f, cardRect.top + 1.8f },
                          0.5f, rgba(255, 255, 255, 0.22f * alpha));

            // 1px glass border
            ui::Color glassBorder = rgba(255, 255, 255, 0.13f * alpha);
            strokeRoundRect(cardRect, 7.0f, glassBorder, 1.0f);

            // Beak edge strokes. These have always drawn in the card fill color, not glassBorder: the shared
            // brush was re-colored by the fillRoundRect calls below before the lines were drawn.
            brushColor_ = rgba(18, 17, 16, 0.96f * alpha);
            if (placeBelow) {
                fillRoundRect({ beakX - beakHalfW + 0.5f, cardTop - 0.5f, beakX + beakHalfW - 0.5f, cardTop + 1.5f },
                              0.0f, rgba(18, 17, 16, 0.96f * alpha));
                canvas_->drawLine((beakPts[0]).x, (beakPts[0]).y, (beakPts[1]).x, (beakPts[1]).y, brushColor_, 1.0f);
                canvas_->drawLine((beakPts[1]).x, (beakPts[1]).y, (beakPts[2]).x, (beakPts[2]).y, brushColor_, 1.0f);
            } else {
                fillRoundRect({ beakX - beakHalfW + 0.5f, cardBottom - 1.5f, beakX + beakHalfW - 0.5f, cardBottom + 0.5f },
                              0.0f, rgba(18, 17, 16, 0.96f * alpha));
                canvas_->drawLine((beakPts[0]).x, (beakPts[0]).y, (beakPts[1]).x, (beakPts[1]).y, brushColor_, 1.0f);
                canvas_->drawLine((beakPts[1]).x, (beakPts[1]).y, (beakPts[2]).x, (beakPts[2]).y, brushColor_, 1.0f);
            }

            // Clean DirectWrite text rendering
            // The layout box the tooltip always used: text width, 1000 DIPs tall, anchored top-left.
            ui::Rect textBox = { cardRect.left + 12.0f, cardRect.top + 8.0f,
                                 cardRect.left + 12.0f + (cardW - 24.0f), cardRect.top + 8.0f + 1000.0f };
            canvas_->drawText(activeTooltipText_, textBox, ui::FontRole::Tooltip, rgba(240, 243, 248, 0.96f * alpha),
                              ui::HAlign::Leading, ui::VAlign::Top);

            canvas_->setTransform(prevXform);
        }
    }

    canvas_->endFrame();
}

void AppUi::drawRailIcon(int kind, float cx, float cy, ui::Color c) {
    const float w = 1.6f;
    if (kind == 0) {   // home
        ui::Path roof;
        roof.moveTo(cx - 8.5f, cy - 0.5f);
        roof.lineTo(cx, cy - 8.0f);
        roof.lineTo(cx + 8.5f, cy - 0.5f);
        canvas_->strokePath(roof, c, w);
        ui::Path body;
        body.moveTo(cx - 6.0f, cy - 2.5f);
        body.lineTo(cx - 6.0f, cy + 7.5f);
        body.lineTo(cx + 6.0f, cy + 7.5f);
        body.lineTo(cx + 6.0f, cy - 2.5f);
        canvas_->strokePath(body, c, w);
    } else if (kind == 1) {   // sessions: a monitor
        strokeRoundRect({ cx - 9.5f, cy - 7.5f, cx + 9.5f, cy + 4.5f }, 2.5f, c, w);
        canvas_->drawLine(cx, cy + 4.5f, cx, cy + 8.0f, c, w);
        canvas_->drawLine(cx - 5.0f, cy + 8.0f, cx + 5.0f, cy + 8.0f, c, w);
    } else if (kind == 2) {   // files: a folder
        ui::Path p;
        p.moveTo(cx - 9.5f, cy + 7.0f);
        p.lineTo(cx - 9.5f, cy - 7.0f);
        p.lineTo(cx - 3.5f, cy - 7.0f);
        p.lineTo(cx - 1.0f, cy - 4.0f);
        p.lineTo(cx + 9.5f, cy - 4.0f);
        p.lineTo(cx + 9.5f, cy + 7.0f);
        p.close();
        canvas_->strokePath(p, c, w);
    } else {   // settings: a gear
        canvas_->strokeEllipse(cx, cy, 2.8f, 2.8f, c, w);
        canvas_->strokeEllipse(cx, cy, 6.3f, 6.3f, c, w);
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * 0.7853982f;
            canvas_->drawLine(cx + std::cos(a) * 6.3f, cy + std::sin(a) * 6.3f,
                              cx + std::cos(a) * 9.0f, cy + std::sin(a) * 9.0f, c, 2.4f);
        }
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
    } else if (index == 3) {
        switchTab(ActiveTab::Settings);
    }
    shell_->invalidate();
}

void AppUi::drawNavRail(float height) {
    const float railW = theme::railWidth;
    fillRoundRect({ 0.0f, 0.0f, railW, height }, 0.0f, COL_RAIL_BG);

    const float itemH = 58.0f;
    const float homeTop = 12.0f, sessTop = homeTop + itemH + 4.0f, filesTop = sessTop + itemH + 4.0f;
    const float settTop = height - 12.0f - itemH, themeTop = settTop - 4.0f - itemH;
    const float profTop = themeTop - 4.0f - 44.0f;   // the own avatar slot, 32 px circle in 44 px

    // The page indicator slides between Home, Sessions and Settings; Files opens a drawer, so it lights on its own.
    const bool onSessions = activeTab_ == ActiveTab::RemoteSession || activeTab_ == ActiveTab::Fleet;
    railIndTarget_ = (activeTab_ == ActiveTab::Settings) ? settTop : onSessions ? sessTop : homeTop;
    if (!railIndInit_) {
        railIndY_ = railIndTarget_;
        railIndVel_ = 0.0f;
        railIndInit_ = true;
    }
    fillRoundRect({ 6.0f, railIndY_, railW - 6.0f, railIndY_ + itemH }, 12.0f, rgba(255, 255, 255, 0.10f));
    fillRoundRect({ 0.0f, railIndY_ + 17.0f, 3.0f, railIndY_ + itemH - 17.0f }, 1.5f, COL_PRIMARY_ACCENT);

    auto item = [&](const std::string& id, const std::string& label, int icon, float top, bool active, size_t badge,
                    std::function<void()> onClick) {
        const UiRect r = { 6.0f, top, railW - 6.0f, top + itemH };
        clickRegions_.push_back({ r, id, std::move(onClick), false });
        const UiRect ar = getWidgetAnimRect(id, r);
        const float hT = std::clamp(widgetAnims_[id].hoverT, 0.0f, 1.0f);
        if (!active && hT > 0.01f) fillRoundRect(ar, 12.0f, rgba(255, 255, 255, 0.06f * hT));
        const ui::Color fg = active ? COL_RAIL_TEXT_ACTIVE : lerpColor(COL_RAIL_TEXT, COL_RAIL_TEXT_ACTIVE, hT);
        if (icon < 0) {
            drawIconTheme(ar.centerX(), ar.top + 21.0f, 7.5f, identity_.settings().darkTheme, fg);
        } else {
            drawRailIcon(icon, ar.centerX(), ar.top + 21.0f, fg);
        }
        drawText(label, { ar.left - 4.0f, ar.top + 36.0f, ar.right + 4.0f, ar.top + 52.0f },
                 ui::FontRole::Small, fg, ui::HAlign::Center, ui::VAlign::Center);
        if (badge > 0) {
            const std::string b = badge > 99 ? "99+" : std::to_string(badge);
            const float bw = std::max(16.0f, canvas_->measureTextWidth(b, ui::FontRole::Small) + 8.0f);
            const UiRect br = { ar.centerX() + 3.0f, ar.top + 5.0f, ar.centerX() + 3.0f + bw, ar.top + 21.0f };
            fillRoundRect(br.inflate(1.5f, 1.5f), 9.5f, COL_RAIL_BG);
            fillRoundRect(br, 8.0f, COL_PRIMARY_ACCENT);
            drawText(b, br, ui::FontRole::Small, COL_TEXT_ON_ACCENT, ui::HAlign::Center, ui::VAlign::Center);
        }
    };

    const uint32_t unreadChat = network_.unreadChatCount();
    const size_t transfers = network_.fileTransferManager().snapshotTransfers().size();
    item("rail_home", "Home", 0, homeTop, activeTab_ == ActiveTab::Dashboard, 0, [this]() { selectRailItem(0); });
    item("rail_sessions", "Sessions", 1, sessTop, onSessions, sessionTabs_.tabCount() + fleet_.size(),
         [this]() { selectRailItem(1); });
    if (showFileDrawer_) fillRoundRect({ 6.0f, filesTop, railW - 6.0f, filesTop + itemH }, 12.0f, rgba(255, 255, 255, 0.10f));
    item("btn_drawer", "Files", 2, filesTop, showFileDrawer_, unreadChat > 0 ? unreadChat : transfers,
         [this]() { selectRailItem(2); });
    {   // Own avatar: opens Settings > Profile
        const UiRect pr = { 6.0f, profTop, railW - 6.0f, profTop + 44.0f };
        clickRegions_.push_back({ pr, "rail_profile", [this]() {
            switchTab(ActiveTab::Settings);
            settingsSection_ = SettingsSection::Profile;
            settingsScrollOffset_ = settingsScrollTarget_ = settingsScrollVel_ = 0.0f;
        }, false });
        activeTooltips_.push_back({ pr, "Profile" });
        const UiRect ar = getWidgetAnimRect("rail_profile", pr);   // press shrinks it to 0.97 like the other rail items
        const float hT = std::clamp(widgetAnims_["rail_profile"].hoverT, 0.0f, 1.0f);
        if (hT > 0.01f) fillRoundRect(ar, 12.0f, rgba(255, 255, 255, 0.06f * hT));
        drawAvatar(ar.centerX(), ar.centerY(), 16.0f * ar.height() / pr.height(), identity_.deskId(), ownAvatarName(), 1.0f);
    }
    item("btn_nav_theme", "Theme", -1, themeTop, false, 0, [this]() {
        AppSettings s = identity_.settings();
        s.darkTheme = !s.darkTheme;
        identity_.updateSettings(s);
        applyWindowThemeAttribute();
    });
    item("rail_settings", "Settings", 3, settTop, activeTab_ == ActiveTab::Settings, 0, [this]() { selectRailItem(3); });
}

void AppUi::drawSessionsEmptyView(const UiRect& bounds, float alpha) {
    const float cx = bounds.centerX(), cy = bounds.centerY();
    const ui::Transform2D prev = canvas_->transform();
    canvas_->setTransform(ui::Transform2D::scale(2.0f, 2.0f, cx, cy - 64.0f) * prev);
    drawRailIcon(1, cx, cy - 64.0f, withAlpha(COL_TEXT_MUTED, alpha));
    canvas_->setTransform(prev);
    drawText("No sessions open", { bounds.left + 24.0f, cy - 34.0f, bounds.right - 24.0f, cy - 8.0f },
             ui::FontRole::Heading, withAlpha(COL_TEXT_PRIMARY, alpha), ui::HAlign::Center);
    drawText("Connect to a desk from Home and its session shows up here.",
             { bounds.left + 24.0f, cy - 4.0f, bounds.right - 24.0f, cy + 18.0f },
             ui::FontRole::Body, withAlpha(COL_TEXT_SECONDARY, alpha), ui::HAlign::Center);
    drawButton("sessions_go_home", { cx - 72.0f, cy + 34.0f, cx + 72.0f, cy + 74.0f }, "Go to Home",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 9.0f, [this]() { selectRailItem(0); });
}

std::vector<AppUi::HomeRow> AppUi::buildHomeRows(size_t& nearbyStart) const {
    const auto discovered = network_.discoveredPeers();
    const auto recents = identity_.recentSessions();
    const auto paired = identity_.pairedHosts();
    auto isPaired = [&](uint64_t id) {
        return id > 0 && std::any_of(paired.begin(), paired.end(), [&](const PairedPeer& p) { return p.deskId == id; });
    };
    auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };

    std::vector<HomeRow> saved, nearby;
    for (const auto& r : recents) {   // most recently used first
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
    for (const auto& d : discovered) {
        if (std::any_of(saved.begin(), saved.end(), [&](const HomeRow& s) { return d.deskId != 0 && s.deskId == d.deskId; })) continue;
        HomeRow row;
        row.deskId = d.deskId;
        row.hostname = d.hostname;
        row.endpoint = d.ip + ":" + std::to_string(d.port);
        row.live = true;
        nearby.push_back(std::move(row));
    }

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
    for (auto& r : saved) if (keep(r)) rows.push_back(r);
    nearbyStart = rows.size();
    if (dashboardFilterTag_ == "All" || dashboardFilterTag_ == "Nearby") {
        for (auto& r : nearby) if (keep(r)) rows.push_back(r);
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
    undoRemoved_ = removed;   // after showToast, which drops any older undo
}

void AppUi::undoHomeRemove() {
    if (!undoRemoved_) return;
    // shortcut: the desk comes back at the top of the list, not at its old place; keep an index if people mind
    const RecentSessionEntry e = *undoRemoved_;
    undoRemoved_.reset();
    identity_.addOrUpdateRecentSession(e.deskId, e.hostname, e.address, e.alias, e.tag, e.notes);
    if (e.isFavorite) identity_.toggleFavoriteSession(e.deskId);
    toastExpireTick_ = 0;
    shell_->invalidate();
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
            if (!row.saved) identity_.addOrUpdateRecentSession(row.deskId, row.hostname, row.endpoint);
            identity_.toggleFavoriteSession(row.deskId);
        } });
        items.push_back({ "home_menu_edit", "Rename & tags\xE2\x80\xA6", false, [this, row]() {
            editingDeskId_ = row.deskId;
            editAliasInput_ = row.alias;
            editTagInput_ = row.tag;
            editNotesInput_ = row.notes;
            showAddressBookEditModal_ = true;
        } });
        if (shell_->has(ui::Capability::DesktopShortcut)) {
            items.push_back({ "home_menu_lnk", "Desktop shortcut", false, [this, row]() {
                if (ShortcutManager::createDesktopShortcut(std::to_string(row.deskId), row.alias)) {
                    showToast("Desktop shortcut created: " + row.name);
                } else {
                    showToast("Failed to create desktop shortcut", true);
                }
            } });
        }
        if (row.saved) items.push_back({ "home_menu_remove", "Remove", true, [this, row]() { removeHomeDesk(row); } });
    }

    drawPopoverMenu(items, homeMenuX_, homeMenuY_, false, homeMenu_, homeMenuAnimT_, winW, winH, "home_menu");
}

// Every context menu looks and moves the same: a card at the anchor (left edge, or right edge when alignRight) that flips
// above when it would run off the bottom, and grows 0.95 -> 1 from the anchor. A pick or a click outside closes it.
void AppUi::drawSegmented(const UiRect& r, const std::vector<MenuEntry>& segs, int active) {
    fillRoundRect(r, 9.0f, COL_BG_SUBTLE);
    strokeRoundRect(r, 9.0f, COL_BORDER);
    const float w = r.width() / static_cast<float>(segs.size());
    for (size_t i = 0; i < segs.size(); ++i) {
        const bool on = static_cast<int>(i) == active;
        const UiRect sr = { r.left + w * i + 3.0f, r.top + 3.0f, r.left + w * (i + 1) - 3.0f, r.bottom - 3.0f };
        drawButton(segs[i].id, sr, segs[i].label, on ? COL_BG_RAISED : ui::Color{ 0, 0, 0, 0 }, on ? COL_BG_RAISED : COL_SEC_BTN_HV,
                   on ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY, 7.0f, segs[i].act, ui::FontRole::Small, on, COL_BORDER);
    }
}

void AppUi::drawPopoverMenu(const std::vector<MenuEntry>& items, float anchorX, float anchorY, bool alignRight,
                            bool& open, float animT, float winW, float winH, const std::string& idPrefix) {
    if (items.empty()) return;
    const float w = 212.0f, itemH = 32.0f, pad = 6.0f;
    const bool sep = items.back().danger;
    const float h = pad * 2.0f + itemH * static_cast<float>(items.size()) + (sep ? 9.0f : 0.0f);
    const float left = std::clamp(alignRight ? anchorX - w : anchorX, 8.0f, std::max(8.0f, winW - w - 8.0f));
    const float top = (anchorY + h > winH - 8.0f) ? std::max(8.0f, anchorY - h) : anchorY;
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
    for (const auto& e : items) {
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
        drawText(e.label, { r.left + 10.0f, r.top, r.right - 10.0f, r.bottom }, ui::FontRole::Body,
                 e.danger ? COL_DANGER : COL_TEXT_PRIMARY);
        y += itemH;
    }
    canvas_->popOpacity();
    canvas_->setTransform(prev);
}

void AppUi::startUpdate() {
    if (isDownloadingUpdate_) return;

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
        [doneBox](bool ok, const std::string& message) {
            std::lock_guard<std::mutex> lk(doneBox->mtx);
            if (!doneBox->alive) return;
            doneBox->ok = ok;
            doneBox->message = message;
            doneBox->ready = true;
        });
}

void AppUi::drawDashboardView(const UiRect& bounds, float alpha) {
    if (alpha <= 0.01f) return;

    const float pad = 28.0f;
    const float panelW = std::clamp(bounds.width() * 0.27f, 264.0f, 320.0f);
    const UiRect panel = { bounds.right - pad - panelW, bounds.top + pad, bounds.right - pad, bounds.bottom - pad };
    const float mx = bounds.left + pad, mrx = panel.left - 24.0f;
    float y = bounds.top + pad;

    // ========== CONNECT BAR ==========
    drawText("Connect to a desk", { mx, y, mrx, y + 28.0f }, ui::FontRole::Heading, withAlpha(COL_TEXT_PRIMARY, alpha));
    if (latestUpdateInfo_.success && latestUpdateInfo_.updateRequired) {   // pill on the heading line
        std::string ver = latestUpdateInfo_.latestVersion;
        if (!ver.empty() && (ver[0] == 'v' || ver[0] == 'V')) ver.erase(0, 1);
        const float frac = std::clamp(updateDownloadProgress_, 0.0f, 1.0f);
        const std::string label = isDownloadingUpdate_ ? "Updating " + std::to_string(static_cast<int>(frac * 100.0f)) + "%"
                                                       : (shell_->has(ui::Capability::AutoUpdate) ? "Update to v" : "Get v") + ver;
        const float pillW = canvas_->measureTextWidth(isDownloadingUpdate_ ? "Updating 100%" : label, ui::FontRole::Small) + 28.0f;
        const float inT = 1.0f - std::pow(1.0f - std::clamp(updatePillT_, 0.0f, 1.0f), 3.0f);   // ease-out; fade, plus a 4 px slide unless motion is reduced
        const float slide = reduceMotionActive() ? 0.0f : 4.0f * (1.0f - inT);
        const float a = alpha * inT;
        const UiRect pill = { mrx - pillW, y - 1.0f + slide, mrx, y + 29.0f + slide };
        if (isDownloadingUpdate_) {   // the fill is the download progress
            fillRoundRect(pill, 15.0f, withAlpha(COL_PRIMARY_ACCENT, 0.16f * a));
            if (frac > 0.0f) fillRoundRect({ pill.left, pill.top, pill.left + pillW * frac, pill.bottom }, 15.0f, withAlpha(COL_PRIMARY_ACCENT, 0.35f * a));
            drawButton("home_update_pill", pill, label, withAlpha(COL_PRIMARY_ACCENT, 0.0f), withAlpha(COL_PRIMARY_ACCENT, 0.0f),
                       withAlpha(COL_TEXT_ACCENT, a), 15.0f, [this]() { startUpdate(); }, ui::FontRole::Small);
        } else {
            drawButton("home_update_pill", pill, label, withAlpha(COL_PRIMARY_ACCENT, a), withAlpha(COL_PRIMARY_ACCENT_HV, a),
                       withAlpha(COL_TEXT_ON_ACCENT, a), 15.0f, [this]() { startUpdate(); }, ui::FontRole::Small);
        }
    }
    y += 38.0f;
    const float connectW = 112.0f, pwW = std::clamp((mrx - mx) * 0.28f, 150.0f, 200.0f);
    const UiRect idField = { mx, y, mrx - connectW - pwW - 20.0f, y + 44.0f };
    drawTextField("field_remote_id", FocusedField::RemoteId, idField, remoteIdInput_, "Desk ID or name", false);
    const UiRect pwField = { idField.right + 10.0f, y, idField.right + 10.0f + pwW, y + 44.0f };
    drawTextField("field_remote_pw", FocusedField::RemotePassword, pwField, remotePasswordInput_, "Password or code", true);
    drawButton("btn_connect", { pwField.right + 10.0f, y, mrx, y + 44.0f }, "Connect",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 9.0f, [this]() { connectFromHomeBar(); });
    y += 60.0f;

    // ========== FILTERS + LIST ACTIONS ==========
    const auto recents = identity_.recentSessions();
    const size_t fleetLive = fleet_.size();
    const UiRect refreshBtn = { mrx - 84.0f, y, mrx, y + 30.0f };
    drawButton("btn_refresh_lan", refreshBtn, "Refresh", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 15.0f, [this]() {
        network_.sendDiscoveryQuery(0);
        showToast("Looking for desks on this network\xE2\x80\xA6");
    }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    const std::string fleetLabel = fleetLive > 0 ? "Back to grid (" + std::to_string(fleetLive) + ")" : "Do it on all";
    const float fleetW = canvas_->measureTextWidth(fleetLabel, ui::FontRole::Small) + 28.0f;
    const UiRect fleetBtn = { refreshBtn.left - 8.0f - fleetW, y, refreshBtn.left - 8.0f, y + 30.0f };
    const bool gridOn = homeGridSelect_ && fleetLive == 0;
    drawButton("dash_fleet", fleetBtn, fleetLabel, gridOn ? COL_TEXT_PRIMARY : COL_SEC_BTN_BG,
               gridOn ? COL_TEXT_PRIMARY : COL_SEC_BTN_HV, gridOn ? COL_BG_CARD : COL_TEXT_PRIMARY, 15.0f, [this]() {
                   if (fleet_.size() > 0) {
                       focusedField_ = FocusedField::None;
                       switchTab(ActiveTab::Fleet);
                       return;
                   }
                   homeGridSelect_ = !homeGridSelect_;
                   fleetPicked_.clear();
               }, ui::FontRole::Small, !gridOn, COL_BORDER, gridOn ? COL_BG_CARD : COL_TEXT_ACCENT);

    if (!gridOn) {   // All, Favorites, Nearby, then the tags people actually use
        std::vector<std::string> chips = { "All", "Favorites", "Nearby" };
        for (const auto& r : recents) {
            if (r.tag.empty()) continue;
            const bool seen = std::any_of(chips.begin() + 3, chips.end(), [&](const std::string& c) {
                return c.size() == r.tag.size() && std::equal(c.begin(), c.end(), r.tag.begin(), [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
                });
            });
            if (!seen) chips.push_back(r.tag);
        }
        if (std::find(chips.begin(), chips.end(), dashboardFilterTag_) == chips.end()) dashboardFilterTag_ = "All";
        float chipX = mx;
        for (const auto& c : chips) {
            const float cw = canvas_->measureTextWidth(c, ui::FontRole::Small) + 28.0f;
            if (chipX + cw > fleetBtn.left - 12.0f) break;
            const bool on = dashboardFilterTag_ == c;
            drawButton("tag_chip_" + c, { chipX, y, chipX + cw, y + 30.0f }, c, on ? COL_TEXT_PRIMARY : COL_SEC_BTN_BG,
                       on ? COL_TEXT_PRIMARY : COL_SEC_BTN_HV, on ? COL_BG_CARD : COL_TEXT_PRIMARY, 15.0f, [this, c]() {
                           dashboardFilterTag_ = c;
                           homeSel_ = -1;
                           homeScroll_ = 0.0f;
                       }, ui::FontRole::Small, !on, COL_BORDER, on ? COL_BG_CARD : COL_TEXT_ACCENT);
            chipX += cw + 6.0f;
        }
    } else {
        drawText("Pick paired desks on this network to control them together.", { mx, y, fleetBtn.left - 12.0f, y + 30.0f },
                 ui::FontRole::Small, COL_TEXT_SECONDARY);
    }
    y += 44.0f;

    // ========== DESK LIST ==========
    const UiRect listCard = { mx, y, mrx, bounds.bottom - pad };
    drawCardSurface(listCard, 16.0f, alpha);
    const float footH = gridOn ? 64.0f : 0.0f;
    const UiRect listR = { listCard.left, listCard.top + 6.0f, listCard.right, listCard.bottom - 6.0f - footH };
    homeListRect_ = listR;
    homeRowRects_.clear();
    homeRowTops_.clear();
    const float rowH = 60.0f, headH = 34.0f;
    const float rx0 = listR.left + 8.0f, rx1 = listR.right - 8.0f;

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
                     { rx0 + 12.0f, ry, rx1 - 12.0f, ry + rowH }, ui::FontRole::Body, COL_TEXT_SECONDARY);
            ry += rowH;
        }
        for (const auto& m : eligible) {
            const UiRect row = { rx0, ry, rx1, ry + rowH };
            const bool on = isPicked(m.deskId);
            const bool can = on || picked < FleetManager::kMaxMembers;
            const std::string rid = "fleet_pick_" + std::to_string(m.deskId);
            const float hT = std::clamp(widgetAnims_[rid].hoverT, 0.0f, 1.0f);
            fillRoundRect(row, 10.0f, lerpColor(COL_BG_CARD, on ? COL_BG_CARD_ALT : COL_BG_SUBTLE, on ? 1.0f : hT));
            const UiRect box = { row.left + 14.0f, row.centerY() - 10.0f, row.left + 34.0f, row.centerY() + 10.0f };
            if (on) {
                fillRoundRect(box, 6.0f, COL_PRIMARY_ACCENT);
                drawText("\xE2\x9C\x93", box, ui::FontRole::Small, COL_TEXT_ON_ACCENT, ui::HAlign::Center, ui::VAlign::Center);
            } else {
                strokeRoundRect(box, 6.0f, can ? COL_BORDER_ALT : COL_BORDER, 1.5f);
            }
            drawText(m.name, { row.left + 50.0f, row.top, row.right - 130.0f, row.bottom }, ui::FontRole::BodyBold,
                     can ? COL_TEXT_PRIMARY : COL_TEXT_MUTED);
            drawText(CryptoUtils::formatDeskId(m.deskId), { row.right - 126.0f, row.top, row.right - 14.0f, row.bottom },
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
            strokeRoundRect({ row.left + 14.0f, row.centerY() - 10.0f, row.left + 34.0f, row.centerY() + 10.0f }, 6.0f, COL_BORDER, 1.5f);
            drawText(peerName(p.hostname), { row.left + 50.0f, row.top, row.right - 130.0f, row.bottom }, ui::FontRole::BodyBold, COL_TEXT_MUTED);
            drawText("Offline", { row.right - 126.0f, row.top, row.right - 14.0f, row.bottom }, ui::FontRole::Small,
                     COL_TEXT_MUTED, ui::HAlign::Trailing);
            ry += rowH + 2.0f;
        }
        canvas_->popClip();
        homeMaxScroll_ = std::max(0.0f, ry + homeScroll_ - listR.bottom);

        const float by = listCard.bottom - 16.0f - 36.0f;
        drawButton("fleet_pick_cancel", { rx1 - 270.0f, by, rx1 - 160.0f, by + 36.0f }, "Cancel",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 9.0f, [this]() {
                       homeGridSelect_ = false;
                       fleetPicked_.clear();
                   }, ui::FontRole::Small, true, COL_BORDER);
        const UiRect openBtn = { rx1 - 150.0f, by, rx1, by + 36.0f };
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
        homeRows_ = buildHomeRows(nearbyStart);
        if (homeSel_ >= static_cast<int>(homeRows_.size())) homeSel_ = -1;

        if (homeRows_.empty()) {
            const bool nothingAtAll = recents.empty() && network_.discoveredPeers().empty();
            const uint64_t typedId = CryptoUtils::parseDeskId(remoteIdInput_);
            const std::string title = nothingAtAll ? "No desks yet" : "No desks match";
            const std::string body = nothingAtAll ? "Enter a desk ID above, or desks on your network will show up here."
                                   : typedId != 0 ? "Press Enter to connect to " + CryptoUtils::formatDeskId(typedId) + "."
                                                  : "Try another name, ID or filter.";
            const float cy = listR.top + std::min(140.0f, listR.height() * 0.4f);
            drawText(title, { rx0, cy - 26.0f, rx1, cy }, ui::FontRole::Subheading, COL_TEXT_PRIMARY, ui::HAlign::Center);
            drawText(body, { rx0 + 24.0f, cy + 2.0f, rx1 - 24.0f, cy + 24.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY, ui::HAlign::Center);
        }

        canvas_->pushClip(listR);
        float ry = listR.top - homeScroll_;
        for (size_t i = 0; i < homeRows_.size(); ++i) {
            const HomeRow& row = homeRows_[i];
            if (i == nearbyStart && dashboardFilterTag_ == "All") {
                drawText("NEARBY ON THIS NETWORK", { rx0 + 12.0f, ry + 10.0f, rx1, ry + headH - 4.0f }, ui::FontRole::Small, COL_TEXT_MUTED);
                ry += headH;
            }
            // Rows cascade in 30 ms apart the first time Home shows, then appear at once
            const float introT = std::clamp((homeIntroT_ - 0.03f * static_cast<float>(std::min<size_t>(i, 10))) / 0.16f, 0.0f, 1.0f);
            const float introE = 1.0f - (1.0f - introT) * (1.0f - introT);
            const UiRect rr = { rx0, ry + (1.0f - introE) * 8.0f, rx1, ry + rowH + (1.0f - introE) * 8.0f };
            homeRowTops_.push_back(ry + homeScroll_ - listR.top);
            homeRowRects_.push_back({ rr.left, std::max(rr.top, listR.top), rr.right, std::min(rr.bottom, listR.bottom) });
            ry += rowH + 2.0f;
            if (rr.bottom < listR.top || rr.top > listR.bottom) continue;

            const std::string rid = "home_row_" + std::to_string(i);
            const std::string cid = "home_conn_" + std::to_string(i);
            const std::string oid = "home_more_" + std::to_string(i);
            const float hT = std::clamp(std::max({ widgetAnims_[rid].hoverT, widgetAnims_[cid].hoverT, widgetAnims_[oid].hoverT }), 0.0f, 1.0f);
            const bool sel = static_cast<int>(i) == homeSel_;
            canvas_->pushOpacity(introE);
            fillRoundRect(rr, 10.0f, sel ? COL_BG_CARD_ALT : lerpColor(COL_BG_CARD, COL_BG_SUBTLE, hT));
            if (sel) strokeRoundRect(rr, 10.0f, COL_BORDER_ALT, 1.0f);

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

            drawAvatar(rr.left + 32.0f, rr.centerY(), 18.0f,
                       row.deskId != 0 ? row.deskId : std::hash<std::string>{}(row.endpoint), row.name, 1.0f);

            const bool showActions = hT > 0.5f || sel;
            const float textRight = rr.right - (showActions ? 150.0f : 190.0f);
            drawText(row.name, { rr.left + 62.0f, rr.top + 10.0f, textRight, rr.top + 30.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            drawText(row.sub, { rr.left + 62.0f, rr.top + 31.0f, textRight, rr.top + 49.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);

            float cx = rr.right - 14.0f;
            if (row.favorite) {
                drawIconStar(cx - 8.0f, rr.centerY(), 6.0f, true, COL_PRIMARY_ACCENT);
                cx -= 26.0f;
            }
            if (showActions) {
                const UiRect more = { cx - 32.0f, rr.centerY() - 16.0f, cx, rr.centerY() + 16.0f };
                drawButton(oid, more, "\xE2\x8B\xAF", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this, i, more]() {
                    if (i < homeRows_.size()) {
                        homeSel_ = static_cast<int>(i);
                        openHomeMenu(homeRows_[i], more.right - 212.0f, more.bottom + 4.0f);
                    }
                }, ui::FontRole::BodyBold, true, COL_BORDER);
                const UiRect conn = { more.left - 92.0f, more.top, more.left - 8.0f, more.bottom };
                drawButton(cid, conn, "Connect", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this, i]() {
                    if (i < homeRows_.size()) connectHomeRow(homeRows_[i], false);
                }, ui::FontRole::Small);
            } else {
                if (row.paired) {
                    const UiRect chip = { cx - 54.0f, rr.centerY() - 11.0f, cx, rr.centerY() + 11.0f };
                    fillRoundRect(chip, 11.0f, withAlpha(COL_PRIMARY_ACCENT, 0.14f));
                    drawText("Paired", chip, ui::FontRole::Small, COL_TEXT_ACCENT, ui::HAlign::Center, ui::VAlign::Center);
                    cx -= 64.0f;
                }
                if (row.live) {
                    drawText("Online", { cx - 60.0f, rr.top, cx, rr.bottom }, ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Trailing);
                    canvas_->fillEllipse(cx - 68.0f, rr.centerY(), 3.5f, 3.5f, COL_SUCCESS);
                }
            }
            canvas_->popOpacity();
        }
        canvas_->popClip();
        homeMaxScroll_ = std::max(0.0f, ry + homeScroll_ - listR.bottom);
    }
    homeScroll_ = std::clamp(homeScroll_, 0.0f, homeMaxScroll_);
    if (homeMaxScroll_ > 0.5f) {   // a thin thumb says the list scrolls
        const float trackH = listR.height() - 16.0f;
        const float thumbH = std::max(28.0f, trackH * listR.height() / (listR.height() + homeMaxScroll_));
        const float thumbY = listR.top + 8.0f + (trackH - thumbH) * (homeScroll_ / homeMaxScroll_);
        fillRoundRect({ listR.right - 5.0f, thumbY, listR.right - 2.0f, thumbY + thumbH }, 1.5f, withAlpha(COL_TEXT_MUTED, 0.5f));
    }

    drawThisDeskPanel(panel, alpha);
    if (homeMenu_ || homeMenuAnimT_ > 0.004f) drawHomeMenu(bounds.right, bounds.bottom);
}

void AppUi::drawThisDeskPanel(const UiRect& panel, float alpha) {
    drawCardSurface(panel, 16.0f, alpha);
    const float lx = panel.left + 20.0f, rx = panel.right - 20.0f;
    float y = panel.top + 18.0f;

    const bool elevated = InputInjector::isElevated() || !shell_->has(ui::Capability::Elevation);
    drawText("This desk", { lx, y, rx - (elevated ? 0.0f : 112.0f), y + 24.0f }, ui::FontRole::Subheading, withAlpha(COL_TEXT_PRIMARY, alpha));
    if (!elevated) {
        drawButton("btn_elevate_admin", { rx - 108.0f, y - 1.0f, rx, y + 25.0f }, "Elevate Admin",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_ACCENT, 13.0f, [this]() {
                       if (shell_->relaunchElevated()) {
                           shell_->quitApp();
                       }
                   }, ui::FontRole::Small, true, COL_BORDER);
    }
    y += 36.0f;

    drawText("Your desk ID", { lx, y, rx - 64.0f, y + 18.0f }, ui::FontRole::Small, withAlpha(COL_TEXT_SECONDARY, alpha));
    drawButton("btn_copy_id", { rx - 58.0f, y - 4.0f, rx, y + 22.0f }, "Copy", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
               13.0f, [this]() {
                   ClipboardManager::setClipboardUtf8(identity_.formattedDeskId());
                   showToast("Copied Desk ID");
               }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    y += 22.0f;
    drawText(identity_.formattedDeskId(), { lx, y, rx, y + 42.0f }, ui::FontRole::HeroId, withAlpha(COL_TEXT_ACCENT, alpha));
    y += 52.0f;

    drawText("Session code", { lx, y, rx, y + 18.0f }, ui::FontRole::Small, withAlpha(COL_TEXT_SECONDARY, alpha));
    y += 22.0f;
    const UiRect codeBadge = { lx, y, rx - 108.0f, y + 34.0f };
    fillRoundRect(codeBadge, 8.0f, COL_BG_SUBTLE);
    drawText(identity_.sessionCode(), codeBadge, ui::FontRole::Mono, COL_TEXT_PRIMARY, ui::HAlign::Center);
    drawButton("btn_copy_code", { codeBadge.right + 6.0f, y, codeBadge.right + 56.0f, y + 34.0f }, "Copy",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   ClipboardManager::setClipboardUtf8(identity_.sessionCode());
                   showToast("Copied session code");
               }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    drawButton("btn_regen_code", { codeBadge.right + 62.0f, y, rx, y + 34.0f }, "New",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   identity_.regenerateSessionCode();
               }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    y += 50.0f;

    fillRoundRect({ lx, y, rx, y + 1.0f }, 0.0f, withAlpha(COL_BORDER, alpha));
    y += 12.0f;
    drawToggleSwitch("toggle_unattended", { lx, y, rx, y + 28.0f }, identity_.unattendedEnabled(), "Allow password access", [this]() {
        identity_.setUnattendedEnabled(!identity_.unattendedEnabled());
    });
    y += 38.0f;
    if (editingLocalPass_) {
        drawTextField("field_local_pass", FocusedField::LocalPassword, { lx, y, rx, y + 38.0f },
                      localPasswordEdit_, "Unattended password", !showLocalPassword_);
        y += 46.0f;
        drawButton("btn_show_local_pass", { lx, y, lx + 64.0f, y + 32.0f }, showLocalPassword_ ? "Hide" : "Show",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                       showLocalPassword_ = !showLocalPassword_;
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
        drawButton("btn_cancel_local_pass", { rx - 146.0f, y, rx - 76.0f, y + 32.0f }, "Cancel",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                       editingLocalPass_ = false;
                       localPasswordEdit_.clear();
                       if (focusedField_ == FocusedField::LocalPassword) focusedField_ = FocusedField::RemoteId;
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
        drawButton("btn_save_local_pass", { rx - 70.0f, y, rx, y + 32.0f }, "Save",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                       if (!localPasswordEdit_.empty()) {
                           identity_.setUnattendedPassword(localPasswordEdit_);
                           showToast("Password saved");
                           editingLocalPass_ = false;
                       } else {
                           showToast("Enter a password first", true);
                       }
                   }, ui::FontRole::Small);
        y += 44.0f;
    } else {
        drawButton("btn_set_local_pass", { lx, y, rx, y + 34.0f }, "Set unattended password\xE2\x80\xA6",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                       editingLocalPass_ = true;
                       localPasswordEdit_.clear();
                       focusedField_ = FocusedField::LocalPassword;
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
        y += 46.0f;
    }

    // Host status: who is connected and what they may do, or that this desk is ready
    auto hStatus = snapshotHostStatus_ ? *snapshotHostStatus_ : network_.hostSessionStatus();
    const UiRect hostBox = { lx - 6.0f, y, rx + 6.0f, panel.bottom - 14.0f };
    fillRoundRect(hostBox, 12.0f, withAlpha(hStatus.active ? COL_BG_CARD_ALT : COL_BG_SUBTLE, alpha));
    if (hStatus.active) strokeRoundRect(hostBox, 12.0f, withAlpha(COL_BORDER_ALT, alpha), 1.0f);

    const float hx = hostBox.left + 14.0f;
    const float hrx = hostBox.right - 14.0f;
    float hy = hostBox.top + 12.0f;

    if (hStatus.active) {
        drawPulseDot(hx + 5.0f, hy + 10.0f, 4.0f, COL_PRIMARY_ACCENT, alpha);
        drawText("ACTIVE SESSION", { hx + 16.0f, hy, hrx, hy + 20.0f }, ui::FontRole::Small, COL_TEXT_ACCENT);
        hy += 22.0f;
        std::string who = peerName(hStatus.viewerHostname) + " (" + CryptoUtils::formatDeskId(hStatus.viewerDeskId) + ")";
        drawText(who, { hx, hy, hrx, hy + 24.0f }, ui::FontRole::Subheading, COL_TEXT_PRIMARY);
        hy += 26.0f;

        // Screen sharing on Wayland: what the desktop said, when there is something to say. The switches give way
        // before the Disconnect button does.
        const wayland::NoticeText shareText = wayland::describeShareNotice(currentShareNotice());
        const float discTop = hostBox.bottom - 10.0f - 32.0f;
        const bool micLive = currentHostMicLive();
        if (micLive) {   // the viewer's voice opened this computer's microphone
            const std::string micText = "Microphone is on: the viewer can hear this room";
            const float micH = canvas_->measureTextBlock(micText, ui::FontRole::Tooltip, hrx - hx).y;
            drawText(micText, { hx, hy, hrx, hy + micH }, ui::FontRole::Tooltip, COL_WARNING);
            hy += micH + 8.0f;
        }
        if (shareText.visible) {
            drawText(shareText.title, { hx, hy, hrx, hy + 20.0f }, ui::FontRole::BodyBold, COL_WARNING);
            hy += 22.0f;
            const float noticeH = canvas_->measureTextBlock(shareText.body, ui::FontRole::Tooltip, hrx - hx).y;
            drawText(shareText.body, { hx, hy, hrx, hy + noticeH }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
            hy += noticeH + 8.0f;
        }
        const auto roomForSwitch = [&]() { return hy + 24.0f <= discTop - 4.0f; };

        uint8_t perms = hStatus.permissions;
        if (roomForSwitch()) drawToggleSwitch("perm_host_input", { hx, hy, hrx, hy + 24.0f }, (perms & PERM_INPUT) != 0,
                         "Mouse & Keyboard", [this, perms]() {
                             network_.updateHostSessionPermissions(perms ^ PERM_INPUT);
                         });
        hy += 28.0f;
        if (roomForSwitch()) drawToggleSwitch("perm_host_clip", { hx, hy, hrx, hy + 24.0f }, (perms & PERM_CLIPBOARD) != 0,
                         "Clipboard", [this, perms]() {
                             network_.updateHostSessionPermissions(perms ^ PERM_CLIPBOARD);
                         });
        hy += 28.0f;
        if (roomForSwitch()) drawToggleSwitch("perm_host_file", { hx, hy, hrx, hy + 24.0f }, (perms & PERM_FILE_TRANSFER) != 0,
                         "File Transfer", [this, perms]() {
                             network_.updateHostSessionPermissions(perms ^ PERM_FILE_TRANSFER);
                         });
        hy += 30.0f;

        const float discY = (hy + 32.0f > hostBox.bottom - 10.0f) ? discTop : hy;
        if (discY + 32.0f <= hostBox.bottom - 10.0f) {
            drawButton("btn_disc_host", { hx, discY, hrx, discY + 32.0f }, "Disconnect",
                       COL_DANGER, COL_DANGER_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                           network_.endHostSession();
                           showToast("Disconnected viewer");
                       }, ui::FontRole::Small);
        }
    } else {
        const ui::HostPermissionCard permCard = hostPermissionsActive() ? hostPermissionCard() : ui::HostPermissionCard{};
        if (permCard.visible) {
            drawHostPermissionCard(hostBox, permCard, alpha);
        } else {
            drawPulseDot(hx + 6.0f, hy + 11.0f, 4.2f, COL_SUCCESS, alpha);
            drawText("Ready for connections", { hx + 18.0f, hy, hrx, hy + 22.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            drawText("Share your ID and code to let someone in.", { hx + 18.0f, hy + 22.0f, hrx, hy + 42.0f },
                     ui::FontRole::Small, COL_TEXT_SECONDARY);
        }
    }
}

void AppUi::drawSessionTabBar(const UiRect& bounds, float alpha) {
    if (alpha <= 0.01f || sessionTabs_.tabCount() == 0) return;

    fillRoundRect(bounds, 0.0f, COL_BG_SUBTLE);
    fillRoundRect({ bounds.left, bounds.bottom - 1.0f, bounds.right, bounds.bottom }, 0.0f, COL_BORDER);

    float curX = bounds.left + 8.0f;
    float tabH = 26.0f;
    float tabY = bounds.top + (bounds.height() - tabH) * 0.5f;
    size_t count = sessionTabs_.tabCount();
    float maxTabW = 160.0f;
    float minTabW = 100.0f;
    float availableW = bounds.width() - 60.0f;
    float tabW = std::clamp(availableW / static_cast<float>(std::max<size_t>(1, count)), minTabW, maxTabW);

    for (const auto& tab : sessionTabs_.tabs()) {
        bool isActive = (tab.id == sessionTabs_.activeTabId());
        UiRect chipRect = { curX, tabY, curX + tabW, tabY + tabH };

        ui::Color chipBg = isActive ? COL_BG_CARD : withAlpha(COL_BG_INPUT, 0.75f);
        ui::Color chipBorder = isActive ? COL_PRIMARY_ACCENT : COL_BORDER;

        // Base chip click area
        std::string tabChipId = "tab_chip_" + std::to_string(tab.id);
        drawButton(tabChipId, chipRect, "", chipBg, withAlpha(chipBg, 0.85f), COL_TEXT_PRIMARY, 6.0f, [this, tabId = tab.id]() {
            switchToSessionTab(tabId);
        }, ui::FontRole::BodyBold, true, chipBorder);

        // Status indicator dot
        bool isConn = (tab.state == ViewerConnectionState::Connected);
        bool isConnecting = (tab.state == ViewerConnectionState::ConnectingTcp ||
                             tab.state == ViewerConnectionState::ResolvingId ||
                             tab.state == ViewerConnectionState::Authenticating ||
                             tab.state == ViewerConnectionState::WaitingApproval ||
                             tab.state == ViewerConnectionState::Reconnecting);
        ui::Color dotColor = isConn ? COL_SUCCESS : (isConnecting ? COL_WARNING : COL_TEXT_MUTED);
        drawPulseDot(chipRect.left + 10.0f, chipRect.centerY(), 3.2f, dotColor, alpha);

        // Title
        std::string displayTitle = tab.title.empty() ? (tab.targetInput.empty() ? ("Desk " + std::to_string(tab.deskId)) : tab.targetInput) : tab.title;
        UiRect titleRect = { chipRect.left + 18.0f, chipRect.top, chipRect.right - 22.0f, chipRect.bottom };
        drawText(displayTitle, titleRect, ui::FontRole::Small, isActive ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY, ui::HAlign::Leading);

        // Close button '×'
        UiRect closeRect = { chipRect.right - 20.0f, chipRect.top + 3.0f, chipRect.right - 4.0f, chipRect.bottom - 3.0f };
        std::string closeBtnId = "tab_close_" + std::to_string(tab.id);
        drawButton(closeBtnId, closeRect, "×", ui::Color{0, 0, 0, 0}, withAlpha(COL_DANGER, 0.35f),
                   isActive ? COL_TEXT_PRIMARY : COL_TEXT_MUTED, 4.0f, [this, tabId = tab.id]() {
            closeSessionTab(tabId);
        }, ui::FontRole::Small);

        curX += tabW + 4.0f;
    }

    // New Tab '+' button
    UiRect plusRect = { curX + 2.0f, tabY + 1.0f, curX + 26.0f, tabY + tabH - 1.0f };
    drawButton("tab_plus_btn", plusRect, "+", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 5.0f, [this]() {
        switchTab(ActiveTab::Dashboard);
        focusedField_ = FocusedField::RemoteId;
    }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
}

void AppUi::drawRemoteSessionView(const UiRect& bounds, float alpha) {
    if (alpha <= 0.01f) return;

    auto stats = network_.viewerStats();
    const auto& appSett = identity_.settings();

    UiRect stageRect = bounds;

    if (!isFullscreen_) {
        float tabBarH = (sessionTabs_.tabCount() > 0) ? 36.0f : 0.0f;
        if (tabBarH > 0.0f) {
            UiRect tabBarRect = { bounds.left, bounds.top, bounds.right, bounds.top + tabBarH };
            drawSessionTabBar(tabBarRect, alpha);
        }

        float barH = 48.0f;
        UiRect hudBar = { bounds.left, bounds.top + tabBarH, bounds.right, bounds.top + tabBarH + barH };
        fillRoundRect(hudBar, 0.0f, COL_BG_CARD);
        fillRoundRect({ hudBar.left, hudBar.bottom - 1.0f, hudBar.right, hudBar.bottom }, 0.0f, COL_BORDER);

        float bx = hudBar.left + 18.0f;
        std::string peerTitle = stats.remoteHostname.empty()
            ? CryptoUtils::formatDeskId(stats.remoteDeskId)
            : profile::splitWireName(stats.remoteHostname).name;
        drawAvatar(bx + 12.0f, hudBar.centerY(), 12.0f, stats.remoteDeskId, peerTitle, alpha);
        drawText(peerTitle, { bx + 30.0f, hudBar.top, bx + 170.0f, hudBar.bottom }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        bx += 174.0f;

        ui::Color stateDotCol = COL_WARNING;
        const char* stateLabel = "Connecting...";
        if (stats.state == ViewerConnectionState::Connected) {
            stateDotCol = COL_SUCCESS;
            stateLabel = "Connected";
        } else if (stats.state == ViewerConnectionState::Error) {
            stateDotCol = COL_DANGER;
            stateLabel = "Error";
        } else if (stats.state == ViewerConnectionState::Disconnected) {
            stateDotCol = COL_TEXT_MUTED;
            stateLabel = "Disconnected";
        }
        drawPulseDot(bx + 4.0f, hudBar.centerY(), 3.6f, stateDotCol, alpha);
        if (appSett.showSessionHud && stats.state == ViewerConnectionState::Connected) {
            char fpsBuf[48];
            std::snprintf(fpsBuf, sizeof(fpsBuf), "Connected • %.0f FPS", stats.fps);
            drawText(fpsBuf, { bx + 13.0f, hudBar.top, bx + 165.0f, hudBar.bottom }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        } else {
            drawText(stateLabel, { bx + 13.0f, hudBar.top, bx + 120.0f, hudBar.bottom }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        }

        // Pinned Disconnect Button on far right
        UiRect discBtn = { hudBar.right - 98.0f, hudBar.top + 8.0f, hudBar.right - 14.0f, hudBar.bottom - 8.0f };
        drawButton("sess_disconnect", discBtn, "Disconnect",
                   COL_DANGER, COL_DANGER_HV, COL_TEXT_ON_ACCENT, 7.5f, [this]() {
                       if (sessionRecorder_.isRecording()) {
                           sessionRecorder_.stopRecording();
                       }
                       if (network_.isVoiceIntercomActive()) {
                           network_.stopVoiceIntercom();
                       }
                       rewindBuffer_.clear();
                       showRewindScrubber_ = false;
                       rewindFrozen_ = false;
                       rewindOffsetMs_ = 0;
                       network_.disconnectViewer();
                       hardResetViewerUiState();
                       if (sessionTabs_.tabCount() > 0) {
                           closeSessionTab(sessionTabs_.activeTabId());
                       } else {
                           switchTab(ActiveTab::Dashboard);
                           showToast("Disconnected");
                       }
                   }, ui::FontRole::Small);

        // Viewport and container bounds for session controls
        float statusRight = bx + (appSett.showSessionHud ? 175.0f : 120.0f);

        struct SessionHudButtonDef {
            std::string id;
            std::string label;
            float width;
            ui::Color bgColor;
            ui::Color hoverColor;
            ui::Color textColor;
            bool hasBorder;
            ui::Color borderColor;
            ui::Color hoverTextColor;
            std::function<void()> onClick;
        };

        std::vector<SessionHudButtonDef> hudButtons;

        // 1. Performance HUD
        bool hudOn = showPerformanceHud_;
        hudButtons.push_back({
            "sess_hud_btn", hudOn ? "HUD: ON" : "HUD", 72.0f,
            hudOn ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            hudOn ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            hudOn ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !hudOn, COL_BORDER, hudOn ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this]() {
                showPerformanceHud_ = !showPerformanceHud_;
                showToast(showPerformanceHud_ ? "Performance HUD: ON" : "Performance HUD: OFF");
            }
        });

        // 2. Whiteboard
        bool wbOn = whiteboardActive_;
        hudButtons.push_back({
            "sess_whiteboard_btn", wbOn ? "Board: ON" : "Board", 78.0f,
            wbOn ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            wbOn ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            wbOn ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !wbOn, COL_BORDER, wbOn ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this]() {
                whiteboardActive_ = !whiteboardActive_;
                showToast(whiteboardActive_ ? "Whiteboard active" : "Whiteboard hidden");
            }
        });

        // 3. Tunnels
        bool tunnelsOn = showPortForwardModal_;
        hudButtons.push_back({
            "sess_tunnels_btn", "Tunnels", 76.0f,
            tunnelsOn ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            tunnelsOn ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            tunnelsOn ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !tunnelsOn, COL_BORDER, tunnelsOn ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this]() {
                showPortForwardModal_ = !showPortForwardModal_;
            }
        });

        // 4. Audio / Volume
        bool isMuted = network_.isAudioMuted();
        int vol = network_.audioVolume();
        std::string audioLabel = isMuted ? "Audio: Mute" : ("Vol: " + std::to_string(vol) + "%");
        hudButtons.push_back({
            "sess_audio_btn", audioLabel, 88.0f,
            // Status, not a call to action: neutral like the rest of the bar
            COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, true, COL_BORDER, COL_TEXT_ACCENT,
            [this]() {
                showAudioVolumePopup_ = !showAudioVolumePopup_;
            }
        });

        // 6. Input Control / View Only
        bool canControl = (stats.grantedPermissions & PERM_INPUT) != 0;
        bool inputActive = canControl && remoteInputEnabled_;
        std::string inputLabel = !canControl ? "View Only" : (inputActive ? "Control: ON" : "View Only");
        hudButtons.push_back({
            "sess_input_toggle", inputLabel, 98.0f,
            COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, true, COL_BORDER, COL_TEXT_ACCENT,
            [this, canControl]() {
                if (canControl) {
                    remoteInputEnabled_ = !remoteInputEnabled_;
                    if (!remoteInputEnabled_) network_.sendReleaseAllModifiers();
                    showToast(remoteInputEnabled_ ? "Control enabled" : "View-only mode");
                } else {
                    showToast("Remote control disabled by host", true);
                }
            }
        });

        // 7. Profile Preset
        ConnectionProfile curProf = stats.connectionProfile;
        std::string profLabel = (curProf == ConnectionProfile::LowBandwidth) ? "Profile: Low BW" :
                                (curProf == ConnectionProfile::BalancedBandwidth) ? "Profile: Balanced" :
                                (curProf == ConnectionProfile::HighBandwidth) ? "Profile: High BW" :
                                (curProf == ConnectionProfile::VeryHighBandwidth) ? "Profile: Very High" : "Profile: Custom";
        bool isPreset = (curProf != ConnectionProfile::Custom);
        hudButtons.push_back({
            "sess_profile", profLabel, 116.0f,
            isPreset ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            isPreset ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            isPreset ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !isPreset, COL_BORDER,
            isPreset ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this, curProf]() {
                ConnectionProfile nextProf;
                if (curProf == ConnectionProfile::VeryHighBandwidth) nextProf = ConnectionProfile::HighBandwidth;
                else if (curProf == ConnectionProfile::HighBandwidth) nextProf = ConnectionProfile::BalancedBandwidth;
                else if (curProf == ConnectionProfile::BalancedBandwidth) nextProf = ConnectionProfile::LowBandwidth;
                else nextProf = ConnectionProfile::VeryHighBandwidth;
                network_.applyConnectionProfile(nextProf);
                AppSettings ns = identity_.settings();
                ns.connectionProfile = nextProf;
                QualityPreset qp; uint8_t fps; bool adap;
                getProfileSettings(nextProf, qp, fps, adap);
                ns.defaultQuality = qp;
                ns.targetFps = fps;
                ns.adaptiveFps = adap;
                identity_.updateSettings(ns);
                showToast(std::string("Switched Profile: ") + connectionProfileName(nextProf));
            }
        });

        // 8. Match Resolution
        hudButtons.push_back({
            "sess_match_res", "Match Res", 84.0f,
            COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
            true, COL_BORDER, COL_TEXT_ACCENT,
            [this, bounds]() {
                float dpiScale = shell_->dpiScale();
                float dipW = (stageRect_.width() > 1.0f) ? stageRect_.width() : bounds.width();
                float dipH = (stageRect_.height() > 1.0f) ? stageRect_.height() : std::max(480.0f, bounds.height() - 48.0f);
                uint32_t targetW = static_cast<uint32_t>(std::max(640.0f, std::round(dipW * dpiScale)));
                uint32_t targetH = static_cast<uint32_t>(std::max(480.0f, std::round(dipH * dpiScale)));
                network_.requestHostResolution(targetW, targetH, 2);
                showToast("Requested host resolution match (" + std::to_string(targetW) + "x" + std::to_string(targetH) + ")");
            }
        });

        // 9. Scale Mode
        std::string scaleLabel = (scaleMode_ == ScaleMode::FitAspect) ? "Scale: Fit" :
                                 (scaleMode_ == ScaleMode::FillAspect) ? "Scale: Fill" :
                                 (scaleMode_ == ScaleMode::Stretch) ? "Scale: Stretch" : "Scale: 1:1";
        hudButtons.push_back({
            "sess_scale", scaleLabel, 88.0f,
            (scaleMode_ == ScaleMode::FillAspect) ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            (scaleMode_ == ScaleMode::FillAspect) ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            (scaleMode_ == ScaleMode::FillAspect) ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            (scaleMode_ != ScaleMode::FillAspect), COL_BORDER,
            (scaleMode_ == ScaleMode::FillAspect) ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this]() {
                if (scaleMode_ == ScaleMode::FitAspect) scaleMode_ = ScaleMode::FillAspect;
                else if (scaleMode_ == ScaleMode::FillAspect) scaleMode_ = ScaleMode::Stretch;
                else if (scaleMode_ == ScaleMode::Stretch) scaleMode_ = ScaleMode::Original;
                else scaleMode_ = ScaleMode::FitAspect;
            }
        });

        // 10. Multi-Monitor Display Selector
        if (stats.monitorCount > 1) {
            std::string monLabel = (stats.activeMonitorIndex == -1) ? "All Displays" : ("Display " + std::to_string(stats.activeMonitorIndex + 1));
            hudButtons.push_back({
                "sess_monitor", monLabel, 88.0f,
                stats.activeMonitorIndex == -1 ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                stats.activeMonitorIndex == -1 ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                stats.activeMonitorIndex == -1 ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                stats.activeMonitorIndex != -1, COL_BORDER,
                stats.activeMonitorIndex == -1 ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
                [this, stats]() {
                    int nextMon = 0;
                    if (stats.activeMonitorIndex >= 0 && stats.activeMonitorIndex + 1 < stats.monitorCount) {
                        nextMon = stats.activeMonitorIndex + 1;
                    } else if (stats.activeMonitorIndex >= 0) {
                        nextMon = -1;
                    } else {
                        nextMon = 0;
                    }
                    network_.selectRemoteMonitor(nextMon);
                    showToast(nextMon == -1 ? "Switched to All Displays (Grid View)" : ("Switched to Display " + std::to_string(nextMon + 1)));
                }
            });
        }

        // 11. Task Manager Drawer
        bool diagOpen = (showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics);
        hudButtons.push_back({
            "sess_taskmgr", "Task Mgr", 76.0f,
            diagOpen ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            diagOpen ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            diagOpen ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !diagOpen, COL_BORDER, diagOpen ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this, diagOpen]() {
                if (diagOpen) {
                    network_.setDiagnosticsActive(false);
                    showFileDrawer_ = false;
                } else {
                    showFileDrawer_ = true;
                    drawerTab_ = DrawerTab::Diagnostics;
                    network_.setDiagnosticsActive(true);
                }
            }
        });

        // 12. Voice Intercom
        bool voiceActive = network_.isVoiceIntercomActive();
        bool voiceMuted = network_.isVoiceIntercomMicMuted();
        std::string voiceLabel;
        if (!voiceActive) {
            voiceLabel = "Intercom";
        } else if (voiceMuted) {
            voiceLabel = "Mic: Muted";
        } else {
            float lvl = network_.voiceIntercomInputLevel();
            if (lvl > 0.35f) voiceLabel = "Talk [|||]";
            else if (lvl > 0.08f) voiceLabel = "Talk [||.]";
            else voiceLabel = "Talk [|..]";
        }
        hudButtons.push_back({
            "sess_voice_intercom", voiceLabel, 80.0f,
            voiceActive ? (voiceMuted ? COL_SEC_BTN_BG : rgba(16, 185, 129, 0.95f)) : COL_SEC_BTN_BG,
            voiceActive ? (voiceMuted ? COL_SEC_BTN_HV : rgba(5, 150, 105, 0.95f)) : COL_SEC_BTN_HV,
            voiceActive ? (voiceMuted ? COL_TEXT_PRIMARY : COL_TEXT_ON_ACCENT) : COL_TEXT_PRIMARY,
            !voiceActive || voiceMuted, COL_BORDER,
            (voiceActive && !voiceMuted) ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this, voiceActive]() {
                if (!voiceActive) {
                    if (network_.startVoiceIntercom()) showToast("Voice Intercom active (Mic live)");
                    else showToast("Failed to open microphone", true);
                } else {
                    network_.stopVoiceIntercom();
                    showToast("Voice Intercom stopped");
                }
                shell_->invalidate();
            }
        });

        // 13. Screen Recording
        bool isRec = sessionRecorder_.isRecording();
        std::string recLabel;
        if (isRec) {
            uint64_t durSec = sessionRecorder_.durationSeconds();
            char durBuf[32];
            std::snprintf(durBuf, sizeof(durBuf), "REC %02llu:%02llu",
                          (unsigned long long)(durSec / 60), (unsigned long long)(durSec % 60));
            recLabel = durBuf;
        } else {
            recLabel = "Record";
        }
        float recBtnWidth = isRec ? 92.0f : 68.0f;
        hudButtons.push_back({
            "sess_record", recLabel, recBtnWidth,
            isRec ? COL_DANGER : COL_SEC_BTN_BG,
            isRec ? COL_DANGER_HV : COL_SEC_BTN_HV,
            isRec ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !isRec, isRec ? COL_DANGER : COL_BORDER,
            isRec ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this]() {
                toggleScreenRecording();
            }
        });

        // 14. Screenshot
        hudButtons.push_back({
            "sess_screenshot", "Screenshot", 80.0f,
            COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
            true, COL_BORDER, COL_TEXT_ACCENT,
            [this]() {
                saveRemoteScreenshot();
            }
        });

        // 15. Chat Drawer
        uint32_t unreadChat = network_.unreadChatCount();
        bool chatOpen = (showFileDrawer_ && drawerTab_ == DrawerTab::LiveChat);
        std::string chatLabel = (unreadChat > 0) ? ("Chat (" + std::to_string(unreadChat) + ")") : "Chat";
        hudButtons.push_back({
            "sess_chat", chatLabel, (unreadChat > 0 ? 82.0f : 68.0f),
            (chatOpen || unreadChat > 0) ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            (chatOpen || unreadChat > 0) ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            (chatOpen || unreadChat > 0) ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !(chatOpen || unreadChat > 0), COL_BORDER,
            (chatOpen || unreadChat > 0) ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this, chatOpen]() {
                if (chatOpen) {
                    showFileDrawer_ = false;
                } else {
                    if (drawerTab_ == DrawerTab::Diagnostics) {
                        network_.setDiagnosticsActive(false);
                    }
                    showFileDrawer_ = true;
                    drawerTab_ = DrawerTab::LiveChat;
                    network_.markChatRead();
                    focusedField_ = FocusedField::ChatInput;
                }
            }
        });

        // Rewind Scrubber Toggle
        hudButtons.push_back({
            "sess_rewind", showRewindScrubber_ ? "Rewind: ON" : "Rewind", 82.0f,
            showRewindScrubber_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            showRewindScrubber_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            showRewindScrubber_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !showRewindScrubber_, COL_BORDER,
            showRewindScrubber_ ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this]() {
                showRewindScrubber_ = !showRewindScrubber_;
                if (!showRewindScrubber_) {
                    rewindFrozen_ = false;
                    rewindOffsetMs_ = 0;
                    displayedFrameSeq_ = 0;
                    { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
                }
                showToast(showRewindScrubber_ ? "Rewind Scrubber Active" : "Snapped to Live");
                shell_->invalidate();
            }
        });

        // Command Palette (Omnibar) Modal
        hudButtons.push_back({
            "sess_palette", "Palette", 74.0f,
            showOmnibarModal_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
            showOmnibarModal_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
            showOmnibarModal_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
            !showOmnibarModal_, COL_BORDER,
            showOmnibarModal_ ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT,
            [this]() {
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
            }
        });

        // 16. Fullscreen
        hudButtons.push_back({
            "sess_fullscreen", "Fullscreen", 84.0f,
            COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
            true, COL_BORDER, COL_TEXT_ACCENT,
            [this]() {
                toggleFullscreen();
            }
        });

        // The bar keeps the everyday controls; the rest live under More. A narrow window folds the bar's leftmost ones into More too.
        static const char* const kBarIds[] = { "sess_audio_btn", "sess_input_toggle", "sess_chat", "sess_fullscreen" };
        std::vector<SessionHudButtonDef> bar;
        sessMoreItems_.clear();
        for (auto& b : hudButtons) {
            if (std::any_of(std::begin(kBarIds), std::end(kBarIds), [&](const char* id) { return b.id == id; })) bar.push_back(std::move(b));
            else sessMoreItems_.push_back({ b.id, b.label, false, std::move(b.onClick) });
        }
        const float gap = 6.0f, moreW = 76.0f, barLeft = statusRight + 12.0f;
        auto barWidth = [&]() { float w = moreW; for (const auto& b : bar) w += b.width + gap; return w; };
        while (!bar.empty() && discBtn.left - 10.0f - barWidth() < barLeft) {
            sessMoreItems_.insert(sessMoreItems_.begin(), MenuEntry{ bar.front().id, bar.front().label, false, std::move(bar.front().onClick) });
            bar.erase(bar.begin());
        }
        float btnX = discBtn.left - 10.0f - barWidth();
        bool audioInBar = false;
        for (const auto& btn : bar) {
            const UiRect r = { btnX, hudBar.top + 8.0f, btnX + btn.width, hudBar.bottom - 8.0f };
            drawButton(btn.id, r, btn.label, btn.bgColor, btn.hoverColor, btn.textColor,
                       7.5f, btn.onClick, ui::FontRole::Small, btn.hasBorder, btn.borderColor, btn.hoverTextColor);
            if (btn.id == "sess_audio_btn") { sessAudioBtnRect_ = r; audioInBar = true; }
            btnX += btn.width + gap;
        }
        sessMoreBtnRect_ = { btnX, hudBar.top + 8.0f, btnX + moreW, hudBar.bottom - 8.0f };
        if (!audioInBar) sessAudioBtnRect_ = sessMoreBtnRect_;   // the volume popup still opens from where it was asked for
        drawButton("sess_more", sessMoreBtnRect_, "More", sessMore_ ? COL_SEC_BTN_HV : COL_SEC_BTN_BG, COL_SEC_BTN_HV,
                   COL_TEXT_PRIMARY, 7.5f, [this]() {
                       if (!sessMore_) sessMoreAnimT_ = 0.0f;
                       sessMore_ = true;
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        stageRect = { bounds.left, hudBar.bottom, bounds.right, bounds.bottom };
    }
    stageRect_ = stageRect;

    // Remote Desktop Canvas Stage
    fillRoundRect(stageRect, 0.0f, COL_STAGE_BG);

    // If scrubber was closed without clicking Live, force snap back to live stream
    if (!showRewindScrubber_ && rewindFrozen_) {
        rewindFrozen_ = false;
        rewindOffsetMs_ = 0;
        displayedFrameSeq_ = 0;
        { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
    }

    RECT dirtyBounds{};
    if (network_.copyLatestViewerFrame(displayedFrameSeq_, frameBufferBgra_, frameBufferW_, frameBufferH_, remoteCursor_, &dirtyBounds)) {
        if (frameBufferW_ > 0 && frameBufferH_ > 0 && canvas_) {
            if (sessionRecorder_.isRecording()) {
                if (sessionRecorder_.pushFrame(frameBufferBgra_.data(), frameBufferW_, frameBufferH_)) {
                    showToast("Recording continues in a new file");
                }
            }
            uint64_t nowTick = shell_->nowMs();
            if (nowTick - lastRewindPushTickMs_ >= 500) {
                lastRewindPushTickMs_ = nowTick;
                rewindBuffer_.pushFrame(nowTick, frameBufferBgra_.data(), frameBufferW_, frameBufferH_);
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

    if (showRewindScrubber_ && rewindFrozen_ && !rewindCachedFrameBgra_.empty() && rewindCachedW_ > 0 && rewindCachedH_ > 0 && canvas_) {
        if (!remoteBitmap_.valid() || bitmapW_ != rewindCachedW_ || bitmapH_ != rewindCachedH_) {
            releaseImage(remoteBitmap_);
            remoteBitmap_ = canvas_->createImage(rewindCachedW_, rewindCachedH_, true);
            bitmapW_ = rewindCachedW_;
            bitmapH_ = rewindCachedH_;
        }
        canvas_->updateImage(remoteBitmap_, rewindCachedFrameBgra_.data(), rewindCachedW_ * 4,
                             ui::Rect{0.0f, 0.0f, static_cast<float>(rewindCachedW_), static_cast<float>(rewindCachedH_)});
    }

    if (remoteBitmap_.valid() && bitmapW_ > 0 && bitmapH_ > 0) {
        float availW = isFullscreen_ ? stageRect.width() : (stageRect.width() - 24.0f);
        float availH = isFullscreen_ ? stageRect.height() : (stageRect.height() - 24.0f);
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

        if (!isFullscreen_) {
            drawCardShadow(renderedCanvasRect_, 8.0f, alpha);
            strokeRoundRect(renderedCanvasRect_.inflate(1.2f, 1.2f), 6.0f, COL_BORDER_ALT, 1.2f);
        }

        if (scaleMode_ == ScaleMode::FillAspect) {
            ui::Rect clipRect = ui::Rect{stageRect.left, stageRect.top, stageRect.right, stageRect.bottom};
            canvas_->pushClip(clipRect);
        }

        ui::Rect dRect = ui::Rect{renderedCanvasRect_.left, renderedCanvasRect_.top, renderedCanvasRect_.right, renderedCanvasRect_.bottom};
        canvas_->drawImage(remoteBitmap_, dRect, alpha);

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
                                   showToast("Focused Display " + std::to_string(dispNum));
                               }, ui::FontRole::Small, true, withAlpha(COL_PRIMARY_ACCENT, 0.6f));
                }
            }
        }

        // Draw Whiteboard overlay annotations and floating tool palette
        drawWhiteboardOverlay(renderedCanvasRect_);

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
                fillRoundRect(badge, 6.0f, rgba(28, 27, 25, ripAlpha * 0.92f));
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

        // Screen Recording Live Watermark Pill (Feature 3)
        if (sessionRecorder_.isRecording()) {
            float recPillW = 148.0f;
            float recPillH = 32.0f;
            UiRect recPill = { renderedCanvasRect_.left + 16.0f,
                               renderedCanvasRect_.top + 16.0f,
                               renderedCanvasRect_.left + 16.0f + recPillW,
                               renderedCanvasRect_.top + 16.0f + recPillH };

            fillRoundRect(recPill, 16.0f, rgba(20, 20, 24, 0.94f));
            strokeRoundRect(recPill, 16.0f, withAlpha(COL_DANGER, 0.75f), 1.2f);

            uint64_t tick = shell_->nowMs();
            float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(tick % 1000) / 1000.0f * 6.28318f);
            ui::Color dotColor = ui::Color{0.95f, 0.2f, 0.2f, 0.5f + 0.5f * pulse};
            brushColor_ = dotColor;
            canvas_->fillEllipse((ui::Point{recPill.left + 16.0f, recPill.centerY()}).x, (ui::Point{recPill.left + 16.0f, recPill.centerY()}).y, 5.0f, 5.0f, brushColor_);

            uint64_t durSec = sessionRecorder_.durationSeconds();
            char recTimeBuf[32];
            std::snprintf(recTimeBuf, sizeof(recTimeBuf), "REC %02llu:%02llu",
                          (unsigned long long)(durSec / 60), (unsigned long long)(durSec % 60));

            UiRect recTextRect = { recPill.left + 28.0f, recPill.top, recPill.right - 30.0f, recPill.bottom };
            drawText(recTimeBuf, recTextRect, ui::FontRole::Small, rgba(255, 255, 255, 0.95f), ui::HAlign::Leading);

            // Interactive stop / dismiss button on pill
            UiRect recStopBtn = { recPill.right - 26.0f, recPill.top + 4.0f, recPill.right - 6.0f, recPill.bottom - 4.0f };
            drawButton("rec_pill_stop", recStopBtn, "x",
                       rgba(255, 255, 255, 0.08f), rgba(239, 68, 68, 0.85f), rgba(255, 255, 255, 0.90f),
                       10.0f, [this]() {
                           toggleScreenRecording();
                           shell_->invalidate();
                       }, ui::FontRole::Small);
        }

        // Voice Intercom Live In-Canvas Pill (Feature 4)
        if (network_.isVoiceIntercomActive()) {
            float topY = sessionRecorder_.isRecording()
                ? (renderedCanvasRect_.top + 16.0f + 32.0f + 8.0f)
                : (renderedCanvasRect_.top + 16.0f);
            float icomW = 152.0f;
            float icomH = 32.0f;
            UiRect icomPill = { renderedCanvasRect_.left + 16.0f,
                                topY,
                                renderedCanvasRect_.left + 16.0f + icomW,
                                topY + icomH };

            bool isMuted = network_.isVoiceIntercomMicMuted();
            ui::Color accentCol = isMuted ? rgba(239, 68, 68, 0.9f) : rgba(16, 185, 129, 0.9f);

            fillRoundRect(icomPill, 16.0f, rgba(15, 23, 42, 0.94f));
            strokeRoundRect(icomPill, 16.0f, withAlpha(accentCol, 0.75f), 1.2f);

            // Audio level indicator dot with size responding to RMS volume
            float lvl = network_.voiceIntercomInputLevel();
            float dotRadius = 4.0f + std::min(lvl * 12.0f, 4.0f);
            brushColor_ = accentCol;
            canvas_->fillEllipse((ui::Point{icomPill.left + 16.0f, icomPill.centerY()}).x, (ui::Point{icomPill.left + 16.0f, icomPill.centerY()}).y, dotRadius, dotRadius, brushColor_);

            std::string icomText = isMuted ? "Mic: Muted" : "Voice: Live";
            UiRect icomTextRect = { icomPill.left + 28.0f, icomPill.top, icomPill.right - 30.0f, icomPill.bottom };
            drawText(icomText, icomTextRect, ui::FontRole::Small, rgba(255, 255, 255, 0.95f), ui::HAlign::Leading);

            // Interactive stop / dismiss button on pill
            UiRect icomStopBtn = { icomPill.right - 26.0f, icomPill.top + 4.0f, icomPill.right - 6.0f, icomPill.bottom - 4.0f };
            drawButton("icom_pill_stop", icomStopBtn, "x",
                       rgba(255, 255, 255, 0.08f), rgba(239, 68, 68, 0.85f), rgba(255, 255, 255, 0.90f),
                       10.0f, [this]() {
                           network_.stopVoiceIntercom();
                           showToast("Voice Intercom stopped");
                           shell_->invalidate();
                       }, ui::FontRole::Small);
        }
    } else {
        renderedCanvasRect_ = {};
        if (network_.isRebootPending()) {
            float bannerW = 440.0f;
            float bannerH = 150.0f;
            UiRect bannerRect = { stageRect.centerX() - bannerW * 0.5f,
                                  stageRect.centerY() - bannerH * 0.5f,
                                  stageRect.centerX() + bannerW * 0.5f,
                                  stageRect.centerY() + bannerH * 0.5f };
            drawCardShadow(bannerRect, 14.0f, 0.95f);
            fillRoundRect(bannerRect, 14.0f, rgba(15, 23, 42, 0.96f));
            strokeRoundRect(bannerRect, 14.0f, withAlpha(COL_PRIMARY_ACCENT, 0.6f), 1.2f);

            drawPulseDot(bannerRect.centerX(), bannerRect.top + 28.0f, 5.0f, COL_PRIMARY_ACCENT);
            drawText("Host Restarting...", { bannerRect.left + 20.0f, bannerRect.top + 42.0f, bannerRect.right - 20.0f, bannerRect.top + 68.0f },
                     ui::FontRole::Heading, COL_HUD_TEXT, ui::HAlign::Center);

            std::string subText = "Auto-reconnecting...\nWaiting for remote system to come back online.";
            drawText(subText, { bannerRect.left + 20.0f, bannerRect.top + 70.0f, bannerRect.right - 20.0f, bannerRect.bottom - 46.0f },
                     ui::FontRole::Small, COL_HUD_TEXT_SECONDARY, ui::HAlign::Center);

            UiRect cancelBtn = { bannerRect.centerX() - 70.0f, bannerRect.bottom - 38.0f, bannerRect.centerX() + 70.0f, bannerRect.bottom - 10.0f };
            drawButton("btn_cancel_reboot_rec", cancelBtn, "Cancel Reconnect",
                       COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                           network_.cancelAutoReconnection();
                           network_.disconnectViewer();
                           hardResetViewerUiState();
                           showToast("Auto-reconnection cancelled");
                       }, ui::FontRole::Small, true, COL_BORDER);
        } else {
            drawText(stats.statusMessage, stageRect, ui::FontRole::Subheading, COL_TEXT_SECONDARY, ui::HAlign::Center);
        }
    }

    // Real-Time Performance & Diagnostics HUD Overlay
    drawPerformanceHud(stageRect_, alpha);

    // Master Volume Popup
    if (audioPopAnimT_ > 0.005f && !isFullscreen_) {
        drawAudioVolumePopup(sessAudioBtnRect_.centerX(), sessAudioBtnRect_.bottom + 6.0f);
    }
}

// Settings > Glide: click a paired PC to pick it, then an edge slot to place it there (or an occupied slot with nothing picked to clear it).
void AppUi::drawGlideSettings(float cx, float crx, float& cy) {
    drawText("Glide", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    cy += 25.0f;
    drawText("Push your mouse off a screen edge to control the paired PC you put there.",
             { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    cy += 22.0f;

    const bool cursorKnown = shell_->cursorScreenPos().has_value();
    const char* note = nullptr;
    if (!cursorKnown) note = "Glide needs X11. On Wayland, other PCs can still glide to this one.";
    else if (glidePaused(sessionTabs_.tabCount() > 0, fleet_.size() > 0, false, true))
        note = "Glide is paused while a session or the Do it on all grid is open.";
    if (note) {
        drawText(note, { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_WARNING);
        cy += 22.0f;
    }

    const std::vector<PairedPeer> hosts = identity_.pairedHosts();
    if (hosts.empty()) {
        drawText("Pair with a PC first: connect to it normally and choose Pair.",
                 { cx, cy + 6.0f, crx, cy + 26.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY);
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

    // Left: "This PC" with an edge slot on each side
    // shortcut: a hostname wider than the slot is clipped, not shortened; add an ellipsis helper if long names matter
    const float slotW = 136.0f, slotH = 46.0f, diaW = 460.0f, diaH = 250.0f;
    UiRect dia = { cx, cy, cx + diaW, cy + diaH };
    fillRoundRect(dia, 12.0f, COL_BG_SUBTLE);
    strokeRoundRect(dia, 12.0f, COL_BORDER);
    UiRect me = { dia.centerX() - 60.0f, dia.centerY() - 28.0f, dia.centerX() + 60.0f, dia.centerY() + 28.0f };
    fillRoundRect(me, 10.0f, COL_BG_CARD);
    strokeRoundRect(me, 10.0f, COL_BORDER_ALT);
    drawText("This PC", me, ui::FontRole::BodyBold, COL_TEXT_PRIMARY, ui::HAlign::Center, ui::VAlign::Center);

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
                   }, ui::FontRole::Small, true, glidePickedDesk_ ? COL_PRIMARY_ACCENT : COL_BORDER);
    }

    // Right: the paired PCs
    const float rowH = 38.0f;
    UiRect list = { dia.right + 14.0f, cy, crx, cy + std::max(diaH, 46.0f + rowH * static_cast<float>(hosts.size()) + 8.0f) };
    fillRoundRect(list, 12.0f, COL_BG_SUBTLE);
    strokeRoundRect(list, 12.0f, COL_BORDER);
    drawText("Pick a PC, then click an edge.", { list.left + 16.0f, list.top + 12.0f, list.right - 16.0f, list.top + 30.0f },
             ui::FontRole::Small, COL_TEXT_ACCENT);
    float ry = list.top + 40.0f;
    for (const auto& h : hosts) {
        const bool picked = h.deskId == glidePickedDesk_;
        drawButton("glide_pc_" + std::to_string(h.deskId), { list.left + 12.0f, ry, list.right - 12.0f, ry + rowH - 6.0f }, peerName(h.hostname),
                   picked ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, picked ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   picked ? COL_TEXT_ON_ACCENT : (online(h.deskId) ? COL_TEXT_PRIMARY : COL_TEXT_MUTED),
                   8.0f, [this, id = h.deskId]() { glidePickedDesk_ = (glidePickedDesk_ == id) ? 0 : id; },
                   ui::FontRole::Small, !picked, COL_BORDER);
        ry += rowH;
    }
    cy = list.bottom + 14.0f;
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
        showToast("That picture couldn't be used. Pick a JPEG image.", true);
        return;
    }
    network_.sendProfilePicture();   // also refreshes the avatars here
    showToast("Picture updated");
}

void AppUi::drawSettingsProfile(float cx, float crx, float& cy) {
    drawText("Profile", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    cy += 25.0f;
    drawText("Your name and picture, as the people you connect with see them.",
             { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    cy += 30.0f;

    drawAvatar(cx + 32.0f, cy + 32.0f, 32.0f, identity_.deskId(), ownAvatarName(), 1.0f);
    const float by = cy + 16.0f;
    drawButton("sett_profile_pick", { cx + 84.0f, by, cx + 234.0f, by + 32.0f }, "Change picture...",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   shell_->chooseOpenFile("Choose a picture", "JPEG images", "*.jpg;*.jpeg",
                                          [this](std::optional<std::string> path) { if (path) setOwnPicture(*path); });
               }, ui::FontRole::Small);
    std::error_code ec;
    if (std::filesystem::exists(identity_.ownPicturePath(), ec)) {
        drawButton("sett_profile_remove", { cx + 242.0f, by, cx + 322.0f, by + 32.0f }, "Remove",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                       std::error_code rec;
                       std::filesystem::remove(identity_.ownPicturePath(), rec);
                       network_.sendProfilePicture();
                   }, ui::FontRole::Small);
    }
    cy += 80.0f;

    drawText("Name", { cx, cy, cx + 60.0f, cy + 32.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    const UiRect field = { cx + 64.0f, cy, cx + 64.0f + 260.0f, cy + 32.0f };
    drawTextField("field_display_name", FocusedField::DisplayName, field, displayNameEdit_, identity_.hostname(), false);
    drawText("Shown to anyone you connect with", { field.right + 14.0f, cy, crx, cy + 32.0f },
             ui::FontRole::Small, COL_TEXT_SECONDARY);
    cy += 48.0f;
}

void AppUi::drawSettingsView(const UiRect& bounds, float alpha) {
    if (alpha <= 0.01f) return;

    float sL = std::clamp(tabEnterStaggerT_, 0.0f, 1.15f);
    float sR = std::clamp((tabEnterStaggerT_ - 0.05f) * 1.12f, 0.0f, 1.15f);
    float staggerL = (1.0f - sL) * 12.0f;
    float staggerR = (1.0f - sR) * 14.0f;

    float pad = 18.0f;
    float navW = 210.0f;

    // Sidebar navigation card on left
    UiRect navCard = UiRect{ bounds.left + pad, bounds.top + pad, bounds.left + pad + navW, bounds.bottom - pad }.offset(0.0f, staggerL);
    drawCardShadow(navCard, 14.0f, 0.35f * alpha);
    drawCardSurface(navCard, 14.0f, alpha);

    // Sidebar header
    float navPad = 12.0f;
    float navY = navCard.top + 16.0f;
    drawText("Settings", { navCard.left + 16.0f, navY - 2.0f, navCard.right - 16.0f, navY + 22.0f }, ui::FontRole::Subheading, COL_TEXT_PRIMARY);
    navY += 34.0f;

    struct NavItem {
        SettingsSection section;
        const char* id;
        const char* label;
    };
    static const NavItem navItems[] = {
        { SettingsSection::Profile,        "sett_sec_profile", "Profile" },
        { SettingsSection::Appearance,     "sett_sec_app",    "Appearance" },
        { SettingsSection::DisplayQuality, "sett_sec_disp",   "Display & quality" },
        { SettingsSection::AudioVoice,     "sett_sec_audio",  "Audio & voice" },
        { SettingsSection::Permissions,    "sett_sec_perm",   "Permissions" },
        { SettingsSection::TwoFactorAuth,  "sett_sec_totp",   "Two-factor sign-in" },
        { SettingsSection::NetworkRelay,   "sett_sec_net",    "Network" },
        { SettingsSection::CurtainPrivacy, "sett_sec_priv",   "Privacy" },
        { SettingsSection::SystemService,  "sett_sec_svc",    "System" },
        { SettingsSection::About,          "sett_sec_about",  "About" },
        { SettingsSection::Glide,          "sett_sec_glide",  "Glide" },
    };

    for (const auto& item : navItems) {
        // The curtain and privacy cloak only exist in the Windows host.
        if (item.section == SettingsSection::CurtainPrivacy && !onWindowsShell()) continue;
        UiRect itemRect = { navCard.left + navPad, navY, navCard.right - navPad, navY + 36.0f };
        bool isActive = (settingsSection_ == item.section);

        drawButton(item.id, itemRect, "",
                   isActive ? COL_BG_SUBTLE : ui::Color{ 0, 0, 0, 0 },
                   isActive ? COL_BG_SUBTLE : COL_SEC_BTN_HV,
                   COL_TEXT_PRIMARY,
                   8.0f, [this, sec = item.section]() {
                       if (settingsSection_ == SettingsSection::AudioVoice && sec != SettingsSection::AudioVoice) {
                           network_.stopVoiceMonitor();
                           voiceMonitorAttempted_ = false;
                       }
                       if (sec == SettingsSection::SystemService || settingsSection_ == SettingsSection::SystemService) {
                           systemServiceCacheValid_ = false;
                       }
                       showAudioInputMenu_ = false;
                       showAudioOutputMenu_ = false;
                       settingsSection_ = sec;
                       settingsScrollOffset_ = 0.0f;
                       settingsScrollTarget_ = 0.0f;
                       settingsScrollVel_ = 0.0f;
                   }, ui::FontRole::Small);
        // Same marker as the rail: a short accent bar on the current page
        if (isActive) fillRoundRect({ itemRect.left, itemRect.top + 9.0f, itemRect.left + 3.0f, itemRect.bottom - 9.0f }, 1.5f, COL_PRIMARY_ACCENT);
        drawText(item.label, { itemRect.left + 14.0f, itemRect.top, itemRect.right - 8.0f, itemRect.bottom },
                 isActive ? ui::FontRole::BodyBold : ui::FontRole::Body, isActive ? COL_TEXT_PRIMARY : COL_TEXT_SECONDARY,
                 ui::HAlign::Leading, ui::VAlign::Center);

        navY += 40.0f;
    }

    // Version label at bottom of sidebar
    UiRect verRect = { navCard.left + 12.0f, navCard.bottom - 28.0f, navCard.right - 12.0f, navCard.bottom - 10.0f };
    drawText("v" + std::string(CPP_DESK_VERSION), verRect, ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);

    // Right content pane calculation
    float sectionContentH = 340.0f;
    std::vector<PairedPeer> pairedViewers, pairedHosts;   // copies; the lists can change under us
    if (settingsSection_ == SettingsSection::Permissions) {
        pairedViewers = identity_.pairedViewers();
        pairedHosts = identity_.pairedHosts();
    }
    switch (settingsSection_) {
        case SettingsSection::Appearance:     sectionContentH = 372.0f; break;
        case SettingsSection::DisplayQuality: sectionContentH = 550.0f; break;
        case SettingsSection::AudioVoice:     sectionContentH = 380.0f; break;
        // 280 + the Allow pairing row (28) + two list boxes (46 + 28 per row, one row when empty)
        case SettingsSection::Permissions:    sectionContentH = 308.0f + 92.0f + 28.0f * (std::max<size_t>(1, pairedViewers.size()) + std::max<size_t>(1, pairedHosts.size())); break;
        case SettingsSection::TwoFactorAuth:  sectionContentH = 360.0f; break;
        case SettingsSection::NetworkRelay:   sectionContentH = 320.0f; break;
        case SettingsSection::CurtainPrivacy: sectionContentH = 440.0f; break;
        case SettingsSection::SystemService:  sectionContentH = 360.0f; break;
        case SettingsSection::About:          sectionContentH = 350.0f; break;
        case SettingsSection::Glide:          sectionContentH = 330.0f + 38.0f * identity_.pairedHosts().size(); break;
        case SettingsSection::Profile:        sectionContentH = 230.0f; break;
    }

    float availContentH = navCard.height();
    settingsMaxScroll_ = std::max(0.0f, sectionContentH - availContentH);
    settingsScrollTarget_ = std::clamp(settingsScrollTarget_, 0.0f, settingsMaxScroll_);
    settingsScrollOffset_ = std::clamp(settingsScrollOffset_, 0.0f, settingsMaxScroll_);
    float scrollY = -settingsScrollOffset_;

    float rightPad = (settingsMaxScroll_ > 0.5f) ? (pad + 14.0f) : pad;
    UiRect contentPane = UiRect{ navCard.right + 14.0f, bounds.top + pad, bounds.right - rightPad, bounds.bottom - pad }.offset(0.0f, staggerR);

    drawCardShadow(contentPane, 16.0f, 0.35f * alpha);
    drawCardSurface(contentPane, 16.0f, alpha);

    size_t rightPaneClickStart = clickRegions_.size();
    size_t rightPaneTooltipStart = activeTooltips_.size();

    canvas_->pushClip(ui::Rect{contentPane.left, contentPane.top, contentPane.right, contentPane.bottom});

    const AppSettings s = identity_.settings();
    float cPad = 24.0f;
    float cx = contentPane.left + cPad;
    float crx = contentPane.right - cPad;
    float cy = contentPane.top + 20.0f + scrollY;
    float innerW = crx - cx;

    if (settingsSection_ == SettingsSection::Appearance) {
        drawText("Appearance", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText("Theme, motion and what the session view shows.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        // 1. Theme Segmented Box
        UiRect themeBox = { cx, cy, crx, cy + 68.0f };
        fillRoundRect(themeBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(themeBox, 12.0f, COL_BORDER);

        drawText("Theme", { themeBox.left + 16.0f, themeBox.top + 8.0f, themeBox.right - 16.0f, themeBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        auto setTheme = [this](bool dark) {
            AppSettings ns = identity_.settings();
            ns.darkTheme = dark;
            identity_.updateSettings(ns);
            applyWindowThemeAttribute();
        };
        drawSegmented({ themeBox.left + 16.0f, themeBox.top + 30.0f, themeBox.right - 16.0f, themeBox.top + 62.0f },
                      { { "sett_theme_light", "Light", false, [setTheme]() { setTheme(false); } },
                        { "sett_theme_dark", "Dark", false, [setTheme]() { setTheme(true); } } },
                      s.darkTheme ? 1 : 0);

        cy = themeBox.bottom + 14.0f;

        // Reduce motion: follow the OS, or force it on or off
        UiRect motionBox = { cx, cy, crx, cy + 68.0f };
        fillRoundRect(motionBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(motionBox, 12.0f, COL_BORDER);
        drawText("Reduce motion", { motionBox.left + 16.0f, motionBox.top + 8.0f, motionBox.right - 16.0f, motionBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        static const char* const motionLabels[3] = { "System", "On", "Off" };
        std::vector<MenuEntry> motionSegs;
        for (uint8_t m = 0; m < 3; ++m) {
            motionSegs.push_back({ std::string("sett_motion_") + motionLabels[m], motionLabels[m], false, [this, m]() {
                AppSettings ns = identity_.settings();
                ns.reduceMotion = m;
                identity_.updateSettings(ns);
            } });
        }
        drawSegmented({ motionBox.left + 16.0f, motionBox.top + 30.0f, motionBox.right - 16.0f, motionBox.top + 62.0f },
                      motionSegs, s.reduceMotion);
        cy = motionBox.bottom + 14.0f;

        // 2. Cursor & HUD Box
        UiRect curBox = { cx, cy, crx, cy + 86.0f };
        fillRoundRect(curBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(curBox, 12.0f, COL_BORDER);

        drawText("Session view", { curBox.left + 16.0f, curBox.top + 8.0f, curBox.right - 16.0f, curBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        drawToggleSwitch("sett_show_cursor", { curBox.left + 16.0f, curBox.top + 26.0f, curBox.right - 16.0f, curBox.top + 52.0f },
                         s.showRemoteCursor, "Show remote cursor", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.showRemoteCursor = !ns.showRemoteCursor;
                             identity_.updateSettings(ns);
                         }, "Draw the remote pointer over the picture.");

        drawToggleSwitch("sett_show_hud", { curBox.left + 16.0f, curBox.top + 54.0f, curBox.right - 16.0f, curBox.top + 80.0f },
                         s.showSessionHud, "Show frame rate in session bar", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.showSessionHud = !ns.showSessionHud;
                             identity_.updateSettings(ns);
                         }, "Frame rate, delay and speed, live.");

        cy = curBox.bottom + 14.0f;
    }
    else if (settingsSection_ == SettingsSection::DisplayQuality) {
        drawText("Display & quality", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText("How sharp and smooth the remote screen looks.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        // 1. Connection Quality Profiles
        UiRect profBox = { cx, cy, crx, cy + 68.0f };
        fillRoundRect(profBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(profBox, 12.0f, COL_BORDER);

        ConnectionProfile curProf = inferConnectionProfile(s.defaultQuality, s.targetFps, s.adaptiveFps);
        drawText(curProf == ConnectionProfile::Custom ? "Connection preset \xC2\xB7 custom" : "Connection preset",
                 { profBox.left + 16.0f, profBox.top + 8.0f, profBox.right - 16.0f, profBox.top + 22.0f },
                 ui::FontRole::BodyBold, (curProf == ConnectionProfile::Custom) ? COL_WARNING : COL_TEXT_PRIMARY);

        auto applyProfUi = [this](ConnectionProfile cp) {
            AppSettings ns = identity_.settings();
            ns.connectionProfile = cp;
            QualityPreset qp; uint8_t fps; bool adap;
            getProfileSettings(cp, qp, fps, adap);
            ns.defaultQuality = qp;
            ns.targetFps = fps;
            ns.adaptiveFps = adap;
            identity_.updateSettings(ns);
            network_.applyConnectionProfile(cp);
            showToast(std::string("Applied ") + connectionProfileName(cp) + " profile");
        };

        static const ConnectionProfile kProfiles[] = { ConnectionProfile::LowBandwidth, ConnectionProfile::BalancedBandwidth,
                                                       ConnectionProfile::HighBandwidth, ConnectionProfile::VeryHighBandwidth };
        static const char* const kProfIds[] = { "sett_prof_low", "sett_prof_bal", "sett_prof_high", "sett_prof_ultra" };
        static const char* const kProfLabels[] = { "Low bandwidth", "Balanced", "High", "Very high" };
        std::vector<MenuEntry> profSegs;
        int profOn = -1;
        for (int i = 0; i < 4; ++i) {
            if (curProf == kProfiles[i]) profOn = i;
            profSegs.push_back({ kProfIds[i], kProfLabels[i], false, [applyProfUi, cp = kProfiles[i]]() { applyProfUi(cp); } });
        }
        drawSegmented({ profBox.left + 16.0f, profBox.top + 30.0f, profBox.right - 16.0f, profBox.top + 62.0f }, profSegs, profOn);

        cy = profBox.bottom + 12.0f;

        // 2. Frame Rate
        UiRect fpsBox = { cx, cy, crx, cy + 106.0f };
        fillRoundRect(fpsBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(fpsBox, 12.0f, COL_BORDER);

        drawText("Frame rate",
                 { fpsBox.left + 16.0f, fpsBox.top + 8.0f, fpsBox.right - 16.0f, fpsBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        uint8_t curFps = clampTargetFps(s.targetFps);
        auto setFpsAction = [this](uint8_t fpsVal) {
            AppSettings ns = identity_.settings();
            ns.targetFps = fpsVal;
            identity_.updateSettings(ns);
            network_.setSessionFpsConfig(fpsVal, ns.adaptiveFps);
        };

        static const uint8_t kFps[] = { 15, 30, 45, 60 };
        std::vector<MenuEntry> fpsSegs;
        int fpsOn = -1;
        for (int i = 0; i < 4; ++i) {
            if (curFps == kFps[i]) fpsOn = i;
            fpsSegs.push_back({ "sett_fps_" + std::to_string(kFps[i]), std::to_string(kFps[i]) + " FPS", false,
                                [setFpsAction, f = kFps[i]]() { setFpsAction(f); } });
        }
        drawSegmented({ fpsBox.left + 16.0f, fpsBox.top + 30.0f, fpsBox.right - 16.0f, fpsBox.top + 62.0f }, fpsSegs, fpsOn);

        drawToggleSwitch("sett_adaptive_fps", { fpsBox.left + 16.0f, fpsBox.top + 68.0f, fpsBox.right - 16.0f, fpsBox.top + 98.0f },
                         s.adaptiveFps, "Adjust automatically on slow connections", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.adaptiveFps = !ns.adaptiveFps;
                             identity_.updateSettings(ns);
                             network_.setSessionFpsConfig(ns.targetFps, ns.adaptiveFps);
                         }, "Lowers the frame rate when the network is busy, so input stays quick.");

        cy = fpsBox.bottom + 12.0f;

        // 3. Quality & Scaling
        UiRect qualBox = { cx, cy, crx, cy + 114.0f };
        fillRoundRect(qualBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(qualBox, 12.0f, COL_BORDER);

        drawText("Picture quality and scaling", { qualBox.left + 16.0f, qualBox.top + 8.0f, qualBox.right - 16.0f, qualBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        QualityPreset defQ = s.defaultQuality;
        auto setQualAction = [this](QualityPreset qp) {
            AppSettings ns = identity_.settings();
            ns.defaultQuality = qp;
            identity_.updateSettings(ns);
            auto st = network_.viewerStats();
            if (st.state == ViewerConnectionState::Connected) {
                network_.requestVideoSettings(qp, st.activeMonitorIndex, true, ns.targetFps, ns.adaptiveFps ? 1 : 0);
            }
        };

        drawSegmented({ qualBox.left + 16.0f, qualBox.top + 30.0f, qualBox.right - 16.0f, qualBox.top + 62.0f },
                      { { "sett_q_ultra", "High", false, [setQualAction]() { setQualAction(QualityPreset::Ultra); } },
                        { "sett_q_bal", "Balanced", false, [setQualAction]() { setQualAction(QualityPreset::Balanced); } },
                        { "sett_q_fast", "Fast", false, [setQualAction]() { setQualAction(QualityPreset::LowBandwidth); } } },
                      defQ == QualityPreset::Ultra ? 0 : defQ == QualityPreset::Balanced ? 1 : defQ == QualityPreset::LowBandwidth ? 2 : -1);

        const uint8_t defScale = s.defaultScaleMode;
        auto setScaleAction = [this](uint8_t scMode) {
            AppSettings ns = identity_.settings();
            ns.defaultScaleMode = scMode;
            identity_.updateSettings(ns);
            scaleMode_ = static_cast<ScaleMode>(scMode);
        };

        drawSegmented({ qualBox.left + 16.0f, qualBox.top + 72.0f, qualBox.right - 16.0f, qualBox.top + 104.0f },
                      { { "sett_sc_fit", "Fit", false, [setScaleAction]() { setScaleAction(0); } },
                        { "sett_sc_fill", "Fill", false, [setScaleAction]() { setScaleAction(3); } },
                        { "sett_sc_str", "Stretch", false, [setScaleAction]() { setScaleAction(1); } },
                        { "sett_sc_orig", "1:1", false, [setScaleAction]() { setScaleAction(2); } } },
                      defScale == 0 ? 0 : defScale == 3 ? 1 : defScale == 1 ? 2 : defScale == 2 ? 3 : -1);

        cy = qualBox.bottom + 12.0f;

        // 4. Graphics Acceleration & Virtual Display
        UiRect ovBox = { cx, cy, crx, cy + 88.0f };
        fillRoundRect(ovBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(ovBox, 12.0f, COL_BORDER);

        drawText("Graphics", { ovBox.left + 16.0f, ovBox.top + 8.0f, ovBox.right - 16.0f, ovBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        drawToggleSwitch("sett_hw_accel", { ovBox.left + 16.0f, ovBox.top + 26.0f, ovBox.right - 16.0f, ovBox.top + 52.0f },
                         s.hardwareAcceleration, "Use the graphics card", [this]() {
                             AppSettings ns = identity_.settings();
                             pendingHwAccelChoice_ = !ns.hardwareAcceleration;
                             ns.hardwareAcceleration = pendingHwAccelChoice_;
                             identity_.updateSettings(ns);
                             showHwAccelRestartModal_ = true;
                         }, "Faster drawing with Direct3D 11. Turn it off if the picture glitches.");

        drawToggleSwitch("sett_auto_virtual_display", { ovBox.left + 16.0f, ovBox.top + 54.0f, ovBox.right - 16.0f, ovBox.top + 80.0f },
                         s.autoVirtualDisplay, "Placeholder screen for headless host", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.autoVirtualDisplay = !ns.autoVirtualDisplay;
                             identity_.updateSettings(ns);
                         }, "Shows a placeholder picture when the host has no monitor. No virtual display driver is included.");

        cy = ovBox.bottom + 12.0f;
    }
    else if (settingsSection_ == SettingsSection::AudioVoice) {
        if (!voiceMonitorAttempted_) {
            voiceMonitorAttempted_ = true;
            if (!network_.startVoiceMonitor()) {
                // Microphone unavailable; VU meter remains at zero.
            }
        }

        drawText("Audio & voice", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText("Your microphone, your speakers and the default volume.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        if (cachedInputDevices_.empty()) cachedInputDevices_ = VoiceIntercom::enumerateInputDevices();
        if (cachedOutputDevices_.empty()) cachedOutputDevices_ = VoiceIntercom::enumerateOutputDevices();

        // 1. Microphone Input Device & Live VU Meter
        UiRect inBox = { cx, cy, crx, cy + 96.0f };
        fillRoundRect(inBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(inBox, 12.0f, COL_BORDER);

        drawText("Microphone",
                 { inBox.left + 16.0f, inBox.top + 8.0f, inBox.right - 16.0f, inBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        std::string activeInputName = "System Default";
        for (const auto& dev : cachedInputDevices_) {
            if (dev.id == s.audioInputDeviceId) {
                activeInputName = dev.name;
                break;
            }
        }

        UiRect inBtnRect = { inBox.left + 16.0f, inBox.top + 25.0f, inBox.right - 16.0f, inBox.top + 53.0f };
        audioInputBtnRect_ = inBtnRect;
        std::string inBtnLabel = activeInputName + "  ▾";
        drawButton("sett_audio_in_dropdown", inBtnRect, inBtnLabel,
                   showAudioInputMenu_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   showAudioInputMenu_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   showAudioInputMenu_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   6.0f, [this]() {
                       showAudioInputMenu_ = !showAudioInputMenu_;
                       showAudioOutputMenu_ = false;
                   }, ui::FontRole::Small, !showAudioInputMenu_, COL_BORDER,
                   showAudioInputMenu_ ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT);

        // Live VU Meter Bar
        drawText("Input level", { inBox.left + 16.0f, inBox.top + 64.0f, inBox.left + 90.0f, inBox.top + 82.0f },
                 ui::FontRole::Small, COL_TEXT_SECONDARY);
        UiRect vuTrack = { inBox.left + 95.0f, inBox.top + 69.0f, inBox.right - 16.0f, inBox.top + 77.0f };
        fillRoundRect(vuTrack, 4.0f, COL_STAGE_BG);
        strokeRoundRect(vuTrack, 4.0f, COL_BORDER, 1.0f);

        float rawLevel = network_.voiceIntercomInputLevel();
        float targetVu = 0.0f;
        if (rawLevel > 0.0001f) {
            float db = 20.0f * std::log10(rawLevel);
            targetVu = std::clamp((db + 45.0f) / 45.0f, 0.0f, 1.0f);
        }
        if (targetVu > vuSmoothLevel_) vuSmoothLevel_ = targetVu;
        else vuSmoothLevel_ = vuSmoothLevel_ * 0.82f + targetVu * 0.18f;

        float vuWidth = vuTrack.width() * vuSmoothLevel_;
        if (vuWidth > 0.0f) {
            ui::Color vuCol = (vuSmoothLevel_ > 0.85f) ? COL_DANGER : ((vuSmoothLevel_ > 0.65f) ? rgba(255, 185, 0, 1.0f) : COL_SUCCESS);
            fillRoundRect({ vuTrack.left, vuTrack.top, vuTrack.left + vuWidth, vuTrack.bottom }, 4.0f, vuCol);
        }

        cy = inBox.bottom + 12.0f;

        // 2. Output Device & Test Chime
        UiRect outBox = { cx, cy, crx, cy + 68.0f };
        fillRoundRect(outBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(outBox, 12.0f, COL_BORDER);

        drawText("Speakers",
                 { outBox.left + 16.0f, outBox.top + 8.0f, outBox.right - 16.0f, outBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        std::string activeOutputName = "System Default";
        for (const auto& dev : cachedOutputDevices_) {
            if (dev.id == s.audioOutputDeviceId) {
                activeOutputName = dev.name;
                break;
            }
        }

        UiRect chimeBtnRect = { outBox.right - 104.0f, outBox.top + 26.0f, outBox.right - 16.0f, outBox.top + 52.0f };
        drawButton("sett_audio_test_chime", chimeBtnRect, "Play test sound",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 6.0f, [this]() {
                       shell_->playAlertSound();
                   }, ui::FontRole::Small);

        UiRect outBtnRect = { outBox.left + 16.0f, outBox.top + 26.0f, chimeBtnRect.left - 10.0f, outBox.top + 52.0f };
        audioOutputBtnRect_ = outBtnRect;
        std::string outBtnLabel = activeOutputName + "  ▾";
        drawButton("sett_audio_out_dropdown", outBtnRect, outBtnLabel,
                   showAudioOutputMenu_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   showAudioOutputMenu_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   showAudioOutputMenu_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   6.0f, [this]() {
                       showAudioOutputMenu_ = !showAudioOutputMenu_;
                       showAudioInputMenu_ = false;
                   }, ui::FontRole::Small, !showAudioOutputMenu_, COL_BORDER,
                   showAudioOutputMenu_ ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT);

        cy = outBox.bottom + 12.0f;

        // 3. Playback Defaults: Volume Slider & Mute Toggle
        UiRect defBox = { cx, cy, crx, cy + 96.0f };
        fillRoundRect(defBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(defBox, 12.0f, COL_BORDER);

        drawText("Volume",
                 { defBox.left + 16.0f, defBox.top + 8.0f, defBox.right - 16.0f, defBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        float vy = defBox.top + 32.0f;
        drawText("Default volume", { defBox.left + 16.0f, vy - 4.0f, defBox.left + 115.0f, vy + 16.0f },
                 ui::FontRole::Small, COL_TEXT_SECONDARY);
        UiRect volTrack = { defBox.left + 120.0f, vy, defBox.right - 64.0f, vy + 8.0f };
        fillRoundRect(volTrack, 4.0f, COL_STAGE_BG);
        strokeRoundRect(volTrack, 4.0f, COL_BORDER, 1.0f);
        float fillW = volTrack.width() * (static_cast<float>(s.defaultAudioVolume) / 100.0f);
        if (fillW > 0.0f) {
            fillRoundRect({ volTrack.left, volTrack.top, volTrack.left + fillW, volTrack.bottom }, 4.0f, COL_PRIMARY_ACCENT);
        }
        float thumbX = volTrack.left + fillW;
        brushColor_ = COL_PRIMARY_ACCENT;
        canvas_->fillEllipse((ui::Point{thumbX, volTrack.centerY()}).x, (ui::Point{thumbX, volTrack.centerY()}).y, 6.0f, 6.0f, brushColor_);
        brushColor_ = rgba(255, 255, 255, 0.85f);
        canvas_->strokeEllipse((ui::Point{thumbX, volTrack.centerY()}).x, (ui::Point{thumbX, volTrack.centerY()}).y, 6.0f, 6.0f, brushColor_, 1.5f);

        UiRect volValRect = { volTrack.right + 10.0f, vy - 6.0f, defBox.right - 16.0f, vy + 14.0f };
        drawText(std::to_string(s.defaultAudioVolume) + "%", volValRect, ui::FontRole::Small, COL_TEXT_PRIMARY, ui::HAlign::Trailing);

        UiRect volClickZone = volTrack.inflate(0.0f, 8.0f);
        clickRegions_.push_back(ClickRegion{ volClickZone, "sett_audio_vol_slider", [this, volTrack]() {
            if (volTrack.width() > 1.0f) {
                float frac = (mouseX_ - volTrack.left) / volTrack.width();
                int newVol = std::clamp(static_cast<int>(frac * 100.0f + 0.5f), 0, 100);
                AppSettings ns = identity_.settings();
                ns.defaultAudioVolume = static_cast<uint8_t>(newVol);
                identity_.updateSettings(ns);
                identity_.saveConfig();
                network_.setAudioVolume(newVol);
            }
        }, false });

        float my = defBox.top + 60.0f;
        drawToggleSwitch("sett_audio_mute_default", { defBox.left + 16.0f, my, defBox.right - 16.0f, my + 24.0f },
                         s.audioMutedDefault, "Mute remote audio by default", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.audioMutedDefault = !ns.audioMutedDefault;
                             identity_.updateSettings(ns);
                             identity_.saveConfig();
                             network_.setAudioMuted(ns.audioMutedDefault);
                         }, "Start every session with the remote sound off.");

        cy = defBox.bottom + 12.0f;
    }
    else if (settingsSection_ == SettingsSection::Permissions) {
        drawText("Permissions", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText("What people who connect to this desk can do.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        UiRect permBox = { cx, cy, crx, cy + 232.0f };
        fillRoundRect(permBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(permBox, 12.0f, COL_BORDER);

        drawText("When someone connects",
                 { permBox.left + 16.0f, permBox.top + 8.0f, permBox.right - 16.0f, permBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        float py = permBox.top + 26.0f;
        drawToggleSwitch("sett_auto_accept", { permBox.left + 16.0f, py, permBox.right - 16.0f, py + 24.0f },
                         s.autoAcceptIncoming, "Automatically accept incoming connections", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.autoAcceptIncoming = !ns.autoAcceptIncoming;
                             identity_.updateSettings(ns);
                             network_.setAutoAcceptIncoming(ns.autoAcceptIncoming, ns.defaultPermissions);
                         }, "Skip the prompt. Anyone with the password or code gets in.");
        py += 28.0f;

        drawToggleSwitch("sett_def_perm_input", { permBox.left + 16.0f, py, permBox.right - 16.0f, py + 24.0f },
                         (s.defaultPermissions & PERM_INPUT) != 0, "Allow mouse and keyboard control", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.defaultPermissions ^= PERM_INPUT;
                             identity_.updateSettings(ns);
                             network_.setAutoAcceptIncoming(ns.autoAcceptIncoming, ns.defaultPermissions);
                         }, "They can move your mouse and type.");
        py += 28.0f;

        drawToggleSwitch("sett_def_perm_clip", { permBox.left + 16.0f, py, permBox.right - 16.0f, py + 24.0f },
                         (s.defaultPermissions & PERM_CLIPBOARD) != 0, "Allow clipboard sharing", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.defaultPermissions ^= PERM_CLIPBOARD;
                             identity_.updateSettings(ns);
                             network_.setAutoAcceptIncoming(ns.autoAcceptIncoming, ns.defaultPermissions);
                         }, "Copy on one desk, paste on the other.");
        py += 28.0f;

        drawToggleSwitch("sett_def_perm_file", { permBox.left + 16.0f, py, permBox.right - 16.0f, py + 24.0f },
                         (s.defaultPermissions & PERM_FILE_TRANSFER) != 0, "Allow file transfers", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.defaultPermissions ^= PERM_FILE_TRANSFER;
                             identity_.updateSettings(ns);
                             network_.setAutoAcceptIncoming(ns.autoAcceptIncoming, ns.defaultPermissions);
                         }, "Send files both ways during a session.");
        py += 28.0f;

        // The one folder that folder sync may read, change or delete in; needs file transfers as well
        {
            UiRect clearBtn = { permBox.right - 16.0f - 56.0f, py, permBox.right - 16.0f, py + 26.0f };
            UiRect chooseBtn = { clearBtn.left - 6.0f - 74.0f, py, clearBtn.left - 6.0f, py + 26.0f };
            const float folderLeft = permBox.left + 16.0f + 130.0f;
            drawText("Shared sync folder", { permBox.left + 16.0f, py + 6.0f, folderLeft, py + 20.0f },
                     ui::FontRole::Small, COL_TEXT_PRIMARY);
            drawText(s.syncFolder.empty() ? "Not chosen, so folder sync is off" : keepTail(s.syncFolder, chooseBtn.left - 8.0f - folderLeft),
                     { folderLeft, py + 6.0f, chooseBtn.left - 8.0f, py + 20.0f },
                     ui::FontRole::Small, s.syncFolder.empty() ? COL_TEXT_MUTED : COL_TEXT_PRIMARY);
            drawButton("sett_sync_folder_choose", chooseBtn, "Choose\xE2\x80\xA6",
                       COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                           shell_->chooseFolder("Choose the folder others may sync with", [this](std::optional<std::string> path) {
                               if (!path) return;
                               AppSettings ns = identity_.settings();
                               ns.syncFolder = *path;
                               identity_.updateSettings(ns);
                           });
                       }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
            if (!s.syncFolder.empty()) {
                drawButton("sett_sync_folder_clear", clearBtn, "Clear",
                           COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                               AppSettings ns = identity_.settings();
                               ns.syncFolder.clear();
                               identity_.updateSettings(ns);
                           }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
            }
        }
        py += 32.0f;

        drawToggleSwitch("sett_lock_disc", { permBox.left + 16.0f, py, permBox.right - 16.0f, py + 24.0f },
                         s.lockWorkstationOnDisconnect, "Lock computer when session ends", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.lockWorkstationOnDisconnect = !ns.lockWorkstationOnDisconnect;
                             identity_.updateSettings(ns);
                         }, "Lock this desk as soon as they disconnect.");
        py += 28.0f;

        drawToggleSwitch("sett_allow_pairing", { permBox.left + 16.0f, py, permBox.right - 16.0f, py + 24.0f },
                         s.allowPairing, "Allow pairing", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.allowPairing = !ns.allowPairing;
                             identity_.updateSettings(ns);
                         }, "Desks that got in once can come back without a password. Off by default.");

        cy = permBox.bottom + 12.0f;

        auto drawPairedList = [&](const char* heading, const std::vector<PairedPeer>& peers, bool viewers) {
            UiRect box = { cx, cy, crx, cy + 34.0f + 28.0f * static_cast<float>(std::max<size_t>(1, peers.size())) };
            fillRoundRect(box, 12.0f, COL_BG_SUBTLE);
            strokeRoundRect(box, 12.0f, COL_BORDER);
            drawText(heading, { box.left + 16.0f, box.top + 8.0f, box.right - 16.0f, box.top + 22.0f },
                     ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            float ry = box.top + 26.0f;
            if (peers.empty()) {
                drawText("None yet", { box.left + 16.0f, ry, box.right - 16.0f, ry + 28.0f },
                         ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Leading, ui::VAlign::Center);
            }
            for (const auto& p : peers) {
                std::time_t when = static_cast<std::time_t>(p.pairedAtUnix);
                std::tm tmUtc{};
                bool tmOk = false;
#ifdef _WIN32
                tmOk = (gmtime_s(&tmUtc, &when) == 0);
#else
                tmOk = (gmtime_r(&when, &tmUtc) != nullptr);
#endif
                char date[16] = {};
                if (when <= 0 || !tmOk || std::strftime(date, sizeof(date), "%Y-%m-%d", &tmUtc) == 0) {
                    std::snprintf(date, sizeof(date), "unknown");
                }
                drawText(peerName(p.hostname) + " \xC2\xB7 " + CryptoUtils::formatDeskId(p.deskId) + " \xC2\xB7 paired " + date,
                         { box.left + 16.0f, ry, box.right - 96.0f, ry + 28.0f },
                         ui::FontRole::Small, COL_TEXT_PRIMARY, ui::HAlign::Leading, ui::VAlign::Center);
                uint64_t deskId = p.deskId;
                drawButton((viewers ? "forget_viewer_" : "forget_host_") + std::to_string(deskId),
                           { box.right - 80.0f, ry + 3.0f, box.right - 16.0f, ry + 25.0f }, "Forget",
                           COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this, deskId, viewers]() {
                               if (viewers) identity_.removePairedViewer(deskId);
                               else identity_.removePairedHost(deskId);
                           }, ui::FontRole::Small, true, COL_BORDER);
                ry += 28.0f;
            }
            cy = box.bottom + 12.0f;
        };
        drawPairedList("Paired desks", pairedViewers, true);
        drawPairedList("Desks this one can enter", pairedHosts, false);
    }
    else if (settingsSection_ == SettingsSection::TwoFactorAuth) {
        drawText("Two-Factor Authentication", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText("Ask for a code from an authenticator app when someone connects while you are away.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        UiRect totpBox = { cx, cy, crx, cy + 246.0f };
        fillRoundRect(totpBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(totpBox, 12.0f, COL_BORDER);

        drawText("Authenticator app",
                 { totpBox.left + 16.0f, totpBox.top + 8.0f, totpBox.right - 16.0f, totpBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        drawToggleSwitch("sett_totp_enable",
                         { totpBox.left + 16.0f, totpBox.top + 26.0f, totpBox.right - 16.0f, totpBox.top + 50.0f },
                         s.totpEnabled, "Require 2FA code for unattended access", [this, s]() {
                             if (s.totpEnabled) {
                                 AppSettings ns = identity_.settings();
                                 ns.totpEnabled = false;
                                 identity_.updateSettings(ns);
                                 totpEnrollSuccess_ = false;
                                 totpEnrollFeedback_ = "2FA disabled.";
                                 showToast("Two-Factor Authentication Disabled");
                             } else {
                                 showToast("Verify a 6-digit code below to enable 2FA", true);
                             }
                         }, "Enforce a 6-digit TOTP authenticator code challenge for incoming unattended logins.");

        UiRect qrRect = { totpBox.left + 16.0f, totpBox.top + 56.0f, totpBox.left + 126.0f, totpBox.top + 166.0f };
        renderQrCodeDirect2D(qrRect, totpQrMatrix_, totpQrMatrixSize_, alpha);

        float totpInfoX = qrRect.right + 12.0f;
        float totpInfoRx = totpBox.right - 16.0f;

        drawText("Secret key", { totpInfoX, qrRect.top, totpInfoRx, qrRect.top + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);

        std::string curSecret = s.totpSecret.empty() ? identity_.totpManager().getSecretBase32() : s.totpSecret;
        std::string formattedKey = TotpManager::formatBase32Secret(curSecret);

        UiRect keyBox = { totpInfoX, qrRect.top + 18.0f, totpInfoRx - 64.0f, qrRect.top + 46.0f };
        fillRoundRect(keyBox, 6.0f, COL_BG_INPUT);
        strokeRoundRect(keyBox, 6.0f, COL_BORDER);
        drawText(formattedKey, { keyBox.left + 8.0f, keyBox.top, keyBox.right - 8.0f, keyBox.bottom },
                 ui::FontRole::Mono, COL_TEXT_PRIMARY, ui::HAlign::Leading);

        UiRect copyBtn = { keyBox.right + 6.0f, keyBox.top, totpInfoRx, keyBox.bottom };
        drawButton("sett_totp_copy", copyBtn, "Copy",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this, curSecret]() {
                       ClipboardManager::setClipboardUtf8(curSecret);
                       showToast("Secret key copied to clipboard");
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        UiRect regenBtn = { totpInfoX, keyBox.bottom + 8.0f, totpInfoRx, keyBox.bottom + 36.0f };
        drawButton("sett_totp_regen", regenBtn, "New key",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                       identity_.totpManager().generateNewSecret();
                       std::string newSecret = identity_.totpManager().getSecretBase32();
                       AppSettings ns = identity_.settings();
                       ns.totpSecret = newSecret;
                       ns.totpEnabled = false;
                       identity_.updateSettings(ns);
                       updateTotpQrMatrix();
                       totpEnrollCodeEdit_.clear();
                       totpEnrollSuccess_ = false;
                       totpEnrollFeedback_ = "New key generated. Enter 6-digit code below to re-enable.";
                       showToast("New 2FA key generated", false, 1800);
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        float verifyY = qrRect.bottom + 10.0f;
        drawText("Code from your app", { totpBox.left + 16.0f, verifyY, totpBox.right - 16.0f, verifyY + 16.0f },
                 ui::FontRole::Small, COL_TEXT_SECONDARY);
        verifyY += 18.0f;

        float testFieldW = 120.0f;
        UiRect testField = { totpBox.left + 16.0f, verifyY, totpBox.left + 16.0f + testFieldW, verifyY + 30.0f };
        drawTextField("field_totp_enroll", FocusedField::TotpEnrollTestCode, testField,
                      totpEnrollCodeEdit_, "000000", false);

        float vBtnW = 124.0f;
        UiRect verifyBtn = { testField.right + 8.0f, verifyY, testField.right + 8.0f + vBtnW, verifyY + 30.0f };
        drawButton("sett_totp_verify", verifyBtn, s.totpEnabled ? "Verified" : "Verify & Enable",
                   s.totpEnabled ? COL_SEC_BTN_BG : COL_PRIMARY_ACCENT,
                   s.totpEnabled ? COL_SEC_BTN_HV : COL_PRIMARY_ACCENT_HV,
                   s.totpEnabled ? COL_TEXT_PRIMARY : COL_TEXT_ON_ACCENT, 6.0f, [this]() {
                       if (totpEnrollCodeEdit_.size() == 6) {
                           if (identity_.totpManager().verifyCode(totpEnrollCodeEdit_)) {
                               AppSettings ns = identity_.settings();
                               ns.totpEnabled = true;
                               identity_.updateSettings(ns);
                               totpEnrollSuccess_ = true;
                               totpEnrollFeedback_ = "Code accepted. Two-factor sign-in is on.";
                               showToast("Two-Factor Authentication Enabled");
                           } else {
                               totpEnrollSuccess_ = false;
                               totpEnrollFeedback_ = "That code didn't match. Check your phone's clock.";
                               showToast("Invalid 2FA code", true);
                           }
                       } else {
                           totpEnrollFeedback_ = "Enter all 6 digits.";
                       }
                   }, ui::FontRole::Small, s.totpEnabled, COL_BORDER);

        UiRect fbRect = { verifyBtn.right + 8.0f, verifyY, totpBox.right - 16.0f, verifyY + 30.0f };
        ui::Color fbCol = totpEnrollSuccess_ ? COL_SUCCESS : (totpEnrollFeedback_.empty() ? COL_TEXT_MUTED : COL_DANGER);
        drawText(totpEnrollFeedback_.empty() ? (s.totpEnabled ? "2FA Active" : "Verification required") : totpEnrollFeedback_,
                 fbRect, ui::FontRole::Small, fbCol, ui::HAlign::Leading);

        cy = totpBox.bottom + 12.0f;
    }
    else if (settingsSection_ == SettingsSection::NetworkRelay) {
        drawText("Network", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText("How this desk reaches others that are not on the same network.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        UiRect netBox = { cx, cy, crx, cy + 196.0f };
        fillRoundRect(netBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(netBox, 12.0f, COL_BORDER);

        drawText("Relay server",
                 { netBox.left + 16.0f, netBox.top + 8.0f, netBox.left + 240.0f, netBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        float presetW = 54.0f;
        float presetH = 20.0f;
        float prX = netBox.right - 16.0f;
        UiRect lanPreset = { prX - presetW, netBox.top + 5.0f, prX, netBox.top + 5.0f + presetH };
        UiRect localPreset = { lanPreset.left - 4.0f - 64.0f, netBox.top + 5.0f, lanPreset.left - 4.0f, netBox.top + 5.0f + presetH };

        drawButton("sett_pre_loc", localPreset, "Localhost",
                   (relayModeEdit_ == 1) ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   (relayModeEdit_ == 1) ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   (relayModeEdit_ == 1) ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   5.0f, [this]() {
                       relayServerEdit_ = "127.0.0.1:50999";
                       stunServerEdit_ = "stun.l.google.com:19302";
                       relayModeEdit_ = 1;
                   }, ui::FontRole::Small, relayModeEdit_ != 1, COL_BORDER);

        drawButton("sett_pre_lan", lanPreset, "LAN",
                   (relayModeEdit_ == 2) ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   (relayModeEdit_ == 2) ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   (relayModeEdit_ == 2) ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   5.0f, [this]() {
                       relayServerEdit_ = "127.0.0.1:50999";
                       stunServerEdit_ = "";
                       relayModeEdit_ = 2;
                   }, ui::FontRole::Small, relayModeEdit_ != 2, COL_BORDER);

        float row1Y = netBox.top + 28.0f;
        UiRect relayField = { netBox.left + 16.0f, row1Y, netBox.right - 16.0f, row1Y + 30.0f };
        drawTextField("field_relay_srv_sett", FocusedField::RelayServer, relayField,
                      relayServerEdit_, "Relay host:port (e.g. 127.0.0.1:50999)", false);

        float row2Y = row1Y + 34.0f;
        float halfFieldW = (innerW - 32.0f - 8.0f) * 0.5f;
        UiRect keyField = { netBox.left + 16.0f, row2Y, netBox.left + 16.0f + halfFieldW, row2Y + 30.0f };
        UiRect stunField = { keyField.right + 8.0f, row2Y, netBox.right - 16.0f, row2Y + 30.0f };

        drawTextField("field_relay_key_sett", FocusedField::RelayAuthKey, keyField,
                      relayAuthKeyEdit_, "Auth key (optional)", true);
        drawTextField("field_stun_srv_sett", FocusedField::StunServer, stunField,
                      stunServerEdit_, "STUN server (e.g. stun.l.google.com:19302)", false);

        float row3Y = row2Y + 34.0f;
        float thirdBtnW = (innerW - 32.0f - 16.0f) / 3.0f;
        UiRect pingBtn = { netBox.left + 16.0f, row3Y, netBox.left + 16.0f + thirdBtnW, row3Y + 30.0f };
        UiRect saveBtn = { pingBtn.right + 8.0f, row3Y, pingBtn.right + 8.0f + thirdBtnW, row3Y + 30.0f };
        UiRect toggleRelayBtn = { saveBtn.right + 8.0f, row3Y, netBox.right - 16.0f, row3Y + 30.0f };

        bool isDiagActive = network_.isNetworkDiagnosticRunning();
        drawButton("sett_ping_btn", pingBtn, isDiagActive ? "Testing..." : "Test & Ping",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
                       network_.startNetworkDiagnostics(relayServerEdit_, stunServerEdit_);
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        drawButton("sett_apply_relay", saveBtn, "Save & Apply",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f, [this]() {
                       AppSettings ns = identity_.settings();
                       ns.relayServer = relayServerEdit_;
                       ns.relayAuthKey = relayAuthKeyEdit_;
                       ns.stunServer = stunServerEdit_;
                       ns.relayMode = relayModeEdit_;
                       identity_.updateSettings(ns);
                       network_.setRelayAddressAndReconnect(relayServerEdit_);
                       showToast("Network settings applied & reconnected");
                   }, ui::FontRole::Small);

        bool relayRunning = network_.isLocalRelayRunning();
        drawButton("sett_toggle_relay", toggleRelayBtn, relayRunning ? "Relay: ON" : "Relay: OFF",
                   relayRunning ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   relayRunning ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   relayRunning ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   7.0f, [this, relayRunning]() {
                       if (relayRunning) {
                           network_.stopLocalRelayServer();
                           showToast("Local relay stopped");
                       } else if (network_.startLocalRelayServer(DEFAULT_RELAY_PORT)) {
                           showToast("Local relay started on :50999");
                       } else {
                           showToast("Relay port already in use", true);
                       }
                   }, ui::FontRole::Small, !relayRunning, COL_BORDER, relayRunning ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT);

        float row4Y = row3Y + 33.0f;
        RelayProbeResult rDiag;
        StunNatResult sDiag;
        bool hasResult = network_.getNetworkDiagnosticResult(rDiag, sDiag);

        ui::Color dotCol = COL_TEXT_MUTED;
        std::string diagText;
        if (isDiagActive) {
            dotCol = COL_WARNING;
            diagText = "Testing the relay and your network\xE2\x80\xA6";
        } else if (hasResult) {
            if (rDiag.reachable) {
                dotCol = COL_SUCCESS;
                diagText = "Relay: " + rDiag.message + (sDiag.success ? ("  |  NAT: " + sDiag.publicIp + ":" + std::to_string(sDiag.publicPort)) : ("  |  " + sDiag.natTypeDescription));
            } else {
                dotCol = COL_DANGER;
                diagText = "Relay: " + rDiag.message + ("  |  " + sDiag.natTypeDescription);
            }
        } else {
            dotCol = COL_TEXT_SECONDARY;
            std::string modeName = (relayModeEdit_ == 0) ? "Auto" : (relayModeEdit_ == 1 ? "Self-Hosted" : "Direct LAN");
            diagText = "Mode: " + modeName + "  |  Ready to probe network";
        }

        drawPulseDot(netBox.left + 22.0f, row4Y + 14.0f, 3.8f, dotCol, alpha);
        UiRect diagTextRect = { netBox.left + 32.0f, row4Y, netBox.right - 16.0f, row4Y + 28.0f };
        drawText(diagText, diagTextRect, ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Leading);

        cy = netBox.bottom + 12.0f;
    }
    else if (settingsSection_ == SettingsSection::CurtainPrivacy) {
        drawText("Privacy", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText("What people at this desk see while you work, and which windows stay hidden.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        UiRect privBox = { cx, cy, crx, cy + 128.0f };
        fillRoundRect(privBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(privBox, 12.0f, COL_BORDER);

        drawText("Privacy screen",
                 { privBox.left + 16.0f, privBox.top + 8.0f, privBox.right - 16.0f, privBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        float py1 = privBox.top + 25.0f;
        float pSaveW = 68.0f;
        UiRect brandField = { privBox.left + 16.0f, py1, privBox.right - 16.0f - pSaveW - 8.0f, py1 + 28.0f };
        UiRect privSaveBtn = { privBox.right - 16.0f - pSaveW, py1, privBox.right - 16.0f, py1 + 28.0f };

        drawTextField("field_priv_brand", FocusedField::PrivacyBrand, brandField,
                      privacyBrandEdit_, "Organization name", false);

        drawButton("sett_priv_save", privSaveBtn, "Save",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 6.0f, [this]() {
                       AppSettings ns = identity_.settings();
                       ns.privacyBrandName = privacyBrandEdit_.empty() ? "CppDesk Enterprise Security" : privacyBrandEdit_;
                       ns.privacyCustomNotice = privacyNoticeEdit_.empty() ? "Privacy screen is on. Move the mouse or press a key on this PC to end it." : privacyNoticeEdit_;
                       identity_.updateSettings(ns);
                       network_.configurePrivacyCurtain(ns.privacyCustomNotice, ns.privacyBrandName, ns.privacyShowDeskId);
                       showToast("Privacy screen updated");
                   }, ui::FontRole::Small);

        float py2 = py1 + 32.0f;
        UiRect noticeField = { privBox.left + 16.0f, py2, privBox.right - 16.0f, py2 + 28.0f };
        drawTextField("field_priv_notice", FocusedField::PrivacyNotice, noticeField,
                      privacyNoticeEdit_, "Message on the privacy screen", false);

        float py3 = py2 + 32.0f;
        UiRect showIdToggle = { privBox.left + 16.0f, py3, privBox.right - 16.0f, py3 + 24.0f };
        drawToggleSwitch("sett_priv_show_id", showIdToggle, s.privacyShowDeskId, "Show this desk's ID on the privacy screen", [this]() {
            AppSettings ns = identity_.settings();
            ns.privacyShowDeskId = !ns.privacyShowDeskId;
            identity_.updateSettings(ns);
            network_.configurePrivacyCurtain(ns.privacyCustomNotice, ns.privacyBrandName, ns.privacyShowDeskId);
        }, "People at this desk can read the ID off the screen.");

        cy = privBox.bottom + 12.0f;

        // 2. Privacy Cloak Sensitive Window & PII Auto-Redaction Card
        UiRect cloakBox = { cx, cy, crx, cy + 184.0f };
        fillRoundRect(cloakBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(cloakBox, 12.0f, COL_BORDER);

        drawText("Hide sensitive windows",
                 { cloakBox.left + 16.0f, cloakBox.top + 8.0f, cloakBox.right - 16.0f, cloakBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        float cy1 = cloakBox.top + 26.0f;
        drawToggleSwitch("sett_cloak_enable", { cloakBox.left + 16.0f, cy1, cloakBox.right - 16.0f, cy1 + 24.0f },
                         s.privacyCloakEnabled, "Hide sensitive windows from the remote view", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.privacyCloakEnabled = !ns.privacyCloakEnabled;
                             identity_.updateSettings(ns);
                             network_.configurePrivacyCloak(ns.privacyCloakEnabled, ns.privacyCloakStyle, ns.privacyCloakKeywords);
                             showToast(ns.privacyCloakEnabled ? "Sensitive windows hidden" : "Sensitive windows shown");
                         }, "Windows whose titles match the list below are covered before the picture leaves this desk.");

        float cy2 = cy1 + 30.0f;
        drawText("How they look", { cloakBox.left + 16.0f, cy2, cloakBox.left + 160.0f, cy2 + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        auto setCloakStyle = [this](uint8_t style) {
            AppSettings ns = identity_.settings();
            ns.privacyCloakStyle = style;
            identity_.updateSettings(ns);
            network_.configurePrivacyCloak(ns.privacyCloakEnabled, ns.privacyCloakStyle, ns.privacyCloakKeywords);
            showToast(style == 0 ? "Hidden windows show as a solid block" : "Hidden windows are pixelated");
        };
        drawSegmented({ cloakBox.left + 16.0f, cy2 + 18.0f, cloakBox.right - 16.0f, cy2 + 46.0f },
                      { { "sett_cloak_style_char", "Solid block", false, [setCloakStyle]() { setCloakStyle(0); } },
                        { "sett_cloak_style_mos", "Pixelate", false, [setCloakStyle]() { setCloakStyle(1); } } },
                      s.privacyCloakStyle == 0 ? 0 : 1);

        float cy3 = cy2 + 52.0f;
        drawText("Window titles to hide, separated by commas", { cloakBox.left + 16.0f, cy3, cloakBox.right - 16.0f, cy3 + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        float cSaveW = 68.0f;
        UiRect kwField = { cloakBox.left + 16.0f, cy3 + 18.0f, cloakBox.right - 16.0f - cSaveW - 8.0f, cy3 + 48.0f };
        UiRect kwSaveBtn = { cloakBox.right - 16.0f - cSaveW, cy3 + 18.0f, cloakBox.right - 16.0f, cy3 + 48.0f };

        drawTextField("field_cloak_keywords", FocusedField::PrivacyKeywords, kwField,
                      privacyKeywordsEdit_, "Keywords (e.g. KeePass, Bitwarden, .env)...", false);

        drawButton("sett_cloak_save", kwSaveBtn, "Save",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 6.0f, [this]() {
                       AppSettings ns = identity_.settings();
                       ns.privacyCloakKeywords = privacyKeywordsEdit_;
                       identity_.updateSettings(ns);
                       network_.configurePrivacyCloak(ns.privacyCloakEnabled, ns.privacyCloakStyle, ns.privacyCloakKeywords);
                       showToast("Window list saved");
                   }, ui::FontRole::Small);

        cy = cloakBox.bottom + 12.0f;
    }
    else if (settingsSection_ == SettingsSection::SystemService) {
        drawText("System", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText(onWindowsShell() ? "Run CppDesk as a Windows service, and choose how it gets your attention."
                                  : "Choose how CppDesk gets your attention and opens links.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        const wayland::NoticeText shareText = wayland::describeShareNotice(currentShareNotice());
        if (shareText.visible) {
            const float bodyH = canvas_->measureTextBlock(shareText.body, ui::FontRole::Small, crx - cx - 32.0f).y;
            UiRect shareBox = { cx, cy, crx, cy + 62.0f + bodyH };
            fillRoundRect(shareBox, 12.0f, COL_BG_SUBTLE);
            strokeRoundRect(shareBox, 12.0f, COL_BORDER);
            drawText("Wayland screen sharing (experimental)",
                     { shareBox.left + 16.0f, shareBox.top + 8.0f, shareBox.right - 16.0f, shareBox.top + 22.0f },
                     ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            drawText(shareText.title, { shareBox.left + 16.0f, shareBox.top + 28.0f, shareBox.right - 16.0f, shareBox.top + 50.0f },
                     ui::FontRole::Body, COL_TEXT_PRIMARY);
            drawText(shareText.body, { shareBox.left + 16.0f, shareBox.top + 52.0f, shareBox.right - 16.0f, shareBox.top + 52.0f + bodyH },
                     ui::FontRole::Small, COL_TEXT_SECONDARY);
            cy = shareBox.bottom + 12.0f;
        }

        if (hostPermissionsActive()) {
            // Mac permissions: what macOS has allowed, with a button for each one that is still off.
            UiRect permBox = { cx, cy, crx, cy + 112.0f };
            fillRoundRect(permBox, 12.0f, COL_BG_SUBTLE);
            strokeRoundRect(permBox, 12.0f, COL_BORDER);
            drawText("macOS permissions", { permBox.left + 16.0f, permBox.top + 8.0f, permBox.right - 16.0f, permBox.top + 22.0f },
                     ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            struct PermRow { ui::HostPermission which; const char* name; bool granted; const char* id; };
            const PermRow permRows[] = {
                { ui::HostPermission::ScreenRecording, "Screen Recording", hostPerms_.screenRecording, "sett_perm_screen" },
                { ui::HostPermission::Accessibility, "Accessibility", hostPerms_.accessibility, "sett_perm_access" },
            };
            float py = permBox.top + 28.0f;
            for (const PermRow& r : permRows) {
                drawPulseDot(permBox.left + 22.0f, py + 12.0f, 3.8f, r.granted ? COL_SUCCESS : COL_WARNING, alpha);
                drawText(r.name, { permBox.left + 34.0f, py, permBox.left + 190.0f, py + 24.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
                drawText(r.granted ? "Allowed" : "Needs permission", { permBox.left + 190.0f, py, permBox.right - 112.0f, py + 24.0f },
                         ui::FontRole::Small, r.granted ? COL_SUCCESS : COL_WARNING);
                if (!r.granted) {
                    drawButton(r.id, { permBox.right - 96.0f, py, permBox.right - 16.0f, py + 26.0f }, "Allow...",
                               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f,
                               [this, which = r.which]() { openHostPermission(which); }, ui::FontRole::Small);
                }
                py += 36.0f;
            }
            cy = permBox.bottom + 12.0f;
        }

        if (shell_->has(ui::Capability::WindowsService)) {
            // 1. Windows System Service
            UiRect svcBox = { cx, cy, crx, cy + 78.0f };
            fillRoundRect(svcBox, 12.0f, COL_BG_SUBTLE);
            strokeRoundRect(svcBox, 12.0f, COL_BORDER);

            drawText("Windows service",
                     { svcBox.left + 16.0f, svcBox.top + 8.0f, svcBox.left + 240.0f, svcBox.top + 22.0f },
                     ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

            if (!systemServiceCacheValid_) {
                refreshSystemServiceCache();
            }
            ui::ServiceState svcState = cachedServiceState_;
            std::string svcStateLabel = (svcState == ui::ServiceState::Running) ? "Running" :
                                        (svcState == ui::ServiceState::Stopped) ? "Stopped" :
                                        (svcState == ui::ServiceState::Pending) ? "Pending..." : "Not installed";
            ui::Color svcStateCol = (svcState == ui::ServiceState::Running) ? COL_SUCCESS :
                                       (svcState == ui::ServiceState::Stopped || svcState == ui::ServiceState::Pending) ? COL_WARNING : COL_TEXT_MUTED;

            drawPulseDot(svcBox.right - 100.0f, svcBox.top + 15.0f, 3.8f, svcStateCol, alpha);
            drawText(svcStateLabel, { svcBox.right - 90.0f, svcBox.top + 7.0f, svcBox.right - 16.0f, svcBox.top + 23.0f },
                     ui::FontRole::Small, svcStateCol, ui::HAlign::Leading);

            float sBtnTop = svcBox.top + 28.0f;
            float sBtnBot = svcBox.top + 64.0f;
            float sQuarterW = (innerW - 32.0f - 24.0f) / 4.0f;

            UiRect installBtn   = { svcBox.left + 16.0f, sBtnTop, svcBox.left + 16.0f + sQuarterW, sBtnBot };
            UiRect uninstallBtn = { installBtn.right + 8.0f, sBtnTop, installBtn.right + 8.0f + sQuarterW, sBtnBot };
            UiRect startBtn     = { uninstallBtn.right + 8.0f, sBtnTop, uninstallBtn.right + 8.0f + sQuarterW, sBtnBot };
            UiRect stopBtn      = { startBtn.right + 8.0f, sBtnTop, svcBox.right - 16.0f, sBtnBot };

            bool isInstalled = (svcState != ui::ServiceState::NotInstalled);
            bool isRunning = (svcState == ui::ServiceState::Running);

            drawButton("sett_svc_install", installBtn, "Install",
                       !isInstalled ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                       !isInstalled ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                       !isInstalled ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                       7.0f, [this, isInstalled]() {
                           if (!isInstalled) {
                               if (shell_->runServiceAction(ui::ServiceAction::Install)) {
                                   showToast("Service installed successfully");
                               } else {
                                   showToast("Failed to install service (Admin required)", true);
                               }
                               refreshSystemServiceCache();
                           } else {
                               showToast("Service already installed");
                           }
                       }, ui::FontRole::Small, isInstalled, COL_BORDER, !isInstalled ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT);

            drawButton("sett_svc_uninstall", uninstallBtn, "Uninstall",
                       COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
                       7.0f, [this, isInstalled]() {
                           if (isInstalled) {
                               if (shell_->runServiceAction(ui::ServiceAction::Uninstall)) {
                                   showToast("Service uninstalled");
                               } else {
                                   showToast("Failed to uninstall service (Admin required)", true);
                               }
                               refreshSystemServiceCache();
                           } else {
                               showToast("Service not installed");
                           }
                       }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

            drawButton("sett_svc_start", startBtn, "Start",
                       (isInstalled && !isRunning) ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                       (isInstalled && !isRunning) ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                       (isInstalled && !isRunning) ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                       7.0f, [this, isInstalled, isRunning]() {
                           if (isInstalled && !isRunning) {
                               if (shell_->runServiceAction(ui::ServiceAction::Start)) {
                                   showToast("Service started");
                               } else {
                                   showToast("Failed to start service (Admin required)", true);
                               }
                               refreshSystemServiceCache();
                           } else if (!isInstalled) {
                               showToast("Install service first", true);
                           }
                       }, ui::FontRole::Small, !(isInstalled && !isRunning), COL_BORDER,
                       (isInstalled && !isRunning) ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT);

            drawButton("sett_svc_stop", stopBtn, "Stop",
                       isRunning ? COL_DANGER : COL_SEC_BTN_BG,
                       isRunning ? COL_DANGER_HV : COL_SEC_BTN_HV,
                       isRunning ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                       7.0f, [this, isRunning]() {
                           if (isRunning) {
                               if (shell_->runServiceAction(ui::ServiceAction::Stop)) {
                                   showToast("Service stopped");
                               } else {
                                   showToast("Failed to stop service", true);
                               }
                               refreshSystemServiceCache();
                           }
                       }, ui::FontRole::Small, !isRunning, COL_BORDER, isRunning ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT);

            cy = svcBox.bottom + 12.0f;
        }

        // 2. Notifications & System Integration
        UiRect notifBox = { cx, cy, crx, cy + 158.0f };
        fillRoundRect(notifBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(notifBox, 12.0f, COL_BORDER);

        drawText("Notifications",
                 { notifBox.left + 16.0f, notifBox.top + 8.0f, notifBox.right - 16.0f, notifBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        float ny = notifBox.top + 26.0f;
        if (shell_->has(ui::Capability::ActionCenterToasts)) {
            drawToggleSwitch("sett_push_notif", { notifBox.left + 16.0f, ny, notifBox.right - 16.0f, ny + 24.0f },
                             s.enablePushNotifications, "Windows notifications", [this]() {
                                 AppSettings ns = identity_.settings();
                                 ns.enablePushNotifications = !ns.enablePushNotifications;
                                 identity_.updateSettings(ns);
                             }, "Show a banner when a session starts or ends.");
            ny += 25.0f;
        }

        drawToggleSwitch("sett_taskbar_flash", { notifBox.left + 16.0f, ny, notifBox.right - 16.0f, ny + 24.0f },
                         s.enableTaskbarFlash, "Flash the taskbar", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.enableTaskbarFlash = !ns.enableTaskbarFlash;
                             identity_.updateSettings(ns);
                         }, onWindowsShell() ? "Flash the Windows taskbar icon when background connection requests arrive."
                                             : "Flash the taskbar entry when background connection requests arrive.");
        ny += 25.0f;

        drawToggleSwitch("sett_notif_sound", { notifBox.left + 16.0f, ny, notifBox.right - 16.0f, ny + 24.0f },
                         s.enableNotificationSounds, "Play a sound for requests", [this]() {
                             AppSettings ns = identity_.settings();
                             ns.enableNotificationSounds = !ns.enableNotificationSounds;
                             identity_.updateSettings(ns);
                         }, "A short chime when someone asks to connect.");
        ny += 25.0f;

        if (shell_->has(ui::Capability::TrayIcon)) {
            drawToggleSwitch("sett_min_to_tray", { notifBox.left + 16.0f, ny, notifBox.right - 16.0f, ny + 24.0f },
                             s.minimizeToTray, "Minimize to the tray", [this]() {
                                 AppSettings ns = identity_.settings();
                                 ns.minimizeToTray = !ns.minimizeToTray;
                                 identity_.updateSettings(ns);
                             }, onWindowsShell() ? "Minimizing hides CppDesk in the notification area."
                                                 : "Minimizing hides CppDesk in the tray.");
            ny += 25.0f;
        }

        if (onWindowsShell()) {
            if (!systemServiceCacheValid_) {
                refreshSystemServiceCache();
            }
            bool isUriReg = cachedUriProtocolReg_;
            drawToggleSwitch("sett_reg_uri", { notifBox.left + 16.0f, ny, notifBox.right - 16.0f, ny + 24.0f },
                             isUriReg, "Open cppdesk:// links", [this, isUriReg]() {
                                 if (ShortcutManager::setUriProtocolRegistered(!isUriReg)) {
                                     cachedUriProtocolReg_ = !isUriReg;
                                     showToast(!isUriReg ? "Registered cppdesk:// URL protocol" : "Unregistered cppdesk:// URL protocol");
                                 } else {
                                     showToast("Failed to update cppdesk:// URL protocol", true);
                                 }
                                 refreshSystemServiceCache();
                             }, "Links like cppdesk://123456789 in a browser open here.");
        }

        cy = notifBox.bottom + 12.0f;
    }
    else if (settingsSection_ == SettingsSection::About) {
        drawText("About & Maintenance", { cx, cy, crx, cy + 24.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        cy += 25.0f;
        drawText("Version, updates and the data CppDesk keeps on this desk.",
                 { cx, cy, crx, cy + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        cy += 22.0f;

        // 1. Top Update Banner
        UiRect updateBanner = { cx, cy, crx, cy + 66.0f };
        drawCardShadow(updateBanner, 12.0f, alpha);
        drawCardSurface(updateBanner, 12.0f, alpha);

        float bPad = 16.0f;
        UiRect iconBadge = { updateBanner.left + bPad, updateBanner.top + 13.0f, updateBanner.left + bPad + 40.0f, updateBanner.top + 53.0f };
        ensureAppIconImage();
        if (appIconBitmap_.valid()) {
            drawCardShadow(iconBadge, 10.0f, 0.5f * alpha);
            ui::Rect dst = ui::Rect{iconBadge.left, iconBadge.top, iconBadge.right, iconBadge.bottom};
            canvas_->drawImage(appIconBitmap_, dst, alpha);
        } else {
            fillRoundRect(iconBadge, 10.0f, COL_PRIMARY_ACCENT);
            drawText("CD", iconBadge, ui::FontRole::Subheading, COL_TEXT_ON_ACCENT, ui::HAlign::Center);
        }

        float infoX = iconBadge.right + 14.0f;
        UiRect titleRect = { infoX, updateBanner.top + 12.0f, updateBanner.right - 300.0f, updateBanner.top + 34.0f };
        drawText("CppDesk v" + std::string(CPP_DESK_VERSION) +
                     (onWindowsShell() ? "  •  Fast, secure remote desktop for Windows" : "  •  Fast, secure remote desktop"),
                 titleRect, ui::FontRole::Subheading, COL_TEXT_PRIMARY, ui::HAlign::Leading);

        float dotX = infoX + 5.0f;
        float dotY = updateBanner.top + 45.0f;
        ui::Color statusDotCol = latestUpdateInfo_.updateRequired ? COL_DANGER : (isCheckingUpdates_ ? COL_WARNING : COL_SUCCESS);
        drawPulseDot(dotX, dotY, 3.8f, statusDotCol);

        UiRect statusTextRect = { dotX + 11.0f, updateBanner.top + 35.0f, updateBanner.right - 300.0f, updateBanner.top + 55.0f };
        ui::Color statusTxtCol = latestUpdateInfo_.updateRequired ? COL_DANGER : COL_TEXT_SECONDARY;
        drawText(updateStatusText_, statusTextRect, ui::FontRole::Small, statusTxtCol, ui::HAlign::Leading);

        float btnH = 34.0f;
        float btnY = updateBanner.top + (updateBanner.height() - btnH) * 0.5f;

        float chkW = 140.0f;
        UiRect chkBtn = { updateBanner.right - bPad - chkW, btnY, updateBanner.right - bPad, btnY + btnH };
        drawButton("sett_check_updates_top", chkBtn, isCheckingUpdates_ ? "Checking..." : "Check for updates",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT,
                   8.0f, [this]() {
                       triggerUpdateCheck(true);
                   }, ui::FontRole::Small);

        float relW = 110.0f;
        UiRect relBtn = { chkBtn.left - 8.0f - relW, btnY, chkBtn.left - 8.0f, btnY + btnH };
        drawButton("sett_view_release_top", relBtn, "Release notes",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
                   8.0f, [this]() {
                       shell_->openUrl("https://github.com/oocsng/cppdesk/releases/latest");
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        cy = updateBanner.bottom + 14.0f;

        // 2. About CppDesk Box
        UiRect aboutBox = { cx, cy, crx, cy + 58.0f };
        fillRoundRect(aboutBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(aboutBox, 12.0f, COL_BORDER);

        float aPad = 16.0f;
        drawText("About CppDesk",
                 { aboutBox.left + aPad, aboutBox.top + 8.0f, aboutBox.right - aPad, aboutBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        float aBtnW = 68.0f;
        float aBtnH = 26.0f;
        float aBtnRight = aboutBox.right - aPad;
        float aBtnY = aboutBox.top + 16.0f;

        UiRect licBtn = { aBtnRight - aBtnW, aBtnY, aBtnRight, aBtnY + aBtnH };
        drawButton("sett_about_license", licBtn, "License",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                       shell_->openUrl("https://github.com/oocsng/cppdesk/blob/main/LICENSE");
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        UiRect ghBtn = { licBtn.left - 8.0f - aBtnW, aBtnY, licBtn.left - 8.0f, aBtnY + aBtnH };
        drawButton("sett_about_github", ghBtn, "GitHub",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                       shell_->openUrl("https://github.com/oocsng/cppdesk");
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        UiRect aTextRect = { aboutBox.left + aPad, aboutBox.top + 28.0f, ghBtn.left - 12.0f, aboutBox.top + 48.0f };
        drawText("CppDesk v" + std::string(CPP_DESK_VERSION) + " • Free & Open Source",
                 aTextRect, ui::FontRole::Small, COL_TEXT_SECONDARY);

        cy = aboutBox.bottom + 14.0f;

        // 3. Data & Reset Actions
        UiRect maintBox = { cx, cy, crx, cy + 114.0f };
        fillRoundRect(maintBox, 12.0f, COL_BG_SUBTLE);
        strokeRoundRect(maintBox, 12.0f, COL_BORDER);

        drawText("Your data",
                 { maintBox.left + 16.0f, maintBox.top + 8.0f, maintBox.right - 16.0f, maintBox.top + 22.0f },
                 ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

        float mThirdW = (innerW - 32.0f - 16.0f) / 3.0f;
        // Received-files folder row: label, current path (tail kept when it is too long), Change button
        const float rowTop = maintBox.top + 28.0f;
        UiRect chgBtn = { maintBox.right - 16.0f - 68.0f, rowTop, maintBox.right - 16.0f, rowTop + 26.0f };
        const float pathLeft = maintBox.left + 16.0f + 140.0f;
        drawText("Received files folder",
                 { maintBox.left + 16.0f, rowTop + 6.0f, pathLeft, rowTop + 20.0f },
                 ui::FontRole::Small, COL_TEXT_SECONDARY);
        std::string recvShown = network_.fileTransferManager().receiveDirectory();
        const float recvMaxW = chgBtn.left - 8.0f - pathLeft;
        recvShown = keepTail(std::move(recvShown), recvMaxW);
        drawText(recvShown, { pathLeft, rowTop + 6.0f, chgBtn.left - 8.0f, rowTop + 20.0f },
                 ui::FontRole::Small, COL_TEXT_PRIMARY);
        drawButton("sett_recv_dir_change", chgBtn, "Change",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                       shell_->chooseFolder("Choose where received files go", [this](std::optional<std::string> path) {
                           if (!path) return;
                           AppSettings ns = identity_.settings();
                           ns.receiveDir = *path;
                           identity_.updateSettings(ns);
                           network_.applyReceiveDirectory();
                           showToast("Received files will go to " + std::filesystem::path(*path).filename().string());
                       });
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        float mBtnTop = maintBox.top + 64.0f;
        float mBtnBot = maintBox.top + 100.0f;

        UiRect openRecvBtn = { maintBox.left + 16.0f, mBtnTop, maintBox.left + 16.0f + mThirdW, mBtnBot };
        UiRect clearRecBtn = { openRecvBtn.right + 8.0f, mBtnTop, openRecvBtn.right + 8.0f + mThirdW, mBtnBot };
        UiRect resetBtn    = { clearRecBtn.right + 8.0f, mBtnTop, maintBox.right - 16.0f, mBtnBot };

        drawButton("sett_open_recv", openRecvBtn, "Received files",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                       network_.fileTransferManager().openReceiveDirectoryInExplorer();
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        drawButton("sett_clear_recents", clearRecBtn, "Clear history",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                       identity_.clearRecentSessions();
                       showToast("History cleared");
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

        drawButton("sett_reset_defaults", resetBtn, "Reset settings",
                   COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY, 8.0f, [this]() {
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
                       showToast("Settings restored to defaults");
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ON_ACCENT);

        cy = maintBox.bottom + 12.0f;
    }
    else if (settingsSection_ == SettingsSection::Glide) {
        drawGlideSettings(cx, crx, cy);
    }
    else if (settingsSection_ == SettingsSection::Profile) {
        drawSettingsProfile(cx, crx, cy);
    }

    // Clamp hit-test regions inside contentPane viewport
    for (size_t i = rightPaneClickStart; i < clickRegions_.size(); ++i) {
        clickRegions_[i].rect.top = std::max(clickRegions_[i].rect.top, contentPane.top);
        clickRegions_[i].rect.bottom = std::min(clickRegions_[i].rect.bottom, contentPane.bottom);
        if (clickRegions_[i].rect.bottom <= clickRegions_[i].rect.top) {
            clickRegions_[i].rect = { -10000.0f, -10000.0f, -10000.0f, -10000.0f };
        }
    }
    for (size_t i = rightPaneTooltipStart; i < activeTooltips_.size(); ++i) {
        activeTooltips_[i].rect.top = std::max(activeTooltips_[i].rect.top, contentPane.top);
        activeTooltips_[i].rect.bottom = std::min(activeTooltips_[i].rect.bottom, contentPane.bottom);
        if (activeTooltips_[i].rect.bottom <= activeTooltips_[i].rect.top) {
            activeTooltips_[i].rect = { -10000.0f, -10000.0f, -10000.0f, -10000.0f };
        }
    }

    canvas_->popClip();

    // Vertical Scrollbar for contentPane
    if (settingsMaxScroll_ > 0.5f) {
        UiRect trackRect = { contentPane.right + 3.0f, contentPane.top + 6.0f, contentPane.right + 9.0f, contentPane.bottom - 6.0f };
        float visRatio = std::clamp(contentPane.height() / sectionContentH, 0.12f, 1.0f);
        float thumbH = std::max(36.0f, trackRect.height() * visRatio);
        float scrollFrac = std::clamp(settingsScrollOffset_ / settingsMaxScroll_, 0.0f, 1.0f);
        float thumbTop = trackRect.top + (trackRect.height() - thumbH) * scrollFrac;
        UiRect thumbRect = { trackRect.left, thumbTop, trackRect.right, thumbTop + thumbH };

        settingsScrollTrackRect_ = trackRect;
        settingsScrollThumbRect_ = thumbRect;

        bool hoverTrack = trackRect.inflate(4.0f, 2.0f).contains(mouseX_, mouseY_);
        fillRoundRect(trackRect, 3.0f, withAlpha(COL_BORDER, (hoverTrack || draggingSettingsScrollbar_) ? 0.38f * alpha : 0.18f * alpha));

        ui::Color thumbCol = (draggingSettingsScrollbar_ || hoverTrack)
            ? withAlpha(COL_PRIMARY_ACCENT, 0.85f * alpha)
            : withAlpha(COL_TEXT_MUTED, 0.55f * alpha);
        fillRoundRect(thumbRect, 3.0f, thumbCol);
    } else {
        settingsScrollTrackRect_ = {};
        settingsScrollThumbRect_ = {};
    }

    // Floating Acrylic Dropdown: Microphone Selection
    if (settingsSection_ == SettingsSection::AudioVoice && audioInputMenuAnimT_ > 0.005f) {
        float inMenuAlpha = std::clamp(audioInputMenuAnimT_, 0.0f, 1.0f);
        if (showAudioInputMenu_) {
            clickRegions_.push_back(ClickRegion{ UiRect{ 0.0f, 0.0f, bounds.right, bounds.bottom }, "audio_in_menu_scrim", [this]() {
                showAudioInputMenu_ = false;
            }, false });
        }

        const auto& inDevs = cachedInputDevices_.empty()
            ? (cachedInputDevices_ = VoiceIntercom::enumerateInputDevices())
            : cachedInputDevices_;
        float itemH = 32.0f;
        float dropH = static_cast<float>(inDevs.size()) * itemH + 16.0f;
        float dropW = std::max(audioInputBtnRect_.width(), 280.0f);
        float dropLeft = audioInputBtnRect_.left;
        float dropRight = dropLeft + dropW;
        if (dropRight > bounds.right - 16.0f) {
            dropRight = bounds.right - 16.0f;
            dropLeft = std::max(bounds.left + 16.0f, dropRight - dropW);
        }

        float dropTop = audioInputBtnRect_.bottom + 4.0f;
        if (dropTop + dropH > bounds.bottom - 16.0f && audioInputBtnRect_.top - dropH - 4.0f >= bounds.top) {
            dropTop = audioInputBtnRect_.top - dropH - 4.0f;
        }
        UiRect baseDropRect = { dropLeft, dropTop, dropRight, dropTop + dropH };
        UiRect dropRect = UiPlatform::popoverRect(baseDropRect, audioInputMenuAnimT_, baseDropRect.centerX(), baseDropRect.top);

        if (showAudioInputMenu_) {
            clickRegions_.push_back(ClickRegion{ dropRect, "audio_in_menu_absorb", []() {}, false });
        }

        drawCardShadow(dropRect, 14.0f, 0.95f * inMenuAlpha);
        fillRoundRect(dropRect, 14.0f, withAlpha(COL_BG_CARD, 0.98f * inMenuAlpha));
        strokeRoundRect(dropRect, 14.0f, withAlpha(COL_BORDER, inMenuAlpha), 1.2f);

        float dy = dropRect.top + 8.0f;
        const AppSettings curSettings = identity_.settings();
        for (size_t i = 0; i < inDevs.size(); ++i) {
            const auto& dev = inDevs[i];
            bool isCur = (dev.id == curSettings.audioInputDeviceId);
            UiRect itemR = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
            std::string label = (isCur ? "✓  " : "    ") + dev.name;
            std::string btnId = "sett_drop_in_" + std::to_string(i) + "_" + std::to_string(dev.id);

            drawButton(btnId, itemR, label,
                       isCur ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                       isCur ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                       isCur ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                       6.0f, [this, dev]() {
                           AppSettings ns = identity_.settings();
                           ns.audioInputDeviceId = dev.id;
                           identity_.updateSettings(ns);
                           network_.setVoiceInputDevice(dev.id);
                           showAudioInputMenu_ = false;
                           showToast("Selected Microphone: " + dev.name);
                       }, ui::FontRole::Small, !isCur, COL_BORDER);
            dy += itemH;
        }
    }

    // Floating Acrylic Dropdown: Speaker Selection
    if (settingsSection_ == SettingsSection::AudioVoice && audioOutputMenuAnimT_ > 0.005f) {
        float outMenuAlpha = std::clamp(audioOutputMenuAnimT_, 0.0f, 1.0f);
        if (showAudioOutputMenu_) {
            clickRegions_.push_back(ClickRegion{ UiRect{ 0.0f, 0.0f, bounds.right, bounds.bottom }, "audio_out_menu_scrim", [this]() {
                showAudioOutputMenu_ = false;
            }, false });
        }

        const auto& outDevs = cachedOutputDevices_.empty()
            ? (cachedOutputDevices_ = VoiceIntercom::enumerateOutputDevices())
            : cachedOutputDevices_;
        float itemH = 32.0f;
        float dropH = static_cast<float>(outDevs.size()) * itemH + 16.0f;
        float dropW = std::max(audioOutputBtnRect_.width(), 280.0f);
        float dropLeft = audioOutputBtnRect_.left;
        float dropRight = dropLeft + dropW;
        if (dropRight > bounds.right - 16.0f) {
            dropRight = bounds.right - 16.0f;
            dropLeft = std::max(bounds.left + 16.0f, dropRight - dropW);
        }

        float dropTop = audioOutputBtnRect_.bottom + 4.0f;
        if (dropTop + dropH > bounds.bottom - 16.0f && audioOutputBtnRect_.top - dropH - 4.0f >= bounds.top) {
            dropTop = audioOutputBtnRect_.top - dropH - 4.0f;
        }
        UiRect baseDropRect = { dropLeft, dropTop, dropRight, dropTop + dropH };
        UiRect dropRect = UiPlatform::popoverRect(baseDropRect, audioOutputMenuAnimT_, baseDropRect.centerX(), baseDropRect.top);

        if (showAudioOutputMenu_) {
            clickRegions_.push_back(ClickRegion{ dropRect, "audio_out_menu_absorb", []() {}, false });
        }

        drawCardShadow(dropRect, 14.0f, 0.95f * outMenuAlpha);
        fillRoundRect(dropRect, 14.0f, withAlpha(COL_BG_CARD, 0.98f * outMenuAlpha));
        strokeRoundRect(dropRect, 14.0f, withAlpha(COL_BORDER, outMenuAlpha), 1.2f);

        float dy = dropRect.top + 8.0f;
        const AppSettings curSettings = identity_.settings();
        for (size_t i = 0; i < outDevs.size(); ++i) {
            const auto& dev = outDevs[i];
            bool isCur = (dev.id == curSettings.audioOutputDeviceId);
            UiRect itemR = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
            std::string label = (isCur ? "✓  " : "    ") + dev.name;
            std::string btnId = "sett_drop_out_" + std::to_string(i) + "_" + std::to_string(dev.id);

            drawButton(btnId, itemR, label,
                       isCur ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                       isCur ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                       isCur ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                       6.0f, [this, dev]() {
                           AppSettings ns = identity_.settings();
                           ns.audioOutputDeviceId = dev.id;
                           identity_.updateSettings(ns);
                           network_.setVoiceOutputDevice(dev.id);
                           showAudioOutputMenu_ = false;
                           showToast("Selected Speaker: " + dev.name);
                       }, ui::FontRole::Small, !isCur, COL_BORDER);
            dy += itemH;
        }
    }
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
        showFileDrawer_ = false;
    }, ui::FontRole::Small, false, ui::Color{0, 0, 0, 0}, COL_TEXT_ON_ACCENT);
    UiRect closeAnim = getWidgetAnimRect("drawer_close", closeBtn);
    float closeHover = std::clamp(widgetAnims_["drawer_close"].hoverT, 0.0f, 1.0f);
    drawIconClose(closeAnim.centerX(), closeAnim.centerY(), 4.2f,
                  lerpColor(COL_TEXT_SECONDARY, COL_TEXT_ON_ACCENT, closeHover), 1.6f);

    uint32_t unread = network_.unreadChatCount();

    // Header: a segmented control picks the group, underline tabs pick the page inside it
    struct DrawerTabDef { DrawerTab tab; int group; std::string id, label; std::function<void()> onClick; };
    const std::vector<DrawerTabDef> drawerTabs = {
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
        drawRailIcon(2, drop.centerX(), drop.top + 24.0f, COL_TEXT_SECONDARY);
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
                if (network_.pushLocalClipboardNow()) showToast("Clipboard synced");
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
            drawText("Files you send or receive show up here.", { x, y + 12.0f, rx, y + 32.0f },
                     ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);
        } else {
            for (size_t i = 0; i < items.size() && i < 16; ++i) {
                if (y + 52.0f > r.bottom - 14.0f) break;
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
                canvas_->drawLine(bx, by - 6.0f * dir, bx, by + 6.0f * dir, tone, 1.6f);
                canvas_->drawLine(bx - 4.5f, by + 1.5f * dir, bx, by + 6.0f * dir, tone, 1.6f);
                canvas_->drawLine(bx + 4.5f, by + 1.5f * dir, bx, by + 6.0f * dir, tone, 1.6f);

                const float textL = x + 42.0f, textR = rx - (it.status == TransferStatus::InProgress ? 66.0f : 0.0f);
                drawText(it.fileName, { textL, y + 2.0f, textR, y + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
                drawText(it.statusText, { textL, y + 20.0f, textR, y + 36.0f }, ui::FontRole::Small, failed ? COL_DANGER : COL_TEXT_SECONDARY);

                if (it.status == TransferStatus::InProgress) {
                    const uint32_t tid = it.transferId;
                    const SessionTarget from = it.session;
                    drawButton("xfer_cancel_" + std::to_string(tid), { rx - 60.0f, y + 4.0f, rx, y + 30.0f }, "Cancel",
                               ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_DANGER, 0.12f), COL_TEXT_SECONDARY, 6.0f, [this, tid, from]() {
                                   network_.cancelFileTransfer(tid, from);
                                   showToast("Transfer cancelled");
                               }, ui::FontRole::Small, false, COL_BORDER, COL_DANGER);
                }
                if (!done && !failed) {
                    const UiRect progBg = { textL, y + 40.0f, rx, y + 43.0f };
                    fillRoundRect(progBg, 1.5f, COL_BORDER);
                    const float fillW = progBg.width() * transferProgSmooth_[i];
                    if (fillW > 1.0f) fillRoundRect({ progBg.left, progBg.top, progBg.left + fillW, progBg.bottom }, 1.5f, tone);
                }
                fillRoundRect({ textL, y + 50.0f, rx, y + 51.0f }, 0.0f, COL_BORDER);
                y += 56.0f;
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
                drawText(sender, { bubble.left + 36.0f, bubble.top + 4.0f, bubble.right - 10.0f, bubble.top + 20.0f },
                         ui::FontRole::Small, m.fromLocal ? COL_PRIMARY_ACCENT : COL_TEXT_ACCENT);

                if (m.hasImage) {
                    UiRect imgBadge = { bubble.left + 10.0f, bubble.top + 20.0f, bubble.right - 10.0f, bubble.top + 56.0f };
                    fillRoundRect(imgBadge, 6.0f, rgba(0, 0, 0, 0.28f));
                    strokeRoundRect(imgBadge, 6.0f, COL_BORDER);
                    char imgInfo[128];
                    std::snprintf(imgInfo, sizeof(imgInfo), "[Image Attachment %ux%u - %zu KB]",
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
                           network_.sendChatImage(jpeg, w, h, chatInput_);
                           chatInput_.clear();
                           showToast("Sent image from clipboard");
                       } else {
                           showToast("No image in clipboard (copy image first)", true);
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
                       [this, cmd = q.cmd]() { network_.sendTerminalCommand(cmd); }, ui::FontRole::Small, true, COL_BORDER);
            chipX += cw + 6.0f;
        }
        drawButton("term_clear", { rx - 54.0f, y, rx, y + 28.0f }, "Clear", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 6.0f,
                   [this]() { network_.clearTerminalScrollback(); }, ui::FontRole::Small);
        y += 38.0f;

        UiRect termBox = { x, y, rx, r.bottom - 64.0f };
        fillRoundRect(termBox, 11.0f, rgba(30, 26, 23, 1.0f));   // espresso console in both themes
        strokeRoundRect(termBox, 11.0f, COL_BORDER);

        auto lines = network_.getTerminalScrollback();
        if (lines.empty()) {
            drawText("Run a command on the remote desk.",
                     { termBox.left + 14.0f, termBox.centerY() - 14.0f, termBox.right - 14.0f, termBox.centerY() + 14.0f },
                     ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);
        } else {
            float lineH = 18.0f;
            int maxVisible = std::max(1, static_cast<int>((termBox.height() - 16.0f) / lineH));
            int totalLines = static_cast<int>(lines.size());
            int maxOffset = std::max(0, totalLines - maxVisible);
            terminalScrollOffset_ = std::clamp(terminalScrollOffset_, 0.0f, static_cast<float>(maxOffset));
            int scroll = static_cast<int>(terminalScrollOffset_);
            size_t startIdx = static_cast<size_t>(std::max(0, totalLines - maxVisible - scroll));
            size_t endIdx = std::min(lines.size(), startIdx + static_cast<size_t>(maxVisible));
            float ly = termBox.top + 8.0f;

            for (size_t i = startIdx; i < endIdx; ++i) {
                UiRect lr = { termBox.left + 10.0f, ly, termBox.right - 10.0f, ly + lineH };
                ui::Color lineCol = (lines[i].rfind("> ", 0) == 0)
                    ? COL_PRIMARY_ACCENT
                    : rgba(232, 222, 208, 0.95f);
                drawText(lines[i], lr, ui::FontRole::Mono, lineCol, ui::HAlign::Leading);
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
        drawText("Live Hardware & Process Telemetry",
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

        drawText("HARDWARE SPECIFICATIONS",
                 { hwx, hwy, hwrx, hwy + 15.0f }, ui::FontRole::Small, COL_TEXT_ACCENT);
        hwy += 18.0f;

        // CPU & Cores
        std::string cpuText = (diag.cpuModel.empty() ? "x86_64 Processor" : diag.cpuModel);
        if (diag.cpuCores > 0) cpuText += " (" + std::to_string(diag.cpuCores) + " Cores)";
        drawText("CPU: " + cpuText, { hwx, hwy, hwrx, hwy + 16.0f }, ui::FontRole::Small, COL_TEXT_PRIMARY);
        hwy += 18.0f;

        // GPU Model
        std::string gpuText = (diag.gpuModel.empty() ? "Display Adapter" : diag.gpuModel);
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
        fillRoundRect(cpuBarBg, 3.0f, rgba(255, 255, 255, 0.08f));
        UiRect cpuBarFill = { mx, my + 17.0f, mx + mBarW * (cpu / 100.0f), my + 23.0f };
        ui::Color cpuCol = (cpu < 60.0f) ? COL_SUCCESS : (cpu < 85.0f) ? rgba(250, 173, 20, 1.0f) : COL_DANGER;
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
        fillRoundRect(ramBarBg, 3.0f, rgba(255, 255, 255, 0.08f));
        UiRect ramBarFill = { mx, my + 17.0f, mx + mBarW * (ramPct / 100.0f), my + 23.0f };
        ui::Color ramCol = (ramPct < 70.0f) ? COL_PRIMARY_ACCENT : (ramPct < 88.0f) ? rgba(250, 173, 20, 1.0f) : COL_DANGER;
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
        fillRoundRect(diskBarBg, 3.0f, rgba(255, 255, 255, 0.08f));
        UiRect diskBarFill = { mx, my + 17.0f, mx + mBarW * (diskPct / 100.0f), my + 23.0f };
        ui::Color diskCol = (diskPct < 75.0f) ? rgba(52, 199, 89, 1.0f) : (diskPct < 90.0f) ? rgba(250, 173, 20, 1.0f) : COL_DANGER;
        fillRoundRect(diskBarFill, 3.0f, diskCol);

        y = metricsBox.bottom + 14.0f;

        // 2. Process Manager Controls Bar
        UiRect procSearchField = { x, y, rx - 146.0f, y + 30.0f };
        drawTextField("field_proc_search", FocusedField::ProcessSearch, procSearchField,
                      processSearchQuery_, "Filter processes or PID...", false);

        UiRect runTaskBtn = { rx - 140.0f, y, rx - 42.0f, y + 30.0f };
        drawButton("btn_open_run_task", runTaskBtn, "+ Run Task",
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
                       showToast("Refreshing process telemetry...");
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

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
            std::string emptyMsg = diag.processes.empty() ? "Sampling host processes..." : "No matching processes found";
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
                           [this, targetPid, targetName]() {
                               network_.sendProcessKill(targetPid);
                               showToast("Terminating " + targetName + " (PID " + std::to_string(targetPid) + ")...");
                           }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ON_ACCENT);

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
                   }, ui::FontRole::Small, false, ui::Color{0, 0, 0, 0}, COL_DANGER);

        y += 40.0f;

        UiRect listBox = { x, y, rx, r.bottom - 16.0f };
        fillRoundRect(listBox, 11.0f, COL_BG_SUBTLE);
        strokeRoundRect(listBox, 11.0f, COL_BORDER);

        auto histItems = network_.clipboardManager().history().search(clipSearchQuery_);
        if (histItems.empty()) {
            drawText("Text you copy during a session shows up here.",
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
                uint32_t iid = item.id;
                UiRect copyBtn = { card.right - 82.0f, card.top + 6.0f, card.right - 36.0f, card.top + 26.0f };
                drawButton("clip_copy_" + std::to_string(iid), copyBtn, "Copy",
                           COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 5.0f, [this, iid]() {
                               if (network_.clipboardManager().history().copyItemToClipboard(iid)) {
                                   showToast("Copied to clipboard");
                               }
                           }, ui::FontRole::Small);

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
            { "btn_snip_info", "+ Host info", "host" }, { "btn_snip_sec", "+ Security", "security" }, { "btn_snip_time", "+ Timestamp", "timestamp" },
        };
        float snipX = x;
        for (const auto& sn : kSnips) {
            const float sw = canvas_->measureTextWidth(sn.label, ui::FontRole::Small) + 24.0f;
            drawButton(sn.id, { snipX, y, snipX + sw, y + 28.0f }, sn.label, COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
                       [this, kind = std::string(sn.kind)]() {
                           const auto s = network_.viewerStats();
                           scratchpadTextEdit_ += kind == "host"
                               ? ScratchpadManager::generateSnippet("host", static_cast<uint32_t>(s.remoteDeskId), s.remoteHostname)
                               : ScratchpadManager::generateSnippet(kind);
                           network_.sendScratchpadText(scratchpadTextEdit_);
                       }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
            snipX += sw + 6.0f;
        }
        y += 38.0f;

        // Status metadata bar
        uint64_t rev = network_.scratchpadManager().getRevision();
        uint32_t lastEd = network_.scratchpadManager().getLastEditor();
        std::string metaStr = "Revision " + std::to_string(rev);
        if (lastEd > 0) {
            metaStr += " \xC2\xB7 last edit by " + CryptoUtils::formatDeskId(lastEd);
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

        std::string displayText = scratchpadTextEdit_.empty() ? "Shared notes. Both desks see every edit as it happens." : scratchpadTextEdit_;
        ui::Color textCol = scratchpadTextEdit_.empty() ? COL_TEXT_MUTED : COL_TEXT_PRIMARY;
        drawText(displayText, { textBox.left + 8.0f, textBox.top + 8.0f, textBox.right - 8.0f, textBox.bottom - 8.0f },
                 ui::FontRole::Small, textCol, ui::HAlign::Leading, ui::VAlign::Top);

        // Clear button
        UiRect clrBtn = { rx - 70.0f, r.bottom - 40.0f, rx, r.bottom - 12.0f };
        drawButton("btn_scratch_clear", clrBtn, "Clear", ui::Color{ 0, 0, 0, 0 }, withAlpha(COL_DANGER, 0.12f), COL_TEXT_SECONDARY, 6.0f, [this]() {
            scratchpadTextEdit_.clear();
            network_.sendScratchpadText("");
        }, ui::FontRole::Small, false, ui::Color{0, 0, 0, 0}, COL_DANGER);
    }
}

void AppUi::drawSyncDrawer(const UiRect& contentRect) {
    float x = contentRect.left;
    float rx = contentRect.right;
    float y = contentRect.top;

    drawText("Keep a folder here and one on the remote desk the same.",
             { x, y, rx, y + 16.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    y += 22.0f;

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
               }, ui::FontRole::Small, true, COL_BORDER, COL_PRIMARY_ACCENT);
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
                         syncMirrorPurgeChoice_, "Remove files missing from the source", [this]() {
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
               }, ui::FontRole::Small, true, COL_BORDER, isRunning ? COL_TEXT_MUTED : COL_TEXT_ACCENT);

    if (isRunning) {
        drawButton("sync_btn_cancel", btnAction, "Cancel sync",
                   COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY, 7.5f, [this]() {
                       network_.cancelFolderSync();
                       showToast("Folder sync cancelled");
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ON_ACCENT);
    } else {
        drawButton("sync_btn_start", btnAction, "Start sync",
                   canStart ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, canStart ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_BG,
                   canStart ? COL_TEXT_ON_ACCENT : COL_TEXT_MUTED, 7.5f, [this, canStart]() {
                       if (!canStart) return;
                       if (!network_.startFolderSync(syncLocalPathEdit_, syncRemotePathEdit_,
                                                     syncSelectedMode_, syncMirrorPurgeChoice_)) {
                           showToast("Preview the changes again", true);
                       }
                   }, ui::FontRole::Small, !canStart, COL_BORDER, canStart ? COL_TEXT_ON_ACCENT : COL_TEXT_MUTED);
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
                             (status.state == SyncState::Failed) ? COL_DANGER :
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
                        badgeFg = COL_DANGER;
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
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.44f * alpha));

    const size_t modalClickStart = clickRegions_.size();
    if (req.active) {
        clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_incoming_scrim", []() {}, false });
    }

    // A host whose macOS permissions are off says so before it accepts: the other person would see nothing.
    const ui::HostPermissionCard permCard = hostPermissionsActive() ? hostPermissionCard() : ui::HostPermissionCard{};
    float mw = 440.0f;
    float mh = 276.0f + (permCard.approvalWarning.empty() ? 0.0f : 52.0f);
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardSurface(modal, 20.0f, alpha);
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
    drawText("Someone wants to connect", { mx + 56.0f, my, mrx, my + 28.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    my += 30.0f;

    const std::string callerId = CryptoUtils::formatDeskId(req.callerDeskId);
    const std::string callerLine = callerName.empty() ? "Desk " + callerId : callerName + " \xC2\xB7 " + callerId;
    drawText(callerLine, { mx + 56.0f, my, mrx, my + 24.0f }, ui::FontRole::Subheading, COL_TEXT_PRIMARY);
    my += 24.0f;

    drawText("They will see your screen. Choose what else they can do.",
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
               }, ui::FontRole::BodyBold, true, COL_BORDER, COL_TEXT_ON_ACCENT);

    UiRect acceptBtn = { rejectBtn.right + 12.0f, my, mrx, my + 42.0f };
    drawButton("modal_accept", acceptBtn, "Accept",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 9.5f, [this]() {
                   network_.respondToIncomingRequest(true, modalPermissions_);
                   showToast("Connection accepted");
               });

    if (!req.active) {
        clickRegions_.resize(modalClickStart);
    }

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawDynamicIslandToolbar(float width, float height) {
    if (floatingToolbarY_ <= -58.0f) return;

    auto stats = network_.viewerStats();
    float pillW = std::min(1330.0f, width - 24.0f);
    float pillH = 42.0f;
    float pillLeft = (width - pillW) * 0.5f;
    float pillRight = pillLeft + pillW;
    float pillTop = floatingToolbarY_;
    float pillBottom = pillTop + pillH;
    UiRect pillRect = { pillLeft, pillTop, pillRight, pillBottom };

    // Frosted card surface with shadow
    drawCardShadow(pillRect, 21.0f, 0.95f);
    fillRoundRect(pillRect, 21.0f, withAlpha(COL_BG_CARD, 0.96f));
    strokeRoundRect(pillRect, 21.0f, withAlpha(COL_BORDER_FOCUS, 0.35f), 1.2f);
    fillRoundRect({ pillRect.left + 24.0f, pillRect.top + 1.0f, pillRect.right - 24.0f, pillRect.top + 2.0f },
                  0.5f, rgba(255, 255, 255, 0.40f));

    // Left info: Pulse dot + Host title
    float curX = pillLeft + 16.0f;
    drawPulseDot(curX + 4.0f, pillRect.centerY(), 3.5f, COL_SUCCESS, 1.0f);
    curX += 16.0f;

    std::string peerTitle = stats.remoteHostname.empty()
        ? CryptoUtils::formatDeskId(stats.remoteDeskId)
        : profile::splitWireName(stats.remoteHostname).name;
    drawAvatar(curX + 9.0f, pillRect.centerY(), 9.0f, stats.remoteDeskId, peerTitle, 1.0f);
    drawText(peerTitle, { curX + 22.0f, pillTop, curX + 130.0f, pillBottom }, ui::FontRole::Small, COL_TEXT_PRIMARY);
    curX += 136.0f;

    // 1. Display Switcher
    std::string monLabel = (stats.activeMonitorIndex == -1) ? "All Disp ▾" : ("Disp " + std::to_string(stats.activeMonitorIndex + 1) + " ▾");
    UiRect monBtn = { curX, pillTop + 6.0f, curX + 78.0f, pillBottom - 6.0f };
    drawButton("island_mon_btn", monBtn, monLabel,
               showDisplayMenu_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               showDisplayMenu_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               showDisplayMenu_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   showDisplayMenu_ = !showDisplayMenu_;
                   showAdminMenu_ = false;
                   showQualityMenu_ = false;
                   showAudioVolumePopup_ = false;
               }, ui::FontRole::Small, true, COL_BORDER);
    curX = monBtn.right + 6.0f;

    // 2. Admin Actions Menu
    UiRect adminBtn = { curX, pillTop + 6.0f, curX + 74.0f, pillBottom - 6.0f };
    drawButton("island_admin_btn", adminBtn, "Admin ▾",
               showAdminMenu_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               showAdminMenu_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               showAdminMenu_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   showAdminMenu_ = !showAdminMenu_;
                   showDisplayMenu_ = false;
                   showQualityMenu_ = false;
                   showAudioVolumePopup_ = false;
               }, ui::FontRole::Small, true, COL_BORDER);
    curX = adminBtn.right + 6.0f;

    // 3. Quality & FPS Menu
    std::string qLabel = (stats.connectionProfile == ConnectionProfile::VeryHighBandwidth ? "V-High ▾" :
                         (stats.connectionProfile == ConnectionProfile::HighBandwidth ? "High ▾" :
                         (stats.connectionProfile == ConnectionProfile::BalancedBandwidth ? "Bal ▾" :
                         (stats.connectionProfile == ConnectionProfile::LowBandwidth ? "Low ▾" :
                         (stats.qualityPreset == QualityPreset::Ultra ? "Ultra ▾" :
                         (stats.qualityPreset == QualityPreset::Balanced ? "Bal ▾" : "Low ▾"))))));
    UiRect qualBtn = { curX, pillTop + 6.0f, curX + 72.0f, pillBottom - 6.0f };
    drawButton("island_qual_btn", qualBtn, qLabel,
               showQualityMenu_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               showQualityMenu_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               showQualityMenu_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   showQualityMenu_ = !showQualityMenu_;
                   showDisplayMenu_ = false;
                   showAdminMenu_ = false;
                   showAudioVolumePopup_ = false;
               }, ui::FontRole::Small, true, COL_BORDER);
    curX = qualBtn.right + 6.0f;

    // 4. Clipboard Sync Toggle
    bool clipOn = network_.isClipboardSyncEnabled();
    UiRect clipBtn = { curX, pillTop + 6.0f, curX + 76.0f, pillBottom - 6.0f };
    drawButton("island_clip_btn", clipBtn, clipOn ? "Clip: ON" : "Clip: OFF",
               clipOn ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               clipOn ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               clipOn ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               8.0f, [this, clipOn]() {
                   bool n = !clipOn;
                   network_.setClipboardSyncEnabled(n);
                   showToast(n ? "Clipboard Sync: Enabled" : "Clipboard Sync: Disabled");
               }, ui::FontRole::Small, !clipOn, COL_BORDER);
    curX = clipBtn.right + 6.0f;

    // Audio Mute / Volume Button
    bool islandAudioMuted = network_.isAudioMuted();
    int islandVol = network_.audioVolume();
    std::string islandAudioLabel = islandAudioMuted ? "Muted" : ("Vol: " + std::to_string(islandVol) + "%");
    UiRect islandAudioBtn = { curX, pillTop + 6.0f, curX + 76.0f, pillBottom - 6.0f };
    drawButton("island_audio_btn", islandAudioBtn, islandAudioLabel,
               islandAudioMuted ? COL_SEC_BTN_BG : COL_PRIMARY_ACCENT,
               islandAudioMuted ? COL_SEC_BTN_HV : COL_PRIMARY_ACCENT_HV,
               islandAudioMuted ? COL_TEXT_PRIMARY : COL_TEXT_ON_ACCENT,
               8.0f, [this]() {
                   showAudioVolumePopup_ = !showAudioVolumePopup_;
                   showDisplayMenu_ = false;
                   showAdminMenu_ = false;
                   showQualityMenu_ = false;
               }, ui::FontRole::Small, islandAudioMuted, COL_BORDER);
    curX = islandAudioBtn.right + 6.0f;

    // Port Forwarding Tunnels Button
    UiRect islandTunnelBtn = { curX, pillTop + 6.0f, curX + 70.0f, pillBottom - 6.0f };
    drawButton("island_tunnel_btn", islandTunnelBtn, "Tunnels",
               showPortForwardModal_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               showPortForwardModal_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               showPortForwardModal_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   showPortForwardModal_ = !showPortForwardModal_;
               }, ui::FontRole::Small, !showPortForwardModal_, COL_BORDER);
    curX = islandTunnelBtn.right + 6.0f;

    // Whiteboard Button
    UiRect islandWbBtn = { curX, pillTop + 6.0f, curX + 70.0f, pillBottom - 6.0f };
    drawButton("island_wb_btn", islandWbBtn, whiteboardActive_ ? "Board: ON" : "Board",
               whiteboardActive_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               whiteboardActive_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               whiteboardActive_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   whiteboardActive_ = !whiteboardActive_;
                   showToast(whiteboardActive_ ? "Whiteboard active" : "Whiteboard hidden");
               }, ui::FontRole::Small, !whiteboardActive_, COL_BORDER);
    curX = islandWbBtn.right + 6.0f;

    // 5. Chat Button
    uint32_t unreadChat = network_.unreadChatCount();
    bool islandChatOpen = (showFileDrawer_ && drawerTab_ == DrawerTab::LiveChat);
    std::string islandChatLabel = (unreadChat > 0) ? ("Chat (" + std::to_string(unreadChat) + ")") : "Chat";
    UiRect islandChatBtn = { curX, pillTop + 6.0f, curX + 72.0f, pillBottom - 6.0f };
    drawButton("island_chat_btn", islandChatBtn, islandChatLabel,
               (islandChatOpen || unreadChat > 0) ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               (islandChatOpen || unreadChat > 0) ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               (islandChatOpen || unreadChat > 0) ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               8.0f, [this, islandChatOpen]() {
                   if (islandChatOpen) {
                       showFileDrawer_ = false;
                   } else {
                       showFileDrawer_ = true;
                       drawerTab_ = DrawerTab::LiveChat;
                       network_.markChatRead();
                       focusedField_ = FocusedField::ChatInput;
                   }
               }, ui::FontRole::Small, !(islandChatOpen || unreadChat > 0), COL_BORDER,
               (islandChatOpen || unreadChat > 0) ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT);
    curX = islandChatBtn.right + 6.0f;

    // Task Manager Button
    bool islandDiagOpen = (showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics);
    UiRect islandTaskMgrBtn = { curX, pillTop + 6.0f, curX + 76.0f, pillBottom - 6.0f };
    drawButton("island_taskmgr_btn", islandTaskMgrBtn, "Task Mgr",
               islandDiagOpen ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               islandDiagOpen ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               islandDiagOpen ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               8.0f, [this, islandDiagOpen]() {
                   if (islandDiagOpen) {
                       network_.setDiagnosticsActive(false);
                       showFileDrawer_ = false;
                   } else {
                       showFileDrawer_ = true;
                       drawerTab_ = DrawerTab::Diagnostics;
                       network_.setDiagnosticsActive(true);
                   }
               }, ui::FontRole::Small, !islandDiagOpen, COL_BORDER,
               islandDiagOpen ? COL_TEXT_ON_ACCENT : COL_TEXT_ACCENT);
    curX = islandTaskMgrBtn.right + 6.0f;

    // Pin Exit (F11) and ? to the right edge so they never invert or collide on narrow/HiDPI screens
    const float rightReservedLeft = pillRight - 130.0f;
    const size_t islandMiddleClickStart = clickRegions_.size();
    canvas_->pushClip(ui::Rect{pillLeft, pillTop, std::max(pillLeft, rightReservedLeft - 4.0f), pillBottom});
    // HUD Toggle Button
    UiRect islandHudBtn = { curX, pillTop + 6.0f, curX + 58.0f, pillBottom - 6.0f };
    if (islandHudBtn.right <= rightReservedLeft - 4.0f) {
        drawButton("island_hud_btn", islandHudBtn, showPerformanceHud_ ? "HUD: ON" : "HUD",
                   showPerformanceHud_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   showPerformanceHud_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   showPerformanceHud_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   8.0f, [this]() {
                       showPerformanceHud_ = !showPerformanceHud_;
                       showToast(showPerformanceHud_ ? "Performance HUD: ON" : "Performance HUD: OFF");
                   }, ui::FontRole::Small, !showPerformanceHud_, COL_BORDER);
    }
    curX = islandHudBtn.right + 6.0f;

    // Rewind Button
    UiRect islandRewindBtn = { curX, pillTop + 6.0f, curX + 72.0f, pillBottom - 6.0f };
    if (islandRewindBtn.right <= rightReservedLeft - 4.0f) {
        drawButton("island_rewind_btn", islandRewindBtn, showRewindScrubber_ ? "Rewind: ON" : "Rewind",
                   showRewindScrubber_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   showRewindScrubber_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   showRewindScrubber_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   8.0f, [this]() {
                       showRewindScrubber_ = !showRewindScrubber_;
                       if (!showRewindScrubber_) {
                           rewindFrozen_ = false;
                           rewindOffsetMs_ = 0;
                           displayedFrameSeq_ = 0;
                           { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
                       }
                       showToast(showRewindScrubber_ ? "Rewind Scrubber Active" : "Snapped to Live");
                       shell_->invalidate();
                   }, ui::FontRole::Small, !showRewindScrubber_, COL_BORDER);
    }
    curX = islandRewindBtn.right + 6.0f;

    // Command Palette Button
    UiRect islandPaletteBtn = { curX, pillTop + 6.0f, curX + 68.0f, pillBottom - 6.0f };
    if (islandPaletteBtn.right <= rightReservedLeft - 4.0f) {
        drawButton("island_palette_btn", islandPaletteBtn, "Palette",
                   showOmnibarModal_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   showOmnibarModal_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   showOmnibarModal_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   8.0f, [this]() {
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
                   }, ui::FontRole::Small, !showOmnibarModal_, COL_BORDER);
    }
    curX = islandPaletteBtn.right + 6.0f;

    // 6. Pin Button
    UiRect pinBtn = { curX, pillTop + 6.0f, curX + 54.0f, pillBottom - 6.0f };
    if (pinBtn.right <= rightReservedLeft - 4.0f) {
        drawButton("island_pin_btn", pinBtn, floatingToolbarPinned_ ? "Pinned" : "Pin",
                   floatingToolbarPinned_ ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   floatingToolbarPinned_ ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   floatingToolbarPinned_ ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   8.0f, [this]() {
                       floatingToolbarPinned_ = !floatingToolbarPinned_;
                       showToast(floatingToolbarPinned_ ? "Toolbar Pinned" : "Toolbar Auto-hide");
                   }, ui::FontRole::Small, !floatingToolbarPinned_, COL_BORDER);
    }
    canvas_->popClip();
    (void)islandMiddleClickStart;

    // Fullscreen Exit Button (pinned left of "?")
    UiRect helpBtn = { pillRight - 40.0f, pillTop + 6.0f, pillRight - 10.0f, pillBottom - 6.0f };
    UiRect fsBtn = { std::max(pillLeft + 10.0f, helpBtn.left - 84.0f), pillTop + 6.0f, helpBtn.left - 6.0f, pillBottom - 6.0f };
    drawButton("island_fs_btn", fsBtn, "Exit (F11)",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   toggleFullscreen();
               }, ui::FontRole::Small, true, COL_BORDER);

    // Shortcuts Button "?" (Relocated to far right unobtrusive corner)
    drawButton("island_help_btn", helpBtn, "?",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   toggleShortcutsModal();
               }, ui::FontRole::BodyBold, true, COL_BORDER);

    // Dropdown 1: Display Switcher Menu
    if (displayMenuAnimT_ > 0.005f) {
        float menuAlpha = std::clamp(displayMenuAnimT_, 0.0f, 1.0f);
        float itemH = 32.0f;
        int count = stats.monitors.empty() ? 1 : (static_cast<int>(stats.monitors.size()) + (stats.monitors.size() > 1 ? 1 : 0));
        float bottomAddH = 58.0f;
        float dropH = count * itemH + 16.0f + bottomAddH;
        float dropW = 280.0f;
        UiRect baseDropRect = { monBtn.left - 30.0f, pillBottom + 6.0f, monBtn.left - 30.0f + dropW, pillBottom + 6.0f + dropH };
        UiRect dropRect = UiPlatform::popoverRect(baseDropRect, displayMenuAnimT_, baseDropRect.centerX(), baseDropRect.top);
        drawCardShadow(dropRect, 14.0f, 0.95f * menuAlpha);
        fillRoundRect(dropRect, 14.0f, withAlpha(COL_BG_CARD, 0.98f * menuAlpha));
        strokeRoundRect(dropRect, 14.0f, withAlpha(COL_BORDER, menuAlpha), 1.2f);

        float dy = dropRect.top + 8.0f;
        if (stats.monitors.empty()) {
            UiRect itemR = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
            drawButton("drop_mon_0", itemR, "Primary Display (Default)",
                       COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 6.0f,
                       [this]() { showDisplayMenu_ = false; }, ui::FontRole::Small);
            dy += itemH;
        } else {
            if (stats.monitors.size() > 1) {
                bool isAll = (stats.activeMonitorIndex == -1);
                UiRect allItemR = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
                drawButton("drop_mon_all", allItemR, "All Displays (Grid View)",
                           isAll ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                           isAll ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                           isAll ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                           6.0f, [this]() {
                               network_.selectRemoteMonitor(-1);
                               showDisplayMenu_ = false;
                               showToast("Switched to All Displays (Grid View)");
                           }, ui::FontRole::Small, !isAll, COL_BORDER);
                dy += itemH;
            }
            for (size_t i = 0; i < stats.monitors.size(); ++i) {
                const auto& m = stats.monitors[i];
                bool isCur = (m.index == stats.activeMonitorIndex);
                bool isVirt = (m.isVirtual || m.name.find("[Virtual]") != std::string::npos);
                UiRect itemR = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
                std::string btnId = "drop_mon_" + std::to_string(i);

                if (isVirt) {
                    float closeW = 26.0f;
                    UiRect btnR = { itemR.left, itemR.top, itemR.right - closeW - 4.0f, itemR.bottom };
                    UiRect closeR = { itemR.right - closeW, itemR.top, itemR.right, itemR.bottom };
                    std::string label = m.name.empty()
                        ? ("Display " + std::to_string(m.index + 1) + " [Virtual]")
                        : m.name;

                    drawButton(btnId, btnR, label,
                               isCur ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                               isCur ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                               isCur ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                               6.0f, [this, m]() {
                                   network_.selectRemoteMonitor(m.index);
                                   showDisplayMenu_ = false;
                                   showToast("Switched to " + m.name);
                               }, ui::FontRole::Small, !isCur, COL_BORDER);

                    drawButton("drop_mon_del_" + std::to_string(i), closeR, "X",
                               COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY,
                               6.0f, [this, m]() {
                                   network_.requestDestroyVirtualDisplay(m.virtualId);
                                   showToast("Removing virtual display...");
                               }, ui::FontRole::Small, true, COL_BORDER);
                } else {
                    std::string label = m.name.empty() ? ("Display " + std::to_string(m.index + 1)) : m.name;
                    drawButton(btnId, itemR, label,
                               isCur ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                               isCur ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                               isCur ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                               6.0f, [this, m]() {
                                   network_.selectRemoteMonitor(m.index);
                                   showDisplayMenu_ = false;
                                   showToast("Switched to Display " + std::to_string(m.index + 1));
                               }, ui::FontRole::Small, !isCur, COL_BORDER);
                }
                dy += itemH;
            }
        }

        // Section: + Add Virtual Display
        dy += 4.0f;
        UiRect addTitleR = { dropRect.left + 10.0f, dy, dropRect.right - 10.0f, dy + 18.0f };
        drawText("+ Add Virtual Display", addTitleR, ui::FontRole::Small, withAlpha(COL_TEXT_SECONDARY, menuAlpha));
        dy += 20.0f;

        float chipSpacing = 4.0f;
        float totalChipW = (dropRect.right - 8.0f) - (dropRect.left + 8.0f);
        float chipW = (totalChipW - 3.0f * chipSpacing) / 4.0f;
        float chipH = 24.0f;

        // Chip 1: 1080p
        UiRect chip1R = { dropRect.left + 8.0f, dy, dropRect.left + 8.0f + chipW, dy + chipH };
        drawButton("chip_res_1080p", chip1R, "1080p",
                   COL_SEC_BTN_BG, COL_PRIMARY_ACCENT, COL_TEXT_PRIMARY,
                   5.0f, [this]() {
                       network_.requestCreateVirtualDisplay(1920, 1080, 60);
                       showToast("Creating virtual display (1920x1080)...");
                       showDisplayMenu_ = false;
                    }, ui::FontRole::Small, true, COL_BORDER);

        // Chip 2: 1440p
        UiRect chip2R = { chip1R.right + chipSpacing, dy, chip1R.right + chipSpacing + chipW, dy + chipH };
        drawButton("chip_res_1440p", chip2R, "1440p",
                   COL_SEC_BTN_BG, COL_PRIMARY_ACCENT, COL_TEXT_PRIMARY,
                   5.0f, [this]() {
                       network_.requestCreateVirtualDisplay(2560, 1440, 60);
                       showToast("Creating virtual display (2560x1440)...");
                       showDisplayMenu_ = false;
                   }, ui::FontRole::Small, true, COL_BORDER);

        // Chip 3: 4K
        UiRect chip3R = { chip2R.right + chipSpacing, dy, chip2R.right + chipSpacing + chipW, dy + chipH };
        drawButton("chip_res_4k", chip3R, "4K",
                   COL_SEC_BTN_BG, COL_PRIMARY_ACCENT, COL_TEXT_PRIMARY,
                   5.0f, [this]() {
                       network_.requestCreateVirtualDisplay(3840, 2160, 60);
                       showToast("Creating virtual display (3840x2160)...");
                       showDisplayMenu_ = false;
                   }, ui::FontRole::Small, true, COL_BORDER);

        // Chip 4: Fit Window
        UiRect chip4R = { chip3R.right + chipSpacing, dy, dropRect.right - 8.0f, dy + chipH };
        drawButton("chip_res_fit", chip4R, "Fit",
                   COL_SEC_BTN_BG, COL_PRIMARY_ACCENT, COL_TEXT_PRIMARY,
                   5.0f, [this, width, height]() {
                       uint32_t fitW = static_cast<uint32_t>(std::max(800.0f, width));
                       uint32_t fitH = static_cast<uint32_t>(std::max(600.0f, height));
                       network_.requestCreateVirtualDisplay(fitW, fitH, 60);
                       showToast("Creating virtual display (" + std::to_string(fitW) + "x" + std::to_string(fitH) + ")...");
                       showDisplayMenu_ = false;
                   }, ui::FontRole::Small, true, COL_BORDER);
    }

    // Dropdown 2: Admin Actions Menu
    if (adminMenuAnimT_ > 0.005f) {
        float menuAlpha = std::clamp(adminMenuAnimT_, 0.0f, 1.0f);
        float itemH = 32.0f;
        float dropH = 4 * itemH + 16.0f;
        UiRect baseDropRect = { adminBtn.left - 20.0f, pillBottom + 6.0f, adminBtn.left + 210.0f, pillBottom + 6.0f + dropH };
        UiRect dropRect = UiPlatform::popoverRect(baseDropRect, adminMenuAnimT_, baseDropRect.centerX(), baseDropRect.top);
        drawCardShadow(dropRect, 14.0f, 0.95f * menuAlpha);
        fillRoundRect(dropRect, 14.0f, withAlpha(COL_BG_CARD, 0.98f * menuAlpha));
        strokeRoundRect(dropRect, 14.0f, withAlpha(COL_BORDER, menuAlpha), 1.2f);

        float dy = dropRect.top + 8.0f;
        UiRect r1 = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
        drawButton("drop_adm_lock", r1, "Lock Workstation",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                       network_.sendSystemAction(SystemActionType::LockWorkstation);
                       showAdminMenu_ = false;
                       showToast("Remote Workstation Locked");
                   }, ui::FontRole::Small, true, COL_BORDER);
        dy += itemH;

        UiRect r2 = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
        drawButton("drop_adm_desktop", r2, "Show Desktop",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                       network_.sendSystemAction(SystemActionType::ShowDesktop);
                       showAdminMenu_ = false;
                       showToast("Remote Show Desktop");
                   }, ui::FontRole::Small, true, COL_BORDER);
        dy += itemH;

        UiRect r3 = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
        drawButton("drop_adm_sas", r3, "Task Manager (Ctrl+Alt+Del)",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this]() {
                       network_.sendSystemAction(SystemActionType::SendCtrlAltDel);
                       showAdminMenu_ = false;
                       showToast("Sent Ctrl+Alt+Del to remote PC");
                   }, ui::FontRole::Small, true, COL_BORDER);
        dy += itemH;

        // No "Reboot & Reconnect" here: nothing restarts CppDesk after the reboot (no service, no autostart),
        // so the host would stay unreachable.
        UiRect r5 = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 28.0f };
        drawButton("drop_adm_reboot", r5, "Emergency Reboot...",
                   COL_DANGER, COL_DANGER_HV, COL_TEXT_ON_ACCENT, 6.0f, [this]() {
                       showAdminMenu_ = false;
                       rebootIsEmergency_ = true;
                       showRebootConfirmModal_ = true;
                   }, ui::FontRole::Small);
    }

    // Dropdown 3: Quality & FPS Menu
    if (qualityMenuAnimT_ > 0.005f) {
        float menuAlpha = std::clamp(qualityMenuAnimT_, 0.0f, 1.0f);
        float itemH = 30.0f;
        float dropH = 8 * itemH + 20.0f;
        UiRect baseDropRect = { qualBtn.left - 40.0f, pillBottom + 6.0f, qualBtn.left + 220.0f, pillBottom + 6.0f + dropH };
        UiRect dropRect = UiPlatform::popoverRect(baseDropRect, qualityMenuAnimT_, baseDropRect.centerX(), baseDropRect.top);
        drawCardShadow(dropRect, 14.0f, 0.95f * menuAlpha);
        fillRoundRect(dropRect, 14.0f, withAlpha(COL_BG_CARD, 0.98f * menuAlpha));
        strokeRoundRect(dropRect, 14.0f, withAlpha(COL_BORDER, menuAlpha), 1.2f);

        float dy = dropRect.top + 8.0f;
        auto addQualItem = [&](const std::string& id, const std::string& label, ConnectionProfile prof) {
            bool isCur = (stats.connectionProfile == prof);
            UiRect ir = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 26.0f };
            drawButton(id, ir, label,
                       isCur ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                       isCur ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                       isCur ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                       6.0f, [this, prof]() {
                           network_.applyConnectionProfile(prof);
                           AppSettings ns = identity_.settings();
                           ns.connectionProfile = prof;
                           QualityPreset qp; uint8_t fps; bool adap;
                           getProfileSettings(prof, qp, fps, adap);
                           ns.defaultQuality = qp;
                           ns.targetFps = fps;
                           ns.adaptiveFps = adap;
                           identity_.updateSettings(ns);
                           showQualityMenu_ = false;
                           showToast(std::string("Applied ") + connectionProfileName(prof) + " Profile");
                       }, ui::FontRole::Small, !isCur, COL_BORDER);
            dy += itemH;
        };

        addQualItem("drop_q_ultra", "Very High (60 FPS)", ConnectionProfile::VeryHighBandwidth);
        addQualItem("drop_q_high", "High Bandwidth (45 FPS)", ConnectionProfile::HighBandwidth);
        addQualItem("drop_q_bal", "Balanced (30 FPS)", ConnectionProfile::BalancedBandwidth);
        addQualItem("drop_q_low", "Low Bandwidth (15 FPS)", ConnectionProfile::LowBandwidth);

        fillRoundRect({ dropRect.left + 12.0f, dy + 1.0f, dropRect.right - 12.0f, dy + 2.0f }, 0.5f, withAlpha(COL_BORDER, menuAlpha));
        dy += 6.0f;

        auto addFpsItem = [&](const std::string& id, const std::string& label, uint8_t fps) {
            bool isCur = (stats.targetFps == fps);
            UiRect ir = { dropRect.left + 8.0f, dy, dropRect.right - 8.0f, dy + 26.0f };
            drawButton(id, ir, label,
                       isCur ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                       isCur ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                       isCur ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                       6.0f, [this, stats, fps]() {
                           network_.updateQualitySettings(stats.qualityPreset, fps, stats.adaptiveFps);
                           AppSettings ns = identity_.settings();
                           ns.targetFps = fps;
                           identity_.updateSettings(ns);
                           showQualityMenu_ = false;
                           showToast("FPS Target: " + std::to_string(fps));
                       }, ui::FontRole::Small, !isCur, COL_BORDER);
            dy += itemH;
        };

        addFpsItem("drop_fps_60", "FPS Cap: 60 FPS", 60);
        addFpsItem("drop_fps_45", "FPS Cap: 45 FPS", 45);
        addFpsItem("drop_fps_30", "FPS Cap: 30 FPS", 30);
        addFpsItem("drop_fps_15", "FPS Cap: 15 FPS", 15);
    }

    if (audioPopAnimT_ > 0.005f) {
        drawAudioVolumePopup(islandAudioBtn.centerX(), pillBottom + 6.0f);
    }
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

    // Dynamic Island Pill sizing and position
    float pillW = 380.0f;
    float pillH = 38.0f;
    float pillLeft = (width - pillW) * 0.5f;
    float pillRight = pillLeft + pillW;
    float pillTop = isFullscreen_ ? (floatingToolbarY_ > 0.0f ? floatingToolbarY_ + 48.0f : 16.0f) : 66.0f;
    float pillBottom = pillTop + pillH;
    UiRect pillRect = { pillLeft, pillTop, pillRight, pillBottom };

    // Obsidian card background (#0B0D13) with glass styling
    drawCardShadow(pillRect, 19.0f, 0.90f);
    fillRoundRect(pillRect, 19.0f, rgba(11, 13, 19, 0.94f));
    strokeRoundRect(pillRect, 19.0f, withAlpha(COL_BORDER_FOCUS, 0.35f), 1.0f);

    // Accent progress fill bar under the surface (Windows Fluent Blue #0078D6)
    if (progress > 0.005f) {
        float barW = (pillW - 8.0f) * std::clamp(progress, 0.0f, 1.0f);
        UiRect barRect = { pillLeft + 4.0f, pillBottom - 4.0f, pillLeft + 4.0f + barW, pillBottom - 2.0f };
        fillRoundRect(barRect, 1.0f, COL_PRIMARY_ACCENT);
    }

    // Pulse dot
    drawPulseDot(pillLeft + 16.0f, pillRect.centerY(), 3.5f, COL_PRIMARY_ACCENT, 1.0f);

    // Label formatting: e.g. "Setup.iso • 78% • 24.6 MB/s"
    char buf[128];
    if (fname.size() > 18) {
        fname = fname.substr(0, 15) + "...";
    }
    if (speedMBs > 0.05f) {
        std::snprintf(buf, sizeof(buf), "%s • %d%% • %.1f MB/s", fname.c_str(), pct, speedMBs);
    } else {
        std::snprintf(buf, sizeof(buf), "%s • %d%%", fname.c_str(), pct);
    }
    UiRect textRect = { pillLeft + 28.0f, pillTop, pillRight - 38.0f, pillBottom };
    drawText(buf, textRect, ui::FontRole::Small, COL_TEXT_PRIMARY, ui::HAlign::Leading);

    // Interactive Cancel Button "✕"
    UiRect cancelBtn = { pillRight - 32.0f, pillTop + 6.0f, pillRight - 8.0f, pillBottom - 6.0f };
    drawButton("island_clip_cancel_btn", cancelBtn, "✕",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
               8.0f, [this]() {
                   network_.clipboardFileTransferManager().cancelActiveTransfer();
                   showToast("Clipboard transfer cancelled");
               }, ui::FontRole::Small, true, COL_BORDER);
}

void AppUi::drawShortcutsModal(float width, float height, float modalProgress) {
    if (modalProgress <= 0.005f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.55f * alpha));

    // Clicking scrim closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_sc_scrim", [this]() {
        showShortcutsModal_ = false;
    }, false });

    float mw = 560.0f;
    float mh = 500.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_sc_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardSurface(modal, 20.0f, alpha);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 24.0f;

    drawText("Keyboard shortcuts", { mx, my, mrx - 40.0f, my + 28.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 28.0f, my, mrx, my + 28.0f };
    drawButton("modal_sc_close", closeBtn, "×",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
               [this]() { showShortcutsModal_ = false; }, ui::FontRole::Heading);
    my += 38.0f;

    drawText("Work faster in a session.",
             { mx, my, mrx, my + 20.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 26.0f;

    struct ShortcutRow {
        std::string key;
        std::string desc;
    };
    std::vector<ShortcutRow> rows = {
        { "F11", "Toggle Borderless Fullscreen Mode" },
        { "F1  or  ?", "Open / Close this Shortcuts Cheat Sheet" },
        { "F8", "Toggle Remote Input Control (View-Only vs Control)" },
        { "Ctrl + Alt + [1-9]", "Switch Remote Display Monitor instantly" },
        { "Ctrl + Alt + 0", "Switch to All Displays (Grid View)" },
        { "Ctrl + Alt + L", "Lock Remote Workstation" },
        { "Ctrl + Alt + D", "Show Desktop (Minimize all remote windows)" },
        { "Ctrl + Alt + Del", "Open Task Manager / Lock Screen" },
        { "Ctrl + Shift + O", "Toggle Real-Time Performance & Diagnostics HUD" },
        { "Ctrl + Shift + M", "Toggle Remote Audio Mute / Unmute" },
        { "Esc", "Dismiss open menus, modals, or exit fullscreen" }
    };

    float rowH = 30.0f;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        UiRect badgeRect = { mx, my, mx + 160.0f, my + 24.0f };
        fillRoundRect(badgeRect, 6.0f, COL_BG_SUBTLE);
        strokeRoundRect(badgeRect, 6.0f, COL_BORDER, 1.0f);
        drawText(r.key, badgeRect, ui::FontRole::Mono, COL_TEXT_ACCENT, ui::HAlign::Center);

        UiRect descRect = { mx + 172.0f, my, mrx, my + 24.0f };
        drawText(r.desc, descRect, ui::FontRole::Body, COL_TEXT_PRIMARY, ui::HAlign::Leading);

        my += rowH;
    }

    my += 8.0f;
    drawText("In full screen, move the pointer to the top edge to show the session bar.",
             { mx, my, mrx, my + 20.0f }, ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Center);

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawPortForwardModal(float width, float height, float modalProgress) {
    if (!showPortForwardModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.52f * alpha));

    // Clicking scrim closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_pf_scrim", [this]() {
        showPortForwardModal_ = false;
    }, false });

    float mw = 620.0f;
    float mh = 510.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_pf_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardSurface(modal, 20.0f, alpha);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    drawText("Port forwarding", { mx, my, mrx - 40.0f, my + 28.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 28.0f, my, mrx, my + 28.0f };
    drawButton("modal_pf_close", closeBtn, "×",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
               [this]() { showPortForwardModal_ = false; }, ui::FontRole::Heading);
    my += 34.0f;

    drawText("Reach a service on the remote desk through a port on this one.",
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
        forwardDescEdit_ = "RDP Remote Desktop";
    }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

    drawButton("pre_ssh", p2, "SSH (2222->22)", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.5f, [this]() {
        forwardLocalPortEdit_ = "2222";
        forwardTargetPortEdit_ = "22";
        forwardDescEdit_ = "SSH Terminal";
    }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

    drawButton("pre_web", p3, "Web (8080->80)", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.5f, [this]() {
        forwardLocalPortEdit_ = "8080";
        forwardTargetPortEdit_ = "80";
        forwardDescEdit_ = "Web Server";
    }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

    drawButton("pre_vnc", p4, "VNC (5901->5900)", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.5f, [this]() {
        forwardLocalPortEdit_ = "5901";
        forwardTargetPortEdit_ = "5900";
        forwardDescEdit_ = "VNC Server";
    }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

    my += 36.0f;

    // Add Rule Inputs Row
    drawText("New rule", { mx, my, mrx, my + 16.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    my += 20.0f;

    float fLocalW = 100.0f;
    float fTargetW = 100.0f;
    float fAddW = 76.0f;
    float fDescW = mrx - mx - fLocalW - fTargetW - fAddW - 24.0f;

    UiRect rLocal = { mx, my, mx + fLocalW, my + 32.0f };
    drawTextField("field_fwd_local", FocusedField::ForwardLocal, rLocal, forwardLocalPortEdit_, "Port here", false);

    UiRect rTarget = { rLocal.right + 8.0f, my, rLocal.right + 8.0f + fTargetW, my + 32.0f };
    drawTextField("field_fwd_target", FocusedField::ForwardTarget, rTarget, forwardTargetPortEdit_, "Port there", false);

    UiRect rDesc = { rTarget.right + 8.0f, my, rTarget.right + 8.0f + fDescW, my + 32.0f };
    drawTextField("field_fwd_desc", FocusedField::ForwardDesc, rDesc, forwardDescEdit_, "Description (optional)", false);

    UiRect rAdd = { rDesc.right + 8.0f, my, mrx, my + 32.0f };
    drawButton("btn_add_fwd_rule", rAdd, "Add", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.5f, [this]() {
        try {
            int lp = std::stoi(forwardLocalPortEdit_);
            int tp = std::stoi(forwardTargetPortEdit_);
            if (lp > 0 && lp <= 65535 && tp > 0 && tp <= 65535) {
                network_.addPortForwardRule(static_cast<uint16_t>(lp), static_cast<uint16_t>(tp), forwardDescEdit_, true);
                showToast("Tunnel rule added: " + std::to_string(lp) + " -> " + std::to_string(tp));
            } else {
                showToast("Ports must be between 1 and 65535", true);
            }
        } catch (...) {
            showToast("Invalid port number", true);
        }
    }, ui::FontRole::Small);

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

            drawPulseDot(cardR.left + 14.0f, cardR.centerY(), 3.5f, r.active ? COL_SUCCESS : COL_TEXT_MUTED);

            std::string routeStr = "127.0.0.1:" + std::to_string(r.localPort) + "  ➔  Remote :" + std::to_string(r.targetPort);
            drawText(routeStr, { cardR.left + 26.0f, cardR.top + 4.0f, cardR.right - 140.0f, cardR.top + 22.0f },
                     ui::FontRole::BodyBold, COL_TEXT_PRIMARY);

            std::string sub = r.description.empty() ? "TCP Proxy" : r.description;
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
                       }, ui::FontRole::Small, isAct, COL_BORDER);

            UiRect delBtn = { cardR.right - 60.0f, cardR.top + 7.0f, cardR.right - 8.0f, cardR.bottom - 7.0f };
            drawButton("rule_del_" + std::to_string(rid), delBtn, "Remove",
                       COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_SECONDARY,
                       6.0f, [this, rid]() {
                           network_.removePortForwardRule(rid);
                           showToast("Rule removed");
                       }, ui::FontRole::Small, false, ui::Color{0, 0, 0, 0}, COL_TEXT_ON_ACCENT);

            rTop += itemH;
        }
    }

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawAddressBookModal(float width, float height, float modalProgress) {
    if (!showAddressBookEditModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.52f * alpha));

    // Clicking scrim closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_ab_scrim", [this]() {
        showAddressBookEditModal_ = false;
    }, false });

    float mw = 480.0f;
    float mh = 330.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_ab_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardSurface(modal, 20.0f, alpha);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    drawText("Edit desk", { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 28.0f, my, mrx, my + 28.0f };
    drawButton("modal_ab_close", closeBtn, "×",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
               [this]() { showAddressBookEditModal_ = false; }, ui::FontRole::Heading);
    my += 34.0f;

    std::string idText = "Desk " + CryptoUtils::formatDeskId(editingDeskId_);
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
                  editNotesInput_, "Anything worth remembering", false);
    my += 48.0f;

    // Action Buttons
    const float btnW = 100.0f;
    UiRect cancelBtn = { mrx - btnW * 2.0f - 10.0f, my, mrx - btnW - 10.0f, my + 36.0f };
    drawButton("modal_ab_cancel", cancelBtn, "Cancel",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   showAddressBookEditModal_ = false;
               }, ui::FontRole::Small, true, COL_BORDER);

    UiRect saveBtn = { mrx - btnW, my, mrx, my + 36.0f };
    drawButton("modal_ab_save", saveBtn, "Save",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                   identity_.updateRecentSessionMetadata(editingDeskId_, editAliasInput_, editTagInput_, editNotesInput_);
                   showAddressBookEditModal_ = false;
                   showToast("Desk saved");
               }, ui::FontRole::Small);

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawPairOfferModal(float width, float height, float modalProgress) {
    if (!showPairOfferModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.52f * alpha));

    // The scrim swallows clicks but does not dismiss: closing is an explicit "Not now"
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_pair_scrim", []() {}, false });

    float mw = 440.0f;
    float mh = 190.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_pair_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, modal.centerX(), modal.centerY()));

    drawCardSurface(modal, 20.0f, alpha);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    drawText("Pair with this desk?", { mx, my, mrx, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    my += 38.0f;

    // Body text does not wrap, so a long line was cut off at "no passw"; the tooltip format wraps.
    const std::string offerText = "Next time you connect to " + pairOfferName_ + ", you'll go straight in, with no password.";
    const float offerH = canvas_->measureTextBlock(offerText, ui::FontRole::Tooltip, mrx - mx).y;
    drawText(offerText, { mx, my, mrx, my + offerH }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
    my += 66.0f;

    float btnW = (mrx - mx - 12.0f) * 0.5f;
    UiRect notNowBtn = { mx, my, mx + btnW, my + 36.0f };
    drawButton("pair_not_now", notNowBtn, "Not now",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   showPairOfferModal_ = false;
               }, ui::FontRole::Small, true, COL_BORDER);

    UiRect pairBtn = { notNowBtn.right + 12.0f, my, mrx, my + 36.0f };
    drawButton("pair_yes", pairBtn, "Pair",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                   network_.requestPairing();
                   showPairOfferModal_ = false;
               }, ui::FontRole::Small);

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawLinkConnectModal(float width, float height, float modalProgress) {
    if (!showLinkConnectModal_ && modalProgress <= 0.01f) return;
    if (linkConnectShownMs_ == 0) linkConnectShownMs_ = shell_->nowMs();

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.52f * alpha));

    // The scrim swallows clicks but does not dismiss: closing is an explicit "Cancel"
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_link_scrim", []() {}, false });

    float mw = 440.0f;
    float mh = 190.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, modal.centerX(), modal.centerY()));

    drawCardSurface(modal, 20.0f, alpha);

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
               }, ui::FontRole::Small, true, COL_BORDER);

    UiRect connectBtn = { cancelBtn.right + 12.0f, my, mrx, my + 36.0f };
    drawButton("link_connect_yes", connectBtn, "Connect to desk",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                   if (!showLinkConnectModal_) return;   // still fading out after an answer
                   if (shell_->nowMs() - linkConnectShownMs_ < 500) return;   // a click meant for what was here before
                   showLinkConnectModal_ = false;
                   connectTo(linkConnectId_);
               }, ui::FontRole::Small);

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
    const float lx = bounds.left + pad, rx = bounds.right - pad, y = bounds.top + 18.0f;

    // Toolbar
    drawText("Do it on all", { lx, y, rx - 460.0f, y + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    drawText(fleetTypeAll_ ? "Typing goes to every PC." : "Typing goes to the highlighted PC. Click a PC to pick it.",
             { lx, y + 26.0f, rx - 460.0f, y + 44.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    UiRect closeBtn = { rx - 80.0f, y + 4.0f, rx, y + 36.0f };
    drawButton("fleet_close", closeBtn, "Close",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.5f, [this]() {
                   switchTab(ActiveTab::Dashboard);   // closes every PC in the grid on the way out
               }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    UiRect sendBtn = { closeBtn.left - 120.0f, y + 4.0f, closeBtn.left - 10.0f, y + 36.0f };
    drawButton("fleet_send", sendBtn, "Send file\xE2\x80\xA6",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.5f, [this]() {
                   shell_->chooseOpenFile("Send File to All", "All Files", "*.*", [this](std::optional<std::string> path) {
                       if (!path) return;
                       const size_t n = fleet_.sendFileToAll(*path);
                       if (n > 0) showToast("Sending to " + std::to_string(n) + " PC(s)");
                       else showToast("No PC in the grid is live yet", true);
                   });
               }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    drawToggleSwitch("fleet_type_all", { sendBtn.left - 170.0f, y + 8.0f, sendBtn.left - 20.0f, y + 32.0f },
                     fleetTypeAll_, "Type into all", [this]() {
                         fleetTypeAll_ = !fleetTypeAll_;
                         if (!fleetTypeAll_) fleet_.releaseModifiers(0);   // no PC keeps a held Ctrl or Shift
                     });

    // Grid. status() also keeps each live PC on the low-bandwidth preset, so it is asked every frame.
    auto tiles = fleet_.status();
    if (snapshotFleetTiles_) snapshotFleetTiles_(tiles);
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
        if (canvas_ && fleet_.copyFrame(t.deskId, img.seq, img.bgra, img.w, img.h, img.cursor) && img.w > 0 && img.h > 0) {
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
            stateCol = busy ? COL_WARNING : COL_DANGER;
        }
        const float stateW = canvas_->measureTextBlock(state, ui::FontRole::Small, openBtn.left - 6.0f - tx).x;
        drawText(state, { tx, by + 20.0f, openBtn.left - 6.0f, by + 37.0f }, ui::FontRole::Small, stateCol);
        if (t.lastOutgoing && tx + stateW + 10.0f < openBtn.left - 6.0f) {
            std::string sent;
            ui::Color sentCol = COL_TEXT_SECONDARY;
            switch (t.lastOutgoing->status) {
                case TransferStatus::InProgress:
                    sent = "Sending " + std::to_string(static_cast<int>(t.lastOutgoing->progressFraction() * 100.0f)) + "%";
                    break;
                case TransferStatus::Completed: sent = "\xE2\x9C\x93 Sent"; sentCol = COL_SUCCESS; break;
                default: sent = "\xE2\x9C\x97 Failed"; sentCol = COL_DANGER; break;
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
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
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
    activeFilePane_ = pane;
    if (index < 0 || index >= static_cast<int>(st.entries.size())) return;

    const uint64_t now = shell_->nowMs();
    const bool doubleClick = (st.lastClickIndex == index && now - st.lastClickTick < 450);
    st.lastClickIndex = index;
    st.lastClickTick = now;
    st.selectedIndex = index;
    if (!doubleClick) return;

    const FileBrowserItemEntry entry = st.entries[index];  // copy: navigating replaces the entry list
    if (!entry.isDirectory) return;
    const std::string target = (entry.name == "..")
        ? RemoteFileBrowserManager::getParentDirectory(st.currentPath)
        : RemoteFileBrowserManager::joinPath(st.currentPath, entry.name);
    navigateFilePane(pane, target);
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
            showToast("Enter a plain name without slashes", true);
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
    showToast("Launch requested...");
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
        clickRegions_.push_back({ area, idp + "area", [this, paneIdx]() { activeFilePane_ = paneIdx; }, false });

        const float px = area.left + 8.0f;
        const float prx = area.right - 8.0f;
        float py = area.top + 6.0f;
        drawText(paneIdx == 0 ? "This desk" : "Remote desk", { px, py, prx, py + 16.0f }, ui::FontRole::Small,
                 active ? COL_TEXT_ACCENT : COL_TEXT_SECONDARY);
        py += 18.0f;

        UiRect upBtn = { px, py, px + 26.0f, py + 28.0f };
        drawButton(idp + "up", upBtn, "↑", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this, paneIdx]() {
            activeFilePane_ = paneIdx;
            const FileBrowserPaneState& s = (paneIdx == 0) ? localFilePane_ : remoteFilePane_;
            navigateFilePane(paneIdx, RemoteFileBrowserManager::getParentDirectory(s.currentPath));
        }, ui::FontRole::Small, true, COL_BORDER);

        UiRect refreshBtn = { prx - 26.0f, py, prx, py + 28.0f };
        drawButton(idp + "refresh", refreshBtn, "↺", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f, [this, paneIdx]() {
            activeFilePane_ = paneIdx;
            const std::string cur = ((paneIdx == 0) ? localFilePane_ : remoteFilePane_).currentPath;
            navigateFilePane(paneIdx, cur.empty() ? "$DRIVES$" : cur);
        }, ui::FontRole::Small, true, COL_BORDER);

        UiRect pathField = { upBtn.right + 4.0f, py, refreshBtn.left - 4.0f, py + 28.0f };
        drawTextField(idp + "path", paneIdx == 0 ? FocusedField::FileBrowserLocalPath : FocusedField::FileBrowserRemotePath,
                      pathField, paneIdx == 0 ? fileBrowserInputLocalPath_ : fileBrowserInputRemotePath_,
                      "Type a path, press Enter", false);
        py += 34.0f;

        UiRect listBox = { px, py, prx, area.bottom - 22.0f };
        fillRoundRect(listBox, 7.0f, COL_BG_CARD);

        const float rowH = 24.0f;
        const int visible = std::max(1, static_cast<int>((listBox.height() - 4.0f) / rowH));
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
                     st.statusMessage.empty() ? COL_TEXT_MUTED : COL_DANGER, ui::HAlign::Center);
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
            footer = std::to_string(count) + " items";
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

    drawButton("fm_upload", btnRect(0), "Upload \xE2\x86\x92", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
        const FileBrowserItemEntry* sel = localFilePane_.selectedEntry();
        if (!sel || sel->isDirectory) {
            showToast("Select a file in 'This PC' to upload", true);
            return;
        }
        const std::string name = sel->name;
        const std::string full = RemoteFileBrowserManager::joinPath(localFilePane_.currentPath, name);
        if (network_.sendFilePath(std::filesystem::path(std::u8string(full.begin(), full.end()))) > 0) showToast("Uploading " + name);
        else showToast("Could not send " + name, true);
    }, ui::FontRole::Small);

    drawButton("fm_download", btnRect(1), "← Download", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
        const FileBrowserItemEntry* sel = remoteFilePane_.selectedEntry();
        if (!sel || sel->isDirectory) {
            showToast("Select a file in 'Remote Host' to download", true);
            return;
        }
        const std::string name = sel->name;
        network_.sendRemoteFileDownload(RemoteFileBrowserManager::joinPath(remoteFilePane_.currentPath, name), name);
        showToast("Requested " + name + " - progress is in the Files tab");
    }, ui::FontRole::Small);

    drawButton("fm_newdir", btnRect(2), "New folder", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
               [this]() { openFileBrowserModal(activeFilePane_, 0); }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    drawButton("fm_rename", btnRect(3), "Rename", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
               [this]() { openFileBrowserModal(activeFilePane_, 1); }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    drawButton("fm_delete", btnRect(4), "Delete", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_DANGER, 8.0f,
               [this]() { openFileBrowserModal(activeFilePane_, 2); }, ui::FontRole::Small, true, COL_BORDER, COL_DANGER);
}

void AppUi::drawRunTaskModal(float width, float height, float modalProgress) {
    if (!showRunTaskModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.55f * alpha));

    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_runtask_scrim", [this]() {
        showRunTaskModal_ = false;
        focusedField_ = FocusedField::None;
    }, false });

    float mw = 500.0f;
    float mh = 290.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };
    clickRegions_.push_back({ modal, "modal_runtask_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    drawCardSurface(modal, 18.0f, alpha);

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 22.0f;

    drawText("Run a program", { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_runtask_close", closeBtn, "×", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f, [this]() {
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
               }, ui::FontRole::Small, true, COL_BORDER);
    drawButton("modal_runtask_run", { mrx - btnW, my, mrx, my + btnH }, "Run",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
               [this]() { submitRunTask(); }, ui::FontRole::Small);

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawFileBrowserActionModal(float width, float height, float modalProgress) {
    const bool anyOpen = showFileBrowserNewDirModal_ || showFileBrowserRenameModal_ || showFileBrowserDeleteModal_;
    if (!anyOpen && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.55f * alpha));

    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_fileaction_scrim", [this]() {
        closeFileBrowserModal();
    }, false });

    const int kind = fileBrowserModalKind_;
    const bool isDelete = (kind == 2);
    const bool local = (fileBrowserModalPane_ == 0);

    float mw = 460.0f;
    float mh = isDelete ? 210.0f : 232.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };
    clickRegions_.push_back({ modal, "modal_fileaction_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));
    drawCardSurface(modal, 18.0f, alpha);

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 22.0f;

    const char* title = (kind == 0) ? "New folder" : (kind == 1 ? "Rename" : "Delete");
    drawText(title, { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_fileaction_close", closeBtn, "×", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f,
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
               ui::FontRole::Small, true, COL_BORDER);
    drawButton("modal_fileaction_confirm", { mrx - btnW, my, mrx, my + btnH }, isDelete ? "Delete" : (kind == 1 ? "Rename" : "Create"),
               isDelete ? COL_DANGER : COL_PRIMARY_ACCENT, isDelete ? COL_DANGER_HV : COL_PRIMARY_ACCENT_HV,
               COL_TEXT_ON_ACCENT, 8.0f, [this]() { submitFileBrowserModal(); }, ui::FontRole::Small);

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawUpdateRequiredModal(float width, float height, float modalProgress) {
    if (!showUpdateRequiredModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.72f * alpha));

    float mw = 520.0f;
    float mh = isDownloadingUpdate_ ? 360.0f : 330.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardShadow(modal, 24.0f, 1.5f * alpha);
    drawCardSurface(modal, 20.0f, alpha);

    float mx = modal.left + 32.0f;
    float mrx = modal.right - 32.0f;
    float my = modal.top + 28.0f;

    // Warning Badge & Heading
    if (showPeerMismatchModal_) {
        UiRect badgeRect = { mx, my, mx + 160.0f, my + 24.0f };
        fillRoundRect(badgeRect, 6.0f, rgba(217, 130, 43, 0.18f));
        strokeRoundRect(badgeRect, 6.0f, rgba(217, 130, 43, 0.45f), 1.0f);
        drawText("Version mismatch", badgeRect, ui::FontRole::Small, COL_WARNING, ui::HAlign::Center);
        my += 34.0f;

        drawText("The other desk has a newer CppDesk", { mx, my, mrx, my + 30.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        my += 34.0f;

        std::string verText = "It runs v" + peerMismatchHostVer_ + ". You have v" + peerMismatchViewerVer_ + ".";
        drawText(verText, { mx, my, mrx, my + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        my += 28.0f;
    } else {
        UiRect badgeRect = { mx, my, mx + 160.0f, my + 24.0f };
        fillRoundRect(badgeRect, 6.0f, rgba(235, 87, 87, 0.18f));
        strokeRoundRect(badgeRect, 6.0f, rgba(235, 87, 87, 0.45f), 1.0f);
        drawText("Update required", badgeRect, ui::FontRole::Small, COL_DANGER, ui::HAlign::Center);
        my += 34.0f;

        drawText("Update CppDesk to keep connecting", { mx, my, mrx, my + 30.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
        my += 34.0f;

        std::string latestVerClean = latestUpdateInfo_.latestVersion;
        if (!latestVerClean.empty() && (latestVerClean[0] == 'v' || latestVerClean[0] == 'V')) {
            latestVerClean = latestVerClean.substr(1);
        }
        std::string verText = "Version " + latestVerClean + " is out. You have v" + std::string(CPP_DESK_VERSION) + ".";
        drawText(verText, { mx, my, mrx, my + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        my += 28.0f;
    }

    // Description text box
    UiRect infoBox = { mx, my, mrx, my + (isDownloadingUpdate_ ? 60.0f : 88.0f) };
    fillRoundRect(infoBox, 10.0f, COL_BG_SUBTLE);
    strokeRoundRect(infoBox, 10.0f, COL_BORDER);

    std::string descText = showPeerMismatchModal_
        ? "You can keep going. Update to v" + peerMismatchHostVer_ + " so every feature works on both desks."
        : "Both desks must run the same protocol to connect safely.\n\nSessions stay locked until you update.";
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
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);
    } else {
        drawButton("update_modal_exit", leftBtn, "Exit CppDesk",
                   COL_SEC_BTN_BG, COL_DANGER, COL_TEXT_PRIMARY, 9.0f, [this]() {
                       shell_->quitApp();
                   }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ON_ACCENT);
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

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawRebootConfirmModal(float width, float height, float modalProgress) {
    if (!showRebootConfirmModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.55f * alpha));

    // Scrim click closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_reboot_scrim", [this]() {
        showRebootConfirmModal_ = false;
    }, false });

    float mw = 480.0f;
    float mh = 250.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_reboot_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardSurface(modal, 18.0f, alpha);

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 22.0f;

    drawText(rebootIsEmergency_ ? "Force restart the remote desk" : "Restart the remote desk",
             { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_reboot_close", closeBtn, "×",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f,
               [this]() { showRebootConfirmModal_ = false; }, ui::FontRole::Heading);
    my += 34.0f;

    drawText(rebootIsEmergency_
                 ? "This will immediately force-reboot the remote machine without saving open work or scheduling automatic reconnect."
                 : "The remote machine will restart and automatically reconnect once Windows boots back up. A secure resume token will authenticate the new session without requiring a password.",
             { mx, my, mrx, my + 44.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 52.0f;

    // Safe mode toggle (only for graceful Reboot & Reconnect)
    if (!rebootIsEmergency_) {
        UiRect toggleR = { mx, my, mrx, my + 26.0f };
        drawToggleSwitch("modal_reboot_safemode", toggleR, rebootSafeModeChoice_,
                         "Boot into Safe Mode with Networking", [this]() {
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
               [this]() { showRebootConfirmModal_ = false; }, ui::FontRole::Small, true, COL_BORDER);

    drawButton("modal_reboot_confirm", rebootBtn,
               rebootIsEmergency_ ? "Emergency Reboot" : "Reboot & Reconnect",
               rebootIsEmergency_ ? COL_DANGER : COL_PRIMARY_ACCENT,
               rebootIsEmergency_ ? COL_DANGER_HV : COL_PRIMARY_ACCENT_HV,
               COL_TEXT_ON_ACCENT, 8.0f,
               [this]() {
                   showRebootConfirmModal_ = false;
                   if (rebootIsEmergency_) {
                       network_.sendSystemAction(SystemActionType::EmergencyReboot);
                       showToast("Force restart sent", true);
                   } else if (network_.requestRemoteReboot(rebootSafeModeChoice_, 5)) {
                       showToast("Reboot requested. Reconnecting once online...");
                   } else {
                       showToast("Failed to request reboot", true);
                   }
               }, ui::FontRole::Small);

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawHwAccelRestartModal(float width, float height, float modalProgress) {
    if (!showHwAccelRestartModal_ && modalProgress <= 0.01f) return;

    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(28, 24, 20, 0.55f * alpha));

    // Scrim click closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_hwaccel_scrim", [this]() {
        showHwAccelRestartModal_ = false;
        showToast("Setting saved. Restart CppDesk to apply changes.");
    }, false });

    float mw = 490.0f;
    float mh = 220.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_hwaccel_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardSurface(modal, 18.0f, alpha);

    float mx = modal.left + 26.0f;
    float mrx = modal.right - 26.0f;
    float my = modal.top + 22.0f;

    drawText("Restart CppDesk", { mx, my, mrx - 40.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);

    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_hwaccel_close", closeBtn, "\xC3\x97",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f,
               [this]() {
                   showHwAccelRestartModal_ = false;
                   showToast("Setting saved. Restart CppDesk to apply changes.");
               }, ui::FontRole::Heading);
    my += 34.0f;

    std::string promptMsg = pendingHwAccelChoice_
        ? "Hardware accelerated GPU rendering has been enabled. A restart is required to re-initialize graphics pipelines."
        : "Hardware accelerated GPU rendering has been disabled (switching to CPU software rasterization). A restart is required to re-initialize graphics pipelines.";

    drawText(promptMsg + "\nWould you like to restart CppDesk now?",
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
                   showToast("Setting saved. Restart CppDesk to apply changes.");
               }, ui::FontRole::Small, true, COL_BORDER);

    drawButton("modal_hwaccel_now", nowBtn, "Restart now",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
               [this]() {
                   showHwAccelRestartModal_ = false;
                   shell_->relaunchApp();
               }, ui::FontRole::Small);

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
            showToast("Failed to open recording file", true);
        }
    }
    trimInFrame_ = 0;
    trimOutFrame_ = 0;
    hasTrimIn_ = false;
    hasTrimOut_ = false;
    showRecordingPlayer_ = true;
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
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(14, 16, 20, 0.74f * alpha));

    // Scrim click closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "player_scrim", [this]() {
        closeRecordingPlayer();
    }, false });

    float mw = std::min(860.0f, width - 32.0f);
    float mh = std::min(640.0f, height - 32.0f);
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "player_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardSurface(modal, 18.0f, alpha);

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
                   shell_->chooseOpenFile("Open Session Recording", "AVI Session Recordings", "*.avi",
                                          [this](std::optional<std::string> path) {
                                              if (path) openRecordingPlayer(*path);
                                          });
               }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

    // Close button
    UiRect closeBtn = { mrx - 30.0f, my, mrx, my + 28.0f };
    drawButton("player_modal_close", closeBtn, "×",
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
        if (recordingPlayer_->hasNewFrame()) {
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
        drawText("Open an AVI recording to inspect frames, scrub timeline, and export clips",
                 viewport, ui::FontRole::Body, COL_TEXT_MUTED,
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
            fillRoundRect(trimR, 3.0f, rgba(59, 130, 246, 0.45f));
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
        drawText("00:00 / 00:00   •   Frame 0 / 0", { mx, timeY, mrx, timeY + 16.0f }, ui::FontRole::Small, COL_TEXT_MUTED);
    }

    // Transport Controls Bar
    float ctlY = timeY + 22.0f;
    float btnH = 30.0f;
    float cx = mx;

    // Step Prev |<
    UiRect prevBtn = { cx, ctlY, cx + 36.0f, ctlY + btnH };
    drawButton("player_step_prev", prevBtn, "|<",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (recordingPlayer_) recordingPlayer_->stepFrame(-1);
               }, ui::FontRole::Small);
    cx = prevBtn.right + 6.0f;

    // Play/Pause Toggle
    bool playing = (recordingPlayer_ && recordingPlayer_->isPlaying());
    UiRect playBtn = { cx, ctlY, cx + 44.0f, ctlY + btnH };
    drawButton("player_play_toggle", playBtn, playing ? "||" : ">",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 6.0f,
               [this]() {
                   if (recordingPlayer_) recordingPlayer_->togglePlayPause();
               }, ui::FontRole::Small);
    cx = playBtn.right + 6.0f;

    // Step Next >|
    UiRect nextBtn = { cx, ctlY, cx + 36.0f, ctlY + btnH };
    drawButton("player_step_next", nextBtn, ">|",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (recordingPlayer_) recordingPlayer_->stepFrame(+1);
               }, ui::FontRole::Small);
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
    drawButton("player_mark_in", markInBtn, "[ In",
               hasTrimIn_ ? rgba(59, 130, 246, 0.35f) : COL_SEC_BTN_BG,
               COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (recordingPlayer_ && recordingPlayer_->isOpen()) {
                       trimInFrame_ = recordingPlayer_->currentFrameIndex();
                       hasTrimIn_ = true;
                       if (hasTrimOut_ && trimInFrame_ > trimOutFrame_) trimOutFrame_ = trimInFrame_;
                       showToast("Trim In set to Frame " + std::to_string(trimInFrame_ + 1));
                   }
               }, ui::FontRole::Small, true, COL_BORDER);
    cx = markInBtn.right + 6.0f;

    // Mark Out
    UiRect markOutBtn = { cx, ctlY, cx + 54.0f, ctlY + btnH };
    drawButton("player_mark_out", markOutBtn, "Out ]",
               hasTrimOut_ ? rgba(59, 130, 246, 0.35f) : COL_SEC_BTN_BG,
               COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (recordingPlayer_ && recordingPlayer_->isOpen()) {
                       trimOutFrame_ = recordingPlayer_->currentFrameIndex();
                       hasTrimOut_ = true;
                       if (hasTrimIn_ && trimOutFrame_ < trimInFrame_) trimInFrame_ = trimOutFrame_;
                       showToast("Trim Out set to Frame " + std::to_string(trimOutFrame_ + 1));
                   }
               }, ui::FontRole::Small, true, COL_BORDER);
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
                       showToast("Trim range reset");
                   }, ui::FontRole::Small);
        cx = resetTrimBtn.right + 6.0f;
    }

    // Right-aligned Export action buttons: Snapshot & Trim Clip
    float rx = mrx;
    UiRect trimBtn = { rx - 80.0f, ctlY, rx, ctlY + btnH };
    drawButton("player_trim_export", trimBtn, "Trim Clip",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 6.0f,
               [this]() {
                   if (!recordingPlayer_ || !recordingPlayer_->isOpen() || recordingPlayer_->totalFrames() == 0) {
                       showToast("No recording open to trim", true);
                       return;
                   }
                   std::string dir = network_.fileTransferManager().receiveDirectory();
                   std::string outPath = (std::filesystem::path(dir) / ("Trimmed_" + std::to_string(shell_->nowMs()) + ".avi")).string();
                   uint32_t sF = hasTrimIn_ ? trimInFrame_ : 0;
                   uint32_t eF = hasTrimOut_ ? trimOutFrame_ : (recordingPlayer_->totalFrames() - 1);
                   if (recordingPlayer_->trimClip(outPath, sF, eF)) {
                       std::string fname = std::filesystem::path(outPath).filename().string();
                       showToast("Trimmed clip exported: " + fname);
                   } else {
                       showToast("Failed to export trimmed clip", true);
                   }
               }, ui::FontRole::Small);
    rx = trimBtn.left - 8.0f;

    UiRect snapBtn = { rx - 76.0f, ctlY, rx, ctlY + btnH };
    drawButton("player_snapshot", snapBtn, "Snapshot",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 6.0f,
               [this]() {
                   if (!recordingPlayer_ || !recordingPlayer_->isOpen()) {
                       showToast("No recording open for snapshot", true);
                       return;
                   }
                   std::string dir = network_.fileTransferManager().receiveDirectory();
#if defined(_WIN32)
                   const char* snapExt = ".png";
#else
                   const char* snapExt = ".bmp";
#endif
                   std::string outPath = (std::filesystem::path(dir) / ("Snapshot_" + std::to_string(shell_->nowMs()) + snapExt)).string();
                   if (recordingPlayer_->exportSnapshot(outPath)) {
                       std::string fname = std::filesystem::path(outPath).filename().string();
                       showToast("Snapshot saved: " + fname);
                   } else {
                       showToast("Failed to save snapshot", true);
                   }
               }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ACCENT);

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

void AppUi::drawTotpChallengeModal(float clientW, float clientH) {
    if (!showTotpModal_ && totpModalAnimT_ <= 0.004f) return;

    float alpha = std::clamp(totpModalAnimT_, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, clientW, clientH }, 0.0f, rgba(28, 24, 20, 0.65f * alpha));

    // Scrim click cancels TOTP and closes modal
    clickRegions_.push_back({ { 0.0f, 0.0f, clientW, clientH }, "modal_totp_scrim", [this]() {
        network_.cancelViewerTotp();
        showTotpModal_ = false;
    }, false });

    float mw = 440.0f;
    float mh = 260.0f;
    UiRect modal = { (clientW - mw) * 0.5f, (clientH - mh) * 0.5f, (clientW + mw) * 0.5f, (clientH + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_totp_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * totpModalAnimT_;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardShadow(modal, 24.0f, 1.4f * alpha);
    drawCardSurface(modal, 20.0f, alpha);
    strokeRoundRect(modal, 20.0f, withAlpha(COL_PRIMARY_ACCENT, 0.45f * alpha), 1.5f);

    float mx = modal.left + 28.0f;
    float mrx = modal.right - 28.0f;
    float my = modal.top + 22.0f;

    UiRect badge = { mx, my, mx + 160.0f, my + 22.0f };
    fillRoundRect(badge, 5.0f, rgba(217, 119, 87, 0.18f));
    strokeRoundRect(badge, 5.0f, rgba(217, 119, 87, 0.45f), 1.0f);
    drawText("Two-factor sign-in", badge, ui::FontRole::Small, COL_PRIMARY_ACCENT, ui::HAlign::Center);

    UiRect closeBtn = { mrx - 26.0f, my, mrx, my + 26.0f };
    drawButton("modal_totp_close", closeBtn, "\xC3\x97",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 13.0f, [this]() {
                   network_.cancelViewerTotp();
                   showTotpModal_ = false;
               }, ui::FontRole::Heading);
    my += 30.0f;

    drawText("Enter the code from your app", { mx, my, mrx - 30.0f, my + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    my += 28.0f;

    std::string promptText = "The host requires a 6-digit TOTP verification code from your authenticator app to authorize unattended access.";
    drawText(promptText, { mx, my, mrx, my + 32.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    my += 38.0f;

    UiRect codeField = { mx, my, mrx, my + 36.0f };
    drawTextField("field_totp_modal_code", FocusedField::TotpModalCode, codeField,
                  totpModalInput_, "Enter 6-digit code (000000)", false);
    my += 42.0f;

    if (!totpModalError_.empty()) {
        drawText(totpModalError_, { mx, my, mrx, my + 18.0f }, ui::FontRole::Small, COL_DANGER, ui::HAlign::Center);
    }
    my += 20.0f;

    float btnW = (mrx - mx - 12.0f) * 0.5f;
    UiRect cancelBtn = { mx, my, mx + btnW, my + 36.0f };
    drawButton("modal_totp_cancel", cancelBtn, "Cancel",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                   network_.cancelViewerTotp();
                   showTotpModal_ = false;
               }, ui::FontRole::Small, true, COL_BORDER);

    UiRect verifyBtn = { cancelBtn.right + 12.0f, my, mrx, my + 36.0f };
    drawButton("modal_totp_submit", verifyBtn, "Connect",
               COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
                   if (totpModalInput_.size() == 6) {
                       network_.submitViewerTotpCode(totpModalInput_);
                       totpModalError_.clear();
                   } else {
                       totpModalError_ = "Enter all 6 digits.";
                   }
               }, ui::FontRole::Small);

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::triggerUpdateCheck(bool manual) {
    if (isCheckingUpdates_) return;
    isCheckingUpdates_ = true;
    updateStatusText_ = "Checking for updates...";
    if (manual) {
        showToast("Checking GitHub for updates...");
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
    float palTop = canvasRect.bottom - palH - 16.0f;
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
                   }, ui::FontRole::Small, !isSel, COL_BORDER);
        curX = tr.right + 5.0f;
    };

    addToolBtn("wb_tool_pen", "Pen", WhiteboardTool::Pen);
    addToolBtn("wb_tool_high", "High", WhiteboardTool::Highlighter);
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
               }, ui::FontRole::Small, true, COL_BORDER, COL_TEXT_ON_ACCENT);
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
    drawButton("wb_close_palette", closePalBtn, "×",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_SECONDARY,
               8.0f, [this]() {
                   whiteboardActive_ = false;
                   showToast("Whiteboard closed");
               }, ui::FontRole::BodyBold, true, COL_BORDER);
}

void AppUi::drawPerformanceHud(const UiRect& stageRect, float alpha) {
    if (hudAnimT_ <= 0.01f || alpha <= 0.01f) return;

    float hudProgress = std::clamp(hudAnimT_, 0.0f, 1.0f) * std::clamp(alpha, 0.0f, 1.0f);
    auto stats = network_.viewerStats();

    float hudW = 310.0f;
    float hudH = 224.0f;
    float hudRight = stageRect.right - 18.0f;
    float hudTop = stageRect.top + 16.0f;
    float hudLeft = hudRight - hudW;
    float hudBottom = hudTop + hudH;
    UiRect hudCard = { hudLeft, hudTop, hudRight, hudBottom };

    // Apply spring slide & scale transform
    float scale = 0.95f + 0.05f * hudProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{hudCard.right, hudCard.top}).x, (ui::Point{hudCard.right, hudCard.top}).y));

    // Frosted glass card surface with specular highlight (hud-sci-fi-fui)
    drawCardShadow(hudCard, 14.0f, 0.95f * hudProgress);
    fillRoundRect(hudCard, 14.0f, rgba(11, 14, 20, 0.92f * hudProgress));
    strokeRoundRect(hudCard, 14.0f, withAlpha(COL_BORDER_FOCUS, 0.45f * hudProgress), 1.2f);
    fillRoundRect({ hudCard.left + 14.0f, hudCard.top + 1.0f, hudCard.right - 14.0f, hudCard.top + 2.0f },
                  0.5f, rgba(255, 255, 255, 0.40f * hudProgress));

    // Header: Pulse dot + Title + Close button
    float curX = hudCard.left + 14.0f;
    drawPulseDot(curX + 4.0f, hudCard.top + 16.0f, 3.6f, rgba(16, 185, 129, hudProgress), hudProgress);
    curX += 16.0f;
    drawText("DIAGNOSTICS & TELEMETRY", { curX, hudCard.top + 8.0f, hudCard.right - 36.0f, hudCard.top + 26.0f },
             ui::FontRole::Small, withAlpha(COL_HUD_TEXT, hudProgress));

    UiRect closeBtn = { hudCard.right - 28.0f, hudCard.top + 7.0f, hudCard.right - 8.0f, hudCard.top + 27.0f };
    drawButton("hud_close_btn", closeBtn, "×",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_SECONDARY,
               6.0f, [this]() {
                   showPerformanceHud_ = false;
               }, ui::FontRole::Small, true, COL_BORDER);

    // Thin separator line
    fillRoundRect({ hudCard.left + 12.0f, hudCard.top + 33.0f, hudCard.right - 12.0f, hudCard.top + 34.0f },
                  0.0f, withAlpha(COL_BORDER, 0.65f * hudProgress));

    float cy = hudCard.top + 40.0f;

    // Row 1: Framerate & Display
    float curFps = stats.fps;
    float frameTimeMs = (curFps > 0.5f) ? (1000.0f / curFps) : 0.0f;
    ui::Color fpsColor = (curFps >= 50.0f) ? rgba(16, 185, 129, hudProgress) :
                            (curFps >= 25.0f) ? rgba(245, 158, 11, hudProgress) :
                                                rgba(239, 68, 68, hudProgress);

    char fpsBuf[64];
    std::snprintf(fpsBuf, sizeof(fpsBuf), "%.0f FPS (%.1f ms)", curFps, frameTimeMs);
    drawText(fpsBuf, { hudCard.left + 14.0f, cy, hudCard.left + 160.0f, cy + 18.0f },
             ui::FontRole::BodyBold, fpsColor);

    char resBuf[64];
    const char* presetName = (stats.qualityPreset == QualityPreset::Ultra) ? "Ultra" :
                             (stats.qualityPreset == QualityPreset::Balanced) ? "Balanced" : "Low";
    std::snprintf(resBuf, sizeof(resBuf), "%dx%d • %s", stats.frameWidth, stats.frameHeight, presetName);
    drawText(resBuf, { hudCard.left + 160.0f, cy, hudCard.right - 14.0f, cy + 18.0f },
             ui::FontRole::Small, withAlpha(COL_HUD_TEXT_SECONDARY, hudProgress), ui::HAlign::Trailing);

    cy += 24.0f;

    // Row 2: Latency Pipeline (Capture | Encode | Decode)
    drawText("LATENCY PIPELINE", { hudCard.left + 14.0f, cy, hudCard.right - 14.0f, cy + 14.0f },
             ui::FontRole::Small, withAlpha(COL_HUD_TEXT_MUTED, hudProgress * 0.85f));
    cy += 16.0f;

    char pipeBuf[80];
    std::snprintf(pipeBuf, sizeof(pipeBuf), "Cap: %.1f ms   Enc: %.1f ms   Dec: %.1f ms",
                  stats.captureLatencyMs, stats.encodeLatencyMs, stats.decodeLatencyMs);
    drawText(pipeBuf, { hudCard.left + 14.0f, cy, hudCard.right - 14.0f, cy + 18.0f },
             ui::FontRole::Mono, withAlpha(COL_HUD_TEXT, hudProgress));

    cy += 24.0f;

    // Row 3: Network Ping & Bitrate
    ui::Color pingColor = (stats.rttMs < 35) ? rgba(16, 185, 129, hudProgress) :
                             (stats.rttMs < 85) ? rgba(245, 158, 11, hudProgress) :
                                                  rgba(239, 68, 68, hudProgress);
    char netBuf[64];
    std::snprintf(netBuf, sizeof(netBuf), "RTT: %u ms   •   %.1f kbps", stats.rttMs, stats.kbps);
    drawText(netBuf, { hudCard.left + 14.0f, cy, hudCard.left + 190.0f, cy + 18.0f },
             ui::FontRole::Small, pingColor);

    char compBuf[64];
    std::snprintf(compBuf, sizeof(compBuf), "Comp: %.1f:1 (%u tiles)",
                  ((std::isfinite(stats.compressionRatio) && stats.compressionRatio > 0.1f) ? stats.compressionRatio : 1.0f),
                  stats.deltaTilesCount);
    drawText(compBuf, { hudCard.left + 160.0f, cy, hudCard.right - 14.0f, cy + 18.0f },
             ui::FontRole::Small, withAlpha(COL_HUD_TEXT_SECONDARY, hudProgress), ui::HAlign::Trailing);

    cy += 20.0f;

    // Row 4: RTT Latency Sparkline
    if (stats.rttHistory.size() >= 2) {
        UiRect sparkRect = { hudCard.left + 14.0f, cy, hudCard.right - 14.0f, cy + 28.0f };
        drawSparkline(sparkRect, stats.rttHistory.data(), stats.rttHistory.size(), 120.0f, COL_PRIMARY_ACCENT, hudProgress);
    } else {
        UiRect sparkRect = { hudCard.left + 14.0f, cy, hudCard.right - 14.0f, cy + 28.0f };
        fillRoundRect(sparkRect, 4.0f, withAlpha(COL_BG_SUBTLE, hudProgress * 0.5f));
        drawText("Sampling network latency...", sparkRect, ui::FontRole::Small,
                 withAlpha(COL_HUD_TEXT_MUTED, hudProgress), ui::HAlign::Center);
    }

    cy += 34.0f;

    // Row 5: Hotkey helper
    drawText("Press Ctrl + Shift + O to toggle overlay",
             { hudCard.left + 14.0f, cy, hudCard.right - 14.0f, cy + 16.0f },
             ui::FontRole::Small, withAlpha(COL_HUD_TEXT_MUTED, hudProgress * 0.70f), ui::HAlign::Center);

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::drawToastBanner(float width, float height, float toastProgress) {
    if (toastText_.empty() || toastProgress <= 0.01f) {
        return;
    }
    float alpha = std::clamp(toastProgress, 0.0f, 1.0f);
    float hiBw = std::max(220.0f, std::min(560.0f, width - 40.0f));
    float bw = std::min(std::max(toastWidth_, 220.0f), hiBw);
    float bh = 40.0f;
    float slideY = (1.0f - toastProgress) * 26.0f;
    UiRect r = UiRect{ (width - bw) * 0.5f, height - bh - 22.0f, (width + bw) * 0.5f, height - 22.0f }.offset(0.0f, slideY);

    drawCardShadow(r, bh * 0.5f, alpha * 1.4f);
    fillRoundRect(r, bh * 0.5f, withAlpha(COL_BG_CARD, 0.98f * alpha));
    strokeRoundRect(r, bh * 0.5f, withAlpha(toastIsError_ ? COL_DANGER : COL_BORDER_ALT, alpha), 1.2f);

    drawPulseDot(r.left + 18.0f, r.centerY(), 3.6f, toastIsError_ ? COL_DANGER : COL_PRIMARY_ACCENT, alpha);
    const float undoW = undoRemoved_ ? 76.0f : 0.0f;
    drawText(toastText_, { r.left + 28.0f, r.top, r.right - 18.0f - undoW, r.bottom },
             ui::FontRole::BodyBold, withAlpha(COL_TEXT_PRIMARY, alpha), ui::HAlign::Center);
    if (undoRemoved_) {
        drawButton("toast_undo", { r.right - 6.0f - undoW, r.top + 6.0f, r.right - 6.0f, r.bottom - 6.0f }, "Undo",
                   COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_ACCENT, 14.0f, [this]() { undoHomeRemove(); }, ui::FontRole::Small);
    }
}

void AppUi::drawAudioVolumePopup(float anchorX, float anchorY) {
    if (audioPopAnimT_ <= 0.005f) return;
    float popAlpha = std::clamp(audioPopAnimT_, 0.0f, 1.0f);

    const DipSize clientDips = clientSizeDips();
    float winW = clientDips.width;
    float winH = clientDips.height;

    bool isMuted = network_.isAudioMuted();
    int curVol = network_.audioVolume();

    float pw = 240.0f;
    float ph = 126.0f;
    float px = std::clamp(anchorX - pw * 0.5f, 20.0f, std::max(20.0f, winW - pw - 20.0f));
    float py = std::min(anchorY, winH - ph - 20.0f);
    UiRect basePopRect = { px, py, px + pw, py + ph };
    UiRect popRect = UiPlatform::popoverRect(basePopRect, audioPopAnimT_, basePopRect.centerX(), basePopRect.top);

    // Scrim/click outside to dismiss, plus popup-body absorb region so clicking padding does not dismiss
    if (showAudioVolumePopup_) {
        clickRegions_.push_back(ClickRegion{ UiRect{ 0.0f, 0.0f, winW, winH }, "audio_pop_scrim", [this]() {
            showAudioVolumePopup_ = false;
        }, false });
        clickRegions_.push_back(ClickRegion{ popRect, "audio_pop_body", []() {}, false });
    }

    drawCardShadow(popRect, 14.0f, 0.95f * popAlpha);
    fillRoundRect(popRect, 14.0f, withAlpha(COL_BG_CARD, 0.98f * popAlpha));
    strokeRoundRect(popRect, 14.0f, withAlpha(COL_BORDER, popAlpha), 1.0f);

    float tx = popRect.left + 16.0f;
    float ty = popRect.top + 14.0f;
    float tr = popRect.right - 16.0f;

    // Header: "Remote Audio" and Close button
    drawText("Remote Audio", { tx, ty, tr - 28.0f, ty + 20.0f }, ui::FontRole::Subheading, withAlpha(COL_TEXT_PRIMARY, popAlpha));

    UiRect closeBtn = { tr - 22.0f, ty - 2.0f, tr, ty + 20.0f };
    drawButton("audio_pop_close", closeBtn, "x",
               COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 10.0f,
               [this]() { showAudioVolumePopup_ = false; }, ui::FontRole::Small);

    ty += 24.0f;
    std::string volStatus = isMuted ? "Status: Muted (Ctrl+Shift+M)" : ("Volume: " + std::to_string(curVol) + "% (Ctrl+Shift+M)");
    drawText(volStatus, { tx, ty, tr, ty + 16.0f }, ui::FontRole::Small, withAlpha(isMuted ? COL_TEXT_SECONDARY : COL_PRIMARY_ACCENT, popAlpha));

    ty += 22.0f;
    // Slider Track
    float trackH = 8.0f;
    UiRect trackRect = { tx, ty, tr, ty + trackH };
    fillRoundRect(trackRect, 4.0f, withAlpha(COL_STAGE_BG, popAlpha));
    strokeRoundRect(trackRect, 4.0f, withAlpha(COL_BORDER, popAlpha), 1.0f);

    float fillWidth = isMuted ? 0.0f : (trackRect.width() * (curVol / 100.0f));
    if (fillWidth > 0.0f) {
        UiRect fillRect = { trackRect.left, trackRect.top, trackRect.left + fillWidth, trackRect.bottom };
        fillRoundRect(fillRect, 4.0f, withAlpha(COL_PRIMARY_ACCENT, popAlpha));
    }
    // Slider thumb
    float thumbX = isMuted ? trackRect.left : (trackRect.left + fillWidth);
    brushColor_ = withAlpha(COL_PRIMARY_ACCENT, popAlpha);
    canvas_->fillEllipse((ui::Point{thumbX, trackRect.centerY()}).x, (ui::Point{thumbX, trackRect.centerY()}).y, 6.0f, 6.0f, brushColor_);
    brushColor_ = withAlpha(rgba(255, 255, 255, 0.8f), popAlpha);
    canvas_->strokeEllipse((ui::Point{thumbX, trackRect.centerY()}).x, (ui::Point{thumbX, trackRect.centerY()}).y, 6.0f, 6.0f, brushColor_, 1.5f);

    // Click anywhere on track to set volume
    if (showAudioVolumePopup_) {
        UiRect trackClickZone = trackRect.inflate(0.0f, 6.0f);
        clickRegions_.push_back(ClickRegion{ trackClickZone, "audio_pop_slider", [this, trackRect]() {
            if (trackRect.width() > 1.0f) {
                float frac = (mouseX_ - trackRect.left) / trackRect.width();
                int newVol = std::clamp(static_cast<int>(frac * 100.0f + 0.5f), 0, 100);
                network_.setAudioVolume(newVol);
                if (network_.isAudioMuted() && newVol > 0) {
                    network_.setAudioMuted(false);
                }
            }
        }, false });
    }

    ty += 18.0f;
    // Action Buttons: Mute/Unmute Toggle & Presets
    float btnW = 54.0f;
    float btnH = 22.0f;
    UiRect muteBtn = { tx, ty, tx + btnW + 10.0f, ty + btnH };
    drawButton("audio_pop_mute_btn", muteBtn, isMuted ? "Unmute" : "Mute",
               isMuted ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
               isMuted ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
               isMuted ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
               6.0f, [this, isMuted]() {
                   network_.setAudioMuted(!isMuted);
                   showToast(!isMuted ? "Audio muted (Ctrl+Shift+M)" : "Audio unmuted (Ctrl+Shift+M)");
               }, ui::FontRole::Small, !isMuted, COL_BORDER);

    float pxPreset = muteBtn.right + 8.0f;
    auto addPreset = [&](const std::string& id, const std::string& lbl, int pVol) {
        UiRect pr = { pxPreset, ty, pxPreset + 38.0f, ty + btnH };
        bool isCurrent = (!isMuted && curVol == pVol);
        drawButton(id, pr, lbl,
                   isCurrent ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   isCurrent ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   isCurrent ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY,
                   6.0f, [this, pVol]() {
                       network_.setAudioVolume(pVol);
                       network_.setAudioMuted(false);
                   }, ui::FontRole::Small, !isCurrent, COL_BORDER);
        pxPreset = pr.right + 4.0f;
    };
    addPreset("audio_pop_p30", "30%", 30);
    addPreset("audio_pop_p60", "60%", 60);
    addPreset("audio_pop_p100", "100%", 100);
}

bool AppUi::anyModalActive() const {
    return modalAnimT_ > 0.004f || shortcutsModalAnimT_ > 0.004f || portForwardModalAnimT_ > 0.004f ||
           addressBookModalAnimT_ > 0.004f || pairOfferModalAnimT_ > 0.004f || linkConnectModalAnimT_ > 0.004f ||
           totpModalAnimT_ > 0.004f || omnibarModalAnimT_ > 0.004f ||
           recordingPlayerModalAnimT_ > 0.004f || updateModalAnimT_ > 0.004f ||
           rebootModalAnimT_ > 0.004f || hwAccelModalAnimT_ > 0.004f || showPeerMismatchModal_ ||
           runTaskModalAnimT_ > 0.004f || fileBrowserModalAnimT_ > 0.004f ||
           showUpdateRequiredModal_;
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

    if (anyModalActive()) {
        return false;
    }
    if (isFullscreen_ && floatingToolbarY_ > -50.0f) {
        float winW = clientSizeDips().width;
        float pillHalfW = 665.0f;
        float pillLeft = (winW * 0.5f) - pillHalfW;
        float pillRight = (winW * 0.5f) + pillHalfW;
        if (x >= pillLeft && x <= pillRight && y >= 0.0f && y <= (floatingToolbarY_ + 48.0f)) {
            return false;
        }
    }
    if (showDisplayMenu_ || showAdminMenu_ || showQualityMenu_ ||
        displayMenuAnimT_ > 0.005f || adminMenuAnimT_ > 0.005f || qualityMenuAnimT_ > 0.005f || audioPopAnimT_ > 0.005f) {
        return false;
    }

    if (drawerAnimT_ > 0.004f) {
        float w = clientSizeDips().width;
        float drawerW = std::min(drawerWidth_, w * 0.48f);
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

    if (btn == MouseButtonId::Left && !isDown && draggingSettingsScrollbar_) {
        mouseLeftDown_ = false;
        draggingSettingsScrollbar_ = false;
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
                        auto& anim = widgetAnims_[it->id];
                        anim.rippleT = 0.0f;
                        anim.rippleX = x;
                        anim.rippleY = y;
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

    bool insideDrawer = false;
    if (drawerAnimT_ > 0.004f) {
        float w = clientSizeDips().width;
        float drawerW = std::min(drawerWidth_, w * 0.48f);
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
                    auto& anim = widgetAnims_[it->id];
                    anim.rippleT = 0.0f;
                    anim.rippleX = x;
                    anim.rippleY = y;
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
            if (remoteInputEnabled_) {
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
    if (anyModalActive()) return;
    if (showAudioInputMenu_ || showAudioOutputMenu_) {
        showAudioInputMenu_ = false;
        showAudioOutputMenu_ = false;
        shell_->invalidate();
    }
    if (drawerAnimT_ > 0.004f) {
        float w = clientSizeDips().width;
        float drawerW = std::min(drawerWidth_, w * 0.48f);
        if (mouseX_ >= (w - drawerW - 14.0f)) {
            if (drawerTab_ == DrawerTab::LiveChat) {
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
    if (showUpdateRequiredModal_) {
        return;
    }
    if (activeTab_ == ActiveTab::RemoteSession && focusedField_ == FocusedField::RemoteCanvas) {
        return;
    }

    std::string* target = activeFocusedTextBuffer();
    if (!target) return;

    bool isTotp = (focusedField_ == FocusedField::TotpEnrollTestCode || focusedField_ == FocusedField::TotpModalCode);
    size_t maxLen = 64;
    if (focusedField_ == FocusedField::ScratchpadText) {
        maxLen = 16384;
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

    bool bufferModified = false;
    if (ch == L'\b') {
        textinput::popLastCodePoint(*target);
        bufferModified = true;
    } else if (ch == 1) {
        target->clear();
        bufferModified = true;
    } else if (ch == 3) {
        if (!target->empty() &&
            focusedField_ != FocusedField::RemotePassword &&
            focusedField_ != FocusedField::LocalPassword &&
            focusedField_ != FocusedField::RelayAuthKey) {
            ClipboardManager::setClipboardUtf8(*target);
            showToast("Copied to clipboard");
        }
    } else if (ch == L'\r' || ch == L'\n') {
        if (focusedField_ == FocusedField::RemoteId || focusedField_ == FocusedField::RemotePassword) {
            if (activeTab_ == ActiveTab::Dashboard) connectFromHomeBar();
            else initiateConnection();
        } else if (focusedField_ == FocusedField::LocalPassword && !localPasswordEdit_.empty()) {
            identity_.setUnattendedPassword(localPasswordEdit_);
            showToast("Password saved");
            editingLocalPass_ = false;
        } else if (focusedField_ == FocusedField::RelayServer && !relayServerEdit_.empty()) {
            identity_.setRelayServerAddress(relayServerEdit_);
            showToast("Relay server saved");
        } else if (focusedField_ == FocusedField::DisplayName) {
            commitDisplayName();
        } else if (focusedField_ == FocusedField::ChatInput) {
            sendChatFromInput();
        } else if (focusedField_ == FocusedField::TerminalInput) {
            sendTerminalFromInput();
        } else if (focusedField_ == FocusedField::ScratchpadText) {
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
            return;
        } else if (focusedField_ == FocusedField::RunTaskCommand || focusedField_ == FocusedField::RunTaskWorkingDir) {
            submitRunTask();
            return;
        } else if (focusedField_ == FocusedField::PrivacyBrand || focusedField_ == FocusedField::PrivacyNotice) {
            AppSettings ns = identity_.settings();
            ns.privacyBrandName = privacyBrandEdit_.empty() ? "CppDesk Enterprise Security" : privacyBrandEdit_;
            ns.privacyCustomNotice = privacyNoticeEdit_.empty() ? "Privacy screen is on. Move the mouse or press a key on this PC to end it." : privacyNoticeEdit_;
            identity_.updateSettings(ns);
            network_.configurePrivacyCurtain(ns.privacyCustomNotice, ns.privacyBrandName, ns.privacyShowDeskId);
            showToast("Privacy screen updated");
        } else if (focusedField_ == FocusedField::TotpEnrollTestCode) {
            if (totpEnrollCodeEdit_.size() == 6) {
                if (identity_.totpManager().verifyCode(totpEnrollCodeEdit_)) {
                    AppSettings ns = identity_.settings();
                    ns.totpEnabled = true;
                    identity_.updateSettings(ns);
                    totpEnrollSuccess_ = true;
                    totpEnrollFeedback_ = "Code accepted. Two-factor sign-in is on.";
                    showToast("Two-Factor Authentication Enabled");
                } else {
                    totpEnrollSuccess_ = false;
                    totpEnrollFeedback_ = "That code didn't match. Check your phone's clock.";
                    showToast("Invalid 2FA code", true);
                }
            } else {
                totpEnrollFeedback_ = "Enter all 6 digits.";
            }
        } else if (focusedField_ == FocusedField::TotpModalCode) {
            if (totpModalInput_.size() == 6) {
                network_.submitViewerTotpCode(totpModalInput_);
                totpModalError_.clear();
            } else {
                totpModalError_ = "Enter all 6 digits.";
            }
        }
    } else if (ch == L'\t') {
        if (showTotpModal_) {
            focusedField_ = FocusedField::TotpModalCode;
        } else if (showOmnibarModal_) {
            focusedField_ = FocusedField::OmnibarInput;
        } else if (showRunTaskModal_) {
            focusedField_ = (focusedField_ == FocusedField::RunTaskCommand) ? FocusedField::RunTaskWorkingDir : FocusedField::RunTaskCommand;
        } else if (focusedField_ == FocusedField::RemoteId) focusedField_ = FocusedField::RemotePassword;
        else if (focusedField_ == FocusedField::RemotePassword) focusedField_ = FocusedField::LocalPassword;
        else if (focusedField_ == FocusedField::LocalPassword) focusedField_ = FocusedField::RelayServer;
        else if (focusedField_ == FocusedField::PrivacyBrand) focusedField_ = FocusedField::PrivacyNotice;
        else if (focusedField_ == FocusedField::PrivacyNotice) focusedField_ = FocusedField::PrivacyBrand;
        else focusedField_ = FocusedField::RemoteId;
    } else if (ch == 22) {
        if (focusedField_ == FocusedField::ChatInput) {
            std::vector<uint8_t> jpeg;
            uint32_t w = 0, h = 0;
            if (ClipboardManager::getClipboardImageJpeg(jpeg, w, h)) {
                network_.sendChatImage(jpeg, w, h, chatInput_);
                chatInput_.clear();
                showToast("Sent image from clipboard");
                shell_->invalidate();
                return;
            }
        }
        std::string clip = ClipboardManager::getClipboardUtf8();
        if (isTotp) {
            for (char c : clip) {
                if (c >= '0' && c <= '9' && target->size() < maxLen) target->push_back(c);
            }
        } else {
            textinput::appendUtf8Text(*target, clip, maxLen, true);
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
        network_.sendScratchpadText(*target);
    } else if (focusedField_ == FocusedField::OmnibarInput && bufferModified) {
        omnibarFiltered_ = network_.commandPaletteManager().search(omnibarQuery_);
        omnibarSelectedIndex_ = 0;
    }

    shell_->invalidate();
}

void AppUi::onKeyEvent(uint16_t vk, uint16_t scan, bool isDown, bool isExtended) {
    if (showUpdateRequiredModal_) {
        if (isDown && vk == VK_ESCAPE && showPeerMismatchModal_) {
            showUpdateRequiredModal_ = false;
            showPeerMismatchModal_ = false;
            shell_->invalidate();
        }
        return;
    }
    if (isDown) {
        if (activeTab_ == ActiveTab::Settings && settingsMaxScroll_ > 0.5f && !showFileDrawer_) {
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

        if (activeTab_ == ActiveTab::Dashboard && !anyModalActive() && !homeGridSelect_ && !homeRows_.empty() &&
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
                    omnibarLastOutput_ = "Executing: " + cmd.commandLine + "...";
                    omnibarHasOutput_ = true;
                    shell_->invalidate();
                    return;
                }
            }
        }

        if (vk == VK_F1 || (vk == 0xBF /* VK_OEM_2 /? */ && shell_->isKeyDown(VK_SHIFT) &&
            focusedField_ == FocusedField::None && !anyModalActive() &&
            activeTab_ != ActiveTab::RemoteSession && activeTab_ != ActiveTab::Fleet)) {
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
            if (showAudioInputMenu_ || showAudioOutputMenu_) {
                showAudioInputMenu_ = false;
                showAudioOutputMenu_ = false;
                shell_->invalidate();
                return;
            }
            if (showOmnibarModal_) {
                showOmnibarModal_ = false;
                focusedField_ = FocusedField::None;
                shell_->invalidate();
                return;
            }
            if (showRewindScrubber_) {
                showRewindScrubber_ = false;
                rewindFrozen_ = false;
                rewindOffsetMs_ = 0;
                displayedFrameSeq_ = 0;
                { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
                shell_->invalidate();
                return;
            }
            if (showTotpModal_) {
                showTotpModal_ = false;
                network_.cancelViewerTotp();
                showToast("2FA challenge cancelled", true);
                shell_->invalidate();
                return;
            }
            if (showPerformanceHud_) {
                showPerformanceHud_ = false;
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
                showAddressBookEditModal_ = false;
                shell_->invalidate();
                return;
            }
            if (showPairOfferModal_) {
                showPairOfferModal_ = false;
                shell_->invalidate();
                return;
            }
            if (homeMenu_ || sessMore_) {
                homeMenu_ = false;
                sessMore_ = false;
                shell_->invalidate();
                return;
            }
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
            if (focusedField_ == FocusedField::ChatInput) {
                focusedField_ = FocusedField::None;
                shell_->invalidate();
                return;
            }
            if (showFileDrawer_) {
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
            showToast(showPerformanceHud_ ? "Performance HUD: ON" : "Performance HUD: OFF");
            shell_->invalidate();
            return;
        }
        // Ctrl+Shift+M: In-Session Audio Mute Hotkey
        if (shell_->isKeyDown(VK_CONTROL) && shell_->isKeyDown(VK_SHIFT) && (vk == 'M' || vk == 'm')) {
            bool nowMuted = !network_.isAudioMuted();
            network_.setAudioMuted(nowMuted);
            showToast(nowMuted ? "Audio: Muted (Ctrl+Shift+M)" : "Audio: Unmuted (Ctrl+Shift+M)");
            shell_->invalidate();
            return;
        }
        // Remote Hotkeys: Ctrl+Alt+[1-9], Ctrl+Alt+0, Ctrl+Alt+G, Ctrl+Alt+L, Ctrl+Alt+D, Ctrl+Alt+Del
        if (activeTab_ == ActiveTab::RemoteSession && shell_->isKeyDown(VK_CONTROL) && shell_->isKeyDown(VK_MENU)) {
            if (vk == '0' || vk == 'G' || vk == 'g') {
                network_.selectRemoteMonitor(-1);
                showToast("Switched to All Displays (Grid View)");
                return;
            }
            if (vk >= '1' && vk <= '9') {
                int monIdx = (vk - '1');
                network_.selectRemoteMonitor(monIdx);
                showToast("Switched to Display " + std::to_string(monIdx + 1));
                return;
            }
            if (vk == 'L') {
                network_.sendSystemAction(SystemActionType::LockWorkstation);
                showToast("Remote Workstation Locked");
                return;
            }
            if (vk == 'D') {
                network_.sendSystemAction(SystemActionType::ShowDesktop);
                showToast("Remote Show Desktop");
                return;
            }
            if (vk == VK_DELETE) {
                network_.sendSystemAction(SystemActionType::SendCtrlAltDel);
                showToast("Sent Ctrl+Alt+Del to remote PC");
                return;
            }
        }
        // Multi-Session Tab Navigation Hotkeys:
        if (shell_->isKeyDown(VK_CONTROL) && !shell_->isKeyDown(VK_MENU)) {
            if (vk == VK_TAB) {
                bool shiftDown = shell_->isKeyDown(VK_SHIFT) != 0;
                const auto& tabs = sessionTabs_.tabs();
                if (tabs.size() > 1) {
                    size_t curIdx = 0;
                    for (size_t i = 0; i < tabs.size(); ++i) {
                        if (tabs[i].id == sessionTabs_.activeTabId()) {
                            curIdx = i;
                            break;
                        }
                    }
                    size_t nextIdx = shiftDown ? ((curIdx + tabs.size() - 1) % tabs.size())
                                               : ((curIdx + 1) % tabs.size());
                    switchToSessionTab(tabs[nextIdx].id);
                }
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
            showToast(remoteInputEnabled_ ? "Control enabled (F8)" : "View-only mode (F8)");
            return;
        }
    }

    // Key-ups always reach the PCs, so a modal opening mid-keystroke never leaves a key held on them
    if (activeTab_ == ActiveTab::RemoteSession && focusedField_ == FocusedField::RemoteCanvas && remoteInputEnabled_ && (!isDown || !anyModalActive())) {
        flushPendingMouseMove();
        network_.sendKeyEvent(vk, scan, isDown, isExtended);
    }

    if (activeTab_ == ActiveTab::Fleet && (!isDown || !anyModalActive())) {
        if (fleetTypeAll_) {
            // Ctrl+V pastes this PC's clipboard everywhere: each PC gets the text before the V arrives
            if (isDown && vk == 'V' && shell_->isKeyDown(VK_CONTROL)) fleet_.pushClipboardToAll();
            fleet_.sendKeyToAll(vk, scan, isDown, isExtended);
        } else if (fleetFocused_ != 0) {
            fleet_.sendKeyTo(fleetFocused_, vk, scan, isDown, isExtended);
        }
    }
}

void AppUi::switchToSessionTab(uint32_t tabId, bool force, bool silent) {
    if (tabId == 0) return;
    if (!force && tabId == sessionTabs_.activeTabId()) return;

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
        hardResetViewerUiState();
        if (!newTab->targetInput.empty()) {
            network_.connectToRemote(newTab->targetInput, newTab->password, newTab->requirePairedDeskId);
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
        rewindBuffer_.clear();
        showRewindScrubber_ = false;
        rewindFrozen_ = false;
        rewindOffsetMs_ = 0;
        prevViewerState_ = ViewerConnectionState::Disconnected;
        network_.disconnectViewer();
        hardResetViewerUiState();
    }

    sessionTabs_.closeTab(tabId);

    if (sessionTabs_.tabCount() > 0) {
        if (wasActive && !quiet) {
            switchToSessionTab(sessionTabs_.activeTabId(), true);
        }
        if (!quiet) showToast("Closed tab: " + tabName);
    } else {
        frameBufferBgra_.clear();
        frameBufferW_ = 0;
        frameBufferH_ = 0;
        displayedFrameSeq_ = 0;
        releaseImage(remoteBitmap_);
        bitmapW_ = 0;
        bitmapH_ = 0;
        if (!quiet) {
            switchTab(ActiveTab::Dashboard);
            showToast("All session tabs closed");
        }
    }

    shell_->invalidate();
}

void AppUi::initiateConnection() {
    if (showUpdateRequiredModal_) {
        showToast("Update required to connect to remote sessions!", true);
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
        showToast("Enter a 9-digit Desk ID", true);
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
    }
    remotePasswordInput_.clear();

    switchToSessionTab(targetTabId, true);
}

void AppUi::openSendFileDialog() {
    shell_->chooseOpenFile("Send File", "All Files", "*.*", [this](std::optional<std::string> path) {
        if (!path) return;
        if (network_.sendFile(*path) > 0) {
            drawerTab_ = DrawerTab::FilesAndClip;
            showFileDrawer_ = true;
            showToast("Sending file...");
        } else {
            showToast("No active session", true);
        }
    });
}

void AppUi::openPickFolderDialog(std::string& outPath) {
    // outPath is a member of this AppUi, so it outlives a dialog that answers later
    shell_->chooseFolder("Select Folder to Synchronize", [&outPath](std::optional<std::string> path) {
        if (path) outPath = *path;
    });
}

bool AppUi::saveBgraSnapshotToBmp(const uint8_t* bgra, size_t bgraSize, int w, int h,
                                  const std::string& prefix, std::string& outFileName) {
    if (!bgra || w <= 0 || h <= 0) return false;
    const uint64_t rowStride = static_cast<uint64_t>(w) * 4ULL;
    const uint64_t imgSize64 = rowStride * static_cast<uint64_t>(h);
    if (imgSize64 == 0 || imgSize64 > UINT32_MAX - (sizeof(BmpFileHeader) + sizeof(BmpInfoHeader))) return false;
    if (bgraSize < imgSize64) return false;
    const uint32_t imgSize = static_cast<uint32_t>(imgSize64);

    std::string dir = network_.fileTransferManager().receiveDirectory();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    outFileName = prefix + "_" + std::to_string(shell_->nowMs()) + ".bmp";
    std::filesystem::path fullPath = std::filesystem::path(dir) / outFileName;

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
        showToast("No video frame available yet", true);
        return;
    }

    std::string fileName;
    if (saveBgraSnapshotToBmp(frameBufferBgra_.data(), frameBufferBgra_.size(), frameBufferW_, frameBufferH_, "Screenshot", fileName)) {
        showToast("Saved " + fileName);
    } else {
        showToast("Failed to save screenshot", true);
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
            showToast("Recording saved: " + fname + " (" + szBuf + ") • Review in Player");
        } else {
            showToast("Recording saved: " + fname + " • Review in Player");
        }
        shell_->invalidate();
    } else {
        if (frameBufferBgra_.empty() || frameBufferW_ <= 0 || frameBufferH_ <= 0) {
            showToast("No active remote video stream to record", true);
            return;
        }

        std::string dir = network_.fileTransferManager().receiveDirectory();
        std::filesystem::path recDir = std::filesystem::path(dir) / "Recordings";
        std::error_code ec;
        std::filesystem::create_directories(recDir, ec);

        std::time_t nowT = std::time(nullptr);
        std::tm st{};
        bool tmOk = false;
#if defined(_WIN32)
        tmOk = (localtime_s(&st, &nowT) == 0);
#else
        tmOk = (localtime_r(&nowT, &st) != nullptr);
#endif
        char nameBuf[128];
        if (tmOk) {
            std::snprintf(nameBuf, sizeof(nameBuf), "Recording_%04d-%02d-%02d_%02d-%02d-%02d.avi",
                          st.tm_year + 1900, st.tm_mon + 1, st.tm_mday, st.tm_hour, st.tm_min, st.tm_sec);
        } else {
            std::snprintf(nameBuf, sizeof(nameBuf), "Recording_%llu.avi",
                          static_cast<unsigned long long>(shell_->nowMs()));
        }

        std::filesystem::path fullPath = recDir / nameBuf;
        if (sessionRecorder_.startRecording(fullPath.string(), frameBufferW_, frameBufferH_, 30,
                                            &SessionRecorder::steadyNowMs)) {
            sessionRecorder_.pushFrame(frameBufferBgra_.data(), frameBufferW_, frameBufferH_);
            showToast("Screen recording started");
            shell_->invalidate();
        } else {
            showToast("Failed to start screen recording", true);
        }
    }
}

void AppUi::sendChatFromInput() {
    if (chatInput_.empty()) return;
    if (network_.sendChatMessage(chatInput_)) {
        chatInput_.clear();
        shell_->invalidate();
    } else {
        showToast("Connect to a remote desk first", true);
    }
}

void AppUi::sendTerminalFromInput() {
    if (terminalInputText_.empty()) return;
    network_.sendTerminalCommand(terminalInputText_);
    terminalInputText_.clear();
    shell_->invalidate();
}

void AppUi::toggleShortcutsModal() {
    showShortcutsModal_ = !showShortcutsModal_;
    shell_->invalidate();
}

void AppUi::showToast(const std::string& message, bool isError, uint32_t durationMs) {
    undoRemoved_.reset();
    toastText_ = message;
    toastIsError_ = isError;
    toastExpireTick_ = shell_->nowMs() + durationMs;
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

    drawCardShadow(barRect, 14.0f, 0.92f * animAlpha);
    fillRoundRect(barRect, 14.0f, withAlpha(COL_BG_CARD, 0.96f * animAlpha));
    strokeRoundRect(barRect, 14.0f, withAlpha(COL_BORDER, animAlpha), 1.2f);

    float bx = barLeft + 14.0f;
    float by = barTop + 8.0f;

    std::string timeLbl;
    if (rewindOffsetMs_ == 0) {
        timeLbl = "LIVE STREAM (60s History Available)";
    } else {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "REWIND: -%.1fs (FROZEN)", static_cast<double>(rewindOffsetMs_) / 1000.0);
        timeLbl = buf;
    }
    drawText(timeLbl, { bx, by, bx + 240.0f, by + 16.0f }, ui::FontRole::Small, withAlpha((rewindOffsetMs_ > 0) ? COL_WARNING : COL_SUCCESS, animAlpha));

    float trackY = by + 24.0f;
    float trackLeft = bx;
    float trackRight = barRight - 240.0f;
    UiRect trackRect = { trackLeft, trackY - 3.0f, trackRight, trackY + 3.0f };
    fillRoundRect(trackRect, 3.0f, withAlpha(COL_BG_SUBTLE, animAlpha));
    strokeRoundRect(trackRect, 3.0f, withAlpha(COL_BORDER, animAlpha), 1.0f);

    float frac = std::clamp(1.0f - static_cast<float>(rewindOffsetMs_) / 60000.0f, 0.0f, 1.0f);
    float thumbX = trackLeft + frac * (trackRight - trackLeft);

    UiRect activeTrack = { trackLeft, trackY - 3.0f, thumbX, trackY + 3.0f };
    fillRoundRect(activeTrack, 3.0f, withAlpha(COL_PRIMARY_ACCENT, animAlpha));

    UiRect thumbHandle = { thumbX - 6.0f, trackY - 8.0f, thumbX + 6.0f, trackY + 8.0f };
    fillRoundRect(thumbHandle, 6.0f, withAlpha(rgba(255, 255, 255, 1.0f), animAlpha));
    strokeRoundRect(thumbHandle, 6.0f, withAlpha(COL_PRIMARY_ACCENT, animAlpha), 1.5f);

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
               5.0f, [this]() {
                   rewindOffsetMs_ = std::min<int64_t>(60000, rewindOffsetMs_ + 1000);
                   rewindFrozen_ = true;
                   uint64_t actualTs = 0;
                   rewindBuffer_.getFrameAtOffset(rewindOffsetMs_, rewindCachedFrameBgra_, rewindCachedW_, rewindCachedH_, actualTs);
                   shell_->invalidate();
               }, ui::FontRole::Small, true, withAlpha(COL_BORDER, animAlpha));

    UiRect stepNextBtn = { stepPrevBtn.right + 4.0f, btnY, stepPrevBtn.right + 36.0f, btnY + btnH };
    drawButton("btn_rewind_next", stepNextBtn, "+1s",
               withAlpha(COL_SEC_BTN_BG, animAlpha), withAlpha(COL_SEC_BTN_HV, animAlpha), withAlpha(COL_TEXT_PRIMARY, animAlpha),
               5.0f, [this]() {
                   rewindOffsetMs_ = std::max<int64_t>(0, rewindOffsetMs_ - 1000);
                   rewindFrozen_ = (rewindOffsetMs_ > 0);
                   if (rewindFrozen_) {
                       uint64_t actualTs = 0;
                       rewindBuffer_.getFrameAtOffset(rewindOffsetMs_, rewindCachedFrameBgra_, rewindCachedW_, rewindCachedH_, actualTs);
                   }
                   shell_->invalidate();
               }, ui::FontRole::Small, true, withAlpha(COL_BORDER, animAlpha));

    UiRect copyBtn = { stepNextBtn.right + 6.0f, btnY, stepNextBtn.right + 76.0f, btnY + btnH };
    drawButton("btn_rewind_copy", copyBtn, "Snapshot",
               withAlpha(COL_SEC_BTN_BG, animAlpha), withAlpha(COL_SEC_BTN_HV, animAlpha), withAlpha(COL_TEXT_PRIMARY, animAlpha),
               5.0f, [this]() {
                   const auto& buf = rewindFrozen_ ? rewindCachedFrameBgra_ : frameBufferBgra_;
                   int sw = rewindFrozen_ ? rewindCachedW_ : frameBufferW_;
                   int sh = rewindFrozen_ ? rewindCachedH_ : frameBufferH_;
                   std::string fileName;
                   if (saveBgraSnapshotToBmp(buf.data(), buf.size(), sw, sh, "RewindSnapshot", fileName)) {
                       showToast("Snapshot saved: " + fileName);
                   } else {
                       showToast("Failed to save snapshot", true);
                   }
               }, ui::FontRole::Small, true, withAlpha(COL_BORDER, animAlpha), withAlpha(COL_TEXT_ACCENT, animAlpha));

    UiRect liveBtn = { copyBtn.right + 6.0f, btnY, copyBtn.right + 58.0f, btnY + btnH };
    drawButton("btn_rewind_live", liveBtn, "Live",
               withAlpha((rewindOffsetMs_ == 0) ? COL_SUCCESS : COL_PRIMARY_ACCENT, animAlpha),
               withAlpha((rewindOffsetMs_ == 0) ? COL_SUCCESS : COL_PRIMARY_ACCENT_HV, animAlpha),
               withAlpha(COL_TEXT_ON_ACCENT, animAlpha), 5.0f, [this]() {
                   rewindOffsetMs_ = 0;
                   rewindFrozen_ = false;
                   showRewindScrubber_ = false;
                   displayedFrameSeq_ = 0;
                   { releaseImage(remoteBitmap_); bitmapW_ = 0; bitmapH_ = 0; }
                   showToast("Snapped to live stream");
                   shell_->invalidate();
               }, ui::FontRole::Small);
}

void AppUi::drawOmnibarModal(float width, float height, float modalProgress) {
    if (!showOmnibarModal_ && modalProgress <= 0.005f) return;
    float alpha = std::clamp(modalProgress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(20, 18, 16, 0.65f * alpha));

    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "modal_omni_scrim", [this]() {
        showOmnibarModal_ = false;
        focusedField_ = FocusedField::None;
    }, false });

    float mw = 640.0f;
    float mh = omnibarHasOutput_ ? 460.0f : 288.0f;
    UiRect modal = { (width - mw) * 0.5f, (height - mh) * 0.5f, (width + mw) * 0.5f, (height + mh) * 0.5f };

    clickRegions_.push_back({ modal, "modal_omni_absorb", []() {}, false });

    float scale = 0.95f + 0.05f * modalProgress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, (ui::Point{modal.centerX(), modal.centerY()}).x, (ui::Point{modal.centerX(), modal.centerY()}).y));

    drawCardSurface(modal, 16.0f, alpha);

    float mx = modal.left + 20.0f;
    float mrx = modal.right - 20.0f;
    float my = modal.top + 16.0f;

    UiRect searchBox = { mx, my, mrx - 36.0f, my + 38.0f };
    drawTextField("field_omni_search", FocusedField::OmnibarInput, searchBox,
                  omnibarQuery_, "Search commands, like ipconfig or ping", false);

    UiRect closeBtn = { mrx - 30.0f, my + 4.0f, mrx, my + 34.0f };
    drawButton("modal_omni_close", closeBtn, "\xC3\x97", ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 8.0f, [this]() {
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

            drawText(cmd.title, { catBadge.right + 10.0f, itemR.top + 6.0f, itemR.right - 170.0f, itemR.bottom - 6.0f },
                     isSel ? ui::FontRole::BodyBold : ui::FontRole::Body, COL_TEXT_PRIMARY, ui::HAlign::Leading, ui::VAlign::Center);
            drawText(cmd.commandLine, { itemR.right - 166.0f, itemR.top + 6.0f, itemR.right - 10.0f, itemR.bottom - 6.0f },
                     ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Trailing, ui::VAlign::Center);

            clickRegions_.push_back({ itemR, "omni_item_" + std::to_string(i), [this, i, cmd]() {
                omnibarSelectedIndex_ = i;
                network_.sendCommandPaletteExec(cmd.commandLine);
                omnibarLastOutput_ = "Executing: " + cmd.commandLine + "...";
                omnibarHasOutput_ = true;
            }});
        }
    }

    my += listH + 10.0f;

    if (omnibarHasOutput_) {
        UiRect outBox = { mx, my, mrx, modal.bottom - 16.0f };
        // Same console colours as the drawer terminal, in both themes
        fillRoundRect(outBox, 8.0f, rgba(30, 26, 23));

        std::string outHdr = "Output \xC2\xB7 exit code " + std::to_string(omnibarLastExitCode_);
        drawText(outHdr, { outBox.left + 10.0f, outBox.top + 8.0f, outBox.right - 10.0f, outBox.top + 22.0f },
                 ui::FontRole::Small, rgba(176, 164, 150));

        std::string displayOut = omnibarLastOutput_.empty() ? "No output." : omnibarLastOutput_;
        if (displayOut.size() > 500) {
            displayOut = displayOut.substr(0, 500) + "...";
        }
        drawText(displayOut, { outBox.left + 10.0f, outBox.top + 26.0f, outBox.right - 10.0f, outBox.bottom - 8.0f },
                 ui::FontRole::Mono, rgba(232, 222, 208), ui::HAlign::Leading, ui::VAlign::Top);
    }

    canvas_->setTransform(ui::Transform2D::identity());
}

void AppUi::toggleFullscreen() {
    if (glide_ && glide_->inside) {   // in a glide, leaving full screen and going home are the same thing
        glideHomeNow(shell_->nowMs());
        return;
    }
    if (shell_->setFullscreen(!isFullscreen_)) {
        isFullscreen_ = !isFullscreen_;
        sessMore_ = false;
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
                toast = name + " no longer trusts this PC; pair again by connecting normally";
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
void AppUi::drawHostPermissionCard(const UiRect& box, const ui::HostPermissionCard& card, float alpha) {
    const float x = box.left + 18.0f, rx = box.right - 18.0f;
    float y = box.top + 14.0f;
    canvas_->pushClip(box);   // a short window shows the top of the card instead of spilling out of the box
    drawText(card.title, { x, y, rx, y + 24.0f }, ui::FontRole::Subheading, withAlpha(COL_TEXT_PRIMARY, alpha));
    y += 28.0f;
    const float bodyH = canvas_->measureTextBlock(card.body, ui::FontRole::Tooltip, rx - x).y;
    drawText(card.body, { x, y, rx, y + bodyH }, ui::FontRole::Tooltip, withAlpha(COL_TEXT_SECONDARY, alpha));
    y += bodyH + 12.0f;
    for (const auto& row : card.rows) {
        const size_t colon = row.label.find(": ");
        const std::string name = colon == std::string::npos ? row.label : row.label.substr(0, colon);
        const std::string what = colon == std::string::npos ? std::string() : row.label.substr(colon + 2);
        const float btnW = 76.0f;
        drawText(name, { x, y, rx - btnW - 8.0f, y + 18.0f }, ui::FontRole::BodyBold, withAlpha(COL_TEXT_PRIMARY, alpha));
        drawText(what, { x, y + 18.0f, rx - btnW - 8.0f, y + 36.0f }, ui::FontRole::Small, withAlpha(COL_TEXT_SECONDARY, alpha));
        drawButton(row.which == ui::HostPermission::ScreenRecording ? "btn_perm_screen" : "btn_perm_access",
                   { rx - btnW, y + 3.0f, rx, y + 33.0f }, "Allow...",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
                   [this, which = row.which]() { openHostPermission(which); }, ui::FontRole::Small);
        y += 42.0f;
    }
    if (card.needsRestart) {
        drawButton("btn_perm_restart", { x, y + 2.0f, rx, y + 34.0f }, "Restart CppDesk",
                   COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
                   [this]() { shell_->relaunchApp(); }, ui::FontRole::Small);
    }
    canvas_->popClip();
}

void AppUi::onFocusChanged(bool focused) {
    if (focused) systemReducedMotion_ = shell_->systemPrefersReducedMotion();
    if (!focused) {
        mouseLeftDown_ = false;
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
    if (hoveredIsTextInput_) return ui::CursorShape::IBeam;
    if (!hoveredWidgetId_.empty()) return ui::CursorShape::Hand;
    return ui::CursorShape::Arrow;
}

void AppUi::onResized() {
    railIndInit_ = false;
    activeTooltipText_.clear();
    tooltipAnimT_ = 0.0f;
    tooltipAnimVel_ = 0.0f;
    shell_->invalidate();
}

void AppUi::onTick() {
    uint64_t tickNow = shell_->nowMs();
    if (sessionRecorder_.writeFailed()) {
        if (!recordingFailureReported_) {
            recordingFailureReported_ = true;
            showToast("Recording stopped: the file could not be written. Is the disk full?", true);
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
                showToast(doneMsg, true);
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
            std::string cleanVer = mismatch.hostVer;
            if (!cleanVer.empty() && (cleanVer[0] == 'v' || cleanVer[0] == 'V')) {
                cleanVer = cleanVer.substr(1);
            }
            latestUpdateInfo_.latestVersion = cleanVer;
            triggerUpdateCheck(false);
            shell_->invalidate();
        }
        for (const auto& senderVersion : notices) {
            showToast("Notice from Viewer: Upgrade to CppDesk v" + senderVersion + " recommended.");
        }
    }
    if (const wayland::ShareNotice notice = currentShareNotice();
        notice.state != shareNoticeSeen_.state || notice.reason != shareNoticeSeen_.reason) {
        shareNoticeSeen_ = notice;
        if (wayland::isShareEnd(notice.state) && !snapshotShareNotice_) {   // the host ended the session: say why
            showToast(wayland::describeShareNotice(notice).title + ", so the viewer was disconnected.", true);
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
    if (activeTab_ == ActiveTab::Settings && settingsSection_ == SettingsSection::SystemService &&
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
        scaleMode_ = static_cast<ScaleMode>(std::clamp<int>(identity_.settings().defaultScaleMode, 0, 3));
        if (vStats.remoteAddress.find("127.0.0.1") != std::string::npos ||
            vStats.remoteDeskId == identity_.deskId()) {
            remoteInputEnabled_ = false;
            if (!glideHome) showToast("Connected on same PC. View-Only enabled (F8 to toggle).");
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
        rewindBuffer_.clear();
        showRewindScrubber_ = false;
        rewindFrozen_ = false;
        rewindOffsetMs_ = 0;
        if (notificationMgr_) {
            std::string hName = prevViewerHostname_.empty() ? "Remote Desktop" : peerName(prevViewerHostname_);
            notificationMgr_->notify(NotificationType::SessionDropped, "Session Disconnected",
                                     "Remote session with " + hName + " ended.", identity_.settings());
        }
        SessionTab* activeTab = sessionTabs_.activeTab();
        if (activeTab) {
            activeTab->state = ViewerConnectionState::Disconnected;
        }
        if (sessionTabs_.tabCount() <= 1) {
            hardResetViewerUiState();
            sessionTabs_.closeAllTabs();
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
    }
    prevViewerState_ = vStats.state;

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
        std::string caller = hostStatus.viewerHostname.empty() ? "Remote User" : peerName(hostStatus.viewerHostname);
        notificationMgr_->notify(NotificationType::IncomingConnection, "Paired PC connected",
                                 caller + " (" + CryptoUtils::formatDeskId(hostStatus.viewerDeskId) + ") connected without a password (paired).",
                                 identity_.settings());
    }
    if (prevHostActive_ && !hostStatus.active) {
        if (notificationMgr_) {
            std::string cName = prevHostClientName_.empty() ? "Remote Client" : prevHostClientName_;
            notificationMgr_->notify(NotificationType::SessionDropped, "Client Disconnected",
                                     cName + " disconnected from your desktop.", identity_.settings());
        }
    }
    if (hostStatus.active) {
        prevHostClientName_ = peerName(hostStatus.viewerHostname);
    }
    prevHostActive_ = hostStatus.active;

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
                    msgs.back().senderName.empty() ? "New Chat Message" : profile::splitWireName(msgs.back().senderName).name,
                    msgs.back().text,
                    identity_.settings()
                );
            }
        }
    }
    lastSeenUnreadChat_ = unreadChat;

    const TextNotSent ownTextNotSent = network_.clipboardManager().takeTextNotSent();
    const TextNotSent fleetTextNotSent = fleet_.takeTextNotSent();
    const TextNotSent textNotSent = ownTextNotSent != TextNotSent::No ? ownTextNotSent : fleetTextNotSent;
    if (textNotSent != TextNotSent::No) {
        showToast(textNotSent == TextNotSent::TooLong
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
                    "File Transfer Complete",
                    "File '" + item.fileName + "' received successfully.",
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
            std::string title = "Incoming Connection Request";
            std::string caller = pending.callerHostname.empty() ? "Remote User" : profile::splitWireName(pending.callerHostname).name;
            std::string msg = caller + " (" + CryptoUtils::formatDeskId(pending.callerDeskId) + ") is requesting remote control.";
            notificationMgr_->notify(NotificationType::IncomingConnection, title, msg, identity_.settings());
        }
        shell_->invalidate();
    }
    prevHasPendingIncoming_ = pending.active;

    bool toastActive = (!toastText_.empty() && tickNow <= toastExpireTick_ + 500);
    bool inLiveSession = (vStats.state != ViewerConnectionState::Disconnected) ||
                         network_.hostSessionStatus().active ||
                         pending.active;

    if (hasPendingMouseMove_) {
        flushPendingMouseMove();
    }

    glideTick(tickNow, vStats, hostStatus.active);

    ++idleTickCounter_;
    bool micMonitoringActive = (activeTab_ == ActiveTab::Settings && settingsSection_ == SettingsSection::AudioVoice && network_.isVoiceMonitoring());
    if (inLiveSession || toastActive || micMonitoringActive || activeTab_ == ActiveTab::Fleet || (idleTickCounter_ % 4 == 0)) {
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
    bitmapW_ = 0;
    bitmapH_ = 0;
    recordingPlayerBitmapW_ = 0;
    recordingPlayerBitmapH_ = 0;
    for (auto& [id, img] : fleetImages_) img = {};   // seq 0 fetches the frame again for a new image
}

void AppUi::onCloseRequested() {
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
    if (!autoConnectTarget_.empty()) connectTo(autoConnectTarget_);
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
        return "Host Active";
    }
    return "Online";
}

void AppUi::onUpdateCheckDone(const UpdateInfo& info, bool manual) {
    latestUpdateInfo_ = info;
    isCheckingUpdates_ = false;
    if (!info.success) {
        updateStatusText_ = "Check failed (Offline or rate-limited)";
        if (manual) showToast("Could not check for updates", true);
    } else if (info.updateRequired) {
        std::string cleanVer = info.latestVersion;
        if (!cleanVer.empty() && (cleanVer[0] == 'v' || cleanVer[0] == 'V')) {
            cleanVer = cleanVer.substr(1);
        }
        // A newer release is advice, not a lock: LAN-only and offline users must still be able to connect.
        updateStatusText_ = "Update available: v" + cleanVer;
        if (manual) showToast("Update v" + cleanVer + " available");
    } else {
        updateStatusText_ = "CppDesk is up to date (v" + std::string(CPP_DESK_VERSION) + ")";
        if (manual) showToast("You have the latest version (v" + std::string(CPP_DESK_VERSION) + ")");
    }
    shell_->invalidate();
}

void AppUi::onScratchpadUpdate(const ScratchpadUpdatePayload& p) {
    if (focusedField_ != FocusedField::ScratchpadText) {
        scratchpadTextEdit_ = p.text;
    }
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
    constexpr float PI = 3.14159265f;
    constexpr float innerR = 0.42f;
    for (int i = 0; i < 10; ++i) {
        float angle = -PI * 0.5f + i * (PI / 5.0f);
        float r = (i % 2 == 0) ? 1.0f : innerR;
        if (i == 0) unitStar_.moveTo(r * std::cos(angle), r * std::sin(angle));
        else unitStar_.lineTo(r * std::cos(angle), r * std::sin(angle));
    }
    unitStar_.close();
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
}

unsigned AppUi::uiDpi() const {
    return static_cast<unsigned>(std::lround(shell_->dpiScale() * 96.0f));
}

void AppUi::render(ui::Canvas& canvas, float widthDip, float heightDip, double dtSec) {
    canvas_ = &canvas;
    frameWidth_ = widthDip;
    frameHeight_ = heightDip;
    if (dtSec > 0.0) {
        lastDt_ = std::clamp(static_cast<float>(dtSec), 0.001f, 0.04f);
        inlineAnimActive_ = false;
        lastAnimMoving_ = stepAnimations(lastDt_);
        // Idle frames are sparse (the step above is capped): keep the caret and pulse on wall-clock time
        animTimeSec_ += std::min(0.5f, std::max(0.0f, static_cast<float>(dtSec) - lastDt_));
    }
    if (snapshotPerFrame_) snapshotPerFrame_(*this);
    if (snapshotFrozen_) animTimeSec_ = 10.0f;
    activeTooltips_.clear();
    updateActivePalette(smoothStepEase(themeAnimT_));
    drawFrame(widthDip, heightDip);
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
    return { "dashboard_light", "dashboard_dark", "theme_mid_blend", "settings_appearance", "settings_display",
             "settings_audio", "settings_permissions", "settings_2fa", "settings_network", "settings_privacy",
             "settings_system", "settings_about", "settings_glide", "settings_profile", "session_view", "session_more_menu", "session_tabs_3", "drawer_file_transfer", "drawer_terminal", "drawer_notes",
             "drawer_file_manager", "drawer_sync", "chat_long_text", "modal_approval", "modal_approval_picture", "modal_totp", "modal_run_task",
             "modal_address_book", "modal_recording_player", "modal_omnibar", "toast", "tooltip",
             "modal_pair_offer", "settings_permissions_paired", "home_grid_select", "fleet_grid",
             "home_desks", "home_desks_pictures", "home_menu", "sessions_empty",
             // Dark twins of the screens the redesign touched (light and dark are both first-class)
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
    snapshotHostPerms_.reset();
    snapshotHostPermsReturned_ = false;
    snapshotShareNotice_.reset();
    snapshotHostStatus_.reset();
    snapshotHostMicLive_.reset();
    // The audio settings page would open the microphone; snapshots must not, and a live level meter
    // would make the output differ run to run.
    voiceMonitorAttempted_ = true;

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
    const std::pair<const char*, SettingsSection> sections[] = {
        { "settings_appearance", SettingsSection::Appearance }, { "settings_display", SettingsSection::DisplayQuality },
        { "settings_audio", SettingsSection::AudioVoice }, { "settings_permissions", SettingsSection::Permissions },
        { "settings_2fa", SettingsSection::TwoFactorAuth }, { "settings_network", SettingsSection::NetworkRelay },
        { "settings_privacy", SettingsSection::CurtainPrivacy }, { "settings_system", SettingsSection::SystemService },
        { "settings_about", SettingsSection::About }, { "settings_glide", SettingsSection::Glide },
        { "settings_profile", SettingsSection::Profile },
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
    {   // A fixed username: the rail avatar would otherwise show this machine's computer name
        AppSettings s = identity_.settings();
        s.displayName = "Jane";
        identity_.updateSettings(s);
        displayNameEdit_ = "Jane";
    }
    network_.injectViewerFrameForTest({}, 0, 0);
    if (name == "dashboard_light") {
        activeTab_ = ActiveTab::Dashboard;
    } else if (name == "dashboard_dark") {
        setDark(true);
        activeTab_ = ActiveTab::Dashboard;
    } else if (name == "theme_mid_blend") {
        setDark(true);
        activeTab_ = ActiveTab::Dashboard;
        snapshotPerFrame_ = [](AppUi& a) { a.themeAnimT_ = 0.5f; a.themeAnimVel_ = 0.0f; };
    } else if (name == "session_view" || name == "session_more_menu") {
        if (name == "session_more_menu") { sessMore_ = true; sessMoreAnimT_ = 1.0f; }
        sessionTabs_.createTab(111222333, "111222333", "Office");   // a live session, else Sessions shows its empty state
        activeTab_ = ActiveTab::RemoteSession;
        network_.injectViewerFrameForTest(remoteFrame(), 1920, 1080);
    } else if (name == "session_tabs_3") {
        sessionTabs_.createTab(111222333, "111222333", "Office");
        sessionTabs_.createTab(444555666, "444555666", "Build Server");
        sessionTabs_.createTab(777888999, "777888999", "Home");
        activeTab_ = ActiveTab::RemoteSession;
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
        viewer.viewerHostname = "Dana \xC2\xB7 Office";   // the ACTIVE SESSION card shows the username only
        viewer.viewerIp = "192.168.1.20";
        snapshotHostStatus_ = viewer;
        snapshotHostMicLive_ = true;
    } else if (name == "modal_approval" || name == "modal_approval_picture") {
        activeTab_ = ActiveTab::Dashboard;
        if (name == "modal_approval_picture") snapshotCallerPicture_ = syntheticPicture(60);
        snapshotPerFrame_ = [](AppUi& a) { a.modalAnimT_ = 1.0f; a.modalAnimVel_ = 0.0f; };
    } else if (name == "modal_totp") {
        showTotpModal_ = true;
    } else if (name == "modal_run_task") {
        showRunTaskModal_ = true;
    } else if (name == "modal_address_book") {
        showAddressBookEditModal_ = true;
        editingDeskId_ = 111222333;
        editAliasInput_ = "Office Workstation";
    } else if (name == "modal_pair_offer") {
        showPairOfferModal_ = true;
        pairOfferName_ = "Office";
    } else if (name == "settings_permissions_paired") {
        activeTab_ = ActiveTab::Settings;
        settingsSection_ = SettingsSection::Permissions;
        PairedPeer p;
        p.hostname = "Office";
        p.pairedAtUnix = 1700000000;   // 2023-11-14, fixed so the render is stable
        p.deskId = kSeedViewer;
        identity_.addPairedViewer(p);
        p.hostname = "Build Server";
        p.deskId = kSeedHost;
        identity_.addPairedHost(p);
    } else if (name == "home_desks" || name == "home_desks_pictures" || name == "home_menu") {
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
            { "net.ipconfig", "Display IP Network Configuration", "Network", "ipconfig /all", false },
            { "net.ping", "Ping Public DNS (8.8.8.8)", "Network", "ping 8.8.8.8", false },
            { "sys.tasks", "List Running Processes", "System", "tasklist", false },
            { "act.reboot", "Restart Host", "Actions", "shutdown /r /t 0", true },
        };
    } else if (name == "toast") {
        showToast("Desk saved");
        toastExpireTick_ = UINT64_MAX;
    } else if (name == "tooltip") {
        activeTab_ = ActiveTab::Settings;
        settingsSection_ = SettingsSection::Appearance;
        snapshotPerFrame_ = [](AppUi& a) {
            a.activeTooltipText_ = "Blend the interface between the light and dark palettes.";
            a.activeTooltipTargetRect_ = { 600.0f, 300.0f, 640.0f, 320.0f };
            a.tooltipAnimT_ = 1.0f;
            a.tooltipAnimVel_ = 0.0f;
        };
    } else {
        for (const auto& sec : sections) {
            if (name == sec.first) {
                activeTab_ = ActiveTab::Settings;
                settingsSection_ = sec.second;
                if (sec.second == SettingsSection::Profile) focusedField_ = FocusedField::DisplayName;
            }
        }
    }
}

void AppUi::onFilesDropped(const std::vector<std::string>& paths, float dropX, float dropY) {
    if (showUpdateRequiredModal_) {
        return;
    }
    if (activeTab_ == ActiveTab::Fleet) {   // onto a tile: that PC only; anywhere else in the grid: every PC
        const int i = fleetTileAt(fleetTileRects_, dropX, dropY);
        size_t sent = 0;
        for (const auto& path : paths)
            sent += (i >= 0) ? (fleet_.sendFileTo(fleetTileIds_[static_cast<size_t>(i)], path) ? 1 : 0) : fleet_.sendFileToAll(path);
        if (sent > 0) showToast("Sending " + std::to_string(paths.size()) + " file(s) to " + (i >= 0 ? "1 PC" : "every live PC"));
        else showToast("No PC in the grid is live yet", true);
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
            showToast("Dropped " + std::to_string(sentCount) + " file(s) onto Remote Desktop");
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
