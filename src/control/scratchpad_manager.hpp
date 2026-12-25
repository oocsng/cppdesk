#pragma once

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
};

} // namespace cppdesk
