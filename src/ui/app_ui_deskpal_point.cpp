// Deskpal: pointing on the other computer's screen (local overlay only).
// Drawn on this side only over the rendered remote canvas; never touches frameBufferBgra_, recordings, screenshots, or network input.

#include "app_ui.hpp"
#include "theme.hpp"
#include "../ai/maker_api.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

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

namespace {

bool toLocalTm(int64_t unixSec, std::tm& out) {
    if (unixSec <= 0) return false;
    const std::time_t tt = static_cast<std::time_t>(unixSec);
#if defined(_WIN32)
    return localtime_s(&out, &tt) == 0;
#else
    return localtime_r(&tt, &out) != nullptr;
#endif
}

} // namespace

std::string formatPlanResetLocal(int64_t resetsAt, int64_t nowSec) {
    if (resetsAt <= 0) return {};
    if (nowSec <= 0) nowSec = static_cast<int64_t>(std::time(nullptr));
    std::tm rt{}, nt{};
    if (!toLocalTm(resetsAt, rt) || !toLocalTm(nowSec, nt)) return {};
    char hhmm[16];
    std::snprintf(hhmm, sizeof(hhmm), "%02d:%02d", rt.tm_hour, rt.tm_min);
    if (rt.tm_year == nt.tm_year && rt.tm_yday == nt.tm_yday) {
        return std::string("New at ") + hhmm;
    }
    static constexpr const char* kDays[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    if (resetsAt > nowSec && resetsAt - nowSec <= 7LL * 86400 && rt.tm_wday >= 0 && rt.tm_wday < 7) {
        return std::string("New on ") + kDays[rt.tm_wday] + ", " + hhmm;
    }
    static constexpr const char* kMonths[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    const char* mon = (rt.tm_mon >= 0 && rt.tm_mon < 12) ? kMonths[rt.tm_mon] : "";
    return std::string("New on ") + std::to_string(rt.tm_mday) + " " + mon + ", " + hhmm;
}

void AppUi::drawProgressRing(float cx, float cy, float radius, float thickness, float percent, ui::Color arcColor) {
    canvas_->strokeEllipse(cx, cy, radius, radius, COL_BORDER_ALT, thickness);
    const float pct = std::clamp(percent, 0.0f, 100.0f);
    if (pct >= 99.5f) {
        canvas_->strokeEllipse(cx, cy, radius, radius, arcColor, thickness);
        return;
    }
    if (pct <= 0.5f) return;
    constexpr float kPi = 3.14159265358979323846f;
    const float startRad = -0.5f * kPi;
    const float endRad = startRad + (pct / 100.0f) * 2.0f * kPi;
    ui::Path p;
    p.moveTo(cx, cy - radius);
    p.arcTo(cx + radius * std::cos(endRad), cy + radius * std::sin(endRad), radius, true, pct > 50.0f);
    canvas_->strokePath(p, arcColor, thickness);
}

void AppUi::drawPlanCard(const UiRect& panelRect, const ai::AiPlanUsage& plan) {
    if (plan.limits.empty() || planRingRect_.width() <= 0.0f) return;
    const float pad = 16.0f;
    const float cardW = std::min(std::max(180.0f, panelRect.width() - 28.0f), 356.0f);
    const float innerW = std::max(80.0f, cardW - pad * 2.0f);
    const char* const footer = "Counts everything you do with Claude, not only Deskpal.";
    const float footerH = std::ceil(canvas_->measureTextBlock(footer, ui::FontRole::Tooltip, innerW).y);
    const float ringR = 21.0f;
    const float rowH = 48.0f, rowGap = 10.0f;
    const float rowsH = static_cast<float>(plan.limits.size()) * rowH + static_cast<float>(plan.limits.size() - 1) * rowGap;
    const float cardH = pad + 24.0f + 12.0f + rowsH + 12.0f + 1.0f + 10.0f + footerH + pad;
    const float cardR = panelRect.right - 14.0f;
    const float cardL = std::max(panelRect.left + 14.0f, cardR - cardW);
    const float minTop = panelTop() + 4.0f;
    const float anchorBottom = planBoxTop_ > 0.0f ? planBoxTop_ - 8.0f : planRingRect_.top - 8.0f;
    const float cardB = std::max(minTop + cardH, anchorBottom);
    const float cardT = std::max(minTop, cardB - cardH);
    const UiRect card{ cardL, cardT, cardR, cardT + cardH };

    drawCardShadow(card, 12.0f, 1.0f);
    fillRoundRect(card, 12.0f, COL_BG_CARD);
    strokeRoundRect(card, 12.0f, COL_BORDER, 1.0f);
    clickRegions_.push_back({ card, "ask_plan_card", []() {}, false });

    float y = card.top + pad;
    const float x = card.left + pad, rx = card.right - pad;
    drawText("Your Claude plan", { x, y, rx, y + 24.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    y += 36.0f;

    for (size_t i = 0; i < plan.limits.size(); ++i) {
        const auto& lim = plan.limits[i];
        const float pct = std::clamp(lim.percent, 0.0f, 100.0f);
        const bool high = pct >= 80.0f;
        const ui::Color arcCol = high ? COL_DANGER_TEXT : COL_PRIMARY_ACCENT;
        const float rcx = x + ringR + 2.0f, rcy = y + rowH * 0.5f;
        drawProgressRing(rcx, rcy, ringR, 3.0f, pct, arcCol);
        const std::string pctStr = std::to_string(static_cast<int>(std::lround(pct))) + "%";
        drawText(pctStr, { rcx - ringR, rcy - 11.0f, rcx + ringR, rcy + 11.0f }, ui::FontRole::Small,
                 high ? COL_DANGER_TEXT : COL_TEXT_PRIMARY, ui::HAlign::Center, ui::VAlign::Center);
        const float tx = x + ringR * 2.0f + 16.0f;
        const std::string when = formatPlanResetLocal(lim.resetsAt);
        if (when.empty()) {
            drawText(lim.name, { tx, y, rx, y + rowH }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        } else {
            drawText(lim.name, { tx, y + 3.0f, rx, y + 24.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            drawText(when, { tx, y + 25.0f, rx, y + rowH }, ui::FontRole::Tooltip, COL_TEXT_MUTED);
        }
        y += rowH + (i + 1 < plan.limits.size() ? rowGap : 0.0f);
    }

    y += 12.0f;
    fillRoundRect({ x, y, rx, y + 1.0f }, 0.0f, COL_BORDER);
    y += 11.0f;
    drawText(footer, { x, y, rx, y + footerH + 2.0f }, ui::FontRole::Tooltip, COL_TEXT_MUTED, ui::HAlign::Leading, ui::VAlign::Top);
}

} // namespace cppdesk
