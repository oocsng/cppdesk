// Deskpal: the large view of the other screen, where parts can be hidden before sending.

#include "app_ui.hpp"
#include "theme.hpp"
#include "../ai/picture.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk {

namespace {

constexpr int kLargeSide = 800;
constexpr int kThumbSide = 264;
constexpr ui::Color kHiddenFill{ ai::kHiddenBgr[2] / 255.0f, ai::kHiddenBgr[1] / 255.0f, ai::kHiddenBgr[0] / 255.0f, 1.0f };
constexpr ui::Color kHiddenInk{ 0.10f, 0.10f, 0.10f, 1.0f };

bool sameRect(const UiRect& a, const UiRect& b) { return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom; }

} // namespace

void AppUi::paintAskShot(AskShot& shot) {
    if (!shot.sourceBgra || shot.sourceW <= 0 || shot.sourceH <= 0) return;
    std::vector<uint8_t> shown;
    shot.pic = ai::makePicture(shot.sourceBgra->data(), shot.sourceW, shot.sourceH, shot.part, ai::kPictureLongSide, &shown, shot.hidden);
    // The two previews come from the painted picture and are not packed: only the first one is sent
    shot.large = ai::smaller(shown, shot.pic.w, shot.pic.h, kLargeSide, shot.largeW, shot.largeH);
    shot.small = ai::smaller(shown, shot.pic.w, shot.pic.h, kThumbSide, shot.smallW, shot.smallH);
    shot.black = ai::isBlack(shown);
    shot.changed = false;
    shot.no = ++askShots_;
    ++askPacks_;
}

void AppUi::alsoHide(AskShot& shot, const std::vector<UiRect>& boxes) {
    const size_t had = shot.hidden.size();
    for (const UiRect& box : boxes)
        if (std::none_of(shot.hidden.begin(), shot.hidden.end(), [&](const UiRect& r) { return sameRect(r, box); })) shot.hidden.push_back(box);
    if (shot.hidden.size() != had) paintAskShot(shot);
}

// A box made now is hidden from what already waits as well. It is never taken off there again.
void AppUi::hideInWaiting(AskTalk& t, const UiRect& box) {
    const auto hide = [&](AskQueued& q) {
        if (!q.screenOn) return;
        AskShot& s = q.shot;
        // Without a picture of its own, or with the same one as the box: the box's, painted only once
        const bool asBox = s.pic.png.empty() || (s.sourceBgra == t.shot.sourceBgra && sameRect(s.part, t.shot.part) && s.hidden.size() + 1 == t.shot.hidden.size() &&
                                                 std::equal(s.hidden.begin(), s.hidden.end(), t.shot.hidden.begin(), sameRect));
        if (asBox) {
            s = t.shot;
            s.mark.reset();
        } else {
            alsoHide(s, { box });
        }
        if (q.mark) q.mark->on = s.no;
    };
    for (AskQueued& q : t.queue) hide(q);
    if (t.sendNow) hide(*t.sendNow);
}

void AppUi::rebuildAskShot(AskTalk& t) {
    if (!t.shot.sourceBgra) return;
    paintAskShot(t.shot);
    if (t.shot.hidden.empty() && t.shot.what == AskWhat::Screen && !t.shot.black && !t.shot.pic.png.empty()) t.lastShot = t.shot.forTurn();
    shell_->invalidate();
}

void AppUi::refreshAskPicture(AskTalk& t) {
    if (!askHasFrame()) {
        showToast("Couldn't take a picture of the screen", true);
        return;
    }
    const bool old = showRewindScrubber_ && rewindFrozen_;
    const std::vector<uint8_t>& px = old ? rewindCachedFrameBgra_ : frameBufferBgra_;
    const int w = old ? rewindCachedW_ : frameBufferW_, h = old ? rewindCachedH_ : frameBufferH_;
    if (t.shot.what != AskWhat::Part) {
        t.shot.what = AskWhat::Screen;
        t.shot.part = { 0.0f, 0.0f, 1.0f, 1.0f };
    }
    t.shot.hidden.clear();
    t.shot.mark.reset();
    t.picUndoMark.clear();
    t.picNewConfirm = false;
    t.shot.sourceBgra = std::make_shared<const std::vector<uint8_t>>(px);
    t.shot.sourceW = w;
    t.shot.sourceH = h;
    t.shot.sample = askSample(t.shot.part);
    rebuildAskShot(t);
}

