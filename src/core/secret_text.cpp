#include "secret_text.hpp"

#include <algorithm>
#include <iterator>

namespace cppdesk {

namespace {

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }
bool isAlnum(char c) { return isDigit(c) || isUpper(c) || (c >= 'a' && c <= 'z'); }
bool isKeyChar(char c) { return isAlnum(c) || c == '-' || c == '_'; }

// "sk-learn-for-beginners", "sk-<uuid>" and "sk-proj-Budget-2026" are short words; the random part of a key is not: it has a
// long run, or, where the prefix already says a lot, a capital inside a word.
bool looksRandom(std::string_view s, bool capitalIsEnough) {
    size_t run = 0, longest = 0;
    for (const char c : s) {
        if (capitalIsEnough && run > 0 && isUpper(c)) return true;
        run = isAlnum(c) ? run + 1 : 0;
        longest = std::max(longest, run);
    }
    return longest >= 16;
}

bool isKey(std::string_view word) {
    struct Shape { std::string_view prefix; size_t rest; };   // rest: the fewest characters after the prefix
    static constexpr Shape shapes[] = {
        { "sk-ant-", 10 }, { "sk-proj-", 10 }, { "sk-svcacct-", 10 }, { "sk-", 32 },
        { "AIza", 35 }, { "xai-", 40 }, { "ghp_", 30 }, { "github_pat_", 30 },
    };
    return std::any_of(std::begin(shapes), std::end(shapes), [word](const Shape& s) {
        return word.starts_with(s.prefix) && word.size() >= s.prefix.size() + s.rest && looksRandom(word.substr(s.prefix.size()), s.prefix != "sk-");
    });
}

// ".png" and the like after the word: a file name. A full stop that ends a sentence is not.
// shortcut: a key, a full stop and a short word with no space between ("KEY.Use") is taken for a file name and goes; look at
// the word itself if that turns up in use.
bool hasExtension(std::string_view after) {
    if (after.empty() || after[0] != '.') return false;
    size_t n = 1;
    while (n < after.size() && isAlnum(after[n])) ++n;
    return n >= 2 && n <= 9;
}

// The first key at or after `from`; an empty view at the end of the text when there is none
std::string_view nextKey(std::string_view text, size_t from) {
    while (from < text.size()) {
        if (!isKeyChar(text[from])) { ++from; continue; }
        // A line end written out in JSON or code: the n of "\n" is not part of the word
        if (from > 0 && text[from - 1] == '\\' && (text[from] == 'n' || text[from] == 'r' || text[from] == 't')) ++from;
        size_t end = from;
        while (end < text.size() && isKeyChar(text[end])) ++end;
        const std::string_view word = text.substr(from, end - from);
        if (isKey(word) && !hasExtension(text.substr(end))) return word;
        from = end;
    }
    return text.substr(text.size());
}

} // namespace

bool looksLikeApiKey(std::string_view text) { return !nextKey(text, 0).empty(); }

std::string withoutKeys(std::string text) {
    std::string out;
    size_t pos = 0;
    for (;;) {
        const std::string_view key = nextKey(text, pos);
        const size_t at = static_cast<size_t>(key.data() - text.data());
        out.append(text, pos, at - pos);
        if (key.empty()) return out;
        out += "[key removed]";
        pos = at + key.size();
    }
}

} // namespace cppdesk
