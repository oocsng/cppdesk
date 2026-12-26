#include "plan_usage.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk::ai::detail {

namespace {

bool readDigits(std::string_view s, size_t at, size_t count, int& out) {
    if (at + count > s.size()) return false;
    int v = 0;
    for (size_t i = 0; i < count; ++i) {
        const char c = s[at + i];
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

// ISO 8601 with offset or Z, parsed by hand without locale; 0 when not readable
int64_t readIso8601(std::string_view s) {
    if (s.size() < 20 || s.size() > 64) return 0;
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!readDigits(s, 0, 4, year) || s[4] != '-' || !readDigits(s, 5, 2, month) || s[7] != '-' || !readDigits(s, 8, 2, day)) return 0;
    if ((s[10] != 'T' && s[10] != 't') || !readDigits(s, 11, 2, hour) || s[13] != ':' || !readDigits(s, 14, 2, minute) || s[16] != ':' || !readDigits(s, 17, 2, second)) return 0;
    if (year < 1970 || year > 9999 || month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59) return 0;
    static constexpr int kDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    const int maxDay = month == 2 && leap ? 29 : kDays[month - 1];
    if (day < 1 || day > maxDay) return 0;

    size_t at = 19;
    if (at < s.size() && s[at] == '.') {
        ++at;
        const size_t start = at;
        while (at < s.size() && s[at] >= '0' && s[at] <= '9') ++at;
        if (at == start) return 0;
    }
    if (at >= s.size()) return 0;
    int64_t offset = 0;
    if (s[at] == 'Z' || s[at] == 'z') {
        ++at;
    } else if (s[at] == '+' || s[at] == '-') {
        const int sign = s[at] == '+' ? 1 : -1;
        ++at;
        int oh = 0, om = 0;
        if (!readDigits(s, at, 2, oh)) return 0;
        at += 2;
        if (at < s.size() && s[at] == ':') ++at;
        if (!readDigits(s, at, 2, om) || oh > 23 || om > 59) return 0;
        at += 2;
        offset = static_cast<int64_t>(sign) * (oh * 3600 + om * 60);
    } else {
        return 0;
    }
    if (at != s.size()) return 0;

    // Civil date to days since 1970-01-01 (Howard Hinnant)
    const int64_t y = year - (month <= 2 ? 1 : 0);
    const int64_t era = y / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = era * 146097 + doe - 719468;
    const int64_t unixTime = days * 86400 + hour * 3600 + minute * 60 + second - offset;
    return unixTime > 0 ? unixTime : 0;
}

} // namespace

std::optional<AiPlanUsage> readPlanUsage(const Json& line) {
    if (line.kind != Json::Kind::Object || line.at("type").text != "assistant") return std::nullopt;
    const Json& limits = line.at("usage_report").at("rate_limits").at("limits");
    if (limits.kind != Json::Kind::List) return std::nullopt;
    AiPlanUsage out;
    for (const Json& row : limits.items) {
        if (row.kind != Json::Kind::Object) continue;
        const Json& kind = row.at("kind");
        if (kind.kind != Json::Kind::Text) continue;
        const char* name = kind.text == "session" ? "5 hours" : kind.text == "weekly_all" ? "Week" : nullptr;
        if (!name) continue;
        if (std::any_of(out.limits.begin(), out.limits.end(), [&](const AiPlanUsage::Limit& l) { return l.name == name; })) continue;
        const Json& pct = row.at("percent");
        if (pct.kind != Json::Kind::Number || !std::isfinite(pct.number)) continue;
        float percent = static_cast<float>(std::clamp(pct.number, 0.0, 100.0));
        if (percent == 0.0f) percent = 0.0f;   // avoid -0.0f
        const Json& reset = row.at("resets_at");
        const int64_t resetsAt = reset.kind == Json::Kind::Text ? readIso8601(reset.text) : 0;
        out.limits.push_back({ name, percent, resetsAt });
    }
    if (out.limits.empty()) return std::nullopt;
    return out;
}

std::optional<AiPlanUsage> readPlanUsage(std::string_view line) {
    const auto json = readJson(line);
    return json ? readPlanUsage(*json) : std::nullopt;
}

} // namespace cppdesk::ai::detail
