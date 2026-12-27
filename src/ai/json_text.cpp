#include "json_text.hpp"

#include "../core/crypto_compat.hpp"

#include <cstdlib>
#include <iterator>

namespace cppdesk::ai {

namespace {

constexpr int kMaxDepth = 32;
constexpr size_t kMaxValues = 200000;   // the longest list of models has some 60 for each of 1000

void addUtf8(std::string& out, uint32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

class Reader {
public:
    explicit Reader(std::string_view s) : s_(s) {}

    bool whole(Json& out) {
        if (!value(out, 0)) return false;
        space();
        return at_ == s_.size();
    }

private:
    char peek() const { return at_ < s_.size() ? s_[at_] : '\0'; }
    void space() {
        while (at_ < s_.size() && (s_[at_] == ' ' || s_[at_] == '\t' || s_[at_] == '\n' || s_[at_] == '\r')) ++at_;
    }
    bool take(char c) {
        space();
        if (peek() != c) return false;
        ++at_;
        return true;
    }
    bool word(std::string_view w) {
        if (s_.substr(at_, w.size()) != w) return false;
        at_ += w.size();
        return true;
    }

    bool value(Json& out, int depth) {
        if (depth > kMaxDepth || ++values_ > kMaxValues) return false;
        space();
        const char c = peek();
        if (c == '"') {
            out.kind = Json::Kind::Text;
            return string(out.text);
        }
        if (c == '{' || c == '[') {
            const bool object = c == '{';
            const char end = object ? '}' : ']';
            out.kind = object ? Json::Kind::Object : Json::Kind::List;
            ++at_;
            if (take(end)) return true;
            do {
                if (object) {
                    space();
                    if (!string(out.names.emplace_back()) || !take(':')) return false;
                }
                if (!value(out.items.emplace_back(), depth + 1)) return false;
            } while (take(','));
            return take(end);
        }
        if (c == 't' || c == 'f') {
            out.kind = Json::Kind::Bool;
            out.yes = c == 't';
            return word(out.yes ? "true" : "false");
        }
        if (c == 'n') return word("null");
        return numberValue(out);
    }

    bool numberValue(Json& out) {
        const size_t from = at_;
        while (at_ < s_.size() && std::string_view("0123456789+-.eE").find(s_[at_]) != std::string_view::npos) ++at_;
        const std::string digits(s_.substr(from, at_ - from));
        if (digits.empty() || digits.size() > 64) return false;
        char* end = nullptr;
        out.kind = Json::Kind::Number;
        out.number = std::strtod(digits.c_str(), &end);
        return end == digits.c_str() + digits.size();
    }

    bool hex4(uint32_t& out) {
        if (s_.size() - at_ < 4) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[at_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool string(std::string& out) {
        if (peek() != '"') return false;
        ++at_;
        if (const size_t end = s_.find('"', at_); end != std::string_view::npos) out.reserve(end - at_);   // a login that grows would leave copies behind
        while (at_ < s_.size()) {
            const char c = s_[at_++];
            if (c == '"') return true;
            if (c != '\\') {
                if (static_cast<unsigned char>(c) < 0x20) return false;
                out += c;
                continue;
            }
            if (at_ >= s_.size()) return false;
            switch (s_[at_++]) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t u = 0;
                    if (!hex4(u)) return false;
                    if (u >= 0xD800 && u < 0xDC00 && s_.substr(at_, 2) == "\\u") {
                        const size_t back = at_;
                        uint32_t low = 0;
                        at_ += 2;
                        if (!hex4(low)) return false;
                        if (low >= 0xDC00 && low < 0xE000) u = 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00);
                        else at_ = back;
                    }
                    addUtf8(out, u >= 0xD800 && u < 0xE000 ? 0xFFFD : u);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    std::string_view s_;
    size_t at_ = 0;
    size_t values_ = 0;
};

// Reads one character; false when the bytes are not UTF-8, and then only the first byte is passed
bool nextChar(std::string_view s, size_t& at, uint32_t& c) {
    const auto byte = [&](size_t i) { return static_cast<unsigned char>(s[i]); };
    const unsigned char b = byte(at);
    const size_t more = b < 0x80 ? 0 : (b & 0xE0) == 0xC0 ? 1 : (b & 0xF0) == 0xE0 ? 2 : (b & 0xF8) == 0xF0 ? 3 : 9;
    if (more == 9 || s.size() - at <= more) { ++at; return false; }
    c = more == 0 ? b : b & (0x3Fu >> more);
    for (size_t i = 1; i <= more; ++i) {
        if ((byte(at + i) & 0xC0) != 0x80) { ++at; return false; }
        c = (c << 6) | (byte(at + i) & 0x3F);
    }
    static constexpr uint32_t kLeast[] = { 0, 0x80, 0x800, 0x10000 };
    if (c < kLeast[more] || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) { ++at; return false; }
    at += more + 1;
    return true;
}

// What nobody can see on the screen, or what turns the text around it: a place to hide words for the AI or for the reader
bool isHidden(uint32_t c) {
    static constexpr struct { uint32_t from, to; } kHidden[] = {
        { 0x00, 0x08 }, { 0x0B, 0x1F }, { 0x7F, 0x9F }, { 0xAD, 0xAD }, { 0x034F, 0x034F }, { 0x061C, 0x061C }, { 0x115F, 0x1160 },
        { 0x17B4, 0x17B5 }, { 0x180B, 0x180F }, { 0x200B, 0x200F }, { 0x202A, 0x202E }, { 0x2060, 0x206F }, { 0x3164, 0x3164 },
        { 0xFE00, 0xFE0F }, { 0xFEFF, 0xFEFF }, { 0xFFA0, 0xFFA0 }, { 0xFFF0, 0xFFFB }, { 0x1BCA0, 0x1BCA3 },
        { 0x1D173, 0x1D17A }, { 0xE0000, 0xE0FFF },
    };
    for (const auto& h : kHidden) if (c >= h.from && c <= h.to) return true;
    return false;
}

} // namespace

const Json& Json::at(std::string_view name) const {
    static const Json none;
    for (size_t i = 0; i < names.size() && i < items.size(); ++i) if (names[i] == name) return items[i];
    return none;
}

uint32_t Json::count() const { return kind == Kind::Number && number >= 0 && number < 4e9 ? static_cast<uint32_t>(number) : 0; }

std::optional<Json> readJson(std::string_view text) {
    Json out;
    if (!Reader(text).whole(out)) return std::nullopt;
    return out;
}

void wipeJson(Json& json) {
    crypto_secure_zero(json.text.data(), json.text.size());
    for (Json& j : json.items) wipeJson(j);
}

std::string jsonText(std::string_view utf8) {
    std::string out = "\"";
    for (const char c : utf8) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (static_cast<unsigned char>(c) < 0x20) {
            static const char* hex = "0123456789abcdef";
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            out += c;
        }
    }
    return out + '"';
}

bool validUtf8(std::string_view text) {
    uint32_t c = 0;
    for (size_t at = 0; at < text.size();) if (!nextChar(text, at, c)) return false;
    return true;
}

std::string cleanText(std::string_view text, size_t maxBytes) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        uint32_t c = 0;
        if (!nextChar(text, at, c)) c = 0xFFFD;
        if (c == 0x2028 || c == 0x2029 || c == 0x85) c = '\n';
        if (isHidden(c)) continue;
        const size_t before = out.size();
        addUtf8(out, c);
        if (out.size() > maxBytes) {
            out.resize(before);
            break;
        }
    }
    return out;
}

} // namespace cppdesk::ai