void AppUi::openAskPicture() {
    AskTalk* t = sessionTalk();
    if (!t) return;
    t->picHideMode = true;
    t->picMarkMode = false;
    t->picNewConfirm = false;
    t->picDrag = false;
    if ((!t->shot.hidden.empty() || t->shot.mark.has_value() || t->shot.what == AskWhat::Part) && t->shot.sourceBgra) {
        if (t->shot.large.empty()) rebuildAskShot(*t);
        t->picViewOpen = true;
        shell_->invalidate();
        return;
    }
    if (!askHasFrame()) {
        showToast("Couldn't take a picture of the screen", true);
        return;
    }
    refreshAskPicture(*t);
    if (!t->shot.pic.png.empty()) t->picViewOpen = true;
    shell_->invalidate();
}

void AppUi::drawAskPictureView(AskTalk& t, const UiRect& area, float open, bool leaving) {   // open: 0 the small picture, 1 here
    const float x = area.left, rx = area.right, w = std::max(40.0f, rx - x);
    float y = area.top;
    if (!leaving) {
        askLeftTalk_ = 0;
        drawText(askShotName(t.shot), { x, y, rx, y + 22.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    }
    y += 28.0f;

    // Measure bottom controls so the picture gets all remaining height without overlapping
    const float btnH = 30.0f, gap = 8.0f;
    const bool hasUndo = !t.shot.hidden.empty() || t.shot.mark.has_value();
    const float markInputH = !t.picNewConfirm && t.shot.mark.has_value() ? 42.0f : 0.0f;
    float ctrlH = btnH + 8.0f;
    if (t.picNewConfirm) {
        const float msgH = std::ceil(canvas_->measureTextBlock("This shows the hidden parts again.", ui::FontRole::Tooltip, w).y);
        ctrlH = msgH + 10.0f + btnH + 8.0f;
    } else {
        auto bw = [&](const char* s) { return std::ceil(canvas_->measureTextWidth(s, ui::FontRole::Small)) + 20.0f; };
        float bx = 0.0f;
        int rows = 1;
        auto addRowW = [&](const char* s) {
            const float cw = bw(s);
            if (bx > 0.0f && bx + cw > w) { bx = 0.0f; ++rows; }
            bx += cw + gap;
        };
        addRowW("Hide a part");
        addRowW("Mark a spot");
        if (hasUndo) addRowW("Undo");
        addRowW("New picture");
        addRowW("Done");
        ctrlH = markInputH + static_cast<float>(rows) * btnH + static_cast<float>(rows - 1) * 6.0f + 8.0f;
    }

    const float imgAvailH = std::max(60.0f, area.bottom - y - ctrlH - 8.0f);
    t.picViewRect = {};
    if (!t.shot.large.empty() && t.shot.largeW > 0 && t.shot.largeH > 0) {
        if (!askLargeImage_.valid() || askLargeNo_ != t.shot.no) {
            releaseImage(askLargeImage_);
            askLargeImage_ = canvas_->createImage(t.shot.largeW, t.shot.largeH, true);
            if (askLargeImage_.valid()) {
                canvas_->updateImage(askLargeImage_, t.shot.large.data(), t.shot.largeW * 4,
                                     { 0.0f, 0.0f, static_cast<float>(t.shot.largeW), static_cast<float>(t.shot.largeH) });
            }
            askLargeNo_ = t.shot.no;
        }
        askLargeUsed_ = true;
        const float sc = std::min(w / static_cast<float>(t.shot.largeW), imgAvailH / static_cast<float>(t.shot.largeH));
        const float iw = std::floor(static_cast<float>(t.shot.largeW) * sc);
        const float ih = std::floor(static_cast<float>(t.shot.largeH) * sc);
        const float il = std::floor(x + (w - iw) * 0.5f);
        UiRect img = { il, y, il + iw, y + ih };
        if (open < 1.0f) {
            const auto to = [open](float a, float b) { return a + (b - a) * open; };
            img = { to(askThumb_.left, img.left), to(askThumb_.top, img.top), to(askThumb_.right, img.right), to(askThumb_.bottom, img.bottom) };
        }
        t.picViewRect = leaving ? UiRect{} : img;
        if (askLargeImage_.valid()) canvas_->drawImage(askLargeImage_, img, 1.0f);
        if (!leaving) clickRegions_.push_back({ img, "ask_pic_canvas", []() {}, false });

        const UiRect& p = t.shot.part;
        const float pw = std::max(1.0e-6f, p.width()), ph = std::max(1.0e-6f, p.height());
        auto toImgRect = [&](const UiRect& wholeBox) {
            const float u0 = std::clamp((std::min(wholeBox.left, wholeBox.right) - p.left) / pw, 0.0f, 1.0f);
            const float v0 = std::clamp((std::min(wholeBox.top, wholeBox.bottom) - p.top) / ph, 0.0f, 1.0f);
            const float u1 = std::clamp((std::max(wholeBox.left, wholeBox.right) - p.left) / pw, 0.0f, 1.0f);
            const float v1 = std::clamp((std::max(wholeBox.top, wholeBox.bottom) - p.top) / ph, 0.0f, 1.0f);
            return UiRect{ img.left + u0 * img.width(), img.top + v0 * img.height(),
                           img.left + u1 * img.width(), img.top + v1 * img.height() };
        };
        auto drawMarkBox = [&](const UiRect& wholeBox, const std::string& note) {
            const UiRect r = toImgRect(wholeBox);
            if (r.width() < 2.0f || r.height() < 2.0f) return;
            strokeRoundRect(r.inflate(1.0f, 1.0f), 5.0f, withAlpha(COL_TEXT_ON_ACCENT, 0.85f), 2.0f);
            strokeRoundRect(r, 4.0f, COL_PRIMARY_ACCENT, 2.0f);
            if (!note.empty()) {
                const std::string pillText = shorten(note, 48);
                const float pillW = std::min(img.width() - 8.0f, std::ceil(canvas_->measureTextWidth(pillText, ui::FontRole::Small)) + 16.0f);
                const float pillH = std::max(22.0f, std::ceil(canvas_->measureTextBlock("Ag", ui::FontRole::Small, 200.0f).y) + 6.0f);
                const float pl = (r.right + 6.0f + pillW <= img.right - 4.0f) ? r.right + 6.0f
                               : std::clamp(r.left, img.left + 4.0f, std::max(img.left + 4.0f, img.right - pillW - 4.0f));
                const float pt = (r.right + 6.0f + pillW <= img.right - 4.0f) ? std::clamp(r.top, img.top + 4.0f, std::max(img.top + 4.0f, img.bottom - pillH - 4.0f))
                               : (r.bottom + 4.0f + pillH <= img.bottom - 4.0f ? r.bottom + 4.0f : std::max(img.top + 4.0f, r.top - pillH - 4.0f));
                const UiRect pill{ pl, pt, pl + pillW, pt + pillH };
                fillRoundRect(pill, 6.0f, COL_PRIMARY_ACCENT);
                canvas_->pushClip(pill);
                drawText(pillText, { pill.left + 6.0f, pill.top, pill.right - 6.0f, pill.bottom }, ui::FontRole::Small, COL_TEXT_ON_ACCENT, ui::HAlign::Center, ui::VAlign::Center);
                canvas_->popClip();
            }
        };
        auto drawHiddenBox = [&](const UiRect& wholeBox) {
            const UiRect r = toImgRect(wholeBox);
            if (r.width() < 2.0f || r.height() < 2.0f) return;
            fillRoundRect(r, 2.0f, kHiddenFill);
            canvas_->pushClip(r);
            drawText("Hidden", r, ui::FontRole::Small, kHiddenInk, ui::HAlign::Center, ui::VAlign::Center);
            canvas_->popClip();
        };

        canvas_->pushClip(img);
        // Marked spot drawn BEFORE hidden boxes so a hidden box always wins where both lie
        if (t.picDrag && t.picMarkMode) {
            const float u0 = std::min(t.picDragFrom.x, t.picDragTo.x), u1 = std::max(t.picDragFrom.x, t.picDragTo.x);
            const float v0 = std::min(t.picDragFrom.y, t.picDragTo.y), v1 = std::max(t.picDragFrom.y, t.picDragTo.y);
            drawMarkBox({ p.left + u0 * pw, p.top + v0 * ph, p.left + u1 * pw, p.top + v1 * ph }, "");
        } else if (t.shot.mark) {
            drawMarkBox(t.shot.mark->box, t.shot.mark->note);
        }
        for (const UiRect& box : t.shot.hidden) drawHiddenBox(box);
        if (t.picDrag && t.picHideMode) {
            const float u0 = std::min(t.picDragFrom.x, t.picDragTo.x), u1 = std::max(t.picDragFrom.x, t.picDragTo.x);
            const float v0 = std::min(t.picDragFrom.y, t.picDragTo.y), v1 = std::max(t.picDragFrom.y, t.picDragTo.y);
            drawHiddenBox({ p.left + u0 * pw, p.top + v0 * ph, p.left + u1 * pw, p.top + v1 * ph });
        }
        canvas_->popClip();
        strokeRoundRect(img, 0.0f, COL_BORDER_ALT, 1.0f);
        y = img.bottom + 10.0f;
    }
    if (leaving) return;

    if (t.picNewConfirm) {
        const std::string warn = "This shows the hidden parts again.";
        const float msgH = std::ceil(canvas_->measureTextBlock(warn, ui::FontRole::Tooltip, w).y);
        drawText(warn, { x, y, rx, y + msgH + 2.0f }, ui::FontRole::Tooltip, COL_TEXT_PRIMARY, ui::HAlign::Leading, ui::VAlign::Top);
        y += msgH + 8.0f;
        const float cw = std::max(104.0f, std::ceil(canvas_->measureTextWidth("Cancel", ui::FontRole::Small)) + 20.0f);   // under the whole button that asked: a double click never says yes
        const float nw = std::ceil(canvas_->measureTextWidth("New picture", ui::FontRole::Small)) + 20.0f;
        drawButton("ask_pic_new_cancel", { x, y, x + cw, y + btnH }, "Cancel", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() {
            if (AskTalk* talk = sessionTalk()) talk->picNewConfirm = false;
        }, ui::FontRole::Small);
        const UiRect ok = { x + cw + gap, y, x + cw + gap + nw, y + btnH };
        drawButton("ask_pic_new_confirm", ok, "New picture", withAlpha(COL_PRIMARY_ACCENT, 0.12f), withAlpha(COL_PRIMARY_ACCENT, 0.18f), COL_TEXT_ACCENT, 7.0f, [this]() {
            if (AskTalk* talk = sessionTalk()) refreshAskPicture(*talk);
        }, ui::FontRole::Small);
        strokeRoundRect(getWidgetAnimRect("ask_pic_new_confirm", ok), 7.0f, COL_PRIMARY_ACCENT, 1.0f);
        return;
    }

    if (t.shot.mark) {
        drawAskBox("field_ask_mark", FocusedField::AiMark, { x, y, rx, y + 36.0f }, t.shot.mark->note, "What about this spot?");
        y += 42.0f;
    }

    float bx = x, by = y;
    auto placeBtn = [&](const std::string& id, const char* label, bool accent, std::function<void()> act) {
        const float bw = std::ceil(canvas_->measureTextWidth(label, ui::FontRole::Small)) + 20.0f;
        if (bx > x && bx + bw > rx) {
            bx = x;
            by += btnH + 6.0f;
        }
        const UiRect r = { bx, by, bx + bw, by + btnH };
        drawButton(id, r, label, accent ? withAlpha(COL_PRIMARY_ACCENT, 0.12f) : COL_SEC_BTN_BG,
                   accent ? withAlpha(COL_PRIMARY_ACCENT, 0.18f) : COL_SEC_BTN_HV,
                   accent ? COL_TEXT_ACCENT : COL_TEXT_PRIMARY, 7.0f, std::move(act), ui::FontRole::Small);
        if (accent) strokeRoundRect(getWidgetAnimRect(id, r), 7.0f, COL_PRIMARY_ACCENT, 1.0f);
        bx += bw + gap;
    };
    placeBtn("ask_pic_hide", "Hide a part", t.picHideMode, [this]() {
        if (AskTalk* talk = sessionTalk()) {
            talk->picHideMode = true;
            talk->picMarkMode = false;
        }
    });
    placeBtn("ask_pic_mark", "Mark a spot", t.picMarkMode, [this]() {
        if (AskTalk* talk = sessionTalk()) {
            talk->picHideMode = false;
            talk->picMarkMode = true;
        }
    });
    if (hasUndo) {
        placeBtn("ask_pic_undo", "Undo", false, [this]() {
            if (AskTalk* talk = sessionTalk()) {
                bool undoMark = false;
                if (!talk->picUndoMark.empty()) {
                    undoMark = talk->picUndoMark.back();
                    talk->picUndoMark.pop_back();
                } else {
                    undoMark = talk->shot.mark.has_value();
                }
                if (undoMark && talk->shot.mark) {
                    talk->shot.mark.reset();
                    if (focusedField_ == FocusedField::AiMark) focusedField_ = FocusedField::AiQuestion;
                } else if (!talk->shot.hidden.empty()) {
                    talk->shot.hidden.pop_back();
                    rebuildAskShot(*talk);
                }
                shell_->invalidate();
            }
        });
    }
    placeBtn("ask_pic_new", "New picture", false, [this]() {
        if (AskTalk* talk = sessionTalk()) {
            if (!talk->shot.hidden.empty()) talk->picNewConfirm = true;
            else refreshAskPicture(*talk);
        }
    });
    const float doneW = std::ceil(canvas_->measureTextWidth("Done", ui::FontRole::Small)) + 20.0f;
    if (bx > x && bx + doneW > rx) by += btnH + 6.0f;
    const float doneX = rx - doneW;
    drawButton("ask_pic_done", { doneX, by, doneX + doneW, by + btnH }, "Done", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_ACCENT, 7.0f, [this]() {
        if (AskTalk* talk = sessionTalk()) {
            talk->picViewOpen = false;
            talk->picNewConfirm = false;
            talk->picDrag = false;
        }
        focusPanel();
    }, ui::FontRole::Small);
}

bool AppUi::askPictureMouse(MouseButtonId btn, bool down, float x, float y) {
    if (!panelOpen_ || askLocked() || anyModalActive() || panelKey() == kHelpTalk) return false;
    AskTalk* t = sessionTalk();
    if (!t || !t->picViewOpen) return false;
    if (btn != MouseButtonId::Left) return t->picDrag;
    const UiRect& img = t->picViewRect;
    auto norm = [&](float px, float py) {
        return ui::Point{ std::clamp((px - img.left) / std::max(1.0f, img.width()), 0.0f, 1.0f),
                          std::clamp((py - img.top) / std::max(1.0f, img.height()), 0.0f, 1.0f) };
    };
    if (down) {
        if ((!t->picHideMode && !t->picMarkMode) || !img.contains(x, y) || img.width() <= 1.0f || img.height() <= 1.0f) return false;
        mouseLeftDown_ = true;
        t->picDrag = true;
        t->dragSend = 0;
        t->picDragFrom = t->picDragTo = norm(x, y);
        shell_->setMouseCapture(true);
        shell_->invalidate();
        return true;
    }
    if (!t->picDrag) return false;
    mouseLeftDown_ = false;
    t->picDrag = false;
    shell_->setMouseCapture(false);
    t->picDragTo = norm(x, y);
    const float u0 = std::min(t->picDragFrom.x, t->picDragTo.x), u1 = std::max(t->picDragFrom.x, t->picDragTo.x);
    const float v0 = std::min(t->picDragFrom.y, t->picDragTo.y), v1 = std::max(t->picDragFrom.y, t->picDragTo.y);
    if ((u1 - u0) * img.width() >= 6.0f && (v1 - v0) * img.height() >= 6.0f) {
        // Store in 0..1 of the WHOLE source picture, never of a cut part
        const UiRect& p = t->shot.part;
        const UiRect wholeBox = { p.left + u0 * p.width(), p.top + v0 * p.height(),
                                  p.left + u1 * p.width(), p.top + v1 * p.height() };
        if (t->picMarkMode) {
            t->shot.mark = AskMark{ wholeBox, "" };
            t->picUndoMark.erase(std::remove(t->picUndoMark.begin(), t->picUndoMark.end(), true), t->picUndoMark.end());
            t->picUndoMark.push_back(true);
            focusedField_ = FocusedField::AiMark;
            askTab_.clear();
        } else {
            t->shot.hidden.push_back(wholeBox);
            t->picUndoMark.push_back(false);
            t->picNewConfirm = false;
            rebuildAskShot(*t);
            hideInWaiting(*t, wholeBox);
        }
    }
    if (const int how = std::exchange(t->dragSend, 0)) {   // Send waited for the end of the drag
        if (how == 1) sendTyped(panelKey());
        else sendNowFromBox(panelKey());
    }
    shell_->invalidate();
    return true;
}

bool AppUi::askPictureMove(float x, float y) {
    if (!panelOpen_ || askLocked() || panelKey() == kHelpTalk) return false;
    AskTalk* t = sessionTalk();
    if (!t || !t->picViewOpen || !t->picDrag) return false;
    const UiRect& img = t->picViewRect;
    t->picDragTo = { std::clamp((x - img.left) / std::max(1.0f, img.width()), 0.0f, 1.0f),
                     std::clamp((y - img.top) / std::max(1.0f, img.height()), 0.0f, 1.0f) };
    shell_->invalidate();
    return true;
}

} // namespace cppdesk
