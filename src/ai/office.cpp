#include "office.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <string_view>
#include <utility>

namespace cppdesk::ai {

namespace detail {

bool inflateRaw(const uint8_t* in, size_t n, std::vector<uint8_t>& out, size_t maxOut) {
    out.clear();
    size_t at = 0;
    uint32_t held = 0;
    unsigned count = 0;
    bool ok = true;
    const auto bits = [&](unsigned want) {
        while (count < want) {
            if (at == n) { ok = false; return 0u; }
            held |= uint32_t(in[at++]) << count;
            count += 8;
        }
        const uint32_t v = held & ((1u << want) - 1);
        held >>= want;
        count -= want;
        return v;
    };
    struct Codes { std::array<uint16_t, 16> count{}; std::array<uint16_t, 320> symbol{}; };
    const auto codes = [](const uint8_t* lengths, size_t size) {
        Codes c;
        size_t next = 0;
        for (size_t len = 1; len < 16; ++len)
            for (size_t s = 0; s < size; ++s) if (lengths[s] == len) { ++c.count[len]; c.symbol[next++] = static_cast<uint16_t>(s); }
        return c;
    };
    const auto read = [&](const Codes& c) {
        int code = 0, first = 0, index = 0;
        for (size_t len = 1; len < 16 && ok; ++len) {
            code |= static_cast<int>(bits(1));
            const int here = c.count[len];
            if (code - here < first) return static_cast<unsigned>(c.symbol[static_cast<size_t>(index + code - first)]);
            index += here;
            first = (first + here) << 1;
            code <<= 1;
        }
        ok = false;
        return 0u;
    };
    for (bool last = false; !last;) {
        if (readStopped()) return false;
        last = bits(1) != 0;
        const unsigned kind = bits(2);
        if (!ok || kind == 3) return false;
        if (kind == 0) {
            held = 0;
            count = 0;   // on to the next whole byte
            const unsigned len = bits(16), inverse = bits(16);
            if (!ok || (len ^ 0xFFFF) != inverse || len > n - at || len > maxOut - out.size()) return false;
            out.insert(out.end(), in + at, in + at + len);
            at += len;
            continue;
        }
        std::array<uint8_t, 320> lengths{};
        unsigned literals = 288, distances = 30;
        if (kind == 1) {
            std::fill_n(lengths.begin(), 288, uint8_t(8));
            std::fill_n(lengths.begin() + 144, 112, uint8_t(9));
            std::fill_n(lengths.begin() + 256, 24, uint8_t(7));
            std::fill_n(lengths.begin() + 288, 30, uint8_t(5));
        } else {
            literals = bits(5) + 257;
            distances = bits(5) + 1;
            const unsigned some = bits(4) + 4;
            constexpr uint8_t kOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
            for (unsigned i = 0; i < some; ++i) lengths[kOrder[i]] = static_cast<uint8_t>(bits(3));
            const Codes c = codes(lengths.data(), 19);
            lengths = {};
            for (unsigned i = 0; ok && i < literals + distances;) {
                const unsigned s = read(c);
                if (s < 16) { lengths[i++] = static_cast<uint8_t>(s); continue; }
                if (s == 16 && i == 0) return false;
                const uint8_t again = s == 16 ? lengths[i - 1] : uint8_t(0);
                unsigned times = s == 16 ? 3 + bits(2) : s == 17 ? 3 + bits(3) : 11 + bits(7);
                if (times > literals + distances - i) return false;
                while (times--) lengths[i++] = again;
            }
        }
        const Codes lit = codes(lengths.data(), literals), dist = codes(lengths.data() + literals, distances);
        for (;;) {
            const unsigned s = read(lit);
            if (!ok || readStopped()) return false;
            if (s == 256) break;
            if (s < 256) {
                if (out.size() == maxOut) return false;
                out.push_back(static_cast<uint8_t>(s));
                continue;
            }
            const unsigned k = s - 257;
            if (k > 28) return false;
            const unsigned extra = k < 8 || k == 28 ? 0 : k / 4 - 1;
            const size_t len = (k == 28 ? 258 : k < 8 ? 3 + k : 3 + ((4 + k % 4) << extra)) + bits(extra);
            const unsigned d = read(dist);
            if (!ok || d > 29) return false;
            const unsigned more = d < 4 ? 0 : d / 2 - 1;
            const size_t back = (d < 4 ? 1 + d : 1 + ((2 + d % 2) << more)) + bits(more);
            if (!ok || back > out.size() || len > maxOut - out.size()) return false;
            for (size_t i = 0; i < len; ++i) out.push_back(out[out.size() - back]);
        }
    }
    return true;
}

} // namespace detail

namespace {

// ---- The zip

class Zip {
public:
    explicit Zip(const std::vector<uint8_t>& file) : file_(file) {}

