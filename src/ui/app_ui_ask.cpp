// What Deskpal says and is asked: the talks, the picture of the other screen, choosing a part of it, and the page they are on.

#include "app_ui.hpp"
#include "help_places.hpp"
#include "text_input.hpp"
#include "theme.hpp"
#include "vk_codes.hpp"
#include "../ai/attach.hpp"
#include "../ai/json_text.hpp"
#include "../ai/picture.hpp"
#include "../core/profile.hpp"
#include "../core/secret_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <future>

namespace cppdesk {

namespace {

constexpr size_t kMaxAskTurns = 10, kMaxQuestion = 4000, kMaxMessage = 16384, kMaxQueue = 5;
constexpr int kThumbSide = 264;
const char* const kCheckLine = "AI answers can be wrong. Check before you act.";
const char* const kSpeechOff = "Voice typing is switched off in the Windows settings of this PC.";

bool blank(const std::string& s) { return s.find_first_not_of(" \t\r\n") == std::string::npos; }

// Files come back into the box behind what was added meanwhile, as far as there is room
template <class Talk, class Files>
void giveBackFiles(Talk& t, Files& files) {
    for (auto& o : files) {
        const auto pictures = std::count_if(t.own.begin(), t.own.end(), [](const auto& a) { return a.picture(); });
        if (t.own.size() >= ai::kMaxAttachments || (o.picture() && static_cast<size_t>(pictures) >= ai::kMaxOwnPictures)) t.ownSay = "Add your files again.";
        else t.own.push_back(std::move(o));
    }
}

// How many characters of each file go, when the text of a question's files is too long together; true per file that loses some
template <class Files>
std::vector<bool> onlyBeginning(const Files& own) {
    std::vector<size_t> chars;
    for (const auto& o : own) chars.push_back(o.chars);
    const std::vector<size_t> shares = ai::textShares(chars);
    std::vector<bool> out;
    size_t i = 0;
    for (const auto& o : own) {
        out.push_back(o.cut || shares[i] < chars[i]);
        ++i;
    }
    return out;
}

// Old words come back before what was typed since, on their own line; true when they did not all fit
bool putBack(std::string& box, std::string old, size_t maxLen) {
    if (blank(old)) return false;
    if (!blank(box)) old += "\n" + box;
    box.clear();
    textinput::appendUtf8Text(box, old, maxLen, true);
    return old.size() > maxLen;
}

// Under a hidden box altogether: the spot does not go along
bool spotHidden(const UiRect& spot, const std::vector<UiRect>& hidden) {
    const float l = std::min(spot.left, spot.right), r = std::max(spot.left, spot.right), t = std::min(spot.top, spot.bottom), b = std::max(spot.top, spot.bottom);
    return std::any_of(hidden.begin(), hidden.end(), [&](const UiRect& h) {
        return std::min(h.left, h.right) <= l && std::max(h.left, h.right) >= r && std::min(h.top, h.bottom) <= t && std::max(h.top, h.bottom) >= b;
    });
}

bool takeKeysOut(std::string& s) {
    std::string clean = withoutKeys(s);
    if (clean == s) return false;
    s = std::move(clean);
    return true;
}

std::string detailsOf(const SystemDiagnosticsPayload& d) {
    char buf[200];
    const double gb = 1024.0 * 1024.0 * 1024.0;
    std::string out = d.osVersion + ".";
    if (d.ramTotalBytes > 0) {
        std::snprintf(buf, sizeof(buf), " Memory: %.1f of %.1f GB used.", static_cast<double>(d.ramUsedBytes) / gb, static_cast<double>(d.ramTotalBytes) / gb);
        out += buf;
    }
    if (d.diskTotalBytes > 0) {
        std::snprintf(buf, sizeof(buf), " Disk: %.0f of %.0f GB used.", static_cast<double>(d.diskUsedBytes) / gb, static_cast<double>(d.diskTotalBytes) / gb);
        out += buf;
    }
    const unsigned long long hours = d.uptimeSeconds / 3600;
    if (hours < 1) out += " Running for less than an hour.";
    else if (hours < 72) out += " Running for " + std::to_string(hours) + (hours == 1 ? " hour." : " hours.");
    else out += " Running for " + std::to_string(hours / 24) + " days.";
    return out;
}

constexpr float kAskToEnd = 1.0e6f;   // scroll: as far as it goes
// An answer is written out at an even pace: what has come is all there kAskCatchUp + kAskWord later, under 300 ms
constexpr float kAskCatchUp = 0.22f, kAskWord = 0.06f;

// Where the words that reach n end: after the next blank, or at the next letter when none comes soon
size_t wordEnd(const std::string& s, size_t n) {
    if (n >= s.size()) return s.size();
    const size_t gap = s.find_first_of(" \n", n);
    if (gap != std::string::npos && gap - n < 40) return gap + 1;
    while (n < s.size() && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) ++n;
    return n;
}

// Calls found(start, end, place) for every "[id]" that is exactly the id of a place
template <class F> void eachPlace(const std::string& text, F found) {
    for (size_t at = text.find('['); at != std::string::npos; at = text.find('[', at + 1)) {
        const size_t end = text.find(']', at);
        if (end == std::string::npos) return;
        const std::string id = text.substr(at + 1, end - at - 1);
        for (const HelpPlace& p : helpPlaces()) if (p.id == id) found(at, end + 1, p);
    }
}

// Every state picture of the page needs an AI that is set up; this one asks nobody
struct SnapshotAi : ai::AiService {
    bool usable = true, plan = false;
    bool codeOffered = false, codeOn = false;   // Claude Code
    bool moreModels = false;
    std::optional<ai::AiPlanUsage> planData;
    bool ready() const override { return usable; }
    ai::AiChoice choice() const override {
        ai::AiChoice c;
        if (plan || codeOn) c.way = ai::Way::Account;
        if (codeOn) {
            c.maker = ai::Maker::Claude;
            c.claudeCode = "2.1.354";
        }
        return c;
    }
    void choose(const ai::AiChoice&) override {}
    bool testKey(ai::Maker, ai::Secret, bool) override { return false; }
    void stopTest(ai::Maker) override {}
    bool listModels() override { return false; }
    ai::AiSetup setup(ai::Maker) const override { return {}; }
    void removeAccount(ai::Maker) override {}
    bool connected(ai::Maker, ai::Way) const override { return false; }
    void disconnect() override {}
    bool signInOffered() const override { return true; }
    std::string startSignIn(bool) override { return {}; }
    void cancelSignIn() override {}
    void answerIsThisYou(bool) override {}
    ai::AiAccount account() const override { return {}; }
    void signOut() override {}
    bool claudeCodeOffered() const override { return codeOffered; }
    bool checkClaudeCode() override { return false; }
    void stopClaudeCodeCheck() override {}
    void claudeCodeOff() override {}
    ai::AiClaudeCode claudeCode() const override {
        if (!codeOn) return {};
        return { true, false, "your Claude plan (pro), alex@example.com", ai::AiFail::None, "It works. Claude Code answers your questions now." };
    }
    std::vector<ai::AiModel> models() const override {
        const std::vector<ai::Effort> all{ ai::Effort::Low, ai::Effort::Medium, ai::Effort::High, ai::Effort::XHigh, ai::Effort::Max };
        if (moreModels) return { { "sonnet", "Sonnet", all }, { "opus", "Opus", all }, { "legacy", "Legacy", {} } };
        return { codeOn ? ai::AiModel{ "sonnet", "Claude Sonnet", all } : ai::AiModel{ "model", "GPT" } };
    }
    bool ask(ai::AiAsk) override { return false; }
    void stop(uint64_t) override {}
    void stopAll() override {}
    std::vector<ai::AiUpdate> takeUpdates() override { return {}; }
    ai::AiUsage usage() const override { return { 12, 41000, 5200 }; }
    std::optional<ai::AiPlanUsage> planUsage() const override { return planData; }
    void readPlanUsage() override {}
    void block(bool) override {}
    bool blocked() const override { return false; }
};

} // namespace

// ---- The talks

AppUi::AskTalk& AppUi::askTalk(uint32_t key) {
    AskTalk& t = askTalks_[key];
    if (t.number == 0) t.number = ++askNumbers_;
    return t;
}

AppUi::AskTalk* AppUi::sessionTalk() {
    return sessionTabs_.activeTab() ? &askTalk(sessionTabs_.activeTabId()) : nullptr;
}

bool AppUi::askLocked() const { return ai_ && (ai_->blocked() || someoneOnThisDesk()); }

// The talk of the panel: about the computer in the tab in use, else about CppDesk
uint32_t AppUi::panelKey() const { return activeTab_ == ActiveTab::RemoteSession && sessionTabs_.activeTabId() != 0 ? sessionTabs_.activeTabId() : kHelpTalk; }

bool AppUi::askSet() const {
    const auto at = askTalks_.find(panelKey());
    return ai_ && (ai_->ready() || (at != askTalks_.end() && at->second.fix == AskFix::SignIn));   // what was written stays to be seen when the sign-in has ended
}

bool AppUi::askEnded() const {
    const ViewerConnectionState state = snapshotViewerState_ ? *snapshotViewerState_ : network_.viewerStats().state;
    return state == ViewerConnectionState::Disconnected || state == ViewerConnectionState::Error;
}

bool AppUi::askOver() const { return panelKey() != kHelpTalk && askEnded(); }

bool AppUi::askTyping() const { return panelOpen_ && !askChoosing_ && panelField() && askSet() && !askLocked() && !askOver(); }

std::string AppUi::askName() const {
    const SessionTab* tab = sessionTabs_.activeTab();
    return tab ? sessionTabTitle(*tab) : "that PC";
}

void AppUi::askIntoBox(std::string words) {
    AskTalk& t = panelTalk();
    if (takeKeysOut(words)) t.keyOut = true;
    if (blank(words)) return;
    if (!blank(t.question)) words.insert(0, "\n");
    textinput::appendUtf8Text(t.question, words, kMaxQuestion, true);
    t.noteOpen = false;
}

void AppUi::askDetails(bool on) {
    AskTalk& t = panelTalk();
    t.details = on;
    t.detailsText.clear();
    t.noDetails = false;
}

bool AppUi::askHasFrame() const {
    const bool old = showRewindScrubber_ && rewindFrozen_;
    const std::vector<uint8_t>& px = old ? rewindCachedFrameBgra_ : frameBufferBgra_;
    const int w = old ? rewindCachedW_ : frameBufferW_, h = old ? rewindCachedH_ : frameBufferH_;
    return w > 0 && h > 0 && px.size() >= static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
}

void AppUi::cancelPendingSend(AskTalk& t) {
    if (!t.pendingSend) return;
    AskPending p = std::move(*t.pendingSend);
    t.pendingSend.reset();
    if (p.again) return;
    if (putBack(t.question, std::move(p.question), kMaxQuestion)) t.joinCut = true;
    if (!blank(p.message)) t.messageOpen = true;
    if (putBack(t.message, std::move(p.message), kMaxMessage)) t.joinCut = true;
    if (!p.details.empty() && !t.details) {
        t.details = true;
        t.detailsText = std::move(p.details);
    }
    giveBackFiles(t, p.own);
    markBack(t, std::move(p.back), p.mark);
}

// What was chosen comes back with its words. What was chosen in the box since stays, and what either of them hid stays hidden.
void AppUi::partBack(AskTalk& t, AskShot&& shot, bool marked) {
    if (!t.screenOn || shot.pic.png.empty()) return;
    if (t.shot.chosen()) {
        alsoHide(t.shot, shot.hidden);
    } else if (shot.chosen() || (marked && t.shot.what == AskWhat::Text)) {   // a spot alone does not replace one that was looked at since
        cancelAskMaking(t.number, false);
        t.shot = std::move(shot);
    }
}

// The question takes what it shows along, so that nothing done to the box later changes it.
// A part and a marked spot are used up; a picture with hidden parts stays in the box as well.
void AppUi::askTakeShot(AskTalk& t, AskQueued& q) {
    if (t.shot.pic.png.empty()) return;
    if (!t.shot.hidden.empty()) {
        if (q.screenOn) q.shot = t.shot;
    } else if (t.shot.what == AskWhat::Part || q.mark) {
        q.shot = std::exchange(t.shot, {});
    }
}

// A marked spot comes back to the box on the picture it was marked on. What was chosen there since stays.
void AppUi::markBack(AskTalk& t, AskShot&& shot, const std::optional<AskMark>& mark) {
    const bool there = mark && t.shot.no == mark->on;   // before the box is painted again
    partBack(t, std::move(shot), mark.has_value());
    if (!mark || !t.screenOn || t.shot.mark || (!there && t.shot.no != mark->on)) return;
    t.shot.mark = mark;
    t.picUndoMark.push_back(true);
}

void AppUi::sendAsk(uint32_t key, bool again) {
    AskTalk& t = askTalk(key);
    shell_->invalidate();
    if (sendCard_ && sendCard_->speech) sendCard_.reset();
    if (t.running || t.pendingSend || !aiReady()) return;
    const bool a = takeKeysOut(t.question), b = takeKeysOut(t.message);
    if (a || b) t.keyOut = true;
    const bool ownReading = std::any_of(t.own.begin(), t.own.end(), [](const AskOwnPic& o) { return o.reading; });
    if (ownReading && !again) t.saidReading = true;   // also after "Got it, send": say why nothing went
    if (again ? t.turns.empty() || !t.turns.back().unfinished
              : blank(t.question) || (t.details && t.detailsText.empty()) || ownReading || askMakingFor(t.number, false)) return;   // what is still to come would be missing
    if (!identity_.settings().aiNoteSeen) {
        openSendCard(false, key, [this, key, again]() { sendAsk(key, again); });
        return;
    }
    closeAskPictureOnSend(t);
    t.say.clear();
    t.ownSay.clear();
    t.queueFull = false;
    t.fix = AskFix::None;
    if (again) {
        AskPending p;
        p.again = true;
        finishSendAsk(key, std::move(p), {});
        return;
    }

    AskQueued q;
    q.question = std::exchange(t.question, {});
    q.message = std::exchange(t.message, {});
    q.details = t.details;
    if (t.details) q.detailsText = t.detailsText;
    q.screenOn = key != kHelpTalk && t.screenOn;
    q.mark = std::exchange(t.shot.mark, std::nullopt);
    if (q.mark) q.mark->on = t.shot.no;
    t.picUndoMark.erase(std::remove(t.picUndoMark.begin(), t.picUndoMark.end(), true), t.picUndoMark.end());
    const bool c = q.mark && takeKeysOut(q.mark->note);
    askTakeShot(t, q);
    q.own = std::exchange(t.own, {});
    t.details = t.messageOpen = false;   // they are in the talk now
    t.keyOut = a || b || c;
    t.cut = t.joinCut = t.noDetails = false;
    sendQueuedItem(key, std::move(q));
}

void AppUi::sumUpAsk(uint32_t key) {
    AskTalk& t = askTalk(key);
    shell_->invalidate();
    if (t.running || t.pendingSend || !aiReady()) return;
    ai::AiAsk ask;
    ask.talk = t.number;
    ask.subject = key == kHelpTalk ? ai::Subject::CppDesk : ai::Subject::OtherComputer;
    ask.sumUp = true;
    for (const AskTurn& from : t.turns) {
        if (from.answer.empty()) continue;
        ai::AiTurn to;
        to.question = from.question;
        to.answer = from.answer;
        to.untrusted = from.message + (from.message.empty() || from.details.empty() ? "" : "\n\n") + from.details;
        // No picture goes along in a session summary
        ask.turns.push_back(std::move(to));
    }
    if (ask.turns.empty()) return;
    ask.turns.emplace_back();   // sumUp ends with an empty-question turn
    if (!identity_.settings().aiNoteSeen) {
        openSendCard(false, key, [this, key]() { sumUpAsk(key); });
        return;
    }
    if (!ai_->ask(std::move(ask))) {
        t.say = "Another question is still being answered. Try again in a moment.";
        t.sayPlain = false;
        return;
    }
    t.running = true;
    t.stopping = false;
    t.summingUp = true;
    t.sentMs = shell_->nowMs();
    t.noteOf = 0;
    t.noteOpen = true;
    t.drafts[0] = (key == kHelpTalk ? "" : askName() + ", ") + fileTimeStamp().substr(0, 10) + "\n\n";
    focusedField_ = FocusedField::AiNote;
    askTab_.clear();
}

// What the person sends closes the large picture; it goes back as with Done
void AppUi::closeAskPictureOnSend(AskTalk& t) {
    if (!t.picViewOpen) return;
    askLeftTalk_ = t.number;
    askLeftRect_ = t.picViewRect;
    t.picViewOpen = t.picNewConfirm = t.picDrag = false;
}

// The large picture is open, and what would go with this question is not what it shows
bool AppUi::askHeld(const AskTalk& t, const AskQueued& q) {
    return t.picViewOpen && q.screenOn && (t.picDrag || t.shot.hidden.empty() || t.shot.pic.png.empty());
}

void AppUi::sendQueuedItem(uint32_t key, AskQueued q) {
    AskTalk& t = askTalk(key);
    if (t.running || t.pendingSend || !aiReady() || askLocked()) {
        t.queue.push_front(std::move(q));   // it keeps its turn, or goes back into the box with the rest
        return;
    }
    if (takeKeysOut(q.question) || takeKeysOut(q.message)) t.keyOut = true;
    if (blank(q.question)) return;
    t.say.clear();
    t.ownSay.clear();
    t.fix = AskFix::None;

    AskPending p;
    p.question = std::move(q.question);
    p.from = q.from.value_or(askWordsAt_);
    p.message = std::move(q.message);
    if (q.details) p.details = std::move(q.detailsText);
    p.keyOut = t.keyOut;
    p.mouseNorm = t.lastMouseNorm;
    p.mark = std::move(q.mark);
    if (p.mark && takeKeysOut(p.mark->note)) t.keyOut = p.keyOut = true;
    p.own = std::move(q.own);

    // Pictures are made smaller to fit beside the files; files that are too big by themselves are refused by the service, in words
    const size_t allBytes = ai::maxPictureBytes(ai_->maker(), ai_->way());
    size_t fileBytes = 0;
    for (const AskOwnPic& o : p.own) fileBytes += (o.file.pdf ? o.file.pdf->size() : 0) + o.file.text.size() * 3 / 4;
    // A question without files of its own takes those of the last one that had some along
    if (p.own.empty()) {
        const auto had = std::find_if(t.turns.rbegin(), t.turns.rend(), [](const AskTurn& a) { return !a.own.empty(); });
        if (had != t.turns.rend())
            for (const AskOwnPic& o : had->own) fileBytes += (o.file.pdf ? o.file.pdf->size() : 0) + o.file.text.size() * 3 / 4 + o.pic.png.size();
    }
    const size_t maxBytes = fileBytes < allBytes ? allBytes - fileBytes : allBytes;
    auto finishOrShrink = [&](AskShot readyShot) {
        size_t bytes = readyShot.pic.png.size();
        for (const AskOwnPic& o : p.own) bytes += o.pic.png.size();
        if (bytes <= maxBytes) {
            finishSendAsk(key, std::move(p), std::move(readyShot));
            return;
        }
        // Too big together: shrink off the UI thread before sending
        std::vector<ai::AiPicture> ownPics;
        ownPics.reserve(p.own.size());
        for (const AskOwnPic& o : p.own) ownPics.push_back(o.pic);
        t.pendingSend = std::move(p);
        t.sentMs = shell_->nowMs();
        startAskMaking(t.number, true, std::async(std::launch::async, [shot = std::move(readyShot), ownPics = std::move(ownPics), maxBytes, hook = askMakingHookForTest_]() mutable {
            if (hook) hook();
            std::optional<ai::AiPicture> screen;
            if (!shot.pic.png.empty()) screen = shot.pic;
            ai::fitPictures(screen, ownPics, maxBytes);
            if (screen) shot.pic = std::move(*screen);
            return AskPrepared{ std::move(shot), std::move(ownPics) };
        }));
    };

    if (key == kHelpTalk || !q.screenOn) {
        finishOrShrink({});
        return;
    }
    const auto frameOf = [&p](const AskShot& s) {
        if (s.sourceBgra) p.frameBgra = *s.sourceBgra;
        p.frameW = s.sourceW;
        p.frameH = s.sourceH;
    };
    if (!q.shot.pic.png.empty()) {   // the one it was asked with
        AskShot ready;   // a black one does not go, but still comes back with the words
        if (!q.shot.black) {
            frameOf(q.shot);
            ready = q.shot.forTurn();
        }
        if (p.mark || q.shot.chosen()) p.back = std::move(q.shot);
        finishOrShrink(std::move(ready));
        return;
    }
    // Once something was hidden, no new picture is taken by itself in that talk: exactly this picture goes, with later questions too
    if (!t.shot.hidden.empty() && !t.shot.pic.png.empty()) {
        frameOf(t.shot);
        finishOrShrink(t.shot.forTurn());
        return;
    }
    if (!t.shot.chosen()) t.shot = {};   // what was chosen for the next question stays
    const UiRect whole{ 0.0f, 0.0f, 1.0f, 1.0f };
    if (!askHasFrame()) {
        finishOrShrink({});
        return;
    }

    p.mark.reset();   // a new picture is never the one a spot was marked on
    const bool old = showRewindScrubber_ && rewindFrozen_;
    const std::vector<uint8_t>& px = old ? rewindCachedFrameBgra_ : frameBufferBgra_;
    const int w = old ? rewindCachedW_ : frameBufferW_, h = old ? rewindCachedH_ : frameBufferH_;
    p.frameBgra = px;
    p.frameW = w;
    p.frameH = h;
    AskShot shot;
    shot.what = AskWhat::Screen;
    shot.part = whole;
    shot.no = ++askShots_;
    ++askPacks_;
    std::vector<ai::AiPicture> ownPics;
    ownPics.reserve(p.own.size());
    for (const AskOwnPic& o : p.own) ownPics.push_back(o.pic);
    t.pendingSend = std::move(p);
    t.sentMs = shell_->nowMs();
    startAskMaking(t.number, true, std::async(std::launch::async, [bgra = px, w, h, shot = std::move(shot), ownPics = std::move(ownPics), maxBytes, hook = askMakingHookForTest_]() mutable {
        if (hook) hook();
        std::vector<uint8_t> shown;
        shot.pic = ai::makePicture(bgra.data(), w, h, shot.part, ai::kPictureLongSide, &shown);
        const ai::AiPicture small = ai::makePicture(bgra.data(), w, h, shot.part, kThumbSide, &shot.small);
        shot.smallW = small.w;
        shot.smallH = small.h;
        shot.black = ai::isBlack(shown);
        if (!shot.black && !shot.pic.png.empty()) {
            size_t total = shot.pic.png.size();
            for (const ai::AiPicture& op : ownPics) total += op.png.size();
            if (total > maxBytes) {
                std::optional<ai::AiPicture> screen = shot.pic;
                ai::fitPictures(screen, ownPics, maxBytes);
                if (screen) shot.pic = std::move(*screen);
            }
        }
        return AskPrepared{ std::move(shot), std::move(ownPics) };
    }));
}

void AppUi::enqueueAsk(uint32_t key) {
    AskTalk& t = askTalk(key);
    shell_->invalidate();
    if (!aiReady() || askLocked()) return;
    if (takeKeysOut(t.question) || takeKeysOut(t.message)) t.keyOut = true;
    const bool ownReading = std::any_of(t.own.begin(), t.own.end(), [](const AskOwnPic& o) { return o.reading; });
    if (blank(t.question) || ownReading || (t.details && t.detailsText.empty()) || askMakingFor(t.number, false)) return;
    if (t.queue.size() >= kMaxQueue) {
        t.queueFull = true;
        return;
    }
    t.queueFull = false;
    t.ownSay.clear();
    AskQueued q;
    q.question = std::exchange(t.question, {});
    q.message = std::exchange(t.message, {});
    q.messageOpen = std::exchange(t.messageOpen, false);
    q.details = std::exchange(t.details, false);
    q.detailsText = std::exchange(t.detailsText, {});
    q.screenOn = key != kHelpTalk && t.screenOn;
    q.mark = std::exchange(t.shot.mark, std::nullopt);
    if (q.mark) q.mark->on = t.shot.no;
    t.picUndoMark.erase(std::remove(t.picUndoMark.begin(), t.picUndoMark.end(), true), t.picUndoMark.end());
    askTakeShot(t, q);
    q.own = std::exchange(t.own, {});
    t.queue.push_back(std::move(q));
    t.joinCut = false;
    closeAskPictureOnSend(t);
}

void AppUi::sendNowFromQueue(uint32_t key, size_t index) {
    AskTalk& t = askTalk(key);
    if (!aiReady() || askLocked() || t.sendNow || index >= t.queue.size()) return;
    AskQueued q = std::move(t.queue[index]);
    t.queue.erase(t.queue.begin() + static_cast<std::ptrdiff_t>(index));
    t.queueFull = false;
    shell_->invalidate();
    if (!t.running && !t.pendingSend) {
        sendQueuedItem(key, std::move(q));
        return;
    }
    if (t.pendingSend) {
        AskPending old = std::move(*t.pendingSend);
        t.pendingSend.reset();
        cancelAskMaking(t.number, true);
        if (!old.again && !blank(old.question)) {
            AskTurn ut;
            ut.question = std::move(old.question);
            ut.message = std::move(old.message);
            ut.details = std::move(old.details);
            ut.own = std::move(old.own);
            ut.unfinished = true;
            ut.no = ++t.asked;
            t.turns.push_back(std::move(ut));
        }
        sendQueuedItem(key, std::move(q));
        return;
    }
    t.sendNow = std::move(q);
    stopAsk(key);
}

void AppUi::sendNowFromBox(uint32_t key) {
    if (sendCardPressed()) return;
    AskTalk& t = askTalk(key);
    if (!aiReady() || askLocked()) return;
    if (t.picViewOpen && t.picDrag) {
        t.dragSend = 2;
        return;
    }
    if (takeKeysOut(t.question) || takeKeysOut(t.message)) t.keyOut = true;
    const bool ownReading = std::any_of(t.own.begin(), t.own.end(), [](const AskOwnPic& o) { return o.reading; });
    if (blank(t.question) || ownReading || (t.details && t.detailsText.empty()) || askMakingFor(t.number, false)) return;
    if (!t.running && !t.pendingSend) {
        sendAsk(key);
        return;
    }
    if (t.sendNow) return;   // already stopping for a Send now
    if (t.queue.size() >= kMaxQueue) {   // it would wait as a sixth if it cannot go when the answer has stopped
        t.queueFull = true;
        shell_->invalidate();
        return;
    }
    AskQueued q;
    q.question = std::exchange(t.question, {});
    q.message = std::exchange(t.message, {});
    q.messageOpen = std::exchange(t.messageOpen, false);
    q.details = std::exchange(t.details, false);
    q.detailsText = std::exchange(t.detailsText, {});
    q.screenOn = key != kHelpTalk && t.screenOn;
    q.mark = std::exchange(t.shot.mark, std::nullopt);
    if (q.mark) q.mark->on = t.shot.no;
    t.picUndoMark.erase(std::remove(t.picUndoMark.begin(), t.picUndoMark.end(), true), t.picUndoMark.end());
    askTakeShot(t, q);
    q.own = std::exchange(t.own, {});
    t.queueFull = t.joinCut = false;
    t.ownSay.clear();
    shell_->invalidate();
    closeAskPictureOnSend(t);
    if (t.pendingSend) {
        AskPending old = std::move(*t.pendingSend);
        t.pendingSend.reset();
        cancelAskMaking(t.number, true);
        if (!old.again && !blank(old.question)) {
            AskTurn ut;
            ut.question = std::move(old.question);
            ut.message = std::move(old.message);
            ut.details = std::move(old.details);
            ut.own = std::move(old.own);
            ut.unfinished = true;
            ut.no = ++t.asked;
            t.turns.push_back(std::move(ut));
        }
        sendQueuedItem(key, std::move(q));
        return;
    }
    t.sendNow = std::move(q);
    stopAsk(key);
}

void AppUi::editQueuedItem(uint32_t key, size_t index) {
    AskTalk& t = askTalk(key);
    if (index >= t.queue.size()) return;
    AskQueued q = std::move(t.queue[index]);
    t.queue.erase(t.queue.begin() + static_cast<std::ptrdiff_t>(index));
    t.queueFull = false;
    if (blank(t.question)) {
        t.question = std::move(q.question);
        if (key != kHelpTalk) t.screenOn = q.screenOn;
        if (q.shot.what == AskWhat::Part && !q.mark && t.shot.hidden.empty()) t.shot = {};   // the box is this question now
    } else if (putBack(t.question, std::move(q.question), kMaxQuestion)) {
        t.joinCut = true;
    }
    if (!blank(q.message)) t.messageOpen = true;
    if (putBack(t.message, std::move(q.message), kMaxMessage)) t.joinCut = true;
    if (q.details && !t.details) {
        t.details = true;
        t.detailsText = std::move(q.detailsText);
    }
    for (AskOwnPic& o : q.own) {
        if (t.own.size() >= ai::kMaxAttachments) t.ownSay = "At most 10 attachments.";
        else if (o.picture() && static_cast<size_t>(std::count_if(t.own.begin(), t.own.end(), [](const AskOwnPic& a) { return a.picture(); })) >= ai::kMaxOwnPictures) t.ownSay = "At most 4 pictures.";
        else t.own.push_back(std::move(o));
    }
    markBack(t, std::move(q.shot), q.mark);
    focusPanel();
    shell_->invalidate();
}

void AppUi::drainQueueToBox(AskTalk& t) {
    std::string question, message, details;
    bool wantsDetails = false;
    std::vector<AskOwnPic> files;
    AskShot part;   // of what waited, the first chosen part, else the first with hidden parts
    std::vector<UiRect> hidden;   // and all that any of them hid
    const auto keep = [&](AskShot& s) {
        hidden.insert(hidden.end(), s.hidden.begin(), s.hidden.end());
        if (part.what != AskWhat::Part && (s.what == AskWhat::Part || (!part.chosen() && s.chosen()))) part = std::move(s);
    };
    const auto take = [&](std::string& words, std::string& pasted, bool hasDetails, std::string& told, std::vector<AskOwnPic>& own) {
        const auto add = [](std::string& to, const std::string& from) {
            if (blank(from)) return;
            if (!to.empty()) to += "\n";
            to += from;
        };
        add(question, words);
        add(message, pasted);
        if (hasDetails) wantsDetails = true;
        if (!told.empty()) details = std::move(told);
        for (AskOwnPic& o : own) files.push_back(std::move(o));
    };
    if (t.pendingSend && !t.pendingSend->again) {
        AskPending& p = *t.pendingSend;
        take(p.question, p.message, !p.details.empty(), p.details, p.own);
        keep(p.back);
        t.pendingSend.reset();
        cancelAskMaking(t.number, true);
    }
    if (t.sendNow) {
        take(t.sendNow->question, t.sendNow->message, t.sendNow->details, t.sendNow->detailsText, t.sendNow->own);
        keep(t.sendNow->shot);
        t.sendNow.reset();
    }
    for (AskQueued& q : t.queue) {
        take(q.question, q.message, q.details, q.detailsText, q.own);
        keep(q.shot);
    }
    t.queue.clear();
    partBack(t, std::move(part));
    if (t.shot.chosen()) alsoHide(t.shot, hidden);
    giveBackFiles(t, files);
    t.queueFull = false;
    if (putBack(t.question, std::move(question), kMaxQuestion)) t.joinCut = true;
    if (!message.empty()) t.messageOpen = true;
    if (putBack(t.message, std::move(message), kMaxMessage)) t.joinCut = true;
    if (wantsDetails && !t.details) {
        t.details = true;
        t.detailsText = std::move(details);
    }
}

void AppUi::finishSendAsk(uint32_t key, AskPending p, AskShot shot) {
    AskTalk& t = askTalk(key);
    if (!aiReady() || !identity_.settings().aiNoteSeen) {   // nothing is handed to the AI before the person agreed
        if (!p.again) {
            t.pendingSend = std::move(p);
            cancelPendingSend(t);
        }
        return;
    }
    t.held = false;
    AskTurn turn;
    if (p.again) {
        if (t.turns.empty() || !t.turns.back().unfinished) return;
        turn = std::move(t.turns.back());
        t.turns.pop_back();
        turn.answer.clear();
        turn.unfinished = false;
        if (t.screenOn && !turn.shot.pic.png.empty() && turn.shot.sourceBgra) {   // what was hidden since is hidden in it too
            AskShot s = turn.shot;
            alsoHide(s, t.shot.hidden);
            if (s.hidden.size() != turn.shot.hidden.size()) {
                const int side = std::max(turn.shot.pic.w, turn.shot.pic.h);   // it fitted beside the files at this size
                if (std::max(s.pic.w, s.pic.h) > side)
                    s.pic = ai::makePicture(s.sourceBgra->data(), s.sourceW, s.sourceH, s.part, side, nullptr, s.hidden);
                turn.shot = std::move(s);
            }
        }
    } else {
        turn.question = std::move(p.question);
        turn.message = std::move(p.message);
        turn.details = std::move(p.details);
        turn.shot = std::move(shot);
        turn.picW = turn.shot.pic.w;
        turn.picH = turn.shot.pic.h;
        turn.own = std::move(p.own);
        turn.back = std::move(p.back);   // what was chosen, until it is answered: it returns with the question
        const std::vector<bool> cut = onlyBeginning(turn.own);
        for (size_t i = 0; i < turn.own.size(); ++i) turn.own[i].cut = cut[i];
        if (!turn.shot.pic.png.empty() && p.mouseNorm) {
            const float pw = std::max(1.0e-6f, turn.shot.part.right - turn.shot.part.left);
            const float ph = std::max(1.0e-6f, turn.shot.part.bottom - turn.shot.part.top);
            if (p.mouseNorm->x >= turn.shot.part.left && p.mouseNorm->x <= turn.shot.part.right &&
                p.mouseNorm->y >= turn.shot.part.top && p.mouseNorm->y <= turn.shot.part.bottom) {
                const int mx = std::clamp(static_cast<int>(std::floor((p.mouseNorm->x - turn.shot.part.left) / pw * static_cast<float>(turn.shot.pic.w))), 0, turn.shot.pic.w - 1);
                const int my = std::clamp(static_cast<int>(std::floor((p.mouseNorm->y - turn.shot.part.top) / ph * static_cast<float>(turn.shot.pic.h))), 0, turn.shot.pic.h - 1);
                turn.mouse = { mx, my };
            }
        }
        if (!turn.shot.pic.png.empty() && p.mark) {
            const UiRect m = { std::min(p.mark->box.left, p.mark->box.right), std::min(p.mark->box.top, p.mark->box.bottom),
                               std::max(p.mark->box.left, p.mark->box.right), std::max(p.mark->box.top, p.mark->box.bottom) };
            // A hidden box wins where both lie
            if (!spotHidden(m, turn.shot.hidden)) {
                const float pw = std::max(1.0e-6f, turn.shot.part.right - turn.shot.part.left);
                const float ph = std::max(1.0e-6f, turn.shot.part.bottom - turn.shot.part.top);
                const float u0 = std::clamp((m.left - turn.shot.part.left) / pw, 0.0f, 1.0f);
                const float v0 = std::clamp((m.top - turn.shot.part.top) / ph, 0.0f, 1.0f);
                const float u1 = std::clamp((m.right - turn.shot.part.left) / pw, 0.0f, 1.0f);
                const float v1 = std::clamp((m.bottom - turn.shot.part.top) / ph, 0.0f, 1.0f);
                if (u1 > u0 && v1 > v0 && turn.shot.pic.w > 0 && turn.shot.pic.h > 0) {
                    const int x0 = std::clamp(static_cast<int>(std::floor(u0 * static_cast<float>(turn.shot.pic.w))), 0, turn.shot.pic.w - 1);
                    const int y0 = std::clamp(static_cast<int>(std::floor(v0 * static_cast<float>(turn.shot.pic.h))), 0, turn.shot.pic.h - 1);
                    const int x1 = std::clamp(static_cast<int>(std::ceil(u1 * static_cast<float>(turn.shot.pic.w))), x0 + 1, turn.shot.pic.w);
                    const int y1 = std::clamp(static_cast<int>(std::ceil(v1 * static_cast<float>(turn.shot.pic.h))), y0 + 1, turn.shot.pic.h);
                    std::string note = p.mark->note;
                    takeKeysOut(note);
                    turn.mark = ai::AiPoint{ x0, y0, x1 - x0, y1 - y0, ai::cleanText(note, 200) };
                    turn.shot.mark = p.mark;   // to be seen on its small picture
                }
            }
        }
    }
    if (!p.again && !turn.shot.pic.png.empty() && !p.frameBgra.empty()) {   // until it is answered, for "Try again"
        turn.shot.sourceBgra = std::make_shared<const std::vector<uint8_t>>(p.frameBgra);
        turn.shot.sourceW = p.frameW;
        turn.shot.sourceH = p.frameH;
    }
    turn.no = ++t.asked;
    for (AskTurn& old : t.turns) {   // a marked spot goes with the next question only
        old.mark.reset();
        old.back = {};
        old.shot.sourceBgra.reset();
    }
    if (!turn.shot.pic.png.empty()) for (AskTurn& old : t.turns) old.shot.pic = {};   // only the newest picture goes again; the small one stays to be seen
    // Only the newest own pictures and files go again; what their chips show stays
    if (!turn.own.empty()) for (AskTurn& old : t.turns) for (AskOwnPic& o : old.own) {
        o.pic = {};
        o.file.text = {};
        o.file.pdf.reset();
    }
    turn.maker = ai_->maker();
    t.turns.push_back(std::move(turn));
    if (t.turns.size() > kMaxAskTurns) t.turns.erase(t.turns.begin());

    ai::AiAsk ask;
    ask.talk = t.number;
    if (key == kHelpTalk) ask.appFacts = askFacts();
    else ask.subject = ai::Subject::OtherComputer;
    for (const AskTurn& from : t.turns) {
        if (from.answer.empty() && &from != &t.turns.back()) continue;   // it got none, so it is not part of the talk
        ai::AiTurn to;
        to.question = from.question;
        to.answer = from.answer;
        to.untrusted = from.message + (from.message.empty() || from.details.empty() ? "" : "\n\n") + from.details;
        if (!from.shot.pic.png.empty()) {
            to.picture = from.shot.pic;
            to.mouse = from.mouse;
            if (&from == &t.turns.back()) to.mark = from.mark;
        } else if (from.picW > 0) {
            to.question += "\n[earlier picture]";
        }
        bool pictures = false, files = false;   // were there, and do not go any more
        for (const AskOwnPic& o : from.own) {
            if (!o.pic.png.empty()) to.own.push_back(o.pic);
            else if (o.file.pdf || !o.file.text.empty()) to.files.push_back(o.file);
            else (o.picture() ? pictures : files) = true;
        }
        if (pictures) to.question += "\n[earlier picture]";
        if (files) to.question += "\n[earlier file]";
        ask.turns.push_back(std::move(to));
    }
    if (!ai_->ask(std::move(ask))) {
        takeBack(t);
        t.say = "Another question is still being answered. Try again in a moment.";
        t.sayPlain = false;
        return;
    }
    t.running = true;
    t.stopping = false;
    t.shownPointTurn = 0;
    t.runningFrameBgra = std::move(p.frameBgra);
    t.runningFrameW = p.frameW;
    t.runningFrameH = p.frameH;
    t.next.clear();
    t.sentMs = shell_->nowMs();
    t.follow = true;
    t.toEnd = false;
    askMoving_ = t.number;
    askFlyNo_ = p.again ? 0 : t.turns.back().no;
    askFlyFrom_ = p.from.value_or(askWordsAt_);
    askRevealNo_ = t.turns.back().no;
    askRevealOld_ = askRevealNew_ = 0;
    askRevealT_ = 1.0f;
    askRevealRate_ = 0.0f;
    askAfterNo_ = 0;
    shell_->invalidate();
}

// Send comes to where Stop was the moment a question ends, and so does the keyboard
void AppUi::sendTyped(uint32_t key) {
    if (sendCardPressed()) return;
    AskTalk& t = askTalk(key);
    if (t.picViewOpen && t.picDrag) {   // a part being dragged is not hidden yet: it goes when that is let go
        t.dragSend = 1;
        return;
    }
    if (t.running || t.pendingSend) {
        enqueueAsk(key);
        return;
    }
    if (shell_->nowMs() >= t.sendFromMs) sendAsk(key);
}

// The system's own dictation types into the question box; nothing is sent by itself
void AppUi::speakIntoBox() {
    focusPanel();
    askMenuOpen_ = false;
    planCardOpen_ = false;
    AskTalk& t = panelTalk();
    if (shell_->dictationOff()) t.speechSay = kSpeechOff;
    else if (onWindowsShell() && !identity_.settings().aiSpeechNoteSeen) {   // the Mac asks by itself
        openSendCard(true, panelKey(), [this]() { speakDue_ = true; });
    }
    else speakDue_ = true;   // after the frame that draws the box with its caret
    shell_->invalidate();
}

void AppUi::startSpeaking() {
    // Our microphone in a call would send what is dictated too. When the dictation ends is not told: no unmute here
    if ((snapshotSessionBusy_ || network_.isVoiceIntercomActive()) && !network_.isVoiceIntercomMicMuted()) {
        network_.setVoiceIntercomMicMuted(true);
        showToast("Your microphone in the call is muted.");
    }
    const ui::Dictation d = shell_->startDictation();
    if (d == ui::Dictation::Started) return;
    panelTalk().speechSay = d == ui::Dictation::OffOnThisPc ? kSpeechOff : onWindowsShell() ? "Couldn't start voice typing."
                          : "Couldn't start dictation. Switch it on in System Settings, Keyboard.";
}

// The question that got no answer goes back into its box. When something was written there since, it stays in the talk with "Try again".
void AppUi::takeBack(AskTalk& t) {
    if (t.turns.empty()) return;
    if (!blank(t.question) || !blank(t.message) || t.shot.what != AskWhat::Text || t.details || !t.own.empty()) {
        t.turns.back().answer.clear();
        t.turns.back().unfinished = true;
        return;
    }
    AskTurn last = std::move(t.turns.back());
    t.turns.pop_back();
    t.question = std::move(last.question);
    t.message = std::move(last.message);
    t.messageOpen = !t.message.empty();
    markBack(t, std::move(last.back), last.shot.mark);
    t.own = std::move(last.own);
    if (!last.details.empty()) {
        t.details = true;
        t.detailsText = std::move(last.details);
    }
}

void AppUi::stopAsk(uint32_t key) {
    const auto at = askTalks_.find(key);
    if (at == askTalks_.end()) return;
    if (at->second.pendingSend) {
        cancelPendingSend(at->second);
        cancelAskMaking(at->second.number, true);
        shell_->invalidate();
        return;
    }
    if (!at->second.running || at->second.stopping) return;
    at->second.stopping = true;
    at->second.runningFrameBgra.clear();
    at->second.runningFrameBgra.shrink_to_fit();
    at->second.runningFrameW = at->second.runningFrameH = 0;
    if (ai_) ai_->stop(at->second.number);
}

void AppUi::dropTalk(uint32_t key) {
    stopAsk(key);
    askTalks_.erase(key);
    for (auto& [no, image] : askImages_) releaseImage(image.first);
    askImages_.clear();
    releaseImage(askLargeImage_);
    askLargeNo_ = 0;
}

void AppUi::onAiUpdate(const ai::AiUpdate& u) {
    const auto at = std::find_if(askTalks_.begin(), askTalks_.end(), [&](const auto& k) { return k.second.number == u.talk; });
    if (at == askTalks_.end() || !at->second.running) return;
    AskTalk& t = at->second;
    if (t.summingUp) {
        t.drafts[0] += u.moreText;
        shell_->invalidate();
        if (!u.done) return;
        t.running = t.stopping = t.summingUp = false;
        t.sendFromMs = shell_->nowMs() + 500;
        if (u.fail != ai::AiFail::None && !u.unfinished) {
            t.noteOpen = false;
            if (u.fail != ai::AiFail::Stopped) t.say = u.say;
            t.sayPlain = u.fail == ai::AiFail::SendAgain;
        }
        return;
    }
    AskTurn& last = t.turns.back();
    last.answer += u.moreText;
    shell_->invalidate();
    if (!u.done) return;
    t.running = t.stopping = false;
    t.sendFromMs = shell_->nowMs() + 500;
    t.next.clear();
    if (u.fail == ai::AiFail::None) {
        for (const std::string& q : u.next) {
            if (t.next.size() < 2 && !blank(q)) t.next.push_back(q);
        }
        if (u.point) acceptAskPoint(at->first, t, last, *u.point);
        last.back = {};
        last.shot.sourceBgra.reset();
        if (ai_) ai_->readPlanUsage();
    }
    t.runningFrameBgra.clear();
    t.runningFrameBgra.shrink_to_fit();
    t.runningFrameW = t.runningFrameH = 0;
    const bool hadSendNow = t.sendNow.has_value();
    if (u.fail == ai::AiFail::None || u.unfinished || (hadSendNow && u.fail == ai::AiFail::Stopped)) {
        last.unfinished = u.fail != ai::AiFail::None;
    } else {
        takeBack(t);
    }
    if (hadSendNow) {
        AskQueued next = std::move(*t.sendNow);
        t.sendNow.reset();
        if (u.fail == ai::AiFail::Stopped) t.say.clear();
        if (askHeld(t, next)) {
            t.queue.push_front(std::move(next));
            t.held = true;
        } else if (!askLocked() && (at->first == kHelpTalk || !askEnded())) {
            sendQueuedItem(at->first, std::move(next));
        } else {
            t.queue.push_front(std::move(next));
        }
        return;
    }
    if (u.fail == ai::AiFail::None) {
        // Next queued question goes only after an answer that ended well, while this talk is shown in the open panel
        if (t.picViewOpen) t.held = !t.queue.empty();
        else if (!t.queue.empty() && panelOpen_ && !askLocked() && at->first == panelKey() && (at->first == kHelpTalk || !askEnded())) {
            AskQueued next = std::move(t.queue.front());
            t.queue.pop_front();
            t.queueFull = false;
            sendQueuedItem(at->first, std::move(next));
        }
        return;
    }
    if (u.fail == ai::AiFail::Stopped && !u.unfinished) return;
    t.say = u.say;
    t.sayPlain = u.fail == ai::AiFail::SendAgain;
    if (u.fail == ai::AiFail::Stopped) return;   // it was read up to here
    t.fix = u.fail == ai::AiFail::Program ? AskFix::Settings : u.fail == ai::AiFail::SignInAgain ? AskFix::SignIn : u.fail == ai::AiFail::PlanLimit ? AskFix::Usage
          : u.fail == ai::AiFail::KeyWrong || u.fail == ai::AiFail::KeyNoRight || u.fail == ai::AiFail::ModelGone || u.fail == ai::AiFail::NotAvailable ? AskFix::Settings : AskFix::None;
    t.follow = false;
    t.scroll = kAskToEnd;   // what went wrong stands at the end
}

void AppUi::askTick() {
    if (!ai_) return;
    if (askLiveDue_ && shell_->nowMs() - askLiveMs_ >= 500) {   // still the newest one: it is drawn now
        askLiveDue_ = false;
        shell_->invalidate();
    }
    const bool ended = askEnded();
    if (askChoosing_ && (activeTab_ != ActiveTab::RemoteSession || !sessionTabs_.activeTab() || anyModalActive() || ended || askLocked())) endChoosing();
    askPictureMade();
    askOwnPictureRead();
    const uint32_t active = sessionTabs_.activeTabId();
    std::vector<uint32_t> gone;
    std::vector<std::pair<uint32_t, std::string>> keepWords;
    if (askLocked()) clearShownAskPoints();
    for (auto& [key, t] : askTalks_) {
        if (askLocked() && (t.pendingSend || t.sendNow || !t.queue.empty())) {
            drainQueueToBox(t);
            shell_->invalidate();
        }
        if (t.fix == AskFix::SignIn && ai_->ready()) {   // signed in again, or another AI was chosen
            t.fix = AskFix::None;
            t.say.clear();
            shell_->invalidate();
        }
        if (key == kHelpTalk) continue;
        if (!sessionTabs_.getTab(key) || (key == active && ended)) {
            if (key == active && ended && sessionTabs_.getTab(key) && (!t.queue.empty() || t.sendNow || t.pendingSend)) {
                drainQueueToBox(t);
                if (!blank(t.question)) keepWords.push_back({ key, t.question });
            }
            gone.push_back(key);
        }
        else if (key != active) stopAsk(key);
    }
    for (uint32_t key : gone) dropTalk(key);
    for (auto& [key, words] : keepWords) askTalk(key).question = std::move(words);

    // What waited for the large picture goes when that is closed
    if (const auto at = askTalks_.find(panelKey()); at != askTalks_.end()) {
        AskTalk& shown = at->second;
        if (shown.held && !shown.picViewOpen && !shown.running && !shown.pendingSend && !shown.queue.empty() && panelOpen_ && aiReady() && !askLocked() && (at->first == kHelpTalk || !ended)) {
            AskQueued next = std::move(shown.queue.front());
            shown.queue.pop_front();
            shown.queueFull = false;
            shown.held = false;   // the ones behind it wait their turn again, also when Stop takes this one back
            sendQueuedItem(at->first, std::move(next));
        }
    }

    AskTalk* t = panelOpen_ && !askChoosing_ && panelKey() != kHelpTalk && !ended ? sessionTalk() : nullptr;
    const ViewerSessionStats stats = network_.viewerStats();
    if (t && t->details && t->detailsText.empty() && stats.state == ViewerConnectionState::Connected && (stats.grantedPermissions & PERM_INPUT) == 0) {   // it would never answer
        t->details = false;
        t->noDetails = true;
        shell_->invalidate();
    }
    // Only while connected: after a drop the other computer has forgotten it, and is asked again
    const bool want = t && t->details && t->detailsText.empty() && (snapshotViewerState_ ? *snapshotViewerState_ : stats.state) == ViewerConnectionState::Connected;
    const bool manager = showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics, left = std::exchange(askManager_, manager) && !manager;
    if (want != askDiag_) {
        askDiag_ = want;
        if (want) network_.clearDiagnostics();   // never those of another computer
        if (want || !manager) network_.setDiagnosticsActive(want);
    } else if (want) {
        if (left) network_.setDiagnosticsActive(true);   // the task manager was closed, which ended it for both
        if (const SystemDiagnosticsPayload d = network_.latestDiagnostics(); !d.osVersion.empty()) {
            t->detailsText = detailsOf(d);
            if (takeKeysOut(t->detailsText)) t->keyOut = true;
            shell_->invalidate();
        }
    }
    if (t && !t->shot.pic.png.empty() && !t->shot.changed && shell_->nowMs() - askLookMs_ >= 1000) {
        askLookMs_ = shell_->nowMs();
        if (sampleChanged(t->shot.sample, askSample(t->shot.part))) {
            t->shot.changed = true;
            shell_->invalidate();
        }
    }
    if (AskTalk* activeSession = !ended && !askLocked() ? sessionTalk() : nullptr) checkAskPointsChanged(*activeSession);
}

// The keys go first: one that is cut in half may not look like a key any more
void AppUi::askPaste(std::string& into, const std::string& clip, size_t maxLen) {
    AskTalk& t = panelTalk();
    std::string text;
    textinput::appendUtf8Text(text, clip, clip.size(), true);
    if (takeKeysOut(text)) t.keyOut = true;
    t.cut = into.size() + text.size() > maxLen;
    textinput::appendUtf8Text(into, text, maxLen, true);
}

bool AppUi::askScroll(AskTalk& t, uint16_t vk) {
    const float page = std::max(40.0f, t.viewH - 40.0f);
    if (vk == VK_PRIOR) t.scroll -= page;
    else if (vk == VK_NEXT) t.scroll += page;
    else if (vk == VK_HOME) t.scroll = 0.0f;
    else if (vk == VK_END) t.scroll = t.maxScroll;
    else return false;
    t.scroll = std::clamp(t.scroll, 0.0f, t.maxScroll);
    t.follow = false;
    t.toEnd = (vk == VK_NEXT || vk == VK_END) && t.maxScroll > 0.5f && t.scroll >= t.maxScroll - 0.5f;
    askShift_ = askShiftVel_ = 0.0f;
    shell_->invalidate();
    return true;
}

// Tab goes through the page as it stands on the screen, Enter presses. True: the key is used up.
bool AppUi::askKey(uint16_t vk) {
    if (!panelFocus() || anyModalActive() || sessMore_ || sideOpen_) return false;
    AskTalk& t = panelTalk();
    if (vk == VK_ESCAPE) {   // the innermost first: a menu, the notes, the session note, and then the page gets the keys
        guideKeyHeld_ = VK_ESCAPE;
        shell_->invalidate();
        if (sendCard_ && !sendCard_->closing) {
            sendCard_->closing = true;
        } else if (askMenuOpen_) {
            askMenuOpen_ = false;
            askTab_.clear();
        } else if (planCardOpen_ || hoveredWidgetId_ == "ask_plan_ring" || hoveredWidgetId_ == "ask_plan_card") {
            planCardOpen_ = false;
            planCardDismissedHover_ = true;
            askTab_.clear();
        } else if (!askLocked() && t.picNewConfirm) {
            t.picNewConfirm = false;
        } else if (!askLocked() && t.picViewOpen) {
            t.picViewOpen = false;
            t.picDrag = false;
        } else if (!askLocked() && t.noteOpen) {
            t.noteOpen = false;
        } else if (dismissAskPointOnEsc()) {
            return true;
        } else {
            leavePanel();
            return true;
        }
        focusPanel();
        return true;
    }
    const bool card = sendCard_ && !sendCard_->closing;
    const auto onCard = [](const std::string& id) { return id == "ask_ok" || id == "ask_later" || id == "ask_speech_go" || id == "ask_speech_later"; };
    if (vk == VK_RETURN && !askTab_.empty()) {
        if (card && !onCard(askTab_) && !sendCard_->speech) {   // from Send or "Try again": Enter once more agrees, as on Send
            guideKeyHeld_ = VK_RETURN;
            sendCardPressed();
            return true;
        }
        const auto at = std::find_if(clickRegions_.begin(), clickRegions_.end(), [this](const ClickRegion& c) { return c.id == askTab_; });
        if (at == clickRegions_.end()) return false;
        const std::function<void()> press = at->onClick;
        guideKeyHeld_ = VK_RETURN;   // held, it must not send the question it may have led to
        press();
        shell_->invalidate();
        return true;
    }
    if (!askMenuOpen_ && askTab_ == "deskpal_edge" && (vk == VK_LEFT || vk == VK_RIGHT)) {
        const float maxW = std::min(560.0f, std::floor(frameWidth_ * 0.48f));
        const int next = std::clamp(static_cast<int>(std::lround(panelWidth() + (vk == VK_LEFT ? 16.0f : -16.0f))),
                                    320, std::max(320, static_cast<int>(maxW)));
        changeSettings([next](AppSettings& s) { s.deskpalPanelWidth = next; });
        shell_->invalidate();
        return true;
    }
    if (askMenuOpen_ ? vk != VK_TAB && vk != VK_UP && vk != VK_DOWN : vk != VK_TAB) return !askMenuOpen_ && !t.noteOpen && !askLocked() && askScroll(t, vk);
    std::vector<const ClickRegion*> stops;
    for (const ClickRegion& c : clickRegions_) if (card ? onCard(c.id) : askMenuOpen_ ? c.id.starts_with("askm_") && !c.id.starts_with("askm_menu") : c.id == "deskpal_edge" || (c.id.starts_with("ask_") && c.id != "ask_pic_canvas") || c.id.starts_with("field_ask_") || (c.id.starts_with("queue_") && !c.id.starts_with("queue_screen_"))) stops.push_back(&c);
    if (stops.empty()) return true;
    const std::string here = !askTab_.empty() ? askTab_ : focusedField_ == FocusedField::AiQuestion ? "field_ask_question"
                           : focusedField_ == FocusedField::AiMessage ? "field_ask_message" : focusedField_ == FocusedField::AiNote ? "field_ask_note"
                           : focusedField_ == FocusedField::AiMark ? "field_ask_mark" : "";
    const auto at = std::find_if(stops.begin(), stops.end(), [&](const ClickRegion* c) { return c->id == here; });
    const size_t n = stops.size(), i = static_cast<size_t>(at - stops.begin());
    const bool back = vk == VK_UP || (vk == VK_TAB && shell_->isKeyDown(VK_SHIFT));
    const ClickRegion* next = stops[at == stops.end() ? (back ? n - 1 : 0) : (i + (back ? n - 1 : 1)) % n];
    if (next->isTextInput) {
        askTab_.clear();
        const std::function<void()> focus = next->onClick;
        focus();
    } else {
        askTab_ = next->id;
        focusedField_ = FocusedField::None;
        if (next->rect.right < 0.0f && !next->id.starts_with("ask_drop_own_")) {   // out of view; the box scrolls its own as it draws
            t.scroll += next->rect.top < t.viewTop ? next->rect.top - t.viewTop - 8.0f : next->rect.bottom - t.viewTop - t.viewH + 8.0f;
            t.scroll = std::clamp(t.scroll, 0.0f, t.maxScroll);
            t.follow = t.toEnd = false;
        }
    }
    shell_->invalidate();
    return true;
}

void AppUi::askWheel(int delta) {
    const auto at = askTalks_.find(panelKey());
    if (at == askTalks_.end()) return;
    AskTalk& t = at->second;
    if (t.ownRows > t.ownShown && t.ownArea.contains(mouseX_, mouseY_)) {
        t.ownTop = std::clamp(t.ownTop + (delta < 0 ? 1 : -1), 0, t.ownRows - t.ownShown);
        shell_->invalidate();
        return;
    }
    t.scroll = std::clamp(t.scroll - static_cast<float>(delta) / 120.0f * 48.0f, 0.0f, t.maxScroll);
    t.follow = false;
    t.toEnd = delta < 0 && t.maxScroll > 0.5f && t.scroll >= t.maxScroll - 0.5f;   // by the person, to the end
    askShift_ = askShiftVel_ = 0.0f;   // what is turned by hand is never animated
    shell_->invalidate();
}

// ---- The picture

std::vector<uint8_t> AppUi::askSample(const UiRect& part) const {
    const bool old = showRewindScrubber_ && rewindFrozen_;
    const std::vector<uint8_t>& px = old ? rewindCachedFrameBgra_ : frameBufferBgra_;
    const int w = old ? rewindCachedW_ : frameBufferW_, h = old ? rewindCachedH_ : frameBufferH_;
    return sampleBgraRect(px, w, h, part);
}

bool AppUi::askMakingFor(uint64_t talk, bool forSend) const {
    return std::any_of(askMakingJobs_.begin(), askMakingJobs_.end(), [&](const AskMakingJob& j) {
        return !j.cancelled && j.talk == talk && j.forSend == forSend && j.done.valid();
    });
}

void AppUi::cancelAskMaking(uint64_t talk, bool forSend) {
    for (AskMakingJob& j : askMakingJobs_) {
        if (j.talk == talk && j.forSend == forSend) j.cancelled = true;
    }
}

void AppUi::startAskMaking(uint64_t talk, bool forSend, std::future<AskPrepared> next) {
    // Only supersede another job of the same kind and talk: neither a pending send nor another talk's part is abandoned.
    for (AskMakingJob& j : askMakingJobs_) {
        if (!j.cancelled && j.forSend == forSend && j.talk == talk) j.cancelled = true;
    }
    askMakingJobs_.push_back({ talk, forSend, false, std::move(next) });
    if (snapshotFrozen_) {
        askMakingJobs_.back().done.wait();
        askPictureMade();
    }
}

void AppUi::takeAskPicture(AskWhat what, const UiRect& part) {
    AskTalk* t = sessionTalk();
    if (!t) return;
    const bool old = showRewindScrubber_ && rewindFrozen_;   // the picture that is on the screen
    const std::vector<uint8_t>& px = old ? rewindCachedFrameBgra_ : frameBufferBgra_;
    const int w = old ? rewindCachedW_ : frameBufferW_, h = old ? rewindCachedH_ : frameBufferH_;
    if (w <= 0 || h <= 0 || px.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) {
        showToast("Couldn't take a picture of the screen", true);
        return;
    }
    AskShot shot;
    shot.what = what;
    shot.part = part;
    t->shot = shot;
    t->screenOn = true;
    shot.sample = askSample(part);
    shot.no = ++askShots_;
    ++askPacks_;
    startAskMaking(t->number, false, std::async(std::launch::async, [bgra = px, w, h, shot = std::move(shot), hook = askMakingHookForTest_]() mutable {
        if (hook) hook();
        std::vector<uint8_t> shown;
        shot.pic = ai::makePicture(bgra.data(), w, h, shot.part, ai::kPictureLongSide, &shown);
        const ai::AiPicture lg = ai::makePicture(bgra.data(), w, h, shot.part, 800, &shot.large);
        shot.largeW = lg.w;
        shot.largeH = lg.h;
        const ai::AiPicture small = ai::makePicture(bgra.data(), w, h, shot.part, kThumbSide, &shot.small);
        shot.smallW = small.w;
        shot.smallH = small.h;
        shot.black = ai::isBlack(shown);
        shot.sourceBgra = std::make_shared<const std::vector<uint8_t>>(std::move(bgra));
        shot.sourceW = w;
        shot.sourceH = h;
        return AskPrepared{ std::move(shot), {} };
    }));
    shell_->invalidate();
}

void AppUi::askPictureMade() {
    std::vector<AskMakingJob> ready;
    for (auto it = askMakingJobs_.begin(); it != askMakingJobs_.end();) {
        if (!it->done.valid() || it->done.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            ready.push_back(std::move(*it));
            it = askMakingJobs_.erase(it);
        } else {
            ++it;
        }
    }
    for (AskMakingJob& job : ready) {
        if (!job.done.valid()) continue;
        AskPrepared prepared = job.done.get();
        if (job.cancelled) continue;
        AskShot& shot = prepared.shot;
        const auto at = std::find_if(askTalks_.begin(), askTalks_.end(), [&](const auto& k) { return k.second.number == job.talk; });
        if (at == askTalks_.end()) continue;
        shell_->invalidate();
        if (job.forSend) {
            AskTalk& t = at->second;
            if (!t.pendingSend) continue;
            if ((at->first != kHelpTalk && at->first != sessionTabs_.activeTabId()) || askLocked()) {
                cancelPendingSend(t);
                continue;
            }
            AskPending p = std::move(*t.pendingSend);
            t.pendingSend.reset();
            if (prepared.ownPics.size() == p.own.size()) {
                for (size_t i = 0; i < p.own.size(); ++i) p.own[i].pic = std::move(prepared.ownPics[i]);
            }
            if (shot.pic.png.empty() || shot.black || !t.screenOn) shot = {};
            else if (shot.what == AskWhat::Screen && shot.hidden.empty()) t.lastShot = shot;
            finishSendAsk(at->first, std::move(p), std::move(shot));
            continue;
        }
        const std::vector<UiRect> hidden = std::move(at->second.shot.hidden);   // added to it while it was made
        at->second.shot = {};
        // Left in the meantime, as with an answer. A chosen part stays: without it the whole screen would go.
        if (at->first != sessionTabs_.activeTabId() && shot.what != AskWhat::Part) continue;
        if (shot.pic.png.empty()) {
            showToast("Couldn't take a picture of the screen", true);
            continue;
        }
        at->second.shot = std::move(shot);
        alsoHide(at->second.shot, hidden);
        askLookMs_ = shell_->nowMs();
    }
}

// No picture at all, also not the one of an earlier question
void AppUi::askTextOnly() {
    AskTalk* t = sessionTalk();
    if (!t) return;
    t->screenOn = false;
    t->picViewOpen = false;
    t->picNewConfirm = false;
    t->picDrag = false;
    cancelAskMaking(t->number, false);
    t->shot = {};
    t->lastShot = {};
    for (AskTurn& a : t->turns) a.shot.pic = {}, a.back = {};
    if (t->pendingSend) t->pendingSend->back = {};
    // Nor with what already waits to be sent: it was asked while the screen went along
    const auto off = [](AskQueued& q) {
        q.screenOn = false;
        q.shot = {};
    };
    for (AskQueued& q : t->queue) off(q);
    if (t->sendNow) off(*t->sendNow);
}

void AppUi::openOwnPictureDialog() {
    const uint32_t key = panelKey();
    shell_->chooseOpenFiles("Choose files or pictures", "Files and pictures",
        "*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.webp;*.pdf;*.docx;*.xlsx;*.pptx;*.txt;*.md;*.csv;*.json;*.log;*.ini;*.xml;*.html;*.yml;*.yaml;*.toml;"
        "*.c;*.cpp;*.h;*.hpp;*.cs;*.java;*.js;*.ts;*.py;*.go;*.rs;*.php;*.rb;*.sh;*.ps1;*.bat;*.css;*.sql", [this, key](std::vector<std::string> paths) {
            if (paths.empty() || askLocked()) return;
            askTalk(key).ownSay.clear();
            for (const std::string& path : paths) addOwnPictureFile(key, path);
        });
}

// On a worker thread: the bytes of one file, what it is, and for a picture its preview. A refused one gives the words why.
std::pair<AppUi::AskOwnPic, std::string> AppUi::readOwnFile(const std::string& path, uint32_t no, size_t maxPdf) {
    namespace fs = std::filesystem;
    const std::string name = ai::cleanName(path);
    const fs::path file{ std::u8string(path.begin(), path.end()) };
    std::error_code ec;
    if (fs::is_directory(file, ec)) return { {}, name + " cannot be added. Pictures, PDF, Word, Excel, PowerPoint and text files work." };
    const uintmax_t size = fs::file_size(file, ec);
    if (ec) return { {}, name + " cannot be read." };
    if (size > ai::kMaxFile) return { {}, name + " is too large. A file can be at most 30 MB." };
    std::vector<uint8_t> bytes(static_cast<size_t>(size)), shown;
    if (size > 0) {
        std::ifstream in(file, std::ios::binary);
        if (!in || !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) return { {}, name + " cannot be read." };
    }
    ai::Attachment a = ai::readAttachment(bytes, name, maxPdf, &shown);
    if (!a.why.empty()) return { {}, a.why };
    AskOwnPic out;
    out.no = no;
    out.size = bytes.size();
    out.file = std::move(a.file);
    out.chars = ai::textChars(out.file.text);
    out.cut = a.cut;
    out.keyOut = a.keyOut;
    if (out.picture()) {
        out.pic = std::move(a.picture);
        const ai::AiPicture sm = ai::makePicture(shown.data(), out.pic.w, out.pic.h, { 0.0f, 0.0f, 1.0f, 1.0f }, kThumbSide, &out.small);
        out.smallW = sm.w;
        out.smallH = sm.h;
    }
    return { std::move(out), {} };
}

void AppUi::startOwnRead(AskTalk& t, AskOwnPic slot, bool fromClipboard, std::function<std::pair<AskOwnPic, std::string>()> read) {
    const uint32_t no = slot.no;
    t.own.push_back(std::move(slot));
    t.ownTop = static_cast<int>(ai::kMaxAttachments);   // the newest one shows
    auto stop = std::make_shared<std::atomic<bool>>(false);
    askOwnReading_.push_back({ t.number, no, fromClipboard, stop, std::async(std::launch::async, [stop, read = std::move(read)] {
        ai::detail::readStop = stop.get();
        auto result = read();
        ai::detail::readStop = nullptr;
        return result;
    }) });
    if (snapshotFrozen_) {
        askOwnReading_.back().done.wait();
        askOwnPictureRead();
    }
    shell_->invalidate();
}

void AppUi::addOwnPictureFile(uint32_t key, const std::string& path) {
    AskTalk& t = askTalk(key);
    if (t.own.size() >= ai::kMaxAttachments) {
        t.ownSay = "At most 10 attachments.";
        shell_->invalidate();
        return;
    }
    AskOwnPic slot;
    slot.no = ++askShots_;
    slot.reading = true;
    slot.file = { ai::FileKind::Text, ai::cleanName(path) };   // what it is shows once it has been read
    const size_t maxPdf = ai_ && ai_->maker() == ai::Maker::Claude && ai_->way() == ai::Way::Account ? ai::kMaxPictureBytesOfClaudeCode - ai::kScreenRoom : ai::kMaxPdf;
    const uint32_t no = slot.no;
    startOwnRead(t, std::move(slot), false, [path, no, maxPdf] { return readOwnFile(path, no, maxPdf); });
}

void AppUi::addOwnPictureClipboard(uint32_t key) {
    AskTalk& t = askTalk(key);
    const auto pictures = std::count_if(t.own.begin(), t.own.end(), [](const AskOwnPic& o) { return o.picture(); });
    if (t.own.size() >= ai::kMaxAttachments || static_cast<size_t>(pictures) >= ai::kMaxOwnPictures) {
        t.ownSay = t.own.size() >= ai::kMaxAttachments ? "At most 10 attachments." : "At most 4 pictures.";
        shell_->invalidate();
        return;
    }
    t.ownSay.clear();
    AskOwnPic slot;
    slot.no = ++askShots_;
    slot.reading = true;
    const uint32_t no = slot.no;
    ui::PlatformShell* sh = shell_;
    startOwnRead(t, std::move(slot), true, [sh, no]() -> std::pair<AskOwnPic, std::string> {
        const std::vector<uint8_t> bytes = sh->clipboardPicture();
        if (bytes.empty()) return { {}, {} };   // nothing on the clipboard
        std::string why;
        std::vector<uint8_t> shown;
        AskOwnPic out;
        out.no = no;
        out.pic = ai::readPicture(bytes, ai::kOwnPictureLongSide, why, &shown);
        if (out.pic.png.empty()) return { {}, why };
        const ai::AiPicture sm = ai::makePicture(shown.data(), out.pic.w, out.pic.h, { 0.0f, 0.0f, 1.0f, 1.0f }, kThumbSide, &out.small);
        out.smallW = sm.w;
        out.smallH = sm.h;
        return { std::move(out), {} };
    });
}

void AppUi::askOwnPictureRead() {
    for (auto it = askOwnReading_.begin(); it != askOwnReading_.end();) {
        if (!it->done.valid() || it->done.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            const bool wanted = std::any_of(askTalks_.begin(), askTalks_.end(), [&](const auto& k) {
                return k.second.number == it->talk && std::any_of(k.second.own.begin(), k.second.own.end(), [&](const AskOwnPic& o) { return o.no == it->no; });
            });
            if (!wanted) *it->stop = true;
            ++it;
            continue;
        }
        auto [pic, why] = it->done.get();
        const uint64_t talkNum = it->talk;
        const uint32_t no = it->no;
        it = askOwnReading_.erase(it);
        const auto talkIt = std::find_if(askTalks_.begin(), askTalks_.end(), [&](const auto& k) { return k.second.number == talkNum; });
        if (talkIt == askTalks_.end()) continue;
        AskTalk& t = talkIt->second;
        const auto slotIt = std::find_if(t.own.begin(), t.own.end(), [&](const AskOwnPic& o) { return o.no == no; });
        if (slotIt != t.own.end()) {
            if (pic.no != 0) {
                if (pic.keyOut) t.keyOut = true;
                *slotIt = std::move(pic);
                // What a file is shows only now, so the limit on pictures is looked at here
                size_t pictures = 0;
                if (std::erase_if(t.own, [&](const AskOwnPic& o) { return o.picture() && !o.reading && ++pictures > ai::kMaxOwnPictures; }) > 0) t.ownSay = "At most 4 pictures.";
            } else {
                t.own.erase(slotIt);
                if (!why.empty()) t.ownSay = why;
            }
        }
        shell_->invalidate();
    }
}

// A file as a chip: a page, its name with the ending kept, and under it what it is
void AppUi::drawAskFile(const AskOwnPic& o, const UiRect& r, bool cut, bool tip, bool crossed) {
    fillRoundRect(r, 8.0f, COL_BG_SUBTLE);
    strokeRoundRect(r, 8.0f, COL_BORDER, 1.0f);
    const float px = r.left + 10.0f, py = r.centerY() - 9.0f;
    const std::pair<float, float> page[] = { { 9, 0 }, { 0, 0 }, { 0, 18 }, { 14, 18 }, { 14, 5 }, { 9, 0 }, { 9, 5 }, { 14, 5 } };
    for (size_t i = 1; i < std::size(page); ++i) canvas_->drawLine(px + page[i - 1].first, py + page[i - 1].second, px + page[i].first, py + page[i].second, COL_TEXT_SECONDARY, 1.2f);
    const float tx = px + 22.0f, right = r.right - 10.0f, nameEnd = crossed ? r.right - 26.0f : right;   // the cross stands on the first line
    std::string name = o.file.name;
    const size_t n = ai::textChars(name);
    for (size_t keep = n; keep > 4 && canvas_->measureTextWidth(name, ui::FontRole::Small) > nameEnd - tx;) {
        --keep;
        const size_t tail = std::min<size_t>(keep / 2, 10);
        name = ai::firstChars(o.file.name, keep - tail) + "\xE2\x80\xA6" + o.file.name.substr(ai::firstChars(o.file.name, n - tail).size());
    }
    static const char* const kKinds[] = { "Picture", "PDF", "Word", "Excel", "PowerPoint", "Text" };
    char mb[24];
    std::snprintf(mb, sizeof(mb), "%.1f MB", static_cast<double>(o.size) / 1e6);
    const std::string size = o.size < 1000 ? std::to_string(o.size) + " bytes" : o.size < 1000000 ? std::to_string((o.size + 500) / 1000) + " KB" : std::string(mb);
    const std::string under = o.reading ? "Reading" : cut ? "Only the beginning" : std::string(kKinds[static_cast<size_t>(o.file.kind)]) + ", " + size;
    canvas_->pushClip({ tx, r.top, right, r.bottom });
    drawText(name, { tx, r.top + 6.0f, right + 4.0f, r.top + 25.0f }, ui::FontRole::Small, COL_TEXT_PRIMARY);
    drawText(under, { tx, r.top + 25.0f, right + 4.0f, r.bottom - 5.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
    canvas_->popClip();
    if (tip) activeTooltips_.push_back({ r, o.file.name, "" });
}

const ui::ImageId* AppUi::askSmallOwn(const AskOwnPic& o) {
    if (o.small.empty() || o.smallW <= 0 || o.smallH <= 0) return nullptr;
    auto& [image, used] = askImages_[o.no];
    if (!image.valid()) {
        image = canvas_->createImage(o.smallW, o.smallH, true);
        canvas_->updateImage(image, o.small.data(), o.smallW * 4, { 0.0f, 0.0f, static_cast<float>(o.smallW), static_cast<float>(o.smallH) });
    }
    used = true;
    return image.valid() ? &image : nullptr;
}

void AppUi::startChoosing() {
    if (frameBufferW_ <= 0 || renderedCanvasRect_.width() <= 1.0f) {
        showToast("Couldn't take a picture of the screen", true);
        return;
    }
    // Nothing stays pressed over there while its picture is ours
    hasPendingMouseMove_ = false;
    for (uint8_t b = 0; b < 8; ++b)
        if ((remoteCanvasPressedMask_ & (1u << b)) != 0) network_.sendMouseButton(static_cast<MouseButtonId>(b), false, coalescedMouseNormX_, coalescedMouseNormY_);
    remoteCanvasPressedMask_ = 0;
    network_.sendReleaseAllModifiers();
    askChoosing_ = true;
    askDrag_ = false;
    askTab_.clear();
    focusedField_ = FocusedField::None;
    shell_->invalidate();
}

void AppUi::endChoosing() {
    askSwallowUp_ = mouseLeftDown_;
    askChoosing_ = false;
    if (askDrag_) shell_->setMouseCapture(false);
    askDrag_ = false;
    focusedField_ = FocusedField::AiQuestion;
    shell_->invalidate();
}

bool AppUi::askMouse(MouseButtonId btn, bool down, float x, float y) {
    if (!askChoosing_) {
        if (askPictureMouse(btn, down, x, y)) return true;
        if (!askSwallowUp_ || btn != MouseButtonId::Left) return false;
        askSwallowUp_ = false;
        if (!down) mouseLeftDown_ = false;
        return !down;
    }
    if (btn != MouseButtonId::Left) return true;
    const UiRect& c = renderedCanvasRect_;
    const ui::Point at = { std::clamp((x - c.left) / std::max(1.0f, c.width()), 0.0f, 1.0f), std::clamp((y - c.top) / std::max(1.0f, c.height()), 0.0f, 1.0f) };
    if (down) {
        mouseLeftDown_ = true;
        const auto cancel = regionRect("askpart_cancel");
        if (cancel && cancel->contains(x, y)) {
            endChoosing();
            return true;
        }
        if (!c.contains(x, y) || !stageRect_.contains(x, y)) {   // the bar, a tab, the window's own buttons: they work as always
            mouseLeftDown_ = false;
            endChoosing();
            return false;
        }
        askDrag_ = true;
        askFrom_ = askTo_ = at;
        shell_->setMouseCapture(true);
    } else {
        mouseLeftDown_ = false;
        if (askDrag_) {
            askDrag_ = false;
            shell_->setMouseCapture(false);
            const UiRect part = { std::min(askFrom_.x, at.x), std::min(askFrom_.y, at.y), std::max(askFrom_.x, at.x), std::max(askFrom_.y, at.y) };
            if (part.width() * c.width() >= 8.0f && part.height() * c.height() >= 8.0f) {   // a click is no box
                takeAskPicture(AskWhat::Part, part);
                endChoosing();
            }
        }
    }
    shell_->invalidate();
    return true;
}

void AppUi::askMove(float x, float y) {
    const auto cancel = regionRect("askpart_cancel");
    hoveredWidgetId_ = cancel && cancel->contains(x, y) ? "askpart_cancel" : "";
    hoveredIsTextInput_ = false;
    if (askDrag_) {
        const UiRect& c = renderedCanvasRect_;
        askTo_ = { std::clamp((x - c.left) / std::max(1.0f, c.width()), 0.0f, 1.0f), std::clamp((y - c.top) / std::max(1.0f, c.height()), 0.0f, 1.0f) };
    }
    shell_->invalidate();
}

void AppUi::drawAskChoosing() {
    const UiRect& c = renderedCanvasRect_;
    const UiRect area = { std::max(c.left, stageRect_.left), std::max(c.top, stageRect_.top), std::min(c.right, stageRect_.right), std::min(c.bottom, stageRect_.bottom) };
    if (!askDrag_) {
        fillRoundRect(area, 0.0f, rgba(0, 0, 0, 0.22f));
        const std::string words = "Drag a box around it. Only that part is sent.";
        const float textW = std::ceil(canvas_->measureTextWidth(words, ui::FontRole::Body));
        const float w = textW + 118.0f, l = std::floor(stageRect_.centerX() - w * 0.5f);
        const UiRect pill = { l, stageRect_.bottom - 64.0f, l + w, stageRect_.bottom - 20.0f };
        drawCardShadow(pill, 22.0f, 1.2f);
        fillRoundRect(pill, 22.0f, COL_BG_CARD);
        strokeRoundRect(pill, 22.0f, COL_BORDER, 1.0f);
        drawText(words, { pill.left + 20.0f, pill.top, pill.left + 22.0f + textW, pill.bottom }, ui::FontRole::Body, COL_TEXT_PRIMARY);
        drawButton("askpart_cancel", { pill.right - 84.0f, pill.top + 7.0f, pill.right - 8.0f, pill.bottom - 7.0f }, "Cancel", COL_SEC_BTN_BG, COL_SEC_BTN_HV,
                   COL_TEXT_PRIMARY, 15.0f, [this]() { endChoosing(); }, ui::FontRole::Small);
        return;
    }
    auto px = [&](const ui::Point& p) { return ui::Point{ c.left + p.x * c.width(), c.top + p.y * c.height() }; };
    const ui::Point a = px(askFrom_), b = px(askTo_);
    const UiRect box = { std::max(area.left, std::round(std::min(a.x, b.x))), std::max(area.top, std::round(std::min(a.y, b.y))),   // whole, or the dimmed parts leave a line where they meet
                         std::min(area.right, std::round(std::max(a.x, b.x))), std::min(area.bottom, std::round(std::max(a.y, b.y))) };
    const ui::Color dim = rgba(0, 0, 0, 0.45f);
    fillRoundRect({ area.left, area.top, area.right, box.top }, 0.0f, dim);
    fillRoundRect({ area.left, box.bottom, area.right, area.bottom }, 0.0f, dim);
    fillRoundRect({ area.left, box.top, box.left, box.bottom }, 0.0f, dim);
    fillRoundRect({ box.right, box.top, area.right, box.bottom }, 0.0f, dim);
    strokeRoundRect(box.inflate(1.0f, 1.0f), 2.0f, rgba(255, 255, 255), 2.0f);   // seen on any picture, together with the line in it
    strokeRoundRect(box, 1.0f, COL_PRIMARY_ACCENT, 1.0f);
}

// ---- The page

// A text box of several lines. Longer text shows its beginning, and while typing its end. bare: without a frame of its own.
void AppUi::drawAskBox(const std::string& id, FocusedField field, const UiRect& r, const std::string& value, const std::string& placeholder, bool bare) {
    const bool focused = focusedField_ == field;
    if (!bare) {
        if (focused) fillRoundRect(r.inflate(3.0f, 3.0f), 11.0f, withAlpha(COL_PRIMARY_ACCENT, 0.22f));
        fillRoundRect(r, 8.0f, COL_BG_INPUT_FOCUS);
        strokeRoundRect(r, 8.0f, focused ? COL_BORDER_FOCUS : COL_BORDER_ALT, 1.0f);
    }
    const UiRect in = { r.left + 12.0f, r.top + 8.0f, r.right - 12.0f, r.bottom - 8.0f };
    const auto high = [&](std::string_view s) { return canvas_->measureTextBlock(s, ui::FontRole::Chat, in.width()).y; };
    const float line = high("Ag");
    const float h = value.empty() ? line : high(value + (value.back() == '\n' ? " " : ""));
    const float top = focused && h > in.height() ? in.bottom - h : in.top;
    canvas_->pushClip({ in.left - 1.0f, r.top + 2.0f, in.right + 2.0f, r.bottom - 2.0f });
    drawText(value.empty() ? placeholder : value, { in.left + (focused && value.empty() ? 4.0f : 0.0f), top, in.right, top + std::max(h, value.empty() ? in.height() : h) + 2.0f }, ui::FontRole::Chat,
             value.empty() ? COL_TEXT_MUTED : COL_TEXT_PRIMARY, ui::HAlign::Leading, ui::VAlign::Top);
    if (focused) {
        // The last line starts with the word that first made the text this high
        size_t from = 0;
        if (value.ends_with('\n')) from = value.size();
        else if (h > line * 1.5f) {
            size_t lo = 0, hi = value.size();
            while (lo + 1 < hi) {
                size_t mid = (lo + hi) / 2;
                while (mid < hi && (static_cast<unsigned char>(value[mid]) & 0xC0) == 0x80) ++mid;
                if (mid >= hi) break;
                (high(std::string_view(value).substr(0, mid)) < h - 1.0f ? lo : hi) = mid;
            }
            from = value.find_last_of(" \n", hi - 1);
            from = from == std::string::npos || from < lo / 2 ? lo : from + 1;
        }
        const float w = canvas_->measureTextWidth(std::string_view(value).substr(from), ui::FontRole::Chat);
        const float cx = std::min(in.left + w + 0.5f, in.right), cy = top + h - line * 0.5f;
        const float a = std::clamp(0.5f + 1.2f * std::sin(animTimeSec_ * 5.8f), 0.0f, 1.0f);
        askCaret_ = UiRect{ cx, cy - 8.0f, cx + 1.5f, cy + 8.0f };   // only the boxes of the panel are drawn here
        fillRoundRect(*askCaret_, 0.75f, withAlpha(COL_PRIMARY_ACCENT, a));
    }
    canvas_->popClip();
    clickRegions_.push_back({ r, id, [this, field]() {
        focusedField_ = field;
        askTab_.clear();
    }, true });
}

AppUi::MenuEntry AppUi::askFixButton(AskFix fix) {
    if (fix == AskFix::Usage) return { "usage", "Manage usage", false, [this]() { openPlanUsage(); } };
    if (fix == AskFix::SignIn) return { "sign_in", "Sign in again", false, [this]() {
        openAiSettings();   // "Is this you?" is asked there
        startChatGpt(false);
    } };
    return { "settings", "Open Settings", false, [this]() { openAiSettings(); } };
}

// Made only while the chip asks for it, at most twice a second
const AppUi::AskShot* AppUi::askLiveShot(uint32_t key) {
    const ViewerConnectionState state = snapshotViewerState_ ? *snapshotViewerState_ : network_.viewerStats().state;
    if (key == kHelpTalk || key != sessionTabs_.activeTabId() || state != ViewerConnectionState::Connected || !askHasFrame() ||
        shell_->windowPresence() == ui::WindowPresence::Minimized) return nullptr;
    const bool old = showRewindScrubber_ && rewindFrozen_;
    const std::vector<uint8_t>& px = old ? rewindCachedFrameBgra_ : frameBufferBgra_;
    const int w = old ? rewindCachedW_ : frameBufferW_, h = old ? rewindCachedH_ : frameBufferH_;
    const std::tuple of{ key, old, old ? uint64_t{ rewindShown_ } : displayedFrameSeq_, w, h };
    if (of != askLiveOf_) {
        if (key == std::get<0>(askLiveOf_) && shell_->nowMs() - askLiveMs_ < 500) {
            askLiveDue_ = true;
        } else {
            askLiveOf_ = of;
            askLiveMs_ = shell_->nowMs();
            askLive_.what = AskWhat::Screen;
            askLive_.no = ++askShots_;
            askLive_.small = ai::glance(px.data(), w, h, kThumbSide, askLive_.smallW, askLive_.smallH);
            if (ai::isBlack(askLive_.small)) askLive_.small.clear();   // no picture goes along
            ++askLiveMade_;
        }
    }
    return &askLive_;   // empty for a black screen: the sign, never the picture of before
}

// The small picture of a shot; kept from frame to frame while it is on the page
const ui::ImageId* AppUi::askSmall(const AskShot& s) {
    if (s.small.empty()) return nullptr;
    auto& [image, used] = askImages_[s.no];
    if (!image.valid()) {
        image = canvas_->createImage(s.smallW, s.smallH, true);
        canvas_->updateImage(image, s.small.data(), s.smallW * 4, { 0.0f, 0.0f, static_cast<float>(s.smallW), static_cast<float>(s.smallH) });
    }
    used = true;
    return image.valid() ? &image : nullptr;
}

// A marked spot on the small picture of its shot: at its place, big enough to be seen, and inside it
void AppUi::drawAskSpot(const UiRect& pic, const AskShot& s) {
    const auto along = [](float a, float b, float from, float part, float at, float size, float least) {
        const float u0 = std::clamp((std::min(a, b) - from) / std::max(1.0e-6f, part), 0.0f, 1.0f), u1 = std::clamp((std::max(a, b) - from) / std::max(1.0e-6f, part), 0.0f, 1.0f);
        const float len = std::clamp((u1 - u0) * size, std::min(least, size), size);
        return std::pair{ std::clamp(at + (u0 + u1) * 0.5f * size - len * 0.5f, at, std::max(at, at + size - len)), len };
    };
    const UiRect& m = s.mark->box;
    const auto [x, w] = along(m.left, m.right, s.part.left, s.part.width(), pic.left, pic.width(), 6.0f);
    const auto [y, h] = along(m.top, m.bottom, s.part.top, s.part.height(), pic.top, pic.height(), 5.0f);
    strokeRoundRect({ x, y, x + w, y + h }, 1.0f, COL_PRIMARY_ACCENT, 1.5f);
}

std::string AppUi::askShotName(const AskShot& s) const { return (s.what == AskWhat::Part ? "Part of " : "") + askName() + "'s screen"; }

float AppUi::askEase(const std::string& key, float to, float from, float omega, float eps) {
    const auto [it, added] = askEases_.try_emplace(key);
    AskEase& e = it->second;
    if (added) e.pos = askFresh_ ? to : from;
    e.frame = askEaseFrame_;
    if (UiPlatform::stepMotion(e.pos, e.vel, to, omega, 1.0f, lastDt_, eps, reduceMotionActive())) inlineAnimActive_ = true;
    return e.pos;
}

void AppUi::drawRising(float p, const std::function<void()>& fn) {
    if (p >= 1.0f) {
        fn();
        return;
    }
    const size_t regions = clickRegions_.size(), tips = activeTooltips_.size();
    const ui::Transform2D before = canvas_->transform();
    const float down = (1.0f - p) * 6.0f;
    canvas_->setTransform(ui::Transform2D::translation(0.0f, down) * before);
    canvas_->pushOpacity(std::max(0.0f, p));
    fn();
    canvas_->popOpacity();
    canvas_->setTransform(before);
    if (p < 0.5f) {   // a press must not land on what is only just appearing
        clickRegions_.resize(regions);
        activeTooltips_.resize(tips);
    } else {
        for (size_t i = regions; i < clickRegions_.size(); ++i) clickRegions_[i].rect.top += down, clickRegions_[i].rect.bottom += down;
        for (size_t i = tips; i < activeTooltips_.size(); ++i) activeTooltips_[i].rect.top += down, activeTooltips_[i].rect.bottom += down;
    }
}

void AppUi::drawFaded(float a, bool pressable, const std::function<void()>& fn) {
    if (a >= 1.0f) {
        fn();
        return;
    }
    const size_t regions = clickRegions_.size(), tips = activeTooltips_.size();
    canvas_->pushOpacity(std::max(0.0f, a));
    fn();
    canvas_->popOpacity();
    if (!pressable) {   // a press must not land on what is only just appearing, or on what is leaving
        clickRegions_.resize(regions);
        activeTooltips_.resize(tips);
    }
}

float AppUi::askSoft(const std::string& key, std::function<void()> fn) {
    const auto [it, added] = askSoft_.try_emplace(key);
    AskSoft& s = it->second;
    if (added) s.a = askFresh_ ? 1.0f : 0.0f;
    s.frame = askEaseFrame_;
    if (UiPlatform::stepMotion(s.a, s.vel, 1.0f, theme::motion::standard.omega, 1.0f, lastDt_, 0.004f, reduceMotionActive())) inlineAnimActive_ = true;
    s.draw = std::move(fn);
    drawFaded(s.a, s.a >= 0.5f, s.draw);
    return std::clamp(s.a, 0.0f, 1.0f);
}

void AppUi::drawSoftGone() {
    for (auto it = askSoft_.begin(); it != askSoft_.end();) {
        AskSoft& s = it->second;
        if (s.frame != askEaseFrame_) {
            if (UiPlatform::stepMotion(s.a, s.vel, 0.0f, theme::motion::standard.omega, 1.0f, lastDt_, 0.01f, reduceMotionActive())) inlineAnimActive_ = true;
            if (s.a <= 0.01f) {
                it = askSoft_.erase(it);
                continue;
            }
            drawFaded(s.a, false, s.draw);
        }
        ++it;
    }
}

// The question of a turn from y down: what went along, and its bubble. draw false: only where it ends and where the words start
float AppUi::drawAskQuestion(const AskTurn& a, const UiRect& view, float y, bool draw, ui::Point* words) {
    const float w = view.width();
    std::string with = a.picW > 0 ? askShotName(a.shot) : "";
    if (!a.message.empty()) with += with.empty() ? "A message from that PC" : ", a message from that PC";
    if (!a.details.empty()) with += with.empty() ? "Its details" : ", its details";
    if (!a.shot.small.empty()) {
        const float s = std::min(132.0f / static_cast<float>(a.shot.smallW), 84.0f / static_cast<float>(a.shot.smallH));
        const UiRect r = { view.right - static_cast<float>(a.shot.smallW) * s, y, view.right, y + static_cast<float>(a.shot.smallH) * s };
        if (const ui::ImageId* small = draw ? askSmall(a.shot) : nullptr) {
            canvas_->drawImage(*small, { r.left, r.top, r.right, r.bottom }, 1.0f);
            strokeRoundRect(r, 3.0f, COL_BORDER_ALT, 1.0f);
            if (a.shot.mark) drawAskSpot(r, a.shot);
        }
        y = r.bottom + 4.0f;
    }
    if (!a.own.empty()) {
        float ox = view.right;
        float rowH = 0.0f;
        for (auto oit = a.own.rbegin(); oit != a.own.rend(); ++oit) {
            const bool picture = oit->picture();
            if (picture && (oit->small.empty() || oit->smallW <= 0 || oit->smallH <= 0)) continue;
            const float s = picture ? std::min(76.0f / static_cast<float>(oit->smallW), 56.0f / static_cast<float>(oit->smallH)) : 0.0f;
            const float iw = picture ? std::max(24.0f, static_cast<float>(oit->smallW) * s) : std::min(220.0f, w);
            const float ih = picture ? std::max(24.0f, static_cast<float>(oit->smallH) * s) : 48.0f;
            if (ox - iw < view.left && ox < view.right) {
                y += rowH + 6.0f;
                ox = view.right;
                rowH = 0.0f;
            }
            const UiRect r = { ox - iw, y, ox, y + ih };
            if (draw && !picture) {
                drawAskFile(*oit, r, oit->cut, r.top >= view.top && r.bottom <= view.bottom);
            } else if (const ui::ImageId* img = draw ? askSmallOwn(*oit) : nullptr) {
                canvas_->drawImage(*img, r, 1.0f);
                strokeRoundRect(r, 4.0f, COL_BORDER_ALT, 1.0f);
            }
            ox -= iw + 6.0f;
            rowH = std::max(rowH, ih);
        }
        if (rowH > 0.0f) y += rowH + 6.0f;
    }
    if (!with.empty()) {
        const float h = canvas_->measureTextBlock(with, ui::FontRole::Tooltip, w).y;
        if (draw) drawText(with, { view.left, y, view.right, y + h + 2.0f }, ui::FontRole::Tooltip, COL_TEXT_MUTED, ui::HAlign::Trailing, ui::VAlign::Top);
        y += h + 6.0f;
    }
    float line = 0.0f;
    for (size_t from = 0; from <= a.question.size();) {
        const size_t end = std::min(a.question.find('\n', from), a.question.size());
        line = std::max(line, canvas_->measureTextWidth(std::string_view(a.question).substr(from, end - from), ui::FontRole::Chat));
        from = end + 1;
    }
    const float qw = std::min(std::ceil(line) + 2.0f, std::floor(w * 0.82f) - 24.0f), qh = canvas_->measureTextBlock(a.question, ui::FontRole::Chat, qw).y;
    const UiRect bubble = { view.right - qw - 24.0f, y, view.right, y + qh + 16.0f };
    if (words) *words = { bubble.left + 12.0f, y + 8.0f };
    if (draw) {
        fillRoundRect(bubble, 12.0f, COL_SEC_BTN_BG);
        drawText(a.question, { bubble.left + 12.0f, y + 8.0f, bubble.right - 12.0f, y + 10.0f + qh }, ui::FontRole::Chat, COL_TEXT_PRIMARY, ui::HAlign::Leading, ui::VAlign::Top);
    }
    return bubble.bottom + 14.0f;
}

// The questions and answers so far, inside view
void AppUi::drawAskTalk(AskTalk& t, uint32_t key, const UiRect& view) {
    const float w = view.width();
    const bool app = key == kHelpTalk;
    const auto high = [&](const std::string& s, float width, ui::FontRole role = ui::FontRole::Tooltip) { return canvas_->measureTextBlock(s, role, width).y; };
    const auto words = [&](const std::string& s, const UiRect& r, ui::Color c, ui::FontRole role = ui::FontRole::Tooltip) { drawText(s, { r.left, r.top, r.right, r.bottom + 2.0f }, role, c, ui::HAlign::Leading, ui::VAlign::Top); };
    const auto inView = [&](const std::string& id, const UiRect& r, const std::function<void()>& act) {   // not over what is above or below the talk
        const bool seen = r.top >= view.top && r.bottom <= view.bottom;
        if (!seen && act) clickRegions_.push_back({ { -1.0e4f, r.top, -1.0e4f, r.bottom }, id, act, false });   // for Tab, which brings it into view
        return seen ? act : std::function<void()>();
    };
    const auto button = [&](const std::string& id, float x, float y, const std::string& label, std::function<void()> act, bool main = false) {
        const UiRect r = { x, y, x + std::ceil(canvas_->measureTextWidth(label, ui::FontRole::Small)) + 20.0f, y + 26.0f };
        drawButton(id, r, label, main ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, main ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV, main ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY, 7.0f, inView(id, r, act), ui::FontRole::Small);
        return r;
    };
    if (UiPlatform::stepMotion(askShift_, askShiftVel_, 0.0f, theme::motion::scroll.omega, 1.0f, lastDt_, 0.5f, reduceMotionActive())) inlineAnimActive_ = true;
    const bool moving = askMoving_ == t.number;
    const float at = std::min(t.scroll, t.maxScroll), start = view.top - at + askShift_;
    float y = start, lastTop = start;
    for (size_t i = 0; i < t.turns.size(); ++i) {
        const AskTurn& a = t.turns[i];
        const bool last = i + 1 == t.turns.size(), writingOut = moving && last && a.no == askRevealNo_, writing = last && (t.running || writingOut);
        const std::string n = std::to_string(i), id = std::to_string(a.no);
        lastTop = y;
        const float fly = moving && a.no == askFlyNo_ ? std::clamp(askEase("fly" + id, 1.0f, 0.0f, theme::motion::panel.omega), 0.0f, 1.0f) : 1.0f;
        if (fly >= 1.0f) {
            y = drawAskQuestion(a, view, y, true);
        } else {   // from where its words stood, over the box, to where it stays
            ui::Point words{};
            const float top = y;
            y = drawAskQuestion(a, view, y, false, &words);
            const ui::Point off{ (askFlyFrom_.x - words.x) * (1.0f - fly), (askFlyFrom_.y - words.y) * (1.0f - fly) };
            askOnTop_ = [this, &a, view, top, off, fly]() {
                const ui::Transform2D before = canvas_->transform();
                canvas_->setTransform(ui::Transform2D::translation(off.x, off.y) * before);
                canvas_->pushOpacity(fly);
                drawAskQuestion(a, view, top, true);
                canvas_->popOpacity();
                canvas_->setTransform(before);
            };
        }

        // Names of places as they are read, with their button under the answer
        std::string answer = a.answer;
        std::vector<const HelpPlace*> places;
        if (app) {
            answer.clear();
            size_t from = 0;
            eachPlace(a.answer, [&](size_t begin, size_t stop, const HelpPlace& p) {
                answer += a.answer.substr(from, begin - from) + "\"" + p.title + "\"";
                from = stop;
                if (last && offered(p) && places.size() < 3 && std::find(places.begin(), places.end(), &p) == places.end()) places.push_back(&p);
            });
            answer += a.answer.substr(from);
            if (writing) {   // a name that is still being written
                if (const size_t open = answer.rfind('['); open != std::string::npos && answer.find(']', open) == std::string::npos) answer.resize(open);
            }
        }
        // What has come is written out word by word, the new ones fading in
        std::string shown = answer, under;
        float fade = 1.0f;
        if (writingOut) {
            const size_t size = answer.size();
            askRevealNew_ = std::min(askRevealNew_, size);
            askRevealOld_ = std::min(askRevealOld_, askRevealNew_);
            if (reduceMotionActive()) {
                askRevealOld_ = askRevealNew_ = size;
                askRevealT_ = 1.0f;
            } else {
                askRevealT_ = std::min(1.0f, askRevealT_ + lastDt_ / kAskWord);
                if (askRevealT_ >= 1.0f && askRevealNew_ < size) {
                    askRevealRate_ = std::max(askRevealRate_, static_cast<float>(size - askRevealNew_) / kAskCatchUp);
                    askRevealOld_ = askRevealNew_;
                    askRevealNew_ = wordEnd(answer, askRevealNew_ + static_cast<size_t>(askRevealRate_ * kAskWord) + 1);
                    askRevealT_ = std::min(1.0f, lastDt_ / kAskWord);
                }
                if (askRevealT_ < 1.0f) inlineAnimActive_ = true;
            }
            if (askRevealNew_ >= size) askRevealRate_ = 0.0f;
            shown = answer.substr(0, askRevealNew_);
            under = answer.substr(0, askRevealOld_);
            fade = askRevealT_;
        }
        const float answerTop = y;
        bool grown = true;
        if (!blank(shown)) {
            // While it is written out, the paragraphs that stand are a text of their own: it stays the same from word to
            // word and keeps its layout, and only what comes after them is laid out new
            size_t cut = 0;
            if (const size_t gap = under.rfind("\n\n"); gap != std::string::npos && !blank(answer.substr(0, gap)) && !blank(shown.substr(gap + 2))) cut = gap + 2;
            const std::string head = answer.substr(0, cut == 0 ? 0 : cut - 1), tail = shown.substr(cut), old = under.substr(std::min(cut, under.size()));
            const float headH = cut == 0 ? 0.0f : high(head + " ", w, ui::FontRole::Chat);
            const float full = headH + high(tail, w, ui::FontRole::Chat);
            const float h = writingOut ? askEase("grow" + id, full, 32.0f, theme::motion::scroll.omega, 0.5f) : full;   // not line by line
            grown = h == full;
            const UiRect r = { view.left, y + headH, view.right, y + full };
            if (!grown) canvas_->pushClip({ view.left, y, view.right, y + h + 2.0f });
            if (cut != 0) words(head, { view.left, y, view.right, y + headH }, COL_TEXT_PRIMARY, ui::FontRole::Chat);
            if (fade < 1.0f && !blank(old)) words(old, r, COL_TEXT_PRIMARY, ui::FontRole::Chat);
            const bool fading = fade < 1.0f;
            if (fading) {   // from the last old line on: painted twice, the lines above would look bold
                if (!blank(old)) canvas_->pushClip({ r.left, r.top + std::max(0.0f, high(old, w, ui::FontRole::Chat) - high("Ag", w, ui::FontRole::Chat)), r.right, r.bottom + 2.0f });
                canvas_->pushOpacity(fade);
            }
            words(tail, r, COL_TEXT_PRIMARY, ui::FontRole::Chat);
            if (fading) {
                canvas_->popOpacity();
                if (!blank(old)) canvas_->popClip();
            }
            if (!grown) canvas_->popClip();
            y += h + 10.0f;
        }
        if (writingOut && !t.running && askRevealNew_ >= answer.size() && askRevealT_ >= 1.0f && grown) {
            askRevealNo_ = 0;
            askAfterNo_ = a.no;
            askAfter_ = 0.0f;
            inlineAnimActive_ = true;
        }
        if (writing) {
            // "Looking at ..." comes in, and gives way to the first words
            const bool none = blank(shown);
            // not before the bubble is there: they would cross
            const float in = std::clamp(askEase("think" + id, fly < 0.95f ? 0.0f : 1.0f, 0.0f, theme::motion::standard.omega), 0.0f, 1.0f);
            const float gone = std::clamp(askEase("thought" + id, none ? 0.0f : 1.0f, none ? 0.0f : 1.0f, theme::motion::menu.omega), 0.0f, 1.0f);
            const auto tag = [&]() { drawPointerTag(view.left + 2.0f, answerTop, a.picW > 0 ? "Looking at " + shorten(askName(), 24) : "Answering", 1.0f); };
            if (gone <= 0.0f) {
                drawRising(in, tag);
            } else if (gone < 1.0f) {   // over the first words, which are coming in
                canvas_->pushOpacity(in * (1.0f - gone));
                tag();
                canvas_->popOpacity();
            }
            if (none) y += 42.0f;
        } else {
            // What comes after the answer: one after the other
            if (moving && a.no == askAfterNo_ && askAfter_ < 0.4f) {
                askAfter_ += lastDt_;
                inlineAnimActive_ = true;
            }
            const float since = moving && a.no == askAfterNo_ && !reduceMotionActive() ? askAfter_ : 1.0f;
            int shownParts = 0;
            const auto part = [&](const std::function<void()>& fn) {
                const float left = 1.0f - std::clamp((since - 0.03f * static_cast<float>(std::min(shownParts++, 4))) / 0.18f, 0.0f, 1.0f);
                drawRising(1.0f - left * left * left, fn);
            };
            for (const HelpPlace* p : places) {
                const char* why = wouldEnd(*p);
                const UiRect r = { view.left, y, view.right, y + kPanelRowH };
                const std::string id = "ask_show_" + p->id;
                part([&]() {
                    drawPanelRow(id, r, p->title, p == places.front(), why ? why : "Show me", why ? std::function<void()>() : inView(id, r, [this, place = p->id]() { showPlace(place); }));
                });
                y += kPanelRowH;
            }
            if (!places.empty()) y += 6.0f;
            if (!app && a.point && !a.point->changed && !askPointTouchesHidden(t, a, a.point->wholeNorm)) {
                part([&]() {
                    const std::string& tag = a.point->point.label;
                    const std::string pid = "ask_point_" + std::to_string(i);
                    const float pw = std::min(w, 26.0f + std::ceil(canvas_->measureTextWidth(tag, ui::FontRole::Small)) + 10.0f);
                    const UiRect pr = { view.left, y, view.left + pw, y + 26.0f };
                    drawButton(pid, pr, "", { 0, 0, 0, 0 }, withAlpha(COL_PRIMARY_ACCENT, 0.12f), COL_TEXT_ACCENT, 7.0f,
                               inView(pid, pr, [this, key, no = a.no]() {
                                   askTalk(key).shownPointTurn = no;
                                   shell_->invalidate();
                               }), ui::FontRole::Small);
                    const float ax = pr.left + 8.0f, ay = pr.centerY() - 5.5f;
                    canvas_->fillPath(softShape({ { ax, ay }, { ax + 11.0f, ay + 4.0f }, { ax + 6.1f, ay + 6.1f }, { ax + 4.0f, ay + 11.0f } }, 0.9f), COL_PRIMARY_ACCENT);
                    canvas_->pushClip({ pr.left + 22.0f, pr.top, pr.right - 6.0f, pr.bottom });
                    drawText(tag, { pr.left + 22.0f, pr.top, pr.right - 6.0f, pr.bottom }, ui::FontRole::Small, COL_TEXT_ACCENT);
                    canvas_->popClip();
                });
                y += 30.0f;
            }
            if (a.unfinished) {
                const std::string s = "Unfinished." + (last && !t.say.empty() ? " " + t.say : "");
                const float h = high(s, w);
                part([&]() { words(s, { view.left, y, view.right, y + h }, COL_TEXT_SECONDARY); });
                y += h + 8.0f;
            }
            float x = view.left;
            part([&]() {
            if (!blank(answer)) {
                const UiRect copy = button("ask_copy_" + n, x, y, "Copy", [this, answer]() { copyText(answer, "Answer copied"); });
                x = copy.right + 6.0f;
                if (!app) activeTooltips_.push_back({ copy, "Clipboard sync also sends it to the other computer", "ask_copy_" + n });
            }
            if (!blank(answer) && !app) x = button("ask_note_" + n, x, y, "Make a note", [this, no = a.no, words = "\nQuestion: " + a.question + "\nAnswer: " + a.answer]() {
                AskTalk* t = sessionTalk();
                if (!t) return;
                if (std::string& note = t->drafts[no]; note.empty()) note = askName() + ", " + fileTimeStamp().substr(0, 10) + words;
                t->noteOf = no;
                t->noteOpen = true;
                focusedField_ = FocusedField::AiNote;
                askTab_.clear();
            }).right + 6.0f;
            if (a.unfinished && last) button("ask_again", x, y, "Try again", [this, key]() { sendAsk(key, true); });
            });
            y += 34.0f;
            if (last && !blank(answer)) {
                for (size_t ni = 0; ni < t.next.size() && ni < 2; ++ni) {
                    const std::string& q = t.next[ni];
                    const std::string id = "ask_next_" + std::to_string(ni);
                    const float maxTextW = std::max(40.0f, w - 24.0f);
                    const bool wraps = canvas_->measureTextWidth(q, ui::FontRole::Small) > maxTextW;
                    const float bw = wraps ? w : std::min(w, std::ceil(canvas_->measureTextWidth(q, ui::FontRole::Small)) + 24.0f);
                    const float bh = wraps ? std::ceil(canvas_->measureTextBlock(q, ui::FontRole::Tooltip, maxTextW).y) + 14.0f : 30.0f;
                    const UiRect nr = { view.left, y, view.left + bw, y + bh };
                    part([&]() {
                    drawButton(id, nr, "", COL_BG_CARD, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, inView(id, nr, [this, key, q]() {
                        askTalk(key).question = q;
                        focusPanel();
                    }), ui::FontRole::Small);
                    strokeRoundRect(getWidgetAnimRect(id, nr), 8.0f, COL_BORDER, 1.0f);
                    drawText(q, { nr.left + 12.0f, nr.top + (wraps ? 6.0f : 0.0f), nr.right - 12.0f, nr.bottom },
                             wraps ? ui::FontRole::Tooltip : ui::FontRole::Small, COL_TEXT_PRIMARY, ui::HAlign::Leading,
                             wraps ? ui::VAlign::Top : ui::VAlign::Center);
                    });
                    y += bh + 6.0f;
                }
                const float h = high(kCheckLine, w);
                part([&]() { words(kCheckLine, { view.left, y, view.right, y + h }, COL_TEXT_MUTED); });
                y += h + 6.0f;
            }
        }
        y += 12.0f;
    }
    if (!t.say.empty() && (t.turns.empty() || !t.turns.back().unfinished)) {
        if (t.scroll >= kAskToEnd) t.scroll = y - start;   // from its first line on, when it is longer than the view
        const float h = high(t.say, w);
        words(t.say, { view.left, y, view.right, y + h }, t.sayPlain ? COL_TEXT_PRIMARY : COL_DANGER_TEXT);
        y += h + 8.0f;
    }
    if (t.fix != AskFix::None) {
        const MenuEntry fix = askFixButton(t.fix);
        button("ask_" + fix.id, view.left, y, fix.label, fix.act, t.fix == AskFix::Usage);
        y += 34.0f;
    }
    t.maxScroll = std::max(lastTop - start, y - start - view.height());   // the last question can always stand at the top, so it stays there when the view gets shorter
    if (t.follow) t.scroll = lastTop - start;   // from the question on, so the answer is read from its beginning
    else if (t.toEnd) t.scroll = t.maxScroll;
    t.scroll = std::clamp(t.scroll, 0.0f, t.maxScroll);
    t.viewTop = view.top;
    t.viewH = view.height();
    if (std::abs(t.scroll - at) > 0.5f) {
        // The view goes there by itself: it is drawn where it was, and moves. Not what a hand turns
        if (!askFresh_ && !reduceMotionActive() && (t.follow || t.toEnd)) askShift_ += t.scroll - at;
        shell_->invalidate();   // this frame did not know the new height yet
    }
}

void AppUi::drawAskPage(const UiRect& area) {
    const uint32_t key = panelKey();
    AskTalk& t = askTalk(key);
    const float x = area.left + 24.0f, rx = area.right - 24.0f, bottom = area.bottom - 14.0f;
    std::erase_if(askEases_, [this](const auto& e) { return e.second.frame != askEaseFrame_; });
    ++askEaseFrame_;
    askChipPixel_ = 0;
    askFresh_ = askDownOf_ != t.number;
    askOnTop_ = {};
    if (askFresh_) {   // what was on its way in this talk is there
        askShift_ = askShiftVel_ = 0.0f;
        askRevealOld_ = askRevealNew_ = std::string::npos;
        askAfter_ = 1.0f;
        askSoft_.clear();
    }
    if (panelField()) {   // the box of this talk, not one that only another has
        if (t.noteOpen) focusedField_ = FocusedField::AiNote;
        else if (focusedField_ == FocusedField::AiMark && (!t.picViewOpen || !t.shot.mark)) focusedField_ = FocusedField::AiQuestion;
        else if (focusedField_ == FocusedField::AiNote || (focusedField_ == FocusedField::AiMessage && !t.messageOpen)) focusedField_ = FocusedField::AiQuestion;
    }

    if (t.noteOpen) {
        askSoft_.clear();   // another page
        const float y = area.top + 4.0f;
        drawText("Session note", { x, y, rx, y + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        drawText(t.summingUp && t.running ? "Writing the note\xE2\x80\xA6" : "Yours to change. It is kept nowhere: copy it when it is done.",
                 { x, y + 20.0f, rx, y + 38.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
        drawAskBox("field_ask_note", FocusedField::AiNote, { x, y + 48.0f, rx, bottom - 66.0f }, t.drafts[t.noteOf], "");
        drawText("Clipboard sync also sends it to the other computer", { x, bottom - 58.0f, rx, bottom - 40.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
        drawButton("ask_note_back", { x, bottom - 32.0f, x + 70.0f, bottom }, "Back", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this, key]() {
            AskTalk& talk = askTalk(key);
            if (talk.summingUp && talk.running) stopAsk(key);
            talk.noteOpen = false;
            focusPanel();
        }, ui::FontRole::Small);
        drawButton("ask_note_copy", { rx - 78.0f, bottom - 32.0f, rx, bottom }, "Copy", withAlpha(COL_PRIMARY_ACCENT, 0.12f), withAlpha(COL_PRIMARY_ACCENT, 0.18f), COL_TEXT_ACCENT, 8.0f,
                   [this]() { copyText(panelTalk().drafts[panelTalk().noteOf], "Note copied"); }, ui::FontRole::Small);
        strokeRoundRect(getWidgetAnimRect("ask_note_copy", { rx - 78.0f, bottom - 32.0f, rx, bottom }), 8.0f, COL_PRIMARY_ACCENT, 1.0f);
        return;
    }

    const bool makingPart = askMakingFor(t.number, false), makingSend = askMakingFor(t.number, true), making = makingPart || makingSend;
    const bool waiting = t.details && t.detailsText.empty();
    const bool ownReading = std::any_of(t.own.begin(), t.own.end(), [](const AskOwnPic& o) { return o.reading; });
    const bool busy = t.running || t.pendingSend.has_value();
    const bool showStop = busy && blank(t.question);
    const bool canSend = aiReady() && !blank(t.question) && !ownReading && !waiting && !makingPart;
    const bool hasScreenChip = key != kHelpTalk && (t.screenOn || makingPart);

    std::vector<std::pair<std::string, ui::Color>> hints;
    if (t.keyOut) hints.push_back({ "A key was taken out of the text.", COL_TEXT_PRIMARY });
    if (t.cut) hints.push_back({ "The pasted text was too long. Only its beginning is there.", COL_TEXT_PRIMARY });
    if (t.joinCut) hints.push_back({ "The text was too long. Only its beginning is there.", COL_TEXT_PRIMARY });
    t.saidReading = t.saidReading && ownReading;
    if (t.saidReading) hints.push_back({ "Still reading a file", COL_TEXT_PRIMARY });
    if (t.queueFull) hints.push_back({ "The queue is full.", COL_DANGER_TEXT });
    if (!t.speechSay.empty()) hints.push_back({ t.speechSay, COL_DANGER_TEXT });
    if (!t.ownSay.empty()) hints.push_back({ t.ownSay, COL_DANGER_TEXT });
    if (t.noDetails) hints.push_back({ "That computer tells its details only to somebody who may control it.", COL_TEXT_PRIMARY });
    if (t.details) hints.push_back({ waiting ? "Waiting for the other computer\xE2\x80\xA6" : t.detailsText, COL_TEXT_SECONDARY });
    if (t.shot.black) hints.push_back({ "This picture is black. That screen may be off, locked or hidden.", COL_TEXT_PRIMARY });
    if (t.shot.changed) hints.push_back({ "The screen has changed since.", COL_TEXT_PRIMARY });
    const auto high = [&](const std::string& s) { return canvas_->measureTextBlock(s, ui::FontRole::Tooltip, rx - x).y; };
    const bool renew = !making && (t.shot.black || t.shot.changed);
    const float qCardH = 58.0f, qGap = 6.0f;
    const float queueH = (!t.picViewOpen && !t.queue.empty()) ? static_cast<float>(t.queue.size()) * (qCardH + qGap) + 4.0f : 0.0f;
    float aboveH = (renew ? 34.0f : 0.0f) + queueH;
    for (const auto& [s, c] : hints) aboveH += high(s) + 5.0f;

    // The box: what goes along, the question, and the row with its buttons
    const UiRect across = { area.left + 14.0f, 0.0f, area.right - 14.0f, 0.0f };
    const float chipH = hasScreenChip || (t.pendingSend && making) ? 40.0f : 0.0f;
    // Pictures as small pictures, files as chips, in rows; more than two rows scroll
    const float inner = across.width() - 22.0f, fileW = inner >= 308.0f ? std::floor((inner - 8.0f) * 0.5f) : inner;
    struct Spot { int row; float x, w; };
    std::vector<Spot> spots;
    int row = 0;
    float at = 0.0f;
    for (const AskOwnPic& o : t.own) {
        const float wide = o.picture() ? 64.0f : fileW;
        if (at > 0.0f && at + wide > inner) {
            ++row;
            at = 0.0f;
        }
        spots.push_back({ row, at, wide });
        at += wide + 8.0f;
    }
    t.ownRows = !spots.empty() ? row + 1 : 0;
    t.ownShown = std::min(t.ownRows, area.height() >= 420.0f ? 2 : 1);
    if (askTab_.starts_with("ask_drop_own_")) {   // the one that Tab came to is in view
        const size_t i = static_cast<size_t>(std::atoi(askTab_.c_str() + 13));
        if (i < spots.size()) t.ownTop = std::clamp(t.ownTop, spots[i].row - t.ownShown + 1, spots[i].row);
    }
    t.ownTop = std::clamp(t.ownTop, 0, std::max(0, t.ownRows - t.ownShown));
    t.ownArea = {};
    const float ownH = t.ownShown > 0 ? 56.0f * static_cast<float>(t.ownShown) + 2.0f : 0.0f;
    const float messageH = t.messageOpen ? 68.0f : 0.0f, rowH = 40.0f;
    const float line = canvas_->measureTextBlock("Ag", ui::FontRole::Chat, 100.0f).y;
    const float most = std::max(line + 16.0f, std::min((area.bottom - panelTop()) / 3.0f, area.height() - 14.0f - aboveH - chipH - ownH - messageH - rowH - 70.0f));
    const float questionH = std::min(most, 16.0f + std::max(line, canvas_->measureTextBlock(t.question + (t.question.ends_with('\n') ? " " : ""), ui::FontRole::Chat, across.width() - 28.0f).y));
    const float boxH = 4.0f + chipH + ownH + messageH + questionH + rowH;
    const float boxNow = askEase("box", boxH, boxH, theme::motion::scroll.omega, 0.5f);   // it grows and shrinks smoothly

    // In the middle until there is a talk (or the large view is open), then at the bottom
    const bool talking = !t.turns.empty() || !t.say.empty() || t.picViewOpen || !t.queue.empty();
    const float rowsH = talking ? 0.0f : drawStartRows(x, rx, 0.0f, area.height() - kGreetingH - aboveH - boxH - 24.0f, true);
    const bool greets = kGreetingH + aboveH + boxH + 8.0f <= area.height();
    const float groupH = (greets ? kGreetingH : 0.0f) + aboveH + boxNow + rowsH + 12.0f;
    const float groupTop = area.top + std::max(0.0f, std::floor((area.height() - 44.0f - groupH) * 0.5f));
    const float midTop = std::min(groupTop + (greets ? kGreetingH : 0.0f) + aboveH, bottom - boxNow), lowTop = bottom - boxNow;
    if (askDownOf_ != t.number || reduceMotionActive()) {   // another talk is simply there
        askDownT_ = talking ? 1.0f : 0.0f;
        askDownVel_ = 0.0f;
    } else if (UiPlatform::stepMotion(askDownT_, askDownVel_, talking ? 1.0f : 0.0f, theme::motion::panel.omega, theme::motion::panel.zeta, lastDt_, 0.002f, false)) {
        inlineAnimActive_ = true;
    }
    askDownOf_ = t.number;
    if (!talking) {
        askMidTop_ = midTop;
        askGreetTop_ = greets ? groupTop : -1.0f;
        askRowsH_ = rowsH;
    }
    // The greeting fades away as the box goes down
    const float hello = std::clamp(askEase("hello", talking ? 0.0f : 1.0f, talking ? 0.0f : 1.0f, theme::motion::standard.omega), 0.0f, 1.0f);
    const float top = std::floor(askMidTop_ + (lowTop - askMidTop_) * askDownT_);
    const UiRect box = { across.left, askDownT_ >= 1.0f ? lowTop : top, across.right, (askDownT_ >= 1.0f ? lowTop : top) + boxNow };

    float cy = box.top - aboveH - 2.0f;
    const float aboveNow = askEase("above", aboveH, aboveH, theme::motion::scroll.omega, 0.5f);
    // Where one of the things above the box is drawn on its way to y; a new one comes up from the box
    const auto rise = [&](const std::string& name, float y) {
        const float off = box.top - y;
        return box.top - askEase(name, off, off - 24.0f, theme::motion::scroll.omega, 0.5f);
    };
    const float picT = std::clamp(askEase("pic", t.picViewOpen ? 1.0f : 0.0f, t.picViewOpen ? 1.0f : 0.0f, theme::motion::panel.omega, 0.002f), 0.0f, 1.0f);
    if (t.picViewOpen) {
        askPicArea_ = { x, area.top + 4.0f, rx, std::max(area.top + 60.0f, cy - 8.0f) };
        drawAskPictureView(t, askPicArea_, picT);
    } else if (talking) {
        if (hello > 0.01f) {
            const size_t regions = clickRegions_.size(), tips = activeTooltips_.size();
            canvas_->pushOpacity(hello);
            if (askGreetTop_ >= 0.0f) drawGreeting(x, rx, askGreetTop_);
            drawStartRows(x, rx, askRowsTop_, askRowsTop_ + askRowsH_ + 1.0f, false);
            canvas_->popOpacity();
            clickRegions_.resize(regions);   // what is leaving takes no press
            activeTooltips_.resize(tips);
        }
        const UiRect view = { x, area.top + 4.0f, rx, std::max(area.top + 5.0f, lowTop - aboveNow - 10.0f) };   // the box is on its way there
        canvas_->pushClip({ view.left, view.top, view.right + 14.0f, std::min(view.bottom, box.top - aboveNow - 6.0f) });
        drawAskTalk(t, key, view);
        if (t.maxScroll > 0.5f) {
            const float h = std::max(24.0f, view.height() * view.height() / (view.height() + t.maxScroll)), at = view.top + (view.height() - h) * t.scroll / t.maxScroll;
            fillRoundRect({ rx + 7.0f, at, rx + 10.0f, at + h }, 1.5f, withAlpha(COL_TEXT_MUTED, 0.45f));
        }
        canvas_->popClip();
    } else {
        if (greets) drawGreeting(x, rx, groupTop);
        askRowsTop_ = box.bottom + 12.0f;
        drawStartRows(x, rx, askRowsTop_, askRowsTop_ + rowsH + 1.0f, false);
    }

    if (queueH > 0.0f) {
        static const char* const kRanks[5] = { "Next in queue", "2nd in queue", "3rd in queue", "4th in queue", "5th in queue" };
        for (size_t i = 0; i < t.queue.size(); ++i) {
            if (!t.queue[i].no) t.queue[i].no = ++askCards_;
            const std::string soft = "q" + std::to_string(t.queue[i].no);
            const float cardTop = rise(soft, cy);
            const UiRect card = { across.left, cardTop, across.right, cardTop + qCardH };
            t.queue[i].from = ui::Point{ card.left + 12.0f, card.top + 7.0f };
            std::string preview = t.queue[i].question;
            std::replace(preview.begin(), preview.end(), '\n', ' ');
            // One line, ending in three dots. Only these words and what is worked out here go into the drawing: the talk
            // holds its pictures, and a copy of it in every frame for every card is slow
            const float room = card.width() - 24.0f;
            const bool cutShort = preview.size() > 600;   // more than a line ever holds
            const auto clip = [&preview](size_t n) {
                if (n >= preview.size()) return;
                while (n > 0 && (static_cast<unsigned char>(preview[n]) & 0xC0) == 0x80) --n;
                preview.resize(n);
            };
            clip(600);
            const float wide = canvas_->measureTextWidth(preview, ui::FontRole::Body);
            if (cutShort || wide > room) {
                if (wide > room) clip(static_cast<size_t>(static_cast<float>(preview.size()) * std::min(1.0f, 1.2f * room / wide)) + 1);
                while (!preview.empty() && canvas_->measureTextWidth(preview + "\xE2\x80\xA6", ui::FontRole::Body) > room) textinput::popLastCodePoint(preview);
                preview += "\xE2\x80\xA6";
            }
            const AskQueued& q = t.queue[i];
            // Which picture of the other screen goes with it, as sendQueuedItem will choose
            std::string goes;
            if (key != kHelpTalk && q.screenOn) {
                const char* const covered = "The picture with your hidden parts goes along";
                if (!q.shot.pic.png.empty()) goes = q.shot.black ? "" : q.shot.hidden.empty() ? "The picture you chose goes along" : covered;
                else if (!t.shot.hidden.empty() && !t.shot.pic.png.empty()) goes = covered;
                else if (askHasFrame()) goes = "A new picture of " + askName() + "'s screen goes along";
            }
            const size_t with = q.own.size();
            // Only on the picture it was marked on
            const bool spot = !goes.empty() && q.mark && !q.shot.pic.png.empty() && !spotHidden(q.mark->box, q.shot.hidden);
            if (spot) goes += ", with your marked spot";
            askSoft(soft, [=, this]() {
            fillRoundRect(card, 10.0f, COL_BG_CARD);
            strokeRoundRect(card, 10.0f, COL_BORDER, 1.0f);
            canvas_->pushClip({ card.left + 12.0f, card.top + 6.0f, card.right - 12.0f, card.top + 28.0f });
            drawText(preview, { card.left + 12.0f, card.top + 6.0f, card.right - 12.0f, card.top + 28.0f }, ui::FontRole::Body, COL_TEXT_PRIMARY);
            canvas_->popClip();

            const float rowTop = card.bottom - 28.0f, rowBot = card.bottom - 5.0f;
            const ui::Color rankCol = i == 0 ? COL_TEXT_ACCENT : COL_TEXT_MUTED;
            // Small three-bar queue icon
            const float ix = card.left + 12.0f, iy = (rowTop + rowBot) * 0.5f;
            canvas_->drawLine(ix, iy - 3.5f, ix + 9.0f, iy - 3.5f, rankCol, 1.4f);
            canvas_->drawLine(ix, iy, ix + 9.0f, iy, rankCol, 1.4f);
            canvas_->drawLine(ix, iy + 3.5f, ix + 6.0f, iy + 3.5f, rankCol, 1.4f);

            const std::string idx = std::to_string(i);
            std::string rank = kRanks[std::min<size_t>(i, 4)];
            const std::string shortRank = i == 0 ? "Next" : rank.substr(0, 3);
            if (with > 0) rank = shortRank + ", " + std::to_string(with) + (with == 1 ? " file" : " files");
            const float textL = ix + 13.0f, signW = goes.empty() ? 0.0f : 18.0f;
            float nowW = std::ceil(canvas_->measureTextWidth("Send now", ui::FontRole::Small)) + 16.0f;
            float remW = std::ceil(canvas_->measureTextWidth("Remove", ui::FontRole::Small)) + 10.0f;
            float editW = std::ceil(canvas_->measureTextWidth("Edit", ui::FontRole::Small)) + 10.0f;
            // Where the words would be cut beside the sign, the buttons give up some side room
            if (card.right - 18.0f - nowW - remW - editW - signW - textL < canvas_->measureTextWidth(rank, ui::FontRole::Small)) { nowW -= 4.0f; remW -= 4.0f; editW -= 4.0f; }
            const UiRect nowR = { card.right - 8.0f - nowW, rowTop, card.right - 8.0f, rowBot };
            const UiRect remR = { nowR.left - 4.0f - remW, rowTop, nowR.left - 4.0f, rowBot };
            const UiRect editR = { remR.left - 2.0f - editW, rowTop, remR.left - 2.0f, rowBot };
            const float room = std::max(textL + 1.0f, editR.left - 4.0f - signW);
            if (with == 0 && canvas_->measureTextWidth(rank, ui::FontRole::Small) > room - textL) rank = shortRank;   // whole words, also beside the sign
            canvas_->pushClip({ textL, rowTop, room, rowBot });
            drawText(rank, { textL, rowTop, room, rowBot }, ui::FontRole::Small, rankCol);
            canvas_->popClip();
            if (!goes.empty()) {
                const float at = std::min(textL + std::ceil(canvas_->measureTextWidth(rank, ui::FontRole::Small)) + 4.0f, room + 2.0f);
                const UiRect sign = { at, rowTop, at + 16.0f, rowBot };
                drawIcon(UiIcon::Monitor, sign.centerX(), sign.centerY(), rankCol, 0.72f);
                if (spot) strokeRoundRect({ sign.centerX() - 1.0f, sign.centerY() - 2.0f, sign.centerX() + 5.0f, sign.centerY() + 3.0f }, 1.0f, COL_PRIMARY_ACCENT, 1.5f);
                clickRegions_.push_back({ sign, "queue_screen_" + idx, []() {}, false });
                activeTooltips_.push_back({ sign, goes, "queue_screen_" + idx });
            }

            drawButton("queue_edit_" + idx, editR, "Edit", { 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 6.0f,
                       [this, key, i]() { editQueuedItem(key, i); }, ui::FontRole::Small);
            drawButton("queue_remove_" + idx, remR, "Remove", { 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 6.0f,
                       [this, key, i]() {
                           AskTalk& talk = askTalk(key);
                           if (i < talk.queue.size()) talk.queue.erase(talk.queue.begin() + static_cast<std::ptrdiff_t>(i));
                           talk.queueFull = false;
                           shell_->invalidate();
                       }, ui::FontRole::Small);
            drawButton("queue_now_" + idx, nowR, "Send now", withAlpha(COL_PRIMARY_ACCENT, 0.10f), withAlpha(COL_PRIMARY_ACCENT, 0.18f), COL_TEXT_ACCENT, 6.0f,
                       [this, key, i]() { sendNowFromQueue(key, i); }, ui::FontRole::Small);
            strokeRoundRect(getWidgetAnimRect("queue_now_" + idx, nowR), 6.0f, COL_PRIMARY_ACCENT, 1.0f);
            });
            cy += qCardH + qGap;
        }
        cy += 4.0f;
    }
    for (const auto& [s, c] : hints) {
        const float h = high(s);
        const UiRect r = { x, rise("h:" + s, cy), rx, 0.0f };
        askSoft("h:" + s, [this, text = s, colour = c, at = UiRect{ r.left, r.top, r.right, r.top + h + 2.0f }]() {
            drawText(text, at, ui::FontRole::Tooltip, colour, ui::HAlign::Leading, ui::VAlign::Top);
        });
        cy += h + 5.0f;
    }
    if (renew) drawButton("ask_new_picture", { x, cy, x + 104.0f, cy + 26.0f }, "New picture", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f,
                          [this, what = t.shot.what, part = t.shot.part]() {
                              AskTalk* talk = sessionTalk();
                              if (!talk || talk->shot.hidden.empty()) return takeAskPicture(what, part);
                              openAskPicture();   // it asks first, there
                              talk->picNewConfirm = true;
                          }, ui::FontRole::Small);

    const bool focused = focusedField_ == FocusedField::AiQuestion || focusedField_ == FocusedField::AiMessage;
    if (focused) fillRoundRect(box.inflate(3.0f, 3.0f), 17.0f, withAlpha(COL_PRIMARY_ACCENT, 0.22f));
    fillRoundRect(box, 14.0f, COL_BG_INPUT_FOCUS);
    strokeRoundRect(box, 14.0f, focused ? COL_BORDER_FOCUS : COL_BORDER_ALT, 1.0f);
    const bool sizing = boxNow != boxH;
    const size_t boxRegions = clickRegions_.size();
    if (sizing) canvas_->pushClip(box);
    float y = box.bottom - boxH + 4.0f;
    if (chipH > 0.0f) {
        // A part, a marked spot and hidden parts go exactly as they are shown; else a new picture goes, so the screen as it is now
        const bool asItIs = t.picViewOpen || !t.shot.hidden.empty() || t.shot.mark || t.shot.what == AskWhat::Part;
        const AskShot* shot = making || asItIs ? nullptr : askLiveShot(key);
        if (!shot) shot = !t.shot.small.empty() ? &t.shot : (!t.lastShot.small.empty() && t.shot.what != AskWhat::Part ? &t.lastShot : &t.shot);
        const ui::ImageId* small = making ? nullptr : askSmall(*shot);
        if (small) {
            const uint8_t* p = &shot->small[(static_cast<size_t>(shot->smallH / 2) * shot->smallW + shot->smallW / 2) * 4];
            askChipPixel_ = uint32_t{ p[2] } << 16 | uint32_t{ p[1] } << 8 | p[0];
        }
        const float iconW = 28.0f, iconH = 18.0f;
        const float s = small ? std::min(44.0f / static_cast<float>(shot->smallW), 26.0f / static_cast<float>(shot->smallH)) : 0.0f;
        const float iw = small ? static_cast<float>(shot->smallW) * s : iconW, ih = small ? static_cast<float>(shot->smallH) * s : iconH;
        const float left = box.left + 14.0f, tx = left + (making ? 10.0f : iw + 12.0f), full = box.right - 8.0f - (making ? 10.0f : 30.0f) - tx;
        const bool spot = !making && shot == &t.shot && t.shot.mark && !spotHidden(t.shot.mark->box, t.shot.hidden);
        const std::string before = t.shot.what == AskWhat::Part ? "Part of " : "", after = spot ? "'s screen, spot marked" : "'s screen";
        std::string name = making ? "Taking the picture\xE2\x80\xA6" : before + askName() + after;
        // The words about the spot stay whole: in a narrow panel the computer's name gives way
        const auto tooWide = [&](const std::string& words) { return canvas_->measureTextWidth(words, ui::FontRole::Small) + 4.0f > full; };
        if (spot && tooWide(name)) {
            std::string who = askName();
            while (!who.empty() && tooWide(before + who + "\xE2\x80\xA6" + after)) textinput::popLastCodePoint(who);
            name = before + who + "\xE2\x80\xA6" + after;
        }
        const float tw = std::min(full, std::ceil(canvas_->measureTextWidth(name, ui::FontRole::Small)) + 4.0f);
        const UiRect chip = { left, y + 4.0f, tx + tw + (making ? 10.0f : 30.0f), y + 38.0f };
        const UiRect mini = { left + 6.0f, chip.centerY() - iconH * 0.5f, left + 6.0f + iconW, chip.centerY() + iconH * 0.5f };
        const UiRect thumb = small ? UiRect{ left + 5.0f, chip.centerY() - ih * 0.5f, left + 5.0f + iw, chip.centerY() + ih * 0.5f } : mini;
        const float here = askSoft("chip", [this, chip]() {
            fillRoundRect(chip, 8.0f, COL_BG_SUBTLE);
            strokeRoundRect(chip, 8.0f, COL_BORDER, 1.0f);
        });
        if (!making) {
            askThumb_ = thumb;
            drawButton("ask_open_picture", { chip.left, chip.top, chip.right - 28.0f, chip.bottom }, "", { 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 8.0f,
                       [this]() { openAskPicture(); });
            std::string tip;
            if (spot) tip = t.shot.mark->note.empty() ? "Your marked spot goes with the question" : "Your spot: \"" + t.shot.mark->note + "\"";
            else if (t.shot.hidden.empty() && t.shot.what != AskWhat::Part && !t.shot.mark) tip = "A new picture of this screen goes with each question";
            if (!tip.empty()) activeTooltips_.push_back({ { chip.left, chip.top, chip.right - 28.0f, chip.bottom }, tip, "ask_open_picture" });
        }
        if (small) canvas_->drawImage(*small, thumb, here);
        if (small && spot) drawFaded(here, true, [&]() { drawAskSpot(thumb, t.shot); });
        askSoft("chip_name", [=, this, pictured = small != nullptr]() {
            if (!pictured && !making) {
                fillRoundRect(mini, 3.0f, COL_BG_MAIN);
                strokeRoundRect(mini, 3.0f, COL_BORDER_ALT, 1.0f);
                drawIcon(UiIcon::Monitor, mini.centerX(), mini.centerY(), COL_TEXT_SECONDARY, 0.72f);
            }
            canvas_->pushClip({ tx, chip.top, tx + tw, chip.bottom });
            drawText(name, { tx, chip.top, tx + tw, chip.bottom }, ui::FontRole::Small, COL_TEXT_SECONDARY);
            canvas_->popClip();
        });
        if (!making) drawButton("ask_drop_picture", { chip.right - 28.0f, chip.top + 4.0f, chip.right - 4.0f, chip.bottom - 4.0f }, "\xC3\x97", { 0, 0, 0, 0 }, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 7.0f, [this]() { askTextOnly(); });
        y += chipH;
    }
    if (ownH > 0.0f) {
        t.ownArea = { box.left, y, box.right, y + ownH };
        const std::vector<bool> cut = onlyBeginning(t.own);
        for (size_t i = 0; i < t.own.size() && i < spots.size(); ++i) {
            const AskOwnPic& o = t.own[i];
            const std::string id = "ask_drop_own_" + std::to_string(i), soft = "own" + std::to_string(o.no);
            const std::function<void()> drop = [this, key, no = o.no]() {
                AskTalk& talk = askTalk(key);
                std::erase_if(talk.own, [&](const AskOwnPic& p) { return p.no == no; });
                talk.ownSay.clear();
                shell_->invalidate();
            };
            const int line = spots[i].row - t.ownTop;
            if (line < 0 || line >= t.ownShown) {
                askSoft(soft, [] {});   // kept while scrolled away, and no ghost if it goes from there
                clickRegions_.push_back({ { -1.0e4f, y, -1.0e4f, y + 1.0f }, id, drop, false });   // for Tab, which brings it into view
                continue;
            }
            const float left = box.left + 14.0f + spots[i].x, top = y + 6.0f + 56.0f * static_cast<float>(line);
            const float at = box.left + askEase(soft + "x", left - box.left, left - box.left, theme::motion::scroll.omega, 0.5f);   // closes the gap
            const UiRect r = { at, top, at + spots[i].w, top + 48.0f };
            const float here = askSoft(soft, [this, r]() { fillRoundRect(r, 8.0f, COL_BG_SUBTLE); });
            const ui::ImageId* img = o.picture() && !o.reading ? askSmallOwn(o) : nullptr;
            if (img) {
                const float s = std::min((r.width() - 4.0f) / static_cast<float>(o.smallW), (r.height() - 4.0f) / static_cast<float>(o.smallH));
                const float iw = static_cast<float>(o.smallW) * s, ih = static_cast<float>(o.smallH) * s;
                canvas_->drawImage(*img, { r.centerX() - iw * 0.5f, r.centerY() - ih * 0.5f, r.centerX() + iw * 0.5f, r.centerY() + ih * 0.5f }, here);
            }
            drawFaded(here, true, [&]() {
                if (!o.picture()) {
                    drawAskFile(o, r, cut[i], true, true);
                } else {
                    if (o.reading) drawText("Reading", r, ui::FontRole::Tooltip, COL_TEXT_SECONDARY, ui::HAlign::Center, ui::VAlign::Center);
                    strokeRoundRect(r, 8.0f, COL_BORDER, 1.0f);
                }
            });
            const UiRect xBtn = { r.right - 18.0f, r.top - 4.0f, r.right + 2.0f, r.top + 16.0f };
            drawButton(id, xBtn, "\xC3\x97", COL_BG_CARD, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 9.0f, drop, ui::FontRole::Small);
            strokeRoundRect(xBtn, 9.0f, COL_BORDER, 1.0f);
        }
        if (t.ownRows > t.ownShown) {
            const float full = ownH - 8.0f, h = full * static_cast<float>(t.ownShown) / static_cast<float>(t.ownRows), from = y + 6.0f + full * static_cast<float>(t.ownTop) / static_cast<float>(t.ownRows);
            fillRoundRect({ box.right - 5.0f, from, box.right - 2.0f, from + h }, 1.5f, withAlpha(COL_TEXT_MUTED, 0.45f));
        }
        y += ownH;
    }
    if (messageH > 0.0f) {
        drawAskBox("field_ask_message", FocusedField::AiMessage, { box.left + 8.0f, y + 4.0f, box.right - 8.0f, y + messageH }, t.message, "The message from that PC, pasted here");
        y += messageH;
    }
    askWordsAt_ = { box.left + 14.0f, y + 8.0f };
    drawAskBox("field_ask_question", FocusedField::AiQuestion, { box.left + 2.0f, y, box.right - 2.0f, y + questionH }, t.question, t.turns.empty() ? "Ask anything" : "Reply", true);

    const UiRect go = { box.right - 40.0f, box.bottom - 40.0f, box.right - 8.0f, box.bottom - 8.0f }, plus = { box.left + 8.0f, go.top, box.left + 40.0f, go.bottom };
    const ui::Color none{ 0, 0, 0, 0 };
    drawButton("ask_plus", plus, "", none, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 8.0f, [this, plus]() { openAskMenu(AskMenu::Plus, plus); });
    drawIcon(UiIcon::Plus, plus.centerX(), plus.centerY(), COL_TEXT_SECONDARY);
    activeTooltips_.push_back({ plus, "Add something", "ask_plus" });
    const std::string chosenId = ai_->choice().*askModelField();
    std::string model = chosenId;
    const std::vector<ai::AiModel> models = ai_->models();
    const ai::AiModel* activeModel = nullptr;
    if (chosenId.empty() && !models.empty()) activeModel = &models.front();
    for (const ai::AiModel& m : models) if (m.id == chosenId) activeModel = &m;
    if (activeModel) {
        model = activeModel->name;
        if (!activeModel->efforts.empty()) {
            const auto above = std::upper_bound(activeModel->efforts.begin(), activeModel->efforts.end(), ai_->choice().effort);
            const ai::Effort eff = above == activeModel->efforts.begin() ? activeModel->efforts.front() : *std::prev(above);
            const char* word = eff == ai::Effort::Low ? "Low" : eff == ai::Effort::Medium ? "Medium" : eff == ai::Effort::High ? "High"
                             : eff == ai::Effort::XHigh ? "Extra high" : eff == ai::Effort::Max ? "Max" : "";
            if (*word) model += std::string(", ") + word;
        }
    }
    if (model.empty()) model = "Model";
    const bool mic = shell_->has(ui::Capability::Dictation);
    const UiRect micR = { go.left - 34.0f, go.top, go.left - 4.0f, go.bottom };
    const auto planUsage = ai_ ? ai_->planUsage() : std::optional<ai::AiPlanUsage>{};
    const bool hasPlan = planUsage && !planUsage->limits.empty();
    planRingRect_ = {};
    planBoxTop_ = box.top;
    askSendRect_ = go;
    askMicRect_ = micR;
    if (hasPlan) {
        const ai::AiPlanUsage::Limit* worst = &planUsage->limits.front();
        for (const auto& lim : planUsage->limits) if (lim.percent > worst->percent) worst = &lim;
        const float ringRight = mic ? micR.left : go.left - 4.0f;
        const UiRect ringR = { ringRight - 30.0f, go.top, ringRight, go.bottom };
        planRingRect_ = ringR;
        const float pct = std::clamp(worst->percent, 0.0f, 100.0f);
        const ui::Color arcCol = pct >= 80.0f ? COL_DANGER_TEXT : COL_PRIMARY_ACCENT;
        drawButton("ask_plan_ring", ringR, "", none, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 8.0f, [this]() {
            if (planCardOpen_) {
                planCardOpen_ = false;
                planCardDismissedHover_ = true;
            } else {
                planCardOpen_ = true;
                planCardDismissedHover_ = false;
            }
            askMenuOpen_ = false;
            shell_->invalidate();
        });
        drawProgressRing(ringR.centerX(), ringR.centerY(), 7.5f, 2.2f, pct, arcCol);
        const std::string tip = "Claude plan: " + std::to_string(static_cast<int>(std::lround(pct))) + "% used (" + worst->name + ")";
        activeTooltips_.push_back({ ringR, tip, "ask_plan_ring" });
    }
    const float modelRight = hasPlan ? planRingRect_.left - 2.0f : mic ? micR.left - 2.0f : go.left - 6.0f;
    const float modelW = std::min(std::ceil(canvas_->measureTextWidth(model, ui::FontRole::Small)) + 20.0f, std::max(24.0f, modelRight - plus.right - 6.0f));
    const UiRect mr = { modelRight - modelW, go.top, modelRight, go.bottom };
    drawButton("ask_model", mr, "", none, COL_SEC_BTN_HV, COL_TEXT_MUTED, 8.0f, [this, mr]() { openAskMenu(AskMenu::Model, mr); });
    if (canvas_->measureTextWidth(model, ui::FontRole::Small) > mr.width() - 16.0f) {
        while (!model.empty() && canvas_->measureTextWidth(model + "\xE2\x80\xA6", ui::FontRole::Small) > mr.width() - 16.0f) textinput::popLastCodePoint(model);
        model += "\xE2\x80\xA6";
    }
    canvas_->pushClip({ mr.left + 8.0f, mr.top, mr.right - 6.0f, mr.bottom });
    drawText(model, { mr.left + 10.0f, mr.top, mr.right, mr.bottom }, ui::FontRole::Small, COL_TEXT_MUTED);
    canvas_->popClip();
    if (mic) {   // after the model, so Tab takes them in the order they stand
        drawButton("ask_mic", micR, "", none, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 8.0f, [this]() { speakIntoBox(); });
        drawIcon(UiIcon::Mic, micR.centerX(), micR.centerY(), COL_TEXT_SECONDARY);
        activeTooltips_.push_back({ micR, "Speak", "ask_mic" });
    }
    const auto arrow = [&](ui::Color c) {
        canvas_->drawLine(go.centerX(), go.centerY() - 6.0f, go.centerX(), go.centerY() + 6.0f, c, 1.7f);
        canvas_->drawLine(go.centerX(), go.centerY() - 6.0f, go.centerX() - 5.0f, go.centerY() - 1.0f, c, 1.7f);
        canvas_->drawLine(go.centerX(), go.centerY() - 6.0f, go.centerX() + 5.0f, go.centerY() - 1.0f, c, 1.7f);
    };
    const auto square = [&]() { fillRoundRect({ go.centerX() - 5.0f, go.centerY() - 5.0f, go.centerX() + 5.0f, go.centerY() + 5.0f }, 2.0f, COL_TEXT_ON_ACCENT); };
    const float stops = std::clamp(askEase("stop", showStop ? 1.0f : 0.0f, showStop ? 1.0f : 0.0f, theme::motion::menu.omega), 0.0f, 1.0f);
    if (showStop) {
        drawButton("ask_stop", go, "", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 9.0f, [this, key]() {
            const AskTalk& talk = askTalk(key);
            if (talk.pendingSend || shell_->nowMs() - talk.sentMs >= 500) stopAsk(key);   // not the second half of a double click on Send
        });
        square();
        activeTooltips_.push_back({ go, "Stop", "ask_stop" });
    } else {
        drawButton("ask_send", go, "", canSend ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, canSend ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_BG, COL_TEXT_ON_ACCENT, 9.0f, [this, key]() { sendTyped(key); });
        arrow(canSend ? COL_TEXT_ON_ACCENT : COL_TEXT_MUTED);
        activeTooltips_.push_back({ go, ownReading ? "Still reading a file" : "Send", "ask_send" });
    }
    if (const float other = showStop ? 1.0f - stops : stops; other > 0.004f) {   // the one that goes, over the one that comes
        canvas_->pushOpacity(other);
        fillRoundRect(go, 9.0f, COL_PRIMARY_ACCENT);
        if (showStop) arrow(COL_TEXT_ON_ACCENT); else square();
        canvas_->popOpacity();
    }
    if (sizing) {
        canvas_->popClip();
        for (size_t i = boxRegions; i < clickRegions_.size(); ++i) clickRegions_[i].rect.top = std::max(clickRegions_[i].rect.top, box.top);
    }
    drawSoftGone();
    // Back into the small picture it came from, if that is still this one
    if (!t.picViewOpen && picT > 0.004f && askLargeImage_.valid()) {
        if (askLargeNo_ == t.shot.no && !t.shot.large.empty()) drawAskPictureView(t, askPicArea_, picT, true);
        else if (askLeftTalk_ == t.number) {   // what was sent took the shot along: its picture alone goes back
            const auto to = [picT](float a, float b) { return a + (b - a) * picT; };
            canvas_->drawImage(askLargeImage_, { to(askThumb_.left, askLeftRect_.left), to(askThumb_.top, askLeftRect_.top), to(askThumb_.right, askLeftRect_.right), to(askThumb_.bottom, askLeftRect_.bottom) }, 1.0f);
            askLargeUsed_ = true;
        }
    }
    if (askOnTop_) askOnTop_();
}

// What the AI is told about this window: fixed words of ours only. Nothing that is written on the page can be in it.
std::string AppUi::askFacts() const {
    static const char* const settings[] = { "General", "Picture and sound", "Access", "Network", "Glide", ai::kDeskpal };
    static const char* const panels[] = { "Transfers", "Messages", "Terminal", "Task Manager", "Clipboard", "Sync", "Notes", "Explorer" };
    std::string out = "Open page: ";
    out += activeTab_ == ActiveTab::Dashboard ? "Home" : activeTab_ == ActiveTab::RemoteSession ? "Session" : activeTab_ == ActiveTab::Fleet ? "Group control"
         : std::string("Settings, ") + settings[static_cast<size_t>(settingsPage_)];
    if (showFileDrawer_) out += std::string("\nOpen panel: ") + panels[static_cast<size_t>(drawerTab_)];
    std::string here, all;
    for (const HelpPlace& p : helpPlaces()) {
        if (!offered(p)) continue;
        const bool seen = std::any_of(clickRegions_.begin(), clickRegions_.end(), [&](const ClickRegion& c) { return std::find(p.regions.begin(), p.regions.end(), c.id) != p.regions.end(); });
        if (seen) here += (here.empty() ? "" : "; ") + p.title;
        all += "\n[" + p.id + "] " + p.title + ". " + p.how;
    }
    return out + "\nOn it now: " + here + "\nWhen a place below helps, write its name with the brackets, exactly as it stands. CppDesk puts a button there.\nPlaces:" + all;
}

// ---- The reminder at the button

void AppUi::openSendCard(bool speech, uint32_t key, std::function<void()> go) {
    if (sendCard_ && !sendCard_->closing && sendCard_->speech == speech) return;   // it stands there already
    sendCard_ = SendCard{ speech, key, askTalk(key).number, ai_->maker(), ai_->way(), std::move(go) };
    askMenuOpen_ = false;
    planCardOpen_ = false;
    shell_->invalidate();
}

bool AppUi::sendCardFits() {
    const SendCard& c = *sendCard_;
    return panelOpen_ && ai_ && !askLocked() && !someoneOnThisDesk() && !askOver() && !anyModalActive() && c.key == panelKey() &&
           c.talk == askTalk(c.key).number && !askTalk(c.key).noteOpen && c.maker == ai_->maker() && c.way == ai_->way();
}

void AppUi::agreeSendCard() {
    if (!sendCard_ || sendCard_->closing) return;
    if (!sendCardFits()) {
        sendCard_.reset();
        return;
    }
    const auto go = sendCard_->go;
    const bool speech = sendCard_->speech;
    sendCard_->closing = true;
    changeSettings([speech](AppSettings& s) { (speech ? s.aiSpeechNoteSeen : s.aiNoteSeen) = true; });
    focusPanel();
    go();
}

// Send or Enter once more agrees too, but never as the second half of a double click: the card has to have stood there
bool AppUi::sendCardPressed() {
    if (!sendCard_ || sendCard_->closing || sendCard_->speech) return false;
    if (!sendCardFits()) {
        sendCard_.reset();
        return false;
    }
    if (sendCard_->t >= 1.0f && shell_->nowMs() - sendCard_->wholeMs >= 800) agreeSendCard();
    shell_->invalidate();
    return true;
}

void AppUi::drawSendCard(const UiRect& panel) {
    if (!sendCard_) return;
    if (!sendCardFits()) {
        sendCard_.reset();
        return;
    }
    SendCard& c = *sendCard_;
    if (c.closing) {
        c.t -= lastDt_ / 0.12f;
        if (c.t <= 0.0f) {
            sendCard_.reset();
            return;
        }
        inlineAnimActive_ = true;
    } else if (c.t < 1.0f) {
        c.t = std::min(1.0f, c.t + lastDt_ / 0.18f);
        if (c.t >= 1.0f) c.wholeMs = shell_->nowMs();
        inlineAnimActive_ = true;
    }
    const UiRect at = c.speech ? askMicRect_ : askSendRect_;

    std::vector<std::pair<std::string, ui::Color>> lines;
    if (c.speech) {
        lines.push_back({ "Windows turns your speech into text. For that it may send the sound to Microsoft.", COL_TEXT_PRIMARY });
    } else {
        const bool openAi = c.maker == ai::Maker::OpenAI;
        if (c.way == ai::Way::Key) {
            lines.push_back({ openAi ? "Your question, files and pictures go to OpenAI with your key." : "Your question, files and pictures go to Anthropic with your key.", COL_TEXT_PRIMARY });
            lines.push_back({ openAi ? "Not used for training by default. OpenAI may keep them up to 30 days to check for abuse."
                                     : "Not used for training by default. Usually deleted within 30 days, longer if flagged.", COL_TEXT_SECONDARY });
        } else {
            lines.push_back({ openAi ? "Your question, files and pictures go to OpenAI under your ChatGPT plan." : "Your question, files and pictures go to Anthropic through your own Claude Code.", COL_TEXT_PRIMARY });
            lines.push_back({ openAi ? "They may be used for training unless you turn that off in ChatGPT, and they count against your plan."
                                     : "On a personal plan your Claude setting decides if they may be used for training and kept up to 5 years.", COL_TEXT_SECONDARY });
        }
        lines.push_back({ "In a session, a picture of the other screen goes along. Ask that person first.", COL_TEXT_SECONDARY });
    }

    constexpr float kPad = 16.0f;
    const float w = std::min(300.0f, at.right - panel.left - 14.0f), wide = w - 2.0f * kPad;
    const auto font = [](size_t line) { return line == 0 ? ui::FontRole::Chat : ui::FontRole::Tooltip; };   // both wrap
    std::vector<float> highs;
    float words = 0.0f;
    for (size_t i = 0; i < lines.size(); ++i) {
        highs.push_back(std::ceil(canvas_->measureTextBlock(lines[i].first, font(i), wide).y));
        words += highs.back();
    }
    const float bottom = planBoxTop_ - 8.0f, count = static_cast<float>(lines.size());
    // Closer together where the window is low: the words must not run under the buttons
    const bool tight = kPad + 20.0f + words + 8.0f * count + 14.0f + 32.0f + 12.0f > bottom - panelTop() - 4.0f;
    const float pad = tight ? 10.0f : kPad, gap = tight ? 4.0f : 8.0f, under = tight ? 10.0f : 12.0f;
    const float h = pad + 20.0f + words + gap * count + (tight ? 6.0f : 14.0f) + 32.0f + under;
    const UiRect card = { at.right - w, std::max(panelTop() + 4.0f, bottom - h), at.right, bottom };

    const size_t regions = clickRegions_.size();
    const auto send = std::find_if(clickRegions_.begin(), clickRegions_.end(), [](const ClickRegion& r) { return r.id == "ask_send"; });
    const std::optional<ClickRegion> again = !c.speech && send != clickRegions_.end() ? std::optional<ClickRegion>(*send) : std::nullopt;
    activeTooltips_.clear();
    clickRegions_.push_back({ { 0.0f, 0.0f, frameWidth_, frameHeight_ }, "ask_card_scrim", [this]() {
        if (sendCard_) sendCard_->closing = true;
        shell_->invalidate();
    }, false });
    clickRegions_.push_back({ card, "ask_card", []() {}, false });
    if (again) clickRegions_.push_back(*again);   // Send stays pressable

    // It grows out of its button and goes back into it
    const float rest = 1.0f - c.t, e = 1.0f - rest * rest * rest, size = reduceMotionActive() ? 1.0f : 0.95f + 0.05f * e;
    const ui::Transform2D before = canvas_->transform();
    if (size < 1.0f) canvas_->setTransform(ui::Transform2D::scale(size, size, at.centerX(), at.centerY()) * before);
    canvas_->pushOpacity(e);
    drawCardShadow(card, 10.0f, 1.0f);
    fillRoundRect(card, 10.0f, COL_BG_CARD);
    strokeRoundRect(card, 10.0f, COL_BORDER, 1.0f);
    ui::Path tail;
    tail.moveTo(at.centerX() - 6.0f, card.bottom - 1.0f);
    tail.lineTo(at.centerX(), card.bottom + 6.0f);
    tail.lineTo(at.centerX() + 6.0f, card.bottom - 1.0f);
    canvas_->fillPath(tail, COL_BG_CARD);
    canvas_->strokePath(tail, COL_BORDER, 1.0f);

    float y = card.top + pad;
    drawText("Good to know", { card.left + kPad, y, card.right - kPad, y + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
    y += 20.0f;
    for (size_t i = 0; i < lines.size(); ++i) {
        y += gap;
        drawText(lines[i].first, { card.left + kPad, y, card.right - kPad, y + highs[i] + 2.0f }, font(i), lines[i].second, ui::HAlign::Leading, ui::VAlign::Top);
        y += highs[i];
    }

    const std::string yes = c.speech ? "Got it, speak" : "Got it, send";
    const float yesW = std::ceil(canvas_->measureTextWidth(yes, ui::FontRole::Small)) + 26.0f, noW = std::ceil(canvas_->measureTextWidth("Not now", ui::FontRole::Small)) + 20.0f;
    const UiRect ok = { card.right - 12.0f - yesW, card.bottom - under - 32.0f, card.right - 12.0f, card.bottom - under };
    const UiRect no = { ok.left - 6.0f - noW, ok.top, ok.left - 6.0f, ok.bottom };
    drawButton(c.speech ? "ask_speech_later" : "ask_later", no, "Not now", withAlpha(COL_SEC_BTN_HV, 0.0f), COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
        if (sendCard_) sendCard_->closing = true;
        focusPanel();
    }, ui::FontRole::Small);
    drawButton(c.speech ? "ask_speech_go" : "ask_ok", ok, yes, COL_TEXT_PRIMARY, withAlpha(COL_TEXT_PRIMARY, 0.86f), COL_BG_CARD, 8.0f, [this]() { agreeSendCard(); }, ui::FontRole::Small);
    canvas_->popOpacity();
    if (size < 1.0f) canvas_->setTransform(before);
    if (c.closing) clickRegions_.resize(regions);   // what is leaving takes no press
}

// ---- Pictures of the states

void AppUi::applyAskSnapshot(const std::string& name) {
    if (name.starts_with("deskpal_")) {
        const bool home = name == "deskpal_home" || name == "deskpal_home_ready" || name == "deskpal_hidden_side" ||
                          name == "deskpal_locked" || name == "deskpal_own_pictures" || name.starts_with("deskpal_files");
        applySnapshotState(home ? "home_desks" : name == "deskpal_fullscreen" ? "session_fullscreen" : "session_view");
        if (name == "deskpal_hidden_side") {
            AppSettings s = identity_.settings();
            s.sidebarCollapsed = true;
            identity_.updateSettings(s);
        } else if (name == "deskpal_locked") {
            HostSessionStatus viewer;
            viewer.active = true;
            viewer.viewerDeskId = 123456789;
            viewer.viewerHostname = "Office";
            viewer.viewerIp = "192.168.1.20";
            snapshotHostStatus_ = viewer;
        }
        auto service = std::make_unique<SnapshotAi>();
        service->usable = name != "deskpal_home";
        service->moreModels = name == "deskpal_menu_model";
        if (name == "deskpal_plan_45" || name == "deskpal_plan_92") {
            service->codeOffered = true;
            service->codeOn = true;
            const std::time_t nowTt = std::time(nullptr);
            std::tm localNow{};
#if defined(_WIN32)
            localtime_s(&localNow, &nowTt);
#else
            localtime_r(&nowTt, &localNow);
#endif
            std::tm todayEnd = localNow;
            todayEnd.tm_hour = 17; todayEnd.tm_min = 20; todayEnd.tm_sec = 0; todayEnd.tm_isdst = -1;
            std::tm nextTue = localNow;
            int daysTue = (2 - localNow.tm_wday + 7) % 7;
            if (daysTue == 0) daysTue = 7;
            nextTue.tm_mday += daysTue; nextTue.tm_hour = 9; nextTue.tm_min = 0; nextTue.tm_sec = 0; nextTue.tm_isdst = -1;
            const int64_t t5h = static_cast<int64_t>(std::mktime(&todayEnd));
            const int64_t tWeek = static_cast<int64_t>(std::mktime(&nextTue));
            if (name == "deskpal_plan_45") {
                service->planData = ai::AiPlanUsage{ { { "5 hours", 45.0f, t5h }, { "Week", 30.0f, tWeek } } };
            } else {
                service->planData = ai::AiPlanUsage{ { { "5 hours", 92.0f, t5h }, { "Week", 61.0f, tWeek } } };
            }
        }
        ai_ = std::move(service);
        panelOpen_ = true;
        panelT_ = 1.0f;
        focusedField_ = name == "deskpal_home" || name == "deskpal_locked" || name == "deskpal_one_ai" ? FocusedField::None : FocusedField::AiQuestion;
        if (name == "deskpal_plan_45" || name == "deskpal_plan_92") {
            planCardOpen_ = true;
            AskTalk& t = askTalk(sessionTabs_.activeTabId());
            t.turns.emplace_back();
            t.turns.back() = { "Why is the printer stuck?", "", "",
                               "The Print Spooler service is stopped. Choose Start the service.",
                               {}, 1920, 1080, std::nullopt, {}, false, 1 };
        } else if (name == "deskpal_width_320" || name == "deskpal_width_560") {
            const int w = name == "deskpal_width_320" ? 320 : 560;
            changeSettings([w](AppSettings& s) { s.deskpalPanelWidth = w; });
            AskTalk& t = askTalk(sessionTabs_.activeTabId());
            t.turns.emplace_back();
            t.turns.back() = { "Why is the printer stuck?", "", "",
                               "The Print Spooler service is stopped. Open Services and choose Start the service.",
                               {}, 1920, 1080, std::nullopt, {}, false, 1 };
        } else if (name == "deskpal_point") {
            AskTalk& t = askTalk(sessionTabs_.activeTabId());
            t.turns.emplace_back();
            t.turns.back() = { "Where do I start the Print Spooler?", "", "",
                               "Choose Start the service, then print again.",
                               {}, 1920, 1080, std::nullopt, {}, false, 1 };
            t.turns.back().point = AskPoint{ ai::AiPoint{ 460, 440, 260, 68, "Start the service" },
                                             { 460.0f / 1920.0f, 440.0f / 1080.0f, 720.0f / 1920.0f, 508.0f / 1080.0f },
                                             {}, false };
            t.shownPointTurn = 1;
            t.next = { "How do I stop it happening again?" };
        } else if (name == "deskpal_mark_spot") {
            snapshotPerFrame_ = [](AppUi& a) {
                if (AskTalk* s = a.sessionTalk(); s && !s->picViewOpen && a.frameBufferW_ > 0) {
                    a.openAskPicture();
                    s->picHideMode = false;
                    s->picMarkMode = true;
                    s->shot.mark = AskMark{ { 0.08f, 0.12f, 0.44f, 0.34f }, "What does this mean?" };
                    s->shot.hidden.push_back({ 0.42f, 0.50f, 0.78f, 0.78f });
                    a.rebuildAskShot(*s);
                }
            };
        } else if (name == "deskpal_spot_chip") {
            snapshotPerFrame_ = [](AppUi& a) {
                if (AskTalk* s = a.sessionTalk(); s && !s->shot.mark && a.frameBufferW_ > 0) {
                    a.openAskPicture();
                    s->shot.mark = AskMark{ { 0.08f, 0.12f, 0.44f, 0.34f }, "What does this mean?" };
                    s->picViewOpen = false;
                }
            };
        } else if (name == "deskpal_menu_maker" || name == "deskpal_menu_plus" || name == "deskpal_menu_model") {
            const AskMenu menu = name == "deskpal_menu_maker" ? AskMenu::Maker : name == "deskpal_menu_plus" ? AskMenu::Plus : AskMenu::Model;
            const std::string btn = menu == AskMenu::Maker ? "ask_menu" : menu == AskMenu::Plus ? "ask_plus" : "ask_model";
            snapshotPerFrame_ = [menu, btn](AppUi& a) {
                if (const auto r = a.regionRect(btn); r && !a.askMenuOpen_) a.openAskMenu(menu, *r);
                a.askMenuT_ = 1.0f;
                a.askMenuVel_ = 0.0f;
            };
        } else if (name == "deskpal_speak_note") {
            snapshotPerFrame_ = [](AppUi& a) {
                a.openSendCard(true, a.panelKey(), []() {});
                if (a.sendCard_) a.sendCard_->t = 1.0f;
            };
        } else if (name == "deskpal_speak_off") {
            askTalk(sessionTabs_.activeTabId()).speechSay = kSpeechOff;
        } else if (name == "deskpal_queue") {
            AskTalk& t = askTalk(sessionTabs_.activeTabId());
            t.turns.emplace_back();
            t.turns.back().question = "Why is this PC so slow?";
            t.turns.back().picW = 1920;
            t.turns.back().picH = 1080;
            t.turns.back().no = 1;
            t.running = true;
            t.queue.push_back({ "Is it safe to restart now?", "", "", false, false, true, {}, {} });
            t.queue.push_back({ "How long will the update take?", "", "", false, false, true, {}, {} });
        } else if (name == "deskpal_own_pictures" || name.starts_with("deskpal_files")) {
            AskTalk& t = askTalk(kHelpTalk);
            t.question = "What does the orange light on my router mean?";
            std::vector<uint8_t> px(160u * 120u * 4u, 255);
            for (int y = 0; y < 120; ++y) {
                for (int x = 0; x < 160; ++x) {
                    uint8_t* p = &px[(static_cast<size_t>(y) * 160 + x) * 4];
                    const bool led = std::abs(x - 80) < 12 && std::abs(y - 60) < 12;
                    p[0] = led ? 30 : 72; p[1] = led ? 110 : 68; p[2] = led ? 220 : 64; p[3] = 255;
                }
            }
            AskOwnPic ready;
            ready.no = ++askShots_;
            ready.pic = ai::makePicture(px.data(), 160, 120, { 0.0f, 0.0f, 1.0f, 1.0f }, 160);
            const ai::AiPicture sm = ai::makePicture(px.data(), 160, 120, { 0.0f, 0.0f, 1.0f, 1.0f }, kThumbSide, &ready.small);
            ready.smallW = sm.w;
            ready.smallH = sm.h;
            t.own.push_back(std::move(ready));
            const auto file = [this](ai::FileKind kind, const char* file, size_t size, bool cut = false) {
                AskOwnPic o;
                o.no = ++askShots_;
                o.file = { kind, file };
                o.size = size;
                o.cut = cut;
                return o;
            };
            AskOwnPic reading = name == "deskpal_own_pictures" ? AskOwnPic{} : file(ai::FileKind::Text, "video-driver.txt", 0);
            reading.no = ++askShots_;
            reading.reading = true;
            if (name == "deskpal_own_pictures") {
                t.own.push_back(std::move(reading));
                return;
            }
            t.own.push_back(file(ai::FileKind::Pdf, "router-manual.pdf", 1'200'000));
            t.own.push_back(file(ai::FileKind::Word, "Notes about the router for the whole office 2026.docx", 48'000));
            t.own.push_back(file(ai::FileKind::Excel, "Price list.xlsx", 9'300));
            t.own.push_back(file(ai::FileKind::PowerPoint, "Setup.pptx", 3'400'000));
            t.own.push_back(file(ai::FileKind::Text, "spooler.log", 640'000, true));
            if (name == "deskpal_files_sent") {
                t.turns.emplace_back();
                t.turns.back().question = std::exchange(t.question, {});
                t.turns.back().answer = "The orange light means that the router has no connection to the internet. Restart it once.";
                t.turns.back().own = std::exchange(t.own, {});
                t.turns.back().no = 1;
                return;
            }
            t.own.push_back(std::move(reading));
            t.ownSay = "setup.exe cannot be added. Pictures, PDF, Word, Excel, PowerPoint and text files work.";
            if (name == "deskpal_files_narrow") changeSettings([](AppSettings& s) { s.deskpalPanelWidth = 320; });
        } else if (name == "deskpal_large_view") {
            snapshotPerFrame_ = [](AppUi& a) {
                if (AskTalk* s = a.sessionTalk(); s && !s->picViewOpen && a.frameBufferW_ > 0) {
                    a.openAskPicture();
                    s->shot.hidden.push_back({ 0.35f, 0.35f, 0.72f, 0.68f });
                    a.rebuildAskShot(*s);
                }
            };
        } else if (name == "deskpal_next_questions") {
            AskTalk& t = askTalk(sessionTabs_.activeTabId());
            t.turns.emplace_back();
            t.turns.back() = { "The printer is dead. Is it because of this here?", "", "",
                               "Yes. The Print Spooler, where your mouse is, is not running. It sends documents to the printer.\n\nChoose Start the service, then print again.",
                               {}, 1920, 1080, std::nullopt, {}, false, 1 };
            t.next = { "How do I stop it happening again?", "It still does not print" };
        } else if (name == "deskpal_one_ai") {
            aiSwitchAsk_ = AiSwitchAsk{
                "CppDesk uses one AI at a time. When ChatGPT works, your Claude API key is removed from this PC. Your open chat goes to the new AI with your next question. Choose New chat first if you do not want that.",
                []() {}
            };
        }
        return;
    }
    const bool settings = name.starts_with("settings_");
    if (!name.starts_with("help_")) applySnapshotState(settings ? "settings_glide" : "session_view");   // it takes the last one's AI away
    auto service = std::make_unique<SnapshotAi>();
    service->plan = name.find("plan") != std::string::npos || name == "ask_sign_in";
    service->usable = name != "ask_sign_in";
    service->codeOffered = name.find("claude_code") != std::string::npos;
    service->codeOn = service->codeOffered && name != "settings_claude_code";
    ai_ = std::move(service);
    if (settings) {
        settingsPage_ = SettingsPage::AiHelper;
        settingsJump_ = "Do you have a Claude plan?";
        return;
    }
    const std::string question = "The printer does not print. What does this message mean?";
    const std::string answer = "The spooler, the Windows service that passes documents to the printer, has stopped. That is quite sure: the message names it.\n\n"
                               "Check without changing anything: open Services and look for \"Print Spooler\". It should say Running.\n\n"
                               "If it does not, choose Start there. This only starts the service again; documents that were waiting may print twice.";
    panelOpen_ = true;
    panelT_ = 1.0f;
    askPageSig_.clear();
    focusedField_ = FocusedField::AiQuestion;
    if (name.starts_with("help_")) {
        activeTab_ = ActiveTab::Dashboard;
        AskTalk& t = askTalk(kHelpTalk);
        t.turns.emplace_back();
        t.turns.back().question = "How do I get a file from the other computer?";
        t.turns.back().answer = "Connect to it first. Then open Files in the panel and choose Explorer, where both computers stand side by side: [browse]. "
                                "To send one the other way, drop it on the window. [send_file]";
        return;
    }
    AskTalk& t = askTalk(sessionTabs_.activeTabId());
    if (name == "ask_answer" || name == "ask_plan" || name == "ask_claude_code") {
        t.turns.emplace_back();
        t.turns.back() = { question, "", "", answer, {}, 912, 340, std::nullopt, {}, false, 1 };
        t.turns.back().shot.pic.png = { 0 };   // it goes along again
    } else if (name == "ask_error") {
        t.question = question;
        t.say = ai::failText(ai::AiFail::KeyWrong, ai::Maker::OpenAI);
        t.fix = AskFix::Settings;
    } else if (name == "ask_plan_limit" || name == "ask_sign_in") {
        t.question = question;
        t.say = ai::failText(name == "ask_sign_in" ? ai::AiFail::SignInAgain : ai::AiFail::PlanLimit, ai::Maker::OpenAI);
        t.fix = name == "ask_sign_in" ? AskFix::SignIn : AskFix::Usage;
        snapshotPerFrame_ = [](AppUi& a) {
            if (AskTalk* s = a.sessionTalk(); s && s->shot.no == 0 && a.frameBufferW_ > 0) a.takeAskPicture(AskWhat::Part, { 0.3f, 0.3f, 0.7f, 0.6f });
        };
    } else if (name == "ask_claude_code_again") {
        t.question = question;
        t.say = ai::sendAgainText("your Claude plan (pro), alex@example.com");
        t.sayPlain = true;
    } else if (name == "ask_notes") {
        t.question = question;
        snapshotPerFrame_ = [](AppUi& a) {
            if (AskTalk* s = a.sessionTalk(); s && s->shot.no == 0 && a.frameBufferW_ > 0) a.takeAskPicture(AskWhat::Screen, { 0.0f, 0.0f, 1.0f, 1.0f });
            a.openSendCard(false, a.panelKey(), []() {});
            if (a.sendCard_) a.sendCard_->t = 1.0f;
        };
    } else if (name == "ask_picture") {
        t.question = question;
        t.details = true;
        t.detailsText = "Windows 11 Pro. Memory: 11.2 of 15.8 GB used. Disk: 212 of 476 GB used. Running for 6 days.";
        snapshotPerFrame_ = [](AppUi& a) {
            if (AskTalk* s = a.sessionTalk(); s && s->shot.no == 0 && a.frameBufferW_ > 0) a.takeAskPicture(AskWhat::Part, { 0.3f, 0.3f, 0.7f, 0.6f });
        };
    }
}

} // namespace cppdesk
