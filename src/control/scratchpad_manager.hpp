#pragma once

#include <array>
#include <optional>
#include <string>
#include <mutex>
#include <cstdint>
#include "../core/protocol.hpp"

namespace cppdesk {

class ScratchpadManager {
public:
    ScratchpadManager() = default;

    // Local text edit: increments monotonic revision counter and updates state
    ScratchpadUpdatePayload updateLocalText(const std::string& newText, uint32_t localDeskId, uint32_t cursorPos = 0);

    // Remote text edit: only accepted if payload.revision >= current revision
    bool handleRemoteUpdate(const ScratchpadUpdatePayload& payload);

    // A session with the desk these notes belong to starts. The next local edit gets a revision above floor, because an
    // older version there may hold a higher one from another desk and refuses lower ones without a word.
    void startSession(uint32_t floor);
    // The key that desk has proven, if any. withhold: the text is set aside unless it was written with that same key;
    // true if that was done.
    using DeskKey = std::optional<std::array<uint8_t, 64>>;
    bool checkKey(const DeskKey& key, bool withhold);
    bool unread() const;           // ...and nobody has read the text since: an edit made now would bring the old one back
    uint32_t otherHosts() const;   // how often a host came without the key of the one before it
    std::string earlier() const;   // set aside, or replaced by what the other side wrote meanwhile; empty if it is in the text again
    void dropEarlier(const std::string& added);   // it is in the notes now

    ScratchpadUpdatePayload current() const;
    bool heard() const;   // the other side has sent its notes in this session, so it knows our revision and we know its

    // Accessors
    std::string getText() const;
    uint64_t getRevision() const;
    uint32_t getLastEditor() const;
    uint32_t getCursorPos() const;

    // Reset buffer
    void clear();

    // Quick diagnostic snippet generator for common remote desktop admin workflows
    static std::string generateSnippet(const std::string& snippetType, uint32_t hostDeskId = 0, const std::string& hostname = "");

private:
    mutable std::mutex mutex_;
    std::string        text_;
    uint32_t           revision_ = 0;
    uint32_t           lastEditorDeskId_ = 0;
    uint32_t           cursorPos_ = 0;
    uint32_t           floor_ = 0;
    bool               heard_ = false;
    bool               agreed_ = false;   // in this session a text from the other side was accepted
    bool               mine_ = false;     // the last edit was made here
    DeskKey            key_;              // text_ was written with the desk that has it
    uint32_t           otherHosts_ = 0;
    std::string        earlier_;
    mutable bool       unread_ = false;

    void keepEarlier();   // mutex_ held
};

} // namespace cppdesk
