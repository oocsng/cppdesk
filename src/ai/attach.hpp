#pragma once

// A file of the person, before it goes to an AI. What it is is decided by its bytes, never by its name.

#include "ai_types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cppdesk::ai {

constexpr size_t kMaxFile = 30u * 1024 * 1024;
constexpr size_t kMaxPdf = 20u * 1024 * 1024;
constexpr size_t kMaxFileText = 100'000;   // characters of one file
constexpr size_t kMaxAskText = 200'000;    // of all files of a question

struct Attachment {
    AiFile file;
    AiPicture picture;    // when file.kind is Picture
    bool cut = false;     // the text is only its beginning
    bool keyOut = false;  // a key was taken out of the text or the name
    std::string why;      // for people; set when it cannot be added, and then there is nothing else
};

// maxPdf: less than kMaxPdf for an AI that takes less. shown: a picture's pixels as they are sent, for the preview.
Attachment readAttachment(const std::vector<uint8_t>& bytes, const std::string& name, size_t maxPdf = kMaxPdf, std::vector<uint8_t>* shown = nullptr);

std::string cleanName(std::string_view path);   // the name alone, at most 120 characters, its ending kept

size_t textChars(std::string_view utf8);
std::string firstChars(std::string_view utf8, size_t n);
// How many characters of each text go, when they are too long together: the short ones whole, the long ones alike
std::vector<size_t> textShares(const std::vector<size_t>& chars, size_t total = kMaxAskText);

} // namespace cppdesk::ai