    // Its list of entries: each in its own place before the list, none reaching into another
    OfficeFail open() {
        if (file_.size() < 22) return OfficeFail::Broken;
        size_t end = file_.size() - 22;
        const size_t least = end - std::min<size_t>(end, 0xFFFF);
        while (u32(end) != 0x06054B50) {
            if (end == least) return OfficeFail::Broken;
            --end;
        }
        const size_t count = u16(end + 10), listSize = u32(end + 12);
        size_t at = u32(end + 16);
        if (count > kMaxZipEntries) return OfficeFail::TooLarge;
        if (at > end || listSize > end - at) return OfficeFail::Broken;
        const size_t list = at, listEnd = at + listSize;
        std::vector<std::pair<size_t, size_t>> taken;
        for (size_t i = 0; i < count; ++i) {
            if (listEnd - at < 46 || u32(at) != 0x02014B50) return OfficeFail::Broken;
            Entry e;
            e.flags = u16(at + 8);
            e.method = u16(at + 10);
            e.packed = u32(at + 20);
            e.size = u32(at + 24);
            const size_t name = u16(at + 28), rest = size_t(u16(at + 30)) + u16(at + 32), local = u32(at + 42);
            if (listEnd - at - 46 < name + rest) return OfficeFail::Broken;
            if (local > list || list - local < 30 || u32(local) != 0x04034B50) return OfficeFail::Broken;
            e.at = local + 30 + u16(local + 26) + u16(local + 28);
            if (e.at > list || e.packed > list - e.at) return OfficeFail::Broken;
            taken.push_back({ local, e.at + e.packed });
            entries_.emplace(std::string(reinterpret_cast<const char*>(file_.data()) + at + 46, name), e);
            at += 46 + name + rest;
        }
        std::sort(taken.begin(), taken.end());
        for (size_t i = 1; i < taken.size(); ++i) if (taken[i].first < taken[i - 1].second) return OfficeFail::Broken;
        return OfficeFail::None;
    }
    bool has(const std::string& name) const { return entries_.count(name) != 0; }
    // An entry, unpacked. fail() says why when it gives nothing.
    std::string read(const std::string& name) {
        const auto it = entries_.find(name);
        if (it == entries_.end()) return no(OfficeFail::Broken);
        Entry& e = it->second;
        if (std::exchange(e.read, true)) return no(OfficeFail::Broken);   // no real file asks twice, and a list of sheets could ask 2000 times
        if (e.flags & 1) return no(OfficeFail::Password);
        if (e.size > kMaxUnpacked - unpacked_) return no(OfficeFail::TooLarge);
        if (e.size > std::max<size_t>(size_t(e.packed) * kMaxRatio, 64 * 1024)) return no(OfficeFail::TooLarge);   // a small entry may be all blanks
        unpacked_ += e.size;
        const uint8_t* from = file_.data() + e.at;
        if (e.method == 0) return e.packed == e.size ? std::string(from, from + e.size) : no(OfficeFail::Broken);
        std::vector<uint8_t> out;
        if (e.method != 8 || !detail::inflateRaw(from, e.packed, out, e.size) || out.size() != e.size) return no(OfficeFail::Broken);
        return std::string(out.begin(), out.end());
    }
    OfficeFail fail() const { return fail_; }

private:
    struct Entry { uint16_t flags = 0, method = 0; uint32_t packed = 0, size = 0; size_t at = 0; bool read = false; };
    uint16_t u16(size_t at) const { return static_cast<uint16_t>(file_[at] | file_[at + 1] << 8); }
    uint32_t u32(size_t at) const { return uint32_t(u16(at)) | uint32_t(u16(at + 2)) << 16; }
    std::string no(OfficeFail why) {
        if (fail_ == OfficeFail::None) fail_ = why;
        return {};
    }

