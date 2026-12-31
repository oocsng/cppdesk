#pragma once

// The text of a .docx, .xlsx or .pptx file, taken out on this PC. The file is hostile until shown otherwise: everything has a
// limit, nothing is written anywhere, and XML gets no entities but the five of its own and numbers.

#include "ai_types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace cppdesk::ai {

constexpr size_t kMaxZipEntries = 2000;
constexpr size_t kMaxUnpacked = 20u * 1024 * 1024;
constexpr size_t kMaxRatio = 200;   // unpacked to packed

enum class OfficeFail : uint8_t { None, NotOffice, Broken, Password, TooLarge };

struct OfficeText {
    OfficeFail fail = OfficeFail::NotOffice;
    FileKind kind = FileKind::Word;
    std::string text;    // not cleaned yet; may be longer than maxBytes by a little
};

// maxBytes: reading stops once the text is this long
OfficeText readOffice(const std::vector<uint8_t>& file, size_t maxBytes);

namespace detail {
// RFC 1951. True when the whole stream was there and gave at most maxOut bytes; out never gets more.
bool inflateRaw(const uint8_t* in, size_t n, std::vector<uint8_t>& out, size_t maxOut);
}

} // namespace cppdesk::ai
