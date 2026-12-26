// Ask AI: the page in a session's panel, choosing a part of the picture, and "Ask" in Help.

#include "app_ui.hpp"
#include "help_places.hpp"
#include "text_input.hpp"
#include "theme.hpp"
#include "vk_codes.hpp"
#include "../ai/picture.hpp"
#include "../core/profile.hpp"
#include "../core/secret_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <future>

namespace cppdesk {

namespace {

constexpr size_t kMaxAskTurns = 10;
const char* const kCheckLine = "AI answers can be wrong. Check before you act.";
const char* const kPictureLine = "Ask the person before you send it. Do not send health data or anything about children.";
const char* const kGuestLine = "Off while somebody is connected to this PC.";

const char* noteFor(ai::Maker maker, ai::Way way) {
    if (way == ai::Way::Key) {
        return maker == ai::Maker::OpenAI
            ? "Sent to OpenAI with your key. Not used for training by default. OpenAI may keep it up to 30 days to check for abuse."
            : "Sent to Anthropic with your key. Not used for training by default. Usually deleted within 30 days, longer if flagged.";
    }
    return maker == ai::Maker::OpenAI
        ? "Sent to OpenAI under your ChatGPT plan. It may be used for training unless you turn that off in ChatGPT, and it counts against your plan."
        : "Sent to Anthropic under your own Claude Code sign-in. On a personal plan your Claude setting decides if it may be used for training and kept up to 5 years.";
}

bool blank(const std::string& s) { return s.find_first_not_of(" \t\r\n") == std::string::npos; }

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

// The newest picture goes with every question after it, unless its question got no answer
bool goesAgain(const auto& turns) {
    return std::any_of(turns.begin(), turns.end(), [](const auto& a) { return !a.shot.pic.png.empty() && !a.answer.empty(); });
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
    std::vector<ai::AiModel> models() const override { return codeOn ? std::vector<ai::AiModel>{ { "sonnet", "Claude Sonnet" } } : std::vector<ai::AiModel>{}; }
    bool ask(ai::AiAsk) override { return false; }
    void stop(uint64_t) override {}
    void stopAll() override {}
    std::vector<ai::AiUpdate> takeUpdates() override { return {}; }
    ai::AiUsage usage() const override { return {}; }
    std::optional<ai::AiPlanUsage> planUsage() const override { return std::nullopt; }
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

bool AppUi::askOpen() const {
    return ai_ && showFileDrawer_ && drawerTab_ == DrawerTab::AskAi && !askChoosing_ && activeTab_ == ActiveTab::RemoteSession && sessionTabs_.activeTabId() != 0;
}

bool AppUi::askLocked() const { return ai_ && (ai_->blocked() || someoneOnThisDesk()); }

bool AppUi::askEnded() const {
    const ViewerConnectionState state = snapshotViewerState_ ? *snapshotViewerState_ : network_.viewerStats().state;
    return state == ViewerConnectionState::Disconnected || state == ViewerConnectionState::Error;
}

bool AppUi::askTyping() const {
    return askOpen() && !askLocked() && !askEnded() && (focusedField_ == FocusedField::AiQuestion || focusedField_ == FocusedField::AiMessage || focusedField_ == FocusedField::AiNote);
}

void AppUi::toggleAsk() {
    if (!ai_) return;
    if (askOpen()) {
        showFileDrawer_ = false;
        focusedField_ = FocusedField::RemoteCanvas;   // not a box out of sight
    } else if (const AskTalk* t = sessionTalk(); !ai_->ready() && !(t && t->fix == AskFix::SignIn)) {
        openAiSettings();
    } else {
        if (focusedField_ == FocusedField::RemoteCanvas) network_.sendReleaseAllModifiers();   // the key-ups go to the question from here
        if (drawerTab_ == DrawerTab::Diagnostics) network_.setDiagnosticsActive(false);
        endAsk_ = {};
        showFileDrawer_ = true;
        drawerTab_ = DrawerTab::AskAi;
        focusedField_ = FocusedField::AiQuestion;
        askTab_.clear();
    }
    shell_->invalidate();
}

std::vector<std::string> AppUi::askNotes(const AskTalk& t) const {
    std::vector<std::string> lines;
    const ai::Maker maker = ai_->maker();
    const ai::Way way = ai_->way();
    if (!aiNoteSeen(maker, way)) lines.push_back(noteFor(maker, way));
    const bool picture = !t.shot.pic.png.empty() || std::any_of(t.turns.begin(), t.turns.end(), [](const AskTurn& a) { return !a.shot.pic.png.empty(); });
    if (picture && !identity_.settings().aiPictureNoteSeen) {
        lines.push_back(kPictureLine);
        if (way == ai::Way::Account) lines.push_back("For other people's screens an API key is the better choice.");
    }
    return lines;
}

void AppUi::sendAsk(uint32_t key, bool again) {
    AskTalk& t = askTalk(key);
    shell_->invalidate();
    if (t.running || !aiReady()) return;
    const bool a = takeKeysOut(t.question), b = takeKeysOut(t.message);
    if (a || b) t.keyOut = true;
    if (again ? t.turns.empty() || !t.turns.back().unfinished
              : blank(t.question) || (t.details && t.detailsText.empty()) || askMakingTalk_ == t.number) return;   // what is still to come would be missing
    if (!askNotes(t).empty()) {
        t.notes = true;
        t.again = again;
        return;
    }
    t.notes = false;
    t.say.clear();
    t.fix = AskFix::None;

    AskTurn turn;
    if (again) {
        turn = std::move(t.turns.back());
        t.turns.pop_back();
        turn.answer.clear();
        turn.unfinished = false;
    } else {
        turn.question = std::exchange(t.question, {});
        if (t.shot.what == AskWhat::Text) turn.message = std::exchange(t.message, {});   // beside a picture its box is not shown
        if (t.details) turn.details = t.detailsText;
        turn.shot = std::exchange(t.shot, {});
        turn.picW = turn.shot.pic.w;
        turn.picH = turn.shot.pic.h;
        t.details = false;   // they are in the talk now
        t.keyOut = a || b;
        t.cut = t.noDetails = false;
    }
    turn.no = ++t.asked;
    for (AskTurn& old : t.turns) {
        if (!turn.shot.pic.png.empty()) old.shot = {};   // only the newest picture goes again
        if (!old.unfinished) old.shot.shown = {};   // one that can be asked again has to be seen again
    }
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
        if (!from.shot.pic.png.empty()) to.picture = from.shot.pic;
        else if (from.picW > 0) to.question += "\n[earlier picture]";
        ask.turns.push_back(std::move(to));
    }
    if (!ai_->ask(std::move(ask))) {
        takeBack(t);
        t.say = "Another question is still being answered. Try again in a moment.";
        return;
    }
    t.running = true;
    t.stopping = false;
    t.sentMs = shell_->nowMs();
    t.follow = true;
}

// Send comes to where Stop was the moment a question ends, and so does the keyboard
void AppUi::sendTyped(uint32_t key) {
    if (shell_->nowMs() >= askTalk(key).sendFromMs) sendAsk(key);
}

// The question that got no answer goes back into its box. When something was written there since, it stays in the talk with "Try again".
void AppUi::takeBack(AskTalk& t) {
    if (t.turns.empty()) return;
    if (!blank(t.question) || !blank(t.message) || t.shot.what != AskWhat::Text || t.details) {
        t.turns.back().answer.clear();
        t.turns.back().unfinished = true;
        return;
    }
    AskTurn last = std::move(t.turns.back());
    t.turns.pop_back();
    t.question = std::move(last.question);
    t.message = std::move(last.message);
    t.shot = std::move(last.shot);
    if (!last.details.empty()) {
        t.details = true;
        t.detailsText = std::move(last.details);
    }
}

void AppUi::stopAsk(uint32_t key) {
    const auto at = askTalks_.find(key);
    if (at == askTalks_.end() || !at->second.running || at->second.stopping) return;
    at->second.stopping = true;
    if (ai_) ai_->stop(at->second.number);
}

void AppUi::dropTalk(uint32_t key) {
    stopAsk(key);
    askTalks_.erase(key);
    releaseImage(askImage_);
}

void AppUi::onAiUpdate(const ai::AiUpdate& u) {
    const auto at = std::find_if(askTalks_.begin(), askTalks_.end(), [&](const auto& k) { return k.second.number == u.talk; });
    if (at == askTalks_.end() || !at->second.running) return;
    AskTalk& t = at->second;
    AskTurn& last = t.turns.back();
    last.answer += u.moreText;
    shell_->invalidate();
    if (!u.done) return;
    t.running = t.stopping = false;
    t.sendFromMs = shell_->nowMs() + 500;
    if (u.fail == ai::AiFail::None || u.unfinished) {
        if (u.fail == ai::AiFail::None) last.shot.shown = {};   // asked again, it has to be seen again
        last.unfinished = u.unfinished;
    } else {
        takeBack(t);
        if (at->first == kHelpTalk) askHelpBack_ = true;
    }
    if (u.fail == ai::AiFail::None || (u.fail == ai::AiFail::Stopped && !u.unfinished)) return;
    t.say = u.say;
    if (u.fail == ai::AiFail::Stopped) return;   // it was read up to here
    t.fix = u.fail == ai::AiFail::Program ? AskFix::Settings : u.fail == ai::AiFail::SignInAgain ? AskFix::SignIn : u.fail == ai::AiFail::PlanLimit ? AskFix::Usage
          : u.fail == ai::AiFail::KeyWrong || u.fail == ai::AiFail::KeyNoRight || u.fail == ai::AiFail::ModelGone || u.fail == ai::AiFail::NotAvailable ? AskFix::Settings : AskFix::None;
    t.follow = false;
    t.scroll = kAskToEnd;   // what went wrong stands at the end
}

void AppUi::askTick() {
    if (!ai_) return;
    const bool ended = askEnded();
    if (askChoosing_ && (activeTab_ != ActiveTab::RemoteSession || !sessionTabs_.activeTab() || anyModalActive() || ended || askLocked())) endChoosing();
    askPictureMade();
    if (const auto at = askTalks_.find(kHelpTalk); showHelp_ && askLocked() && !askHelpBack_ && at != askTalks_.end() && !blank(helpQuery_) &&
        (at->second.notes || helpQuery_ == at->second.question)) {   // it was asked: the visitor does not read it in the box
        at->second.question = std::exchange(helpQuery_, {});
        helpSel_ = -1;
        askHelpBack_ = true;
        shell_->invalidate();
    }
    if (askHelpBack_ && !askLocked()) {
        askHelpBack_ = false;
        if (AskTalk& t = askTalk(kHelpTalk); showHelp_ && blank(helpQuery_) && !blank(t.question)) {
            helpQuery_ = t.question;
            helpSel_ = 1;   // "Ask AI", to try again
        }
    }
    const uint32_t active = sessionTabs_.activeTabId();
    std::vector<uint32_t> gone;
    for (auto& [key, t] : askTalks_) {
        if (t.fix == AskFix::SignIn && ai_->ready()) {   // signed in again, or another AI was chosen
            t.fix = AskFix::None;
            t.say.clear();
            shell_->invalidate();
        }
        if (key == kHelpTalk) continue;
        if (!sessionTabs_.getTab(key) || (key == active && ended)) gone.push_back(key);
        else if (key != active) stopAsk(key);
    }
    for (uint32_t key : gone) dropTalk(key);

    AskTalk* t = askOpen() && !ended ? sessionTalk() : nullptr;
    const ViewerSessionStats stats = network_.viewerStats();
    if (t && t->details && t->detailsText.empty() && stats.state == ViewerConnectionState::Connected && (stats.grantedPermissions & PERM_INPUT) == 0) {   // it would never answer
        t->details = false;
        t->noDetails = true;
        shell_->invalidate();
    }
    // Only while connected: after a drop the other computer has forgotten it, and is asked again
    const bool want = t && t->details && t->detailsText.empty() && (snapshotViewerState_ ? *snapshotViewerState_ : stats.state) == ViewerConnectionState::Connected;
    if (want != askDiag_) {
        askDiag_ = want;
        if (want) network_.clearDiagnostics();   // never those of another computer
        if (want || !(showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics)) network_.setDiagnosticsActive(want);
    } else if (want) {
        if (const SystemDiagnosticsPayload d = network_.latestDiagnostics(); !d.osVersion.empty()) {
            t->detailsText = detailsOf(d);
            if (takeKeysOut(t->detailsText)) t->keyOut = true;
            shell_->invalidate();
        }
    }
    if (t && !t->shot.pic.png.empty() && !t->shot.changed && shell_->nowMs() - askLookMs_ >= 1000) {
        askLookMs_ = shell_->nowMs();
        const std::vector<uint8_t> now = askSample(t->shot.part);
        size_t other = 0;
        for (size_t i = 0; i < now.size() && now.size() == t->shot.sample.size(); ++i) other += std::abs(int(now[i]) - int(t->shot.sample[i])) > 24;
        if (other * 20 > now.size()) {   // more than a clock or a cursor
            t->shot.changed = true;
            shell_->invalidate();
        }
    }
}

// The keys go first: one that is cut in half may not look like a key any more
void AppUi::askPaste(std::string& into, const std::string& clip, size_t maxLen) {
    AskTalk& t = askTalk(showHelp_ ? kHelpTalk : sessionTabs_.activeTabId());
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
    shell_->invalidate();
    return true;
}

// Tab goes through the page as it stands on the screen, Enter presses. True: the key is used up.
bool AppUi::askKey(uint16_t vk) {
    if (!askOpen() || anyModalActive() || sessMore_ || sideOpen_ || focusedField_ == FocusedField::RemoteCanvas) return false;
    if (vk == VK_RETURN && !askTab_.empty()) {
        const auto at = std::find_if(clickRegions_.begin(), clickRegions_.end(), [this](const ClickRegion& c) { return c.id == askTab_; });
        if (at == clickRegions_.end()) return false;
        const std::function<void()> press = at->onClick;
        guideKeyHeld_ = VK_RETURN;   // held, it must not send the question it may have led to
        press();
        shell_->invalidate();
        return true;
    }
    AskTalk& t = askTalk(sessionTabs_.activeTabId());
    if (!t.noteOpen && !t.notes && !askLocked() && askScroll(t, vk)) return true;
    if (vk != VK_TAB) return false;
    std::vector<const ClickRegion*> stops;
    for (const ClickRegion& c : clickRegions_) if (c.id.starts_with("ask_") || c.id.starts_with("field_ask_")) stops.push_back(&c);
    if (stops.empty()) return true;
    const std::string here = !askTab_.empty() ? askTab_ : focusedField_ == FocusedField::AiQuestion ? "field_ask_question"
                           : focusedField_ == FocusedField::AiMessage ? "field_ask_message" : focusedField_ == FocusedField::AiNote ? "field_ask_note" : "";
    const auto at = std::find_if(stops.begin(), stops.end(), [&](const ClickRegion* c) { return c->id == here; });
    const size_t n = stops.size(), i = static_cast<size_t>(at - stops.begin());
    const bool back = shell_->isKeyDown(VK_SHIFT);
    const ClickRegion* next = stops[at == stops.end() ? (back ? n - 1 : 0) : (i + (back ? n - 1 : 1)) % n];
    if (next->isTextInput) {
        askTab_.clear();
        const std::function<void()> focus = next->onClick;
        focus();
    } else {
        askTab_ = next->id;
        focusedField_ = FocusedField::None;
        if (next->rect.right < 0.0f) {   // out of view
            t.scroll += next->rect.top < t.viewTop ? next->rect.top - t.viewTop - 8.0f : next->rect.bottom - t.viewTop - t.viewH + 8.0f;
            t.scroll = std::clamp(t.scroll, 0.0f, t.maxScroll);
            t.follow = false;
        }
    }
    shell_->invalidate();
    return true;
}

void AppUi::askWheel(int delta) {
    const auto at = askTalks_.find(showHelp_ ? kHelpTalk : sessionTabs_.activeTabId());
    if (at == askTalks_.end()) return;
    AskTalk& t = at->second;
    t.scroll = std::clamp(t.scroll - static_cast<float>(delta) / 120.0f * 48.0f, 0.0f, t.maxScroll);
    t.follow = false;
    shell_->invalidate();
}

// ---- The picture

std::vector<uint8_t> AppUi::askSample(const UiRect& part) const {
    const bool old = showRewindScrubber_ && rewindFrozen_;
    const std::vector<uint8_t>& px = old ? rewindCachedFrameBgra_ : frameBufferBgra_;
    const int w = old ? rewindCachedW_ : frameBufferW_, h = old ? rewindCachedH_ : frameBufferH_;
    std::vector<uint8_t> out;
    if (w <= 0 || h <= 0 || px.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return out;
    constexpr int n = 40;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const float fx = part.left + part.width() * (static_cast<float>(i) + 0.5f) / n, fy = part.top + part.height() * (static_cast<float>(j) + 0.5f) / n;
            const int x = std::clamp(static_cast<int>(fx * static_cast<float>(w)), 0, w - 1), y = std::clamp(static_cast<int>(fy * static_cast<float>(h)), 0, h - 1);
            const uint8_t* p = &px[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4];
            out.insert(out.end(), p, p + 3);
        }
    }
    return out;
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
    shot.sample = askSample(part);
    shot.no = ++askShots_;
    askMakingTalk_ = t->number;
    // A 4K screen takes 100 to 250 ms. shortcut: a second picture before the first is done waits here for it, when anybody notices.
    askMaking_ = std::async(std::launch::async, [bgra = px, w, h, shot = std::move(shot)]() mutable {
        shot.pic = ai::makePicture(bgra.data(), w, h, shot.part, ai::kPictureLongSide, &shot.shown);
        shot.black = ai::isBlack(shot.shown);
        return std::move(shot);
    });
    if (snapshotFrozen_) {
        askMaking_.wait();
        askPictureMade();
    }
    shell_->invalidate();
}

void AppUi::askPictureMade() {
    if (!askMaking_.valid() || askMaking_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    AskShot shot = askMaking_.get();
    const uint64_t number = std::exchange(askMakingTalk_, 0);
    const auto at = std::find_if(askTalks_.begin(), askTalks_.end(), [&](const auto& k) { return k.second.number == number; });
    if (at == askTalks_.end()) return;
    shell_->invalidate();
    at->second.shot = {};
    if (at->first != sessionTabs_.activeTabId()) return;   // left in the meantime, as with an answer
    if (shot.pic.png.empty()) {
        showToast("Couldn't take a picture of the screen", true);
        return;
    }
    at->second.shot = std::move(shot);
    askLookMs_ = shell_->nowMs();
}

// No picture at all, also not the one of an earlier question
void AppUi::askTextOnly() {
    AskTalk* t = sessionTalk();
    if (!t) return;
    if (askMakingTalk_ == t->number) askMakingTalk_ = 0;
    t->shot = {};
    for (AskTurn& a : t->turns) a.shot = {};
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
    drawerAnimT_ = std::max(drawerAnimT_, 0.02f);   // its cover is over the picture from the next frame on
    focusedField_ = FocusedField::AiQuestion;
    shell_->invalidate();
}

bool AppUi::askMouse(MouseButtonId btn, bool down, float x, float y) {
    if (!askChoosing_) {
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

// A text box of several lines. Longer text shows its beginning, and while typing its end.
void AppUi::drawAskBox(const std::string& id, FocusedField field, const UiRect& r, const std::string& value, const std::string& placeholder) {
    const bool focused = focusedField_ == field;
    if (focused) fillRoundRect(r.inflate(3.0f, 3.0f), 11.0f, withAlpha(COL_PRIMARY_ACCENT, 0.22f));
    fillRoundRect(r, 8.0f, COL_BG_INPUT_FOCUS);
    strokeRoundRect(r, 8.0f, focused ? COL_BORDER_FOCUS : COL_BORDER_ALT, 1.0f);
    const UiRect in = { r.left + 12.0f, r.top + 8.0f, r.right - 12.0f, r.bottom - 8.0f };
    const auto high = [&](std::string_view s) { return canvas_->measureTextBlock(s, ui::FontRole::Tooltip, in.width()).y; };
    const float line = high("Ag");
    const float h = value.empty() ? line : high(value + (value.back() == '\n' ? " " : ""));
    const float top = focused && h > in.height() ? in.bottom - h : in.top;
    canvas_->pushClip({ in.left - 1.0f, r.top + 2.0f, in.right + 2.0f, r.bottom - 2.0f });
    drawText(value.empty() ? placeholder : value, { in.left, top, in.right, top + std::max(h, value.empty() ? in.height() : h) + 2.0f }, ui::FontRole::Tooltip,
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
        const float w = canvas_->measureTextWidth(std::string_view(value).substr(from), ui::FontRole::Tooltip);
        const float cx = std::min(in.left + w + 0.5f, in.right), cy = top + h - line * 0.5f;
        const float a = std::clamp(0.5f + 1.2f * std::sin(animTimeSec_ * 5.8f), 0.0f, 1.0f);
        fillRoundRect({ cx, cy - 8.0f, cx + 1.5f, cy + 8.0f }, 0.75f, withAlpha(COL_PRIMARY_ACCENT, a));
    }
    canvas_->popClip();
    clickRegions_.push_back({ r, id, [this, field]() {
        focusedField_ = field;
        askTab_.clear();
    }, true });
}

float AppUi::drawAskNotes(const std::vector<std::string>& lines, const UiRect& area) {
    float y = area.top;
    for (const std::string& s : lines) {
        const float h = canvas_->measureTextBlock(s, ui::FontRole::Tooltip, area.width()).y;
        drawText(s, { area.left, y, area.right, y + h + 2.0f }, ui::FontRole::Tooltip, COL_TEXT_PRIMARY, ui::HAlign::Leading, ui::VAlign::Top);
        y += h + 10.0f;
    }
    return y;
}

AppUi::MenuEntry AppUi::askFixButton(AskFix fix) {
    if (fix == AskFix::Usage) return { "usage", "Manage usage", false, [this]() { openPlanUsage(); } };
    if (fix == AskFix::SignIn) return { "sign_in", "Sign in again", false, [this]() {
        openAiSettings();   // "Is this you?" is asked there
        startChatGpt(false);
    } };
    return { "settings", "Open Settings", false, [this]() { openAiSettings(); } };
}

void AppUi::drawAskWho(const std::string& usageId, const UiRect& r) {
    if (!aiReady()) return;   // nobody gets it
    const bool openAi = ai_->maker() == ai::Maker::OpenAI, account = ai_->way() == ai::Way::Account, plan = openAi && account;
    const float w = plan ? std::ceil(canvas_->measureTextWidth("Manage usage", ui::FontRole::Small)) + 20.0f : 0.0f;
    drawText(plan ? "Using your ChatGPT plan" : openAi ? "Using OpenAI with your API key" : account ? "Using Claude Code with your own account" : "Using Claude with your API key", { r.left, r.top, r.right - w, r.bottom }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
    if (plan) drawButton(usageId, { r.right - w, r.top, r.right, r.bottom }, "Manage usage", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() { openPlanUsage(); }, ui::FontRole::Small);
}

// The questions and answers so far, inside view
void AppUi::drawAskTalk(AskTalk& t, uint32_t key, const UiRect& view) {
    const float w = view.width();
    const auto high = [&](const std::string& s, float width) { return canvas_->measureTextBlock(s, ui::FontRole::Tooltip, width).y; };
    const auto words = [&](const std::string& s, const UiRect& r, ui::Color c) { drawText(s, { r.left, r.top, r.right, r.bottom + 2.0f }, ui::FontRole::Tooltip, c, ui::HAlign::Leading, ui::VAlign::Top); };
    const auto button = [&](const std::string& id, float x, float y, const std::string& label, std::function<void()> act, bool main = false) {
        const UiRect r = { x, y, x + std::ceil(canvas_->measureTextWidth(label, ui::FontRole::Small)) + 20.0f, y + 26.0f };
        const bool seen = r.top >= view.top && r.bottom <= view.bottom;   // not over what is above or below the talk
        drawButton(id, r, label, main ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, main ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV, main ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY, 7.0f, seen ? act : std::function<void()>(), ui::FontRole::Small);
        if (!seen) clickRegions_.push_back({ { -1.0e4f, r.top, -1.0e4f, r.bottom }, id, act, false });   // for Tab, which brings it into view
        return r.right + 6.0f;
    };
    const float at = std::min(t.scroll, t.maxScroll), start = view.top - at;
    float y = start, lastTop = start;
    for (size_t i = 0; i < t.turns.size(); ++i) {
        const AskTurn& a = t.turns[i];
        const bool last = i + 1 == t.turns.size(), writing = last && t.running;
        lastTop = y;
        std::string with;
        if (a.picW > 0) with = "With a picture, " + std::to_string(a.picW) + " x " + std::to_string(a.picH);
        if (!a.message.empty()) with = "With a message from that computer";
        if (!a.details.empty()) with += with.empty() ? "With its details" : ", and its details";
        const float qh = high(a.question, w - 24.0f);
        const UiRect bubble = { view.left, y, view.right, y + qh + 16.0f + (with.empty() ? 0.0f : 18.0f) };
        fillRoundRect(bubble, 9.5f, COL_BG_CARD_ALT);
        words(a.question, { bubble.left + 12.0f, y + 8.0f, bubble.right - 12.0f, y + 8.0f + qh }, COL_TEXT_PRIMARY);
        if (!with.empty()) drawText(with, { bubble.left + 12.0f, bubble.bottom - 24.0f, bubble.right - 12.0f, bubble.bottom - 6.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
        y = bubble.bottom + 10.0f;
        if (!a.answer.empty()) {
            const float h = high(a.answer, w);
            words(a.answer, { view.left, y, view.right, y + h }, COL_TEXT_PRIMARY);
            y += h + 8.0f;
        }
        if (writing) {
            if (a.answer.empty()) {
                drawText("Waiting for the answer\xE2\x80\xA6", { view.left, y, view.right, y + 20.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
                y += 24.0f;
            }
        } else {
            if (a.unfinished) {
                const std::string s = "Unfinished." + (last && !t.say.empty() ? " " + t.say : "");
                const float h = high(s, w);
                words(s, { view.left, y, view.right, y + h }, COL_TEXT_SECONDARY);
                y += h + 8.0f;
            }
            const std::string n = std::to_string(i);
            float x = view.left;
            if (!a.answer.empty()) x = button("ask_copy_" + n, x, y, "Copy answer", [this, text = a.answer]() { copyText(text, "Answer copied"); });
            if (!a.answer.empty()) x = button("ask_note_" + n, x, y, "Draft a session note", [this, no = a.no, words = "\nQuestion: " + a.question + "\nAnswer: " + a.answer]() {
                AskTalk* t = sessionTalk();
                if (!t) return;
                if (std::string& note = t->drafts[no]; note.empty()) note = sessionTabTitle(*sessionTabs_.activeTab()) + ", " + fileTimeStamp().substr(0, 10) + words;
                t->noteOf = no;
                t->noteOpen = true;
                focusedField_ = FocusedField::AiNote;
                askTab_.clear();
            });
            if (a.unfinished && last) button("ask_again", x, y, "Try again", [this, key]() { sendAsk(key, true); });
            y += 32.0f;
            if (last && !a.answer.empty()) {
                drawText("Clipboard sync also sends it to the other computer", { view.left, y - 2.0f, view.right, y + 14.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
                y += 18.0f;
            }
        }
        y += 10.0f;
    }
    if (!t.say.empty() && (t.turns.empty() || !t.turns.back().unfinished)) {
        if (t.scroll >= kAskToEnd) t.scroll = y - start;   // from its first line on, when it is longer than the view
        const float h = high(t.say, w);
        words(t.say, { view.left, y, view.right, y + h }, COL_DANGER_TEXT);
        y += h + 8.0f;
    }
    if (t.fix != AskFix::None) {
        const MenuEntry fix = askFixButton(t.fix);
        button("ask_" + fix.id, view.left, y, fix.label, fix.act, t.fix == AskFix::Usage);
        y += 34.0f;
    }
    t.maxScroll = std::max(lastTop - start, y - start - view.height());   // the last question can always stand at the top, so it stays there when the view gets shorter
    if (t.follow) t.scroll = lastTop - start;   // from the question on, so the answer is read from its beginning
    t.scroll = std::clamp(t.scroll, 0.0f, t.maxScroll);
    t.viewTop = view.top;
    t.viewH = view.height();
    if (std::abs(t.scroll - at) > 0.5f) shell_->invalidate();   // this frame did not know the new height yet
}

void AppUi::drawAskPage(float x, float rx, float y, float bottom) {
    const bool ended = askEnded();
    AskTalk* talk = activeTab_ == ActiveTab::RemoteSession && !askLocked() && !ended ? sessionTalk() : nullptr;
    const bool set = ai_ && (ai_->ready() || (talk && talk->fix == AskFix::SignIn));   // what was written stays to be seen when the sign-in has ended
    if (!talk || !set) {
        releaseImage(askImage_);
        const std::string s = askLocked() ? kGuestLine : !set ? "Set up an AI in Settings first."
                            : ended && activeTab_ == ActiveTab::RemoteSession ? "The session has ended."
                            : "Connect to a computer to ask about it. For questions about CppDesk, open Help.";
        const float h = canvas_->measureTextBlock(s, ui::FontRole::Tooltip, rx - x).y;
        drawText(s, { x, y, rx, y + h + 2.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY, ui::HAlign::Leading, ui::VAlign::Top);
        if (!set && !askLocked()) drawButton("ask_settings", { x, y + h + 12.0f, x + 116.0f, y + h + 42.0f }, "Open Settings", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
                             [this]() { openAiSettings(); }, ui::FontRole::Small);
        return;
    }
    AskTalk& t = *talk;
    const uint32_t key = sessionTabs_.activeTabId();
    if (t.shot.shown.empty()) {
        releaseImage(askImage_);
    } else if (!askImage_.valid() || askImageNo_ != t.shot.no) {
        releaseImage(askImage_);
        askImage_ = canvas_->createImage(t.shot.pic.w, t.shot.pic.h, true);
        canvas_->updateImage(askImage_, t.shot.shown.data(), t.shot.pic.w * 4, { 0.0f, 0.0f, static_cast<float>(t.shot.pic.w), static_cast<float>(t.shot.pic.h) });
        askImageNo_ = t.shot.no;
    }

    if (t.noteOpen) {
        drawText("Session note", { x, y, rx, y + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        drawText("Yours to change. It is kept nowhere: copy it when it is done.", { x, y + 20.0f, rx, y + 38.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
        drawAskBox("field_ask_note", FocusedField::AiNote, { x, y + 48.0f, rx, bottom - 66.0f }, t.drafts[t.noteOf], "");
        drawText("Clipboard sync also sends it to the other computer", { x, bottom - 58.0f, rx, bottom - 40.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
        drawButton("ask_note_back", { x, bottom - 32.0f, x + 70.0f, bottom }, "Back", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
            if (AskTalk* t = sessionTalk()) t->noteOpen = false;
            focusedField_ = FocusedField::AiQuestion;
        }, ui::FontRole::Small);
        drawButton("ask_note_copy", { rx - 78.0f, bottom - 32.0f, rx, bottom }, "Copy", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
                   [this]() { if (AskTalk* t = sessionTalk()) copyText(t->drafts[t->noteOf], "Note copied"); }, ui::FontRole::Small);
    } else {
        // From the bottom up
        const bool making = askMakingTalk_ == t.number, waiting = t.details && t.detailsText.empty();
        const bool canSend = !t.notes && aiReady() && !blank(t.question) && !making && !waiting;
        drawText(kCheckLine, { x, bottom - 16.0f, rx, bottom + 2.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
        const UiRect box = { x, bottom - 112.0f, rx - 74.0f, bottom - 50.0f };

        std::vector<std::pair<std::string, ui::Color>> hints;
        if (t.running && focusedField_ == FocusedField::AiMessage) focusedField_ = FocusedField::AiQuestion;   // its box is away until the answer is there
        if (t.noDetails && !t.running) hints.push_back({ "That computer tells its details only to somebody who may control it.", COL_TEXT_PRIMARY });
        if (t.keyOut) hints.push_back({ "A key was taken out of the text.", COL_TEXT_PRIMARY });
        if (t.cut) hints.push_back({ "The pasted text was too long. Only its beginning is there.", COL_TEXT_PRIMARY });
        if (t.shot.black && !t.running) hints.push_back({ "This picture is black. That screen may be off, locked or hidden.", COL_TEXT_PRIMARY });
        if (t.shot.changed && !t.running) hints.push_back({ "The screen has changed since.", COL_TEXT_PRIMARY });
        const bool picture = making || !t.shot.pic.png.empty(), old = !picture && goesAgain(t.turns);
        if (old && !t.running) hints.push_back({ "The last picture goes along again.", COL_TEXT_SECONDARY });
        else if (!picture && !t.running && std::any_of(t.turns.begin(), t.turns.end(), [](const AskTurn& a) { return a.picW > 0; }))
            hints.push_back({ "No picture goes along.", COL_TEXT_SECONDARY });
        const auto high = [&](const std::string& s) { return canvas_->measureTextBlock(s, ui::FontRole::Tooltip, rx - x).y; };
        float hintsH = 0.0f;
        for (const auto& [s, c] : hints) hintsH += high(s) + 4.0f;
        const std::string details = !t.details || t.running ? "" : waiting ? "Waiting for the other computer\xE2\x80\xA6" : t.detailsText;
        const float detailsH = details.empty() ? 0.0f : high(details) + 6.0f;

        if (t.notes) {   // in place of everything but the question
            const std::vector<std::string> lines = askNotes(t);
            drawText("Before you send", { x, y, rx, y + 20.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
            const float by = std::min(drawAskNotes(lines, { x, y + 28.0f, rx, box.top - 44.0f }) + 4.0f, box.top - 40.0f);
            drawButton("ask_ok", { rx - 92.0f, by, rx, by + 32.0f }, "OK, send", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this, key, picture = std::find(lines.begin(), lines.end(), kPictureLine) != lines.end()]() {
                setAiNoteSeen(ai_->maker(), ai_->way());
                if (picture) changeSettings([](AppSettings& s) { s.aiPictureNoteSeen = true; });
                sendAsk(key, askTalk(key).again);
                focusedField_ = FocusedField::AiQuestion;
            }, ui::FontRole::Small);
            drawButton("ask_later", { rx - 178.0f, by, rx - 98.0f, by + 32.0f }, "Not now", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
                if (AskTalk* t = sessionTalk()) t->notes = false;
                focusedField_ = FocusedField::AiQuestion;
            }, ui::FontRole::Small);
        } else {
            const float room = box.top - y - hintsH - detailsH - 26.0f - 30.0f - 30.0f;
            const float midH = picture ? std::clamp(room - 96.0f, 40.0f, 112.0f) : 44.0f;
            float cy = box.top - 8.0f - hintsH;
            if (!t.running) cy -= detailsH + 26.0f + 8.0f + midH + 8.0f + 30.0f;   // nothing here changes a running question: the answer gets the room
            const UiRect view = { x, y, rx, cy - 11.0f };

            if (t.turns.empty() && t.say.empty()) {
                const SessionTab* tab = sessionTabs_.activeTab();
                const std::string s = "Ask about what you see on " + (tab ? sessionTabTitle(*tab) : std::string("the other computer")) + ".\nNothing is sent before you press Send.";
                drawText(s, view, ui::FontRole::Tooltip, COL_TEXT_SECONDARY, ui::HAlign::Leading, ui::VAlign::Top);
            } else {
                canvas_->pushClip({ view.left, view.top, view.right + 14.0f, view.bottom });
                drawAskTalk(t, key, view);
                if (t.maxScroll > 0.5f) {
                    const float h = std::max(24.0f, view.height() * view.height() / (view.height() + t.maxScroll)), top = view.top + (view.height() - h) * t.scroll / t.maxScroll;
                    fillRoundRect({ rx + 7.0f, top, rx + 10.0f, top + h }, 1.5f, withAlpha(COL_TEXT_MUTED, 0.45f));
                }
                canvas_->popClip();
            }
            fillRoundRect({ x, cy - 11.0f, rx, cy - 10.0f }, 0.0f, COL_BORDER);

            if (!t.running) {
                drawSegmented({ x, cy, rx, cy + 30.0f }, {
                    { "ask_what_part", "Choose part", false, [this]() { startChoosing(); } },
                    { "ask_what_screen", "Whole screen", false, [this]() { takeAskPicture(AskWhat::Screen, { 0.0f, 0.0f, 1.0f, 1.0f }); } },
                    { "ask_what_text", "Text only", false, [this]() { askTextOnly(); } } }, old ? -1 : static_cast<int>(t.shot.what));
                cy += 38.0f;
                if (picture) {
                    const UiRect frame = { x, cy, x + std::min(172.0f, (rx - x) * 0.5f), cy + midH };
                    fillRoundRect(frame, 8.0f, COL_BG_SUBTLE);
                    const float iw = std::max(1.0f, static_cast<float>(t.shot.pic.w)), ih = std::max(1.0f, static_cast<float>(t.shot.pic.h));
                    const float s = std::min({ (frame.width() - 8.0f) / iw, (frame.height() - 8.0f) / ih, 1.0f });
                    const UiRect at = { frame.centerX() - iw * s * 0.5f, frame.centerY() - ih * s * 0.5f, frame.centerX() + iw * s * 0.5f, frame.centerY() + ih * s * 0.5f };
                    if (askImage_.valid()) canvas_->drawImage(askImage_, { at.left, at.top, at.right, at.bottom }, 1.0f);
                    strokeRoundRect(frame, 8.0f, COL_BORDER, 1.0f);
                    const float tx = frame.right + 12.0f;
                    if (midH >= 80.0f) {
                        drawText(making ? "Taking the picture\xE2\x80\xA6" : "This picture will be sent", { tx, cy + 2.0f, rx, cy + 20.0f }, ui::FontRole::Small, COL_TEXT_PRIMARY);
                        if (!making) drawText(std::to_string(t.shot.pic.w) + " x " + std::to_string(t.shot.pic.h), { tx, cy + 20.0f, rx, cy + 38.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
                    }
                    drawButton("ask_new_picture", { tx, frame.bottom - 30.0f, rx, frame.bottom }, "Take a new picture", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f,
                               [this, what = t.shot.what, part = t.shot.part]() { takeAskPicture(what, part); }, ui::FontRole::Small);
                } else {
                    drawAskBox("field_ask_message", FocusedField::AiMessage, { x, cy, rx, cy + midH }, t.message, "A message from that computer, pasted here (optional)");
                }
                cy += midH + 8.0f;
                drawToggleSwitch("ask_details", { x, cy, rx, cy + 26.0f }, t.details, "Add its system, memory, disk and uptime", [this]() {
                    AskTalk* t = sessionTalk();
                    if (!t) return;
                    t->details = !t->details;
                    t->detailsText.clear();
                    t->noDetails = false;
                });
                cy += 26.0f;
                if (!details.empty()) {
                    drawText(details, { x, cy, rx, cy + detailsH }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY, ui::HAlign::Leading, ui::VAlign::Top);
                    cy += detailsH;
                }
            }
            cy += 2.0f;
            for (const auto& [s, c] : hints) {
                const float h = high(s);
                drawText(s, { x, cy, rx, cy + h + 2.0f }, ui::FontRole::Tooltip, c, ui::HAlign::Leading, ui::VAlign::Top);
                cy += h + 4.0f;
            }
        }
        drawAskBox("field_ask_question", FocusedField::AiQuestion, box, t.question, t.turns.empty() ? "Your question" : "Ask something else");
        const UiRect go = { rx - 64.0f, box.bottom - 34.0f, rx, box.bottom };
        if (t.running) drawButton("ask_stop", go, "Stop", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this, key]() {
            if (shell_->nowMs() - askTalk(key).sentMs >= 500) stopAsk(key);   // not the second half of a double click on Send
        }, ui::FontRole::Small);
        else drawButton("ask_send", go, "Send", canSend ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   canSend ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_BG, canSend ? COL_TEXT_ON_ACCENT : COL_TEXT_MUTED, 8.0f, [this, key]() { sendTyped(key); }, ui::FontRole::Small);
        drawAskWho("ask_plan_usage", { x, bottom - 44.0f, rx, bottom - 22.0f });
    }

    if (!askTab_.empty()) {
        const auto at = std::find_if(clickRegions_.begin(), clickRegions_.end(), [this](const ClickRegion& c) { return c.id == askTab_; });
        if (at != clickRegions_.end()) {
            strokeRoundRect(at->rect.inflate(3.0f, 3.0f), 10.0f, COL_BORDER_FOCUS, 2.0f);
        } else {   // it went away with what it did
            askTab_.clear();
            if (focusedField_ == FocusedField::None) focusedField_ = FocusedField::AiQuestion;
        }
    }
}

// ---- In Help

// What the AI is told about this window: fixed words of ours only. Nothing that is written on the page can be in it.
std::string AppUi::askFacts() const {
    static const char* const settings[] = { "General", "Picture and sound", "Access", "Network", "Glide", "AI helper" };
    static const char* const panels[] = { "Transfers", "Messages", "Terminal", "Task Manager", "Clipboard", "Sync", "Notes", "Explorer", "Ask AI" };
    std::string out = "Open page: ";
    out += activeTab_ == ActiveTab::Dashboard ? "Home" : activeTab_ == ActiveTab::RemoteSession ? "Session" : activeTab_ == ActiveTab::Fleet ? "Group control"
         : std::string("Settings, ") + settings[static_cast<size_t>(settingsPage_)];
    if (showFileDrawer_) out += std::string("\nOpen panel: ") + panels[static_cast<size_t>(drawerTab_)];
    std::string here, all;
    for (const HelpPlace& p : helpPlaces()) {
        const bool seen = std::any_of(clickRegions_.begin(), clickRegions_.end(), [&](const ClickRegion& c) { return std::find(p.regions.begin(), p.regions.end(), c.id) != p.regions.end(); });
        if (seen) here += (here.empty() ? "" : "; ") + p.title;
        all += "\n[" + p.id + "] " + p.title + ". " + p.how;
    }
    return out + "\nOn it now: " + here + "\nWhen a place below helps, write its name with the brackets, exactly as it stands. CppDesk puts a button there.\nPlaces:" + all;
}

void AppUi::askFromHelp() {
    if (!ai_ || !ai_->ready()) return;
    AskTalk& t = askTalk(kHelpTalk);
    if (t.running) return;
    t.question = helpQuery_;
    sendAsk(kHelpTalk);
    if (t.running) {
        helpQuery_.clear();
        helpSel_ = -1;
    }
}

bool AppUi::helpAnswerUp() const {
    const auto at = askTalks_.find(kHelpTalk);
    if (!ai_ || at == askTalks_.end() || askLocked()) return false;
    const AskTalk& t = at->second;
    return t.notes || (blank(helpQuery_) && !t.turns.empty()) || (!t.say.empty() && helpQuery_ == t.question);
}

std::vector<const HelpPlace*> AppUi::helpRows() const {
    if (!helpAnswerUp()) return findPlaces(helpQuery_);
    std::vector<const HelpPlace*> rows;
    const AskTalk& t = askTalks_.at(kHelpTalk);
    if (t.notes || t.turns.empty() || !blank(helpQuery_)) return rows;
    eachPlace(t.turns.back().answer, [&](size_t, size_t, const HelpPlace& p) {
        if (rows.size() < 3 && std::find(rows.begin(), rows.end(), &p) == rows.end()) rows.push_back(&p);
    });
    return rows;
}

// Draws the notes, or the last question with its answer. measure: only says how high it would be.
float AppUi::drawHelpAnswer(const UiRect& area, bool measure) {
    AskTalk& t = askTalk(kHelpTalk);
    const auto high = [&](const std::string& s) { return canvas_->measureTextBlock(s, ui::FontRole::Tooltip, area.width()).y; };
    const auto words = [&](const std::string& s, float y, float h, ui::Color c) { drawText(s, { area.left, y, area.right, y + h + 2.0f }, ui::FontRole::Tooltip, c, ui::HAlign::Leading, ui::VAlign::Top); };
    if (t.notes) {
        const std::vector<std::string> lines = askNotes(t);
        if (measure) {
            float h = 42.0f;
            for (const std::string& s : lines) h += high(s) + 10.0f;
            return h;
        }
        const float by = drawAskNotes(lines, area);
        drawButton("help_ask_ok", { area.right - 86.0f, by, area.right, by + 30.0f }, "OK, ask", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f, [this]() {
            setAiNoteSeen(ai_->maker(), ai_->way());
            askFromHelp();
        }, ui::FontRole::Small);
        return by + 36.0f - area.top;
    }
    const bool failed = !t.say.empty() && !blank(helpQuery_);
    std::string question, text, end;
    if (failed) {
        text = t.say;
    } else {
        const AskTurn& a = t.turns.back();
        question = a.question;
        size_t from = 0;
        eachPlace(a.answer, [&](size_t start, size_t stop, const HelpPlace& p) {
            text += a.answer.substr(from, start - from) + "\"" + p.title + "\"";
            from = stop;
        });
        text += a.answer.substr(from);
        if (t.running) {   // a name that is still being written
            if (const size_t open = text.rfind('['); open != std::string::npos && text.find(']', open) == std::string::npos) text.resize(open);
        }
        if (t.running && blank(text)) text = "Waiting for the answer\xE2\x80\xA6";
        if (a.unfinished) end = "Unfinished. " + t.say;
    }
    const float qh = question.empty() ? 0.0f : 24.0f, th = high(text), eh = end.empty() ? 0.0f : high(end) + 6.0f, foot = failed ? 6.0f : 24.0f;
    const float sh = t.fix != AskFix::None ? 36.0f : 0.0f;
    if (measure) return qh + th + 6.0f + eh + sh + foot;

    float y = area.top;
    if (!question.empty()) {
        std::string one = question;
        std::replace(one.begin(), one.end(), '\n', ' ');
        const float stopW = t.running ? 62.0f : 0.0f;
        canvas_->pushClip({ area.left, y, area.right - stopW, y + 20.0f });
        drawText(one, { area.left, y, area.right - stopW, y + 20.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        canvas_->popClip();
        if (t.running) drawButton("help_ask_stop", { area.right - 54.0f, y - 3.0f, area.right, y + 21.0f }, "Stop", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f,
                                  [this]() { stopAsk(kHelpTalk); }, ui::FontRole::Small);
        y += qh;
    }
    const UiRect view = { area.left, y, area.right, area.bottom - foot - sh };
    t.maxScroll = std::max(0.0f, th + 6.0f + eh - view.height());
    if (t.follow) t.scroll = 0.0f;
    t.scroll = std::clamp(t.scroll, 0.0f, t.maxScroll);
    t.viewTop = view.top;
    t.viewH = view.height();
    canvas_->pushClip({ view.left, view.top, view.right + 16.0f, view.bottom });
    words(text, y - t.scroll, th, failed ? COL_DANGER_TEXT : COL_TEXT_PRIMARY);
    if (!end.empty()) words(end, y - t.scroll + th + 6.0f, eh, COL_TEXT_SECONDARY);
    if (t.maxScroll > 0.5f) {
        const float h = std::max(24.0f, view.height() * view.height() / (view.height() + t.maxScroll)), top = view.top + (view.height() - h) * t.scroll / t.maxScroll;
        fillRoundRect({ view.right + 7.0f, top, view.right + 10.0f, top + h }, 1.5f, withAlpha(COL_TEXT_MUTED, 0.45f));
    }
    canvas_->popClip();
    if (sh > 0.0f) {
        const MenuEntry fix = askFixButton(t.fix);
        const bool main = t.fix == AskFix::Usage;
        const float w = std::max(116.0f, std::ceil(canvas_->measureTextWidth(fix.label, ui::FontRole::Small)) + 24.0f);
        drawButton("help_ask_" + fix.id, { area.left, view.bottom, area.left + w, view.bottom + 28.0f }, fix.label, main ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG,
                   main ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV, main ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY, 7.0f, fix.act, ui::FontRole::Small);
    }
    if (!failed) drawText(kCheckLine, { area.left, area.bottom - 22.0f, area.right, area.bottom - 4.0f }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY);
    return area.height();
}

// ---- Pictures of the states

void AppUi::applyAskSnapshot(const std::string& name) {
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
    if (name.starts_with("help_")) {
        activeTab_ = ActiveTab::Dashboard;
        openHelp();
        AskTalk& t = askTalk(kHelpTalk);
        t.turns.emplace_back();
        t.turns.back().question = "How do I get a file from the other computer?";
        t.turns.back().answer = "Connect to it first. Then open Files in the panel and choose Explorer, where both computers stand side by side: [browse]. "
                                "To send one the other way, drop it on the window. [send_file]";
        return;
    }
    showFileDrawer_ = true;
    drawerTab_ = DrawerTab::AskAi;
    focusedField_ = FocusedField::AiQuestion;
    AskTalk& t = askTalk(sessionTabs_.activeTabId());
    if (name == "ask_answer" || name == "ask_plan" || name == "ask_claude_code") {
        t.turns.emplace_back();
        t.turns.back() = { question, "", "", answer, {}, 912, 340, false, 1 };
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
    } else if (name == "ask_notes") {
        t.question = question;
        t.notes = true;
        snapshotPerFrame_ = [](AppUi& a) {
            if (AskTalk* s = a.sessionTalk(); s && s->shot.no == 0 && a.frameBufferW_ > 0) a.takeAskPicture(AskWhat::Screen, { 0.0f, 0.0f, 1.0f, 1.0f });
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
