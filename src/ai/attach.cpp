#include "attach.hpp"
#include "json_text.hpp"
#include "office.hpp"
#include "picture.hpp"

#include "../core/secret_text.hpp"

#include <algorithm>
#include <cstring>
#include <new>
#include <numeric>
#include <optional>

namespace cppdesk::ai {

namespace {

constexpr size_t kMaxName = 120;
constexpr size_t kEnough = kMaxFileText * 4 + 4096;   // bytes of text that are looked at: more than the characters that can go
constexpr const char* kWhatWorks = " cannot be added. Pictures, PDF, Word, Excel, PowerPoint and text files work.";

bool begins(const std::vector<uint8_t>& file, std::string_view mark) { return file.size() >= mark.size() && std::memcmp(file.data(), mark.data(), mark.size()) == 0; }

bool endsIn(std::string_view name, std::string_view ending) {   // capitals count as small letters
    return name.size() >= ending.size() && std::equal(ending.begin(), ending.end(), name.end() - static_cast<std::ptrdiff_t>(ending.size()),
                                                      [](char e, char c) { return e == (c >= 'A' && c <= 'Z' ? c + 32 : c); });
}

// Text is what reads as text: UTF-8, or UTF-16 with its mark, and no zero in it
std::optional<std::string> textOf(const std::vector<uint8_t>& file, bool& cut) {
    const bool little = begins(file, "\xFF\xFE"), big = begins(file, "\xFE\xFF");
    std::string out;
    if (little || big) {
        if (file.size() % 2 != 0) return std::nullopt;
        const auto unit = [&](size_t at) { return static_cast<uint32_t>(little ? file[at] | file[at + 1] << 8 : file[at] << 8 | file[at + 1]); };
        for (size_t at = 2; at < file.size(); at += 2) {
            if (out.size() >= kEnough) { cut = true; break; }
            uint32_t c = unit(at);
            if (c >= 0xD800 && c < 0xDC00 && at + 4 <= file.size() && unit(at + 2) >= 0xDC00 && unit(at + 2) < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (unit(at + 2) - 0xDC00);
                at += 2;
            }
            if (c == 0 || (c >= 0xD800 && c < 0xE000)) return std::nullopt;
            if (c < 0x80) out += static_cast<char>(c);
            else {
                const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
                out += static_cast<char>((0xFF << (7 - more)) | (c >> (6 * more)));
                for (int i = more - 1; i >= 0; --i) out += static_cast<char>(0x80 | ((c >> (6 * i)) & 0x3F));
            }
        }
        return out;
    }
    const std::string_view all(reinterpret_cast<const char*>(file.data()) + (begins(file, "\xEF\xBB\xBF") ? 3 : 0),
                               file.size() - (begins(file, "\xEF\xBB\xBF") ? 3 : 0));
    if (all.find('\0') != std::string_view::npos || !validUtf8(all)) return std::nullopt;
    size_t keep = std::min(all.size(), kEnough);
    while (keep < all.size() && keep > 0 && (static_cast<unsigned char>(all[keep]) & 0xC0) == 0x80) --keep;
    cut = keep < all.size();
    return std::string(all.substr(0, keep));
}

// Hidden characters go first: they could keep a key from being recognised. The length goes last: it could cut a key in half.
void fit(Attachment& a, const std::string& raw) {
    const std::string clean = cleanText(raw, std::string::npos);
    std::string text = withoutKeys(clean);
    a.keyOut = a.keyOut || text != clean;
    if (textChars(text) > kMaxFileText) {
        text = firstChars(text, kMaxFileText);
        a.cut = true;
    }
    a.file.text = std::move(text);
}

} // namespace

size_t textChars(std::string_view utf8) {
    return static_cast<size_t>(std::count_if(utf8.begin(), utf8.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

std::string firstChars(std::string_view utf8, size_t n) {
    for (size_t at = 0; at < utf8.size(); ++at) {
        if ((static_cast<unsigned char>(utf8[at]) & 0xC0) == 0x80) continue;
        if (n-- == 0) return std::string(utf8.substr(0, at));
    }
    return std::string(utf8);
}

std::vector<size_t> textShares(const std::vector<size_t>& chars, size_t total) {
    std::vector<size_t> order(chars.size()), out(chars.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return chars[a] < chars[b]; });
    for (size_t k = 0; k < order.size(); ++k) {
        out[order[k]] = std::min(chars[order[k]], total / (order.size() - k));
        total -= out[order[k]];
    }
    return out;
}

std::string cleanName(std::string_view path) {
    if (const size_t at = path.find_last_of("/\\"); at != std::string_view::npos) path.remove_prefix(at + 1);
    std::string name = cleanText(path, std::string::npos);
    std::erase_if(name, [](char c) { return c == '\n' || c == '\t'; });
    name = withoutKeys(name);
    if (textChars(name) > kMaxName) {
        const size_t dot = name.rfind('.');
        const std::string ending = dot != std::string::npos && name.size() - dot <= 16 ? name.substr(dot) : std::string();
        name = firstChars(name, kMaxName - textChars(ending)) + ending;
    }
    return name.empty() ? "file" : name;
}

Attachment readAttachment(const std::vector<uint8_t>& bytes, const std::string& name, size_t maxPdf, std::vector<uint8_t>* shown) {
    Attachment a;
    a.file.name = cleanName(name);
    a.keyOut = a.file.name.find("[key removed]") != std::string::npos;
    const auto refuse = [&](const std::string& why) {
        Attachment no;
        no.why = why;
        return no;
    };
    const std::string& n = a.file.name;
    if (bytes.empty()) return refuse(n + " is empty.");
    if (bytes.size() > kMaxFile) return refuse(n + " is too large. A file can be at most 30 MB.");
    try {
        if (looksLikePicture(bytes)) {
            std::string why;
            a.file.kind = FileKind::Picture;
            a.picture = readPicture(bytes, kOwnPictureLongSide, why, shown);
            return a.picture.png.empty() ? refuse(why) : a;
        }
        if (begins(bytes, "%PDF-")) {
            const size_t most = std::min(maxPdf, kMaxPdf);
            if (bytes.size() > most) return refuse(n + (most < kMaxPdf ? " is too large. Claude Code takes a PDF of at most " + std::to_string(most / 1'000'000) + " MB."
                                                                       : " is too large. A PDF can be at most 16 MB."));
            a.file.kind = FileKind::Pdf;
            a.file.pdf = std::make_shared<const std::vector<uint8_t>>(bytes);
            return a;
        }
        const std::string password = n + " is protected with a password, so it cannot be read.";
        // Office puts a file with a password into the container of its old formats
        if (begins(bytes, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1")) return refuse(endsIn(n, ".docx") || endsIn(n, ".xlsx") || endsIn(n, ".pptx") ? password : n + kWhatWorks);
        if (begins(bytes, "PK\x03\x04") || begins(bytes, "PK\x05\x06")) {
            const OfficeText got = readOffice(bytes, kEnough);
            if (got.fail == OfficeFail::NotOffice) return refuse(n + kWhatWorks);
            if (got.fail == OfficeFail::Password) return refuse(password);
            if (got.fail == OfficeFail::TooLarge) return refuse(n + " is too large when it is unpacked.");
            if (got.fail != OfficeFail::None) return refuse(n + " cannot be read.");
            a.file.kind = got.kind;
            fit(a, got.text);
            a.cut = a.cut || got.text.size() > kEnough;
            return a.file.text.empty() ? refuse(n + " has no text that could be taken out.") : a;
        }
        const std::optional<std::string> text = textOf(bytes, a.cut);
        if (!text) return refuse(n + kWhatWorks);
        fit(a, *text);
        return a.file.text.empty() ? refuse(n + " is empty.") : a;
    } catch (const std::bad_alloc&) {
        return refuse(n + " is too large.");
    }
}

} // namespace cppdesk::ai