    const std::vector<uint8_t>& file_;
    std::map<std::string, Entry> entries_;
    size_t unpacked_ = 0;
    OfficeFail fail_ = OfficeFail::None;
};

// ---- XML, as far as the three readers need it

struct Tag {
    std::string_view full, name, attributes;   // name: without its prefix
    bool closes = false, empty = false;
};

// The next tag, and the text before it. False at the end; comments, declarations and a DOCTYPE are passed over.
class Xml {
public:
    explicit Xml(std::string_view s) : s_(s) {}

    bool next(std::string_view& text, Tag& tag) {
        while (!detail::readStopped()) {
            const size_t open = s_.find('<', at_);
            if (open == std::string_view::npos) return false;
            text = s_.substr(at_, open - at_);
            if (s_.substr(open, 4) == "<!--") {
                const size_t end = s_.find("-->", open + 4);
                if (end == std::string_view::npos) return false;
                at_ = end + 3;
                continue;
            }
            const size_t close = s_.find('>', open + 1);
            if (close == std::string_view::npos) return false;
            at_ = close + 1;
            std::string_view in = s_.substr(open + 1, close - open - 1);
            if (in.empty() || in[0] == '!' || in[0] == '?') continue;
            tag = {};
            if (in[0] == '/') { tag.closes = true; in.remove_prefix(1); }
            if (!in.empty() && in.back() == '/') { tag.empty = true; in.remove_suffix(1); }
            const size_t space = std::min(in.find_first_of(" \t\r\n"), in.size());
            tag.full = in.substr(0, space);
            tag.attributes = in.substr(space);
            const size_t colon = tag.full.find(':');
            tag.name = colon == std::string_view::npos ? tag.full : tag.full.substr(colon + 1);
            return true;
        }
        return false;
    }

private:
    std::string_view s_;
    size_t at_ = 0;
};

// The five entities of XML and numbers; anything else stays as it is written
void addText(std::string& out, std::string_view raw) {
    for (size_t at = 0; at < raw.size();) {
        const size_t amp = std::min(raw.find('&', at), raw.size());
        out.append(raw.substr(at, amp - at));
        if (amp == raw.size()) return;
        const size_t end = raw.substr(amp, 12).find(';');
        const std::string_view name = end == std::string_view::npos ? std::string_view{} : raw.substr(amp + 1, end - 1);
        uint32_t c = name == "amp" ? '&' : name == "lt" ? '<' : name == "gt" ? '>' : name == "quot" ? '"' : name == "apos" ? '\'' : 0;
        if (name.size() > 1 && name[0] == '#') {
            const uint32_t base = name[1] == 'x' ? 16 : 10;
            uint32_t v = 0;
            size_t i = base == 16 ? 2 : 1;
            for (; i < name.size() && v <= 0x10FFFF; ++i) {
                const char d = name[i];
                const uint32_t digit = d >= '0' && d <= '9' ? uint32_t(d - '0') : d >= 'a' && d <= 'f' ? uint32_t(d - 'a') + 10 : d >= 'A' && d <= 'F' ? uint32_t(d - 'A') + 10 : 99;
                if (digit >= base) break;
                v = v * base + digit;
            }
            if (i == name.size() && v <= 0x10FFFF && (v < 0xD800 || v >= 0xE000)) c = v;
        }
        if (c == 0) {
            out += '&';
            at = amp + 1;
            continue;
        }
        if (c < 0x80) out += static_cast<char>(c);
        else {
            const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
            out += static_cast<char>((0xFF << (7 - more)) | (c >> (6 * more)));
            for (int i = more - 1; i >= 0; --i) out += static_cast<char>(0x80 | ((c >> (6 * i)) & 0x3F));
        }
        at = amp + end + 1;
    }
}

std::string attribute(std::string_view all, std::string_view name) {
    for (size_t at = 0, begin = 0; (at = all.find('=', at)) != std::string_view::npos;) {   // begin: never back over an earlier one
        size_t before = at;
        while (before > begin && all[before - 1] == ' ') --before;
        size_t from = before;
        while (from > begin && std::string_view(" \t\r\n").find(all[from - 1]) == std::string_view::npos) --from;
        size_t open = at + 1;
        while (open < all.size() && all[open] == ' ') ++open;
        if (open >= all.size() || (all[open] != '"' && all[open] != '\'')) return {};
        const size_t close = all.find(all[open], open + 1);
        if (close == std::string_view::npos) return {};
        if (all.substr(from, before - from) == name) {
            std::string out;
            addText(out, all.substr(open + 1, close - open - 1));
            return out;
        }
        at = begin = close + 1;
    }
    return {};
}

// ---- The three readers

std::string word(Zip& zip, size_t maxBytes) {
    const std::string part = zip.read("word/document.xml");
    Xml xml(part);
    std::string out;
    std::string_view text;
    Tag tag;
    int tabStops = 0, fallback = 0, cells = 0;   // cells: how deep in tables
    while (out.size() <= maxBytes && xml.next(text, tag)) {
        if (tag.name == "Fallback") {   // the same words once more, for old programs
            if (!tag.empty) fallback += tag.closes ? -1 : 1;
            continue;
        }
        if (fallback > 0) continue;
        if (tag.closes && tag.name == "t") addText(out, text);
        else if (tag.name == "tabs") { if (!tag.empty) tabStops += tag.closes ? -1 : 1; }
        else if (tag.name == "tab" && !tag.closes && tabStops == 0) out += '\t';
        else if ((tag.name == "br" || tag.name == "cr") && !tag.closes) out += cells > 0 ? ' ' : '\n';
        else if (tag.name == "p" && (tag.closes || tag.empty)) out += cells > 0 ? ' ' : '\n';
        else if (tag.name == "tc") {
            if (!tag.closes) cells += tag.empty ? 0 : 1;
            else {
                if (cells > 0) --cells;
                if (out.ends_with(' ')) out.pop_back();
                out += '\t';
            }
        } else if (tag.name == "tr" && tag.closes) {
            if (out.ends_with('\t')) out.pop_back();
            out += '\n';
        }
    }
    return out;
}

// "rId2" -> "worksheets/sheet1.xml", as the zip names it. Only ever looked up in the zip.
std::map<std::string, std::string> targets(Zip& zip, const std::string& folder, const std::string& file) {
    const std::string part = zip.read(folder + "_rels/" + file + ".rels");
    Xml xml(part);
    std::map<std::string, std::string> out;
    std::string_view text;
    Tag tag;
    while (xml.next(text, tag)) {
        if (tag.name != "Relationship" || tag.closes) continue;
        const std::string to = attribute(tag.attributes, "Target");
        out[attribute(tag.attributes, "Id")] = to.starts_with('/') ? to.substr(1) : folder + to;
    }
    return out;
}

// The tags named "name" of a list, with the value of one of their attributes and of the one that ends in ":id"
std::vector<std::pair<std::string, std::string>> listed(const std::string& part, std::string_view name, std::string_view value) {
    Xml xml(part);
    std::vector<std::pair<std::string, std::string>> out;
    std::string_view text;
    Tag tag;
    while (out.size() < kMaxZipEntries && xml.next(text, tag)) {
        if (tag.name != name || tag.closes) continue;
        std::string id = attribute(tag.attributes, "r:id");
        out.push_back({ attribute(tag.attributes, value), std::move(id) });
    }
    return out;
}

std::string excel(Zip& zip, size_t maxBytes) {
    const auto sheets = listed(zip.read("xl/workbook.xml"), "sheet", "name");
    const auto where = targets(zip, "xl/", "workbook.xml");

    std::vector<std::string> shared;
    if (zip.has("xl/sharedStrings.xml")) {
        const std::string part = zip.read("xl/sharedStrings.xml");
        Xml xml(part);
        std::string_view text;
        Tag tag;
        int phonetic = 0;
        while (xml.next(text, tag)) {
            if (tag.name == "si" && !tag.closes) shared.emplace_back();
            else if (tag.name == "rPh") { if (!tag.empty) phonetic += tag.closes ? -1 : 1; }
            else if (tag.name == "t" && tag.closes && phonetic == 0 && !shared.empty()) addText(shared.back(), text);
        }
    }

    std::string out;
    for (const auto& [sheet, id] : sheets) {
        if (out.size() > maxBytes || zip.fail() != OfficeFail::None) break;
        const auto at = where.find(id);
        if (at == where.end()) continue;
        out += "Sheet: " + sheet + "\n";
        const std::string part = zip.read(at->second);
        Xml xml(part);
        std::string_view text;
        Tag tag;
        std::string type, value, row;
        size_t column = 0, next = 0;   // next: the column after the last cell of the row, from 0
        while (out.size() + row.size() <= maxBytes && xml.next(text, tag)) {
            if (tag.name == "row") {
                if (!row.empty()) out += row + "\n";   // also of a row that never closed, or it is made again and again
                row.clear();
                next = 0;
            } else if (tag.name == "c" && !tag.closes) {
                type = attribute(tag.attributes, "t");
                column = 0;
                for (const char c : attribute(tag.attributes, "r")) {
                    if (c < 'A' || c > 'Z' || column > 16384) break;
                    column = column * 26 + static_cast<size_t>(c - 'A' + 1);
                }
                column = column > 0 ? column - 1 : next;
                value.clear();
            } else if ((tag.name == "v" || tag.name == "t") && tag.closes) {
                addText(value, text);
            } else if (tag.name == "c" && tag.closes) {
                if (type == "s") {
                    size_t i = 0;
                    for (const char c : value) if (c >= '0' && c <= '9' && i < shared.size()) i = i * 10 + static_cast<size_t>(c - '0');
                    value = i < shared.size() ? shared[i] : std::string();
                } else if (type == "b") {
                    value = value == "1" ? "TRUE" : "FALSE";
                }
                if (value.empty()) continue;
                if (next > 0 || column > 0) row.append(std::min<size_t>(column >= next ? column - next + (next > 0) : 1, 100), '\t');
                row += value;
                next = column + 1;
            }
        }
        if (!row.empty()) out += row + "\n";   // a row that alone is over the limit: taken, so that it is told as cut
    }
    return out;
}

std::string powerPoint(Zip& zip, size_t maxBytes) {
    const auto slides = listed(zip.read("ppt/presentation.xml"), "sldId", "id");
    const auto where = targets(zip, "ppt/", "presentation.xml");
    std::string out;
    size_t number = 0;
    for (const auto& slide : slides) {
        if (out.size() > maxBytes || zip.fail() != OfficeFail::None) break;
        const auto at = where.find(slide.second);
        if (at == where.end()) continue;
        out += "Slide " + std::to_string(++number) + ":\n";
        const std::string part = zip.read(at->second);
        Xml xml(part);
        std::string_view text;
        Tag tag;
        while (out.size() <= maxBytes && xml.next(text, tag)) {
            if (tag.name == "t" && tag.closes) addText(out, text);
            else if (tag.name == "br" && !tag.closes) out += '\n';
            else if (tag.name == "p" && tag.closes && !out.ends_with('\n')) out += '\n';
        }
    }
    return out;
}

} // namespace

OfficeText readOffice(const std::vector<uint8_t>& file, size_t maxBytes) {
    Zip zip(file);
    OfficeText out;
    out.fail = zip.open();
    if (out.fail != OfficeFail::None) return out;
    if (zip.has("word/document.xml")) {
        out.kind = FileKind::Word;
        out.text = word(zip, maxBytes);
    } else if (zip.has("xl/workbook.xml")) {
        out.kind = FileKind::Excel;
        out.text = excel(zip, maxBytes);
    } else if (zip.has("ppt/presentation.xml")) {
        out.kind = FileKind::PowerPoint;
        out.text = powerPoint(zip, maxBytes);
    } else {
        out.fail = OfficeFail::NotOffice;
        return out;
    }
    out.fail = zip.fail();
    if (out.fail != OfficeFail::None) out.text.clear();
    return out;
}

} // namespace cppdesk::ai
