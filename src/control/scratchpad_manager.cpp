#include "scratchpad_manager.hpp"
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <chrono>
#include <ctime>
#include <limits>

namespace cppdesk {

namespace {
constexpr uint32_t kMaxScratchpadRevisionJump = 1000000u;
constexpr size_t   kMaxScratchpadText = 256 * 1024;   // kept for every desk and sent again at each login; the box itself stops at 16384
}

ScratchpadUpdatePayload ScratchpadManager::updateLocalText(const std::string& newText, uint32_t localDeskId, uint32_t cursorPos) {
    std::lock_guard<std::mutex> lock(mutex_);
    revision_ = std::max(revision_, floor_);
    if (revision_ < std::numeric_limits<uint32_t>::max()) {
        revision_++;
    }
    text_ = newText;
    lastEditorDeskId_ = localDeskId;
    mine_ = true;
    cursorPos_ = cursorPos;

    ScratchpadUpdatePayload payload;
    payload.revision = revision_;
    payload.authorDeskId = lastEditorDeskId_;
    payload.cursorPosition = cursorPos_;
    payload.text = text_;
    return payload;
}

bool ScratchpadManager::handleRemoteUpdate(const ScratchpadUpdatePayload& payload) {
    if (payload.text.size() > kMaxScratchpadText) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    heard_ = true;
    // Reject older revisions and suspicious jumps (e.g. UINT32_MAX poisoning)
    if (payload.revision < revision_) {
        return false;
    }
    if ((payload.revision - revision_) > kMaxScratchpadRevisionJump) {
        return false;
    }
    // Both sides typed at once: both keep the same one of the two texts
    if (payload.revision == revision_ && payload.text < text_) {
        return false;
    }
    // Written on both sides while there was no session: theirs wins, ours can be added again. Not heard_: a letter typed there
    // while the logins cross comes after a packet that was refused.
    if (!agreed_ && mine_ && payload.text.find(text_) == std::string::npos) keepEarlier();
    // Accept equal or newer revision
    agreed_ = true;
    revision_ = payload.revision;
    text_ = payload.text;
    lastEditorDeskId_ = static_cast<uint32_t>(payload.authorDeskId);
    mine_ = false;
    cursorPos_ = payload.cursorPosition;
    return true;
}

void ScratchpadManager::startSession(uint32_t floor) {
    std::lock_guard<std::mutex> lock(mutex_);
    floor_ = floor;
    heard_ = false;
    agreed_ = false;
}

void ScratchpadManager::keepEarlier() {
    if (earlier_.find(text_) != std::string::npos) return;
    const bool add = !earlier_.empty() && text_.find(earlier_) == std::string::npos && earlier_.size() + text_.size() < kMaxScratchpadText;
    earlier_ = add ? earlier_ + "\n" + text_ : text_;
}

bool ScratchpadManager::checkKey(const DeskKey& key, bool withhold) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool aside = withhold && !text_.empty() && !(key && key == key_);
    if (aside) {
        keepEarlier();
        text_.clear();
        lastEditorDeskId_ = 0;
        cursorPos_ = 0;
        mine_ = false;
        unread_ = true;
    }
    if (withhold && !(key && key == key_)) {
        revision_ = 0;   // as a new set, so that this host's own text is taken whatever its revision
        ++otherHosts_;
    }
    key_ = key;
    return aside;
}

bool ScratchpadManager::unread() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return unread_;
}

uint32_t ScratchpadManager::otherHosts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return otherHosts_;
}

std::string ScratchpadManager::earlier() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return text_.find(earlier_) == std::string::npos ? earlier_ : std::string();
}

void ScratchpadManager::dropEarlier(const std::string& added) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (earlier_ == added) earlier_.clear();
}

ScratchpadUpdatePayload ScratchpadManager::current() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ScratchpadUpdatePayload payload;
    payload.revision = revision_;
    payload.authorDeskId = lastEditorDeskId_;
    payload.cursorPosition = cursorPos_;
    payload.text = text_;
    return payload;
}

bool ScratchpadManager::heard() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return heard_;
}

std::string ScratchpadManager::getText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    unread_ = false;
    return text_;
}

uint64_t ScratchpadManager::getRevision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<uint64_t>(revision_);
}

uint32_t ScratchpadManager::getLastEditor() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastEditorDeskId_;
}

uint32_t ScratchpadManager::getCursorPos() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cursorPos_;
}

void ScratchpadManager::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (revision_ < std::numeric_limits<uint32_t>::max()) {
        revision_++;
    }
    text_.clear();
    cursorPos_ = 0;
}

std::string ScratchpadManager::generateSnippet(const std::string& snippetType, uint32_t hostDeskId, const std::string& hostname) {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
#if defined(_WIN32)
    localtime_s(&tmBuf, &tt);
#else
    localtime_r(&tt, &tmBuf);
#endif
    char timeStr[64];
    std::strftime(timeStr, sizeof(timeStr), "%Y-%m-%d %H:%M:%S", &tmBuf);

    if (snippetType == "host" || snippetType == "host_info") {
        std::ostringstream ss;
        ss << "\n--- Host details ---\n";
        ss << "Host: " << (hostname.empty() ? "Remote Desktop" : hostname) << "\n";
        ss << "Desk ID: " << hostDeskId << "\n";
        ss << "Logged: " << timeStr << "\n";
        ss << "Status: In a remote session\n";
        ss << "-------------------------\n";
        return ss.str();
    } else if (snippetType == "security" || snippetType == "connection_stats") {
        std::ostringstream ss;
        ss << "\n--- Connection security ---\n";
        ss << "Encryption: AES-256-GCM with ECDH P-256\n";
        ss << "Connected by: 9-digit desk ID\n";
        ss << "Verified at: " << timeStr << "\n";
        ss << "---------------------------\n";
        return ss.str();
    } else if (snippetType == "timestamp") {
        std::ostringstream ss;
        ss << "[Timestamp: " << timeStr << "] ";
        return ss.str();
    }

    return "[" + std::string(timeStr) + "] Logged\n";
}

} // namespace cppdesk
