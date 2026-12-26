// Deskpal: pointing on the other computer's screen (local overlay only).
// Drawn on this side only over the rendered remote canvas; never touches frameBufferBgra_, recordings, screenshots, or network input.

#include "app_ui.hpp"
#include "theme.hpp"
#include "../ai/maker_api.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk {

UiRect mapAiPointToWholeNorm(const ai::AiPoint& pt, int picW, int picH, const UiRect& part) {
    if (picW <= 0 || picH <= 0) return {};
    const float fw = static_cast<float>(picW), fh = static_cast<float>(picH);
    const float pl = std::min(part.left, part.right), pr = std::max(part.left, part.right);
    const float ptTop = std::min(part.top, part.bottom), pb = std::max(part.top, part.bottom);
    const float pw = pr - pl, ph = pb - ptTop;
    return {
        pl + (static_cast<float>(pt.x) / fw) * pw,
        ptTop + (static_cast<float>(pt.y) / fh) * ph,
        pl + (static_cast<float>(pt.x + pt.w) / fw) * pw,
        ptTop + (static_cast<float>(pt.y + pt.h) / fh) * ph
    };
}

UiRect mapWholeNormToCanvas(const UiRect& wholeNorm, const UiRect& renderedCanvas) {
    return {
        renderedCanvas.left + wholeNorm.left * renderedCanvas.width(),
        renderedCanvas.top + wholeNorm.top * renderedCanvas.height(),
        renderedCanvas.left + wholeNorm.right * renderedCanvas.width(),
        renderedCanvas.top + wholeNorm.bottom * renderedCanvas.height()
    };
}

bool rectsTouch(const UiRect& a, const UiRect& b) {
    const float al = std::min(a.left, a.right), ar = std::max(a.left, a.right);
    const float at = std::min(a.top, a.bottom), ab = std::max(a.top, a.bottom);
    const float bl = std::min(b.left, b.right), br = std::max(b.left, b.right);
    const float bt = std::min(b.top, b.bottom), bb = std::max(b.top, b.bottom);
    return al <= br && ar >= bl && at <= bb && ab >= bt;
}

std::vector<uint8_t> sampleBgraRect(const std::vector<uint8_t>& bgra, int w, int h, const UiRect& normRect) {
    std::vector<uint8_t> out;
    if (w <= 0 || h <= 0 || bgra.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return out;
    constexpr int n = 40;
    out.reserve(static_cast<size_t>(n) * static_cast<size_t>(n) * 3);
    const float rl = std::min(normRect.left, normRect.right), rr = std::max(normRect.left, normRect.right);
    const float rt = std::min(normRect.top, normRect.bottom), rb = std::max(normRect.top, normRect.bottom);
    const float rw = rr - rl, rh = rb - rt;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const float fx = rl + rw * (static_cast<float>(i) + 0.5f) / n;
            const float fy = rt + rh * (static_cast<float>(j) + 0.5f) / n;
            const int x = std::clamp(static_cast<int>(fx * static_cast<float>(w)), 0, w - 1);
            const int y = std::clamp(static_cast<int>(fy * static_cast<float>(h)), 0, h - 1);
            const uint8_t* p = &bgra[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4];
            out.insert(out.end(), p, p + 3);
        }
    }
    return out;
}

bool sampleChanged(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.empty() || a.size() != b.size()) return true;
    size_t other = 0;
    for (size_t i = 0; i < a.size(); ++i) other += std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])) > 24;
    return other * 20 > a.size();   // more than a clock or a cursor
}

bool AppUi::askPointTouchesHidden(const AskTalk& t, const AskTurn& turn, const UiRect& wholeNorm) const {
    for (const UiRect& box : turn.shot.hidden) if (rectsTouch(wholeNorm, box)) return true;
    for (const UiRect& box : t.shot.hidden) if (rectsTouch(wholeNorm, box)) return true;
    return false;
}

bool AppUi::askPointBlockedByUi() const {
    return anyModalActive() || showTotpModal_ || totpSetupOpen_ || deskPopover_ || editingLocalPass_ ||
           askChoosing_ || askLocked() ||
           focusedField_ == FocusedField::RemotePassword ||
           focusedField_ == FocusedField::LocalPassword ||
           focusedField_ == FocusedField::RelayAuthKey ||
           focusedField_ == FocusedField::TotpModalCode ||
           focusedField_ == FocusedField::TotpEnrollTestCode ||
           focusedField_ == FocusedField::AiKey;
}

void AppUi::acceptAskPoint(uint32_t key, AskTalk& t, AskTurn& last, const ai::AiPoint& rawPoint) {
    if (!ai::kPointingAllowed || key == kHelpTalk || last.picW <= 0 || last.picH <= 0) return;
    const auto clean = ai::detail::sanitizeAiPoint(rawPoint, last.picW, last.picH);
    if (!clean) return;
    const UiRect part = last.shot.part.width() > 0.0f && last.shot.part.height() > 0.0f
                        ? last.shot.part : UiRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    const UiRect wholeNorm = mapAiPointToWholeNorm(*clean, last.picW, last.picH, part);
    if (askPointTouchesHidden(t, last, wholeNorm)) return;
    const std::vector<uint8_t> sentSample = !t.runningFrameBgra.empty() && t.runningFrameW > 0 && t.runningFrameH > 0
        ? sampleBgraRect(t.runningFrameBgra, t.runningFrameW, t.runningFrameH, wholeNorm)
        : askSample(wholeNorm);
    const std::vector<uint8_t> liveSample = askSample(wholeNorm);
    if (sampleChanged(sentSample, liveSample)) return;
    last.point = AskPoint{ *clean, wholeNorm, sentSample, false };
    if (panelOpen_ && activeTab_ == ActiveTab::RemoteSession && key == sessionTabs_.activeTabId() && !askLocked()) {
        t.shownPointTurn = last.no;
    }
}

void AppUi::checkAskPointsChanged(AskTalk& t) {
    for (AskTurn& a : t.turns) {
        if (!a.point || a.point->changed) continue;
        if (askPointTouchesHidden(t, a, a.point->wholeNorm) || sampleChanged(a.point->sample, askSample(a.point->wholeNorm))) {
            a.point->changed = true;
            if (t.shownPointTurn == a.no) t.shownPointTurn = 0;
            shell_->invalidate();
        }
    }
}

void AppUi::clearShownAskPoints() {
    for (auto& [k, talk] : askTalks_) talk.shownPointTurn = 0;
}

bool AppUi::dismissAskPointOnEsc() {
    if (activeTab_ != ActiveTab::RemoteSession) return false;
    AskTalk* t = sessionTalk();
    if (!t || t->shownPointTurn == 0) return false;
    t->shownPointTurn = 0;
    shell_->invalidate();
    return true;
}

void AppUi::onRemoteCanvasClickForPoint(float normX, float normY) {
    AskTalk* t = sessionTalk();
    if (!t || t->shownPointTurn == 0) return;
    for (const AskTurn& a : t->turns) {
        if (a.no != t->shownPointTurn) continue;
        if (a.point && a.point->wholeNorm.contains(normX, normY)) {
            t->shownPointTurn = 0;
            shell_->invalidate();
        }
        return;
    }
}

void AppUi::drawAskPointOverlay() {
    if (!ai::kPointingAllowed || !panelOpen_ || askPointBlockedByUi()) return;
    if (renderedCanvasRect_.width() <= 1.0f || renderedCanvasRect_.height() <= 1.0f) return;
    if (stageRect_.width() <= 1.0f || stageRect_.height() <= 1.0f) return;
    AskTalk* t = sessionTalk();
    if (!t || t->shownPointTurn == 0) return;
    const AskTurn* target = nullptr;
    for (const AskTurn& a : t->turns) {
        if (a.no == t->shownPointTurn) { target = &a; break; }
    }
    if (!target || !target->point || target->point->changed || askPointTouchesHidden(*t, *target, target->point->wholeNorm)) {
        t->shownPointTurn = 0;
        return;
    }
    const UiRect box = mapWholeNormToCanvas(target->point->wholeNorm, renderedCanvasRect_);
    if (box.right <= stageRect_.left || box.left >= stageRect_.right || box.bottom <= stageRect_.top || box.top >= stageRect_.bottom) return;
    lastPointOutline_ = box;
    canvas_->pushClip(stageRect_);
    strokeRoundRect(box.inflate(1.5f, 1.5f), 6.0f, withAlpha(COL_TEXT_ON_ACCENT, 0.85f), 2.0f);
    strokeRoundRect(box, 5.0f, COL_PRIMARY_ACCENT, 2.0f);
    const std::string& tag = target->point->point.label;
    const float tagW = 28.0f + std::ceil(canvas_->measureTextWidth(tag, ui::FontRole::Small));
    const float tipX = std::clamp(box.right - 4.0f, stageRect_.left + 4.0f, std::max(stageRect_.left + 4.0f, stageRect_.right - tagW - 4.0f));
    const float tipY = std::clamp(box.bottom - 4.0f, stageRect_.top + 4.0f, std::max(stageRect_.top + 4.0f, stageRect_.bottom - 40.0f));
    drawPointerTag(tipX, tipY, tag, 1.0f);
    canvas_->popClip();
}

} // namespace cppdesk
