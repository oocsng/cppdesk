// libFuzzer entry point for the parsers of peer packets, of the update JSON, of the AI makers' answers and of a person's own
// pictures and files (CMake option CPPDESK_FUZZ).
// The first byte picks the parser and the rest is its input, so a saved crash file replays as it is.

#include "packet_targets.hpp"
#include "../src/ai/maker_api.hpp"
#include "../src/ai/picture.hpp"
#include "../src/ai/plan_usage.hpp"
#include "../src/capture/screen_capture.hpp"
#include "../src/core/secret_text.hpp"
#include "../src/net/updater.hpp"

#include <cmath>
#include <cstdlib>

// The first byte says how long the pieces are in which the answer arrives
static void readAnswer(cppdesk::ai::Maker maker, std::string_view in) {
    using namespace cppdesk::ai;
    if (in.empty()) return;
    const size_t step = static_cast<unsigned char>(in[0]) + size_t(1);
    in.remove_prefix(1);
    if (const auto json = readJson(in)) {
        (void)detail::makerApi(maker).readModels(*json);
        std::string code;
        (void)detail::makerApi(maker).readError(400, *json, code);
        (void)failText(AiFail::NotAccepted, maker, 0, code);
    }
    detail::AnswerReader reader(maker, Way::Key, 1000, 800);
    std::string text;
    for (size_t at = 0; at < in.size() && !reader.ended(); at += step) text += reader.feed(in.substr(at, step));
    HttpResult whole;
    whole.status = 200;
    const AiUpdate last = reader.finish(whole);
    text += last.moreText;
    if (("\n" + text).find("\n[next]") != std::string::npos || last.next.size() > 2) std::abort();
    if (last.point) {
        const auto& p = *last.point;
        if (p.x < 0 || p.y < 0 || p.w <= 0 || p.h <= 0 || int64_t(p.x) + p.w > 1000 || int64_t(p.y) + p.h > 800 ||
            int64_t(p.w) * p.h * 2 > 1000LL * 800LL || p.label.empty() || p.label.size() > 40 ||
            cleanText(p.label, 40) != p.label || cppdesk::looksLikeApiKey(p.label) || p.label.find("[key removed]") != std::string::npos) std::abort();
    }
    for (const std::string& n : last.next) if (n.empty() || n.size() > 80 || n.find('\n') != std::string::npos || cleanText(n, 80) != n) std::abort();
    if (text.size() > detail::kMaxText || cleanText(text, detail::kMaxText) != text) std::abort();
}

// The first byte: the input as it is, or changes (two bytes where, one byte what) to a good PNG or JPEG
static void readOwnPicture(const uint8_t* data, size_t size) {
    using namespace cppdesk;
    static const std::vector<uint8_t> pixels(48u * 32u * 4u, 0x60);
    static const std::vector<uint8_t> png = ai::makePicture(pixels.data(), 48, 32, { 0.0f, 0.0f, 1.0f, 1.0f }, 48).png;
    static const std::vector<uint8_t> jpeg = [] {
        std::vector<uint8_t> out = TileCodec::encodeJpeg(pixels.data(), 48, 32, 85);
        const uint8_t exif[] = { 0xFF, 0xE1, 0, 34, 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 1, 3, 0, 1, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0 };
        out.insert(out.begin() + 2, std::begin(exif), std::end(exif));
        return out;
    }();
    if (size == 0) return;
    const uint8_t kind = data[0] % 3;
    std::vector<uint8_t> file = kind == 1 ? png : kind == 2 ? jpeg : std::vector<uint8_t>(data + 1, data + size);
    for (size_t at = 1; kind && at + 3 <= size; at += 3) file[(size_t(data[at]) << 8 | data[at + 1]) % file.size()] = data[at + 2];
    std::string why;
    const ai::AiPicture pic = ai::readPicture(file, 64, why);
    if (pic.png.empty() == why.empty() || pic.w > 64 || pic.h > 64) std::abort();
}

static void checkPlanUsage(std::string_view in) {
    const auto got = cppdesk::ai::detail::readPlanUsage(in);
    if (!got) return;
    if (got->limits.empty() || got->limits.size() > 2) std::abort();
    for (size_t i = 0; i < got->limits.size(); ++i) {
        const auto& l = got->limits[i];
        if ((l.name != "5 hours" && l.name != "Week") || !std::isfinite(l.percent) || l.percent < 0.0f || l.percent > 100.0f || l.resetsAt < 0) std::abort();
        for (size_t j = i + 1; j < got->limits.size(); ++j) if (got->limits[j].name == l.name) std::abort();
    }
}

static void checkPointLine(std::string_view in) {
    if (in.size() < 4) return;
    const int pw = (static_cast<unsigned char>(in[0]) << 8) | static_cast<unsigned char>(in[1]);
    const int ph = (static_cast<unsigned char>(in[2]) << 8) | static_cast<unsigned char>(in[3]);
    in.remove_prefix(4);
    const auto got = cppdesk::ai::detail::parsePointLine(in, pw, ph);
    if (!got) return;
    if (pw <= 0 || ph <= 0 || got->x < 0 || got->y < 0 || got->w <= 0 || got->h <= 0 ||
        int64_t(got->x) + got->w > pw || int64_t(got->y) + got->h > ph ||
        int64_t(got->w) * got->h * 2 > int64_t(pw) * ph ||
        got->label.empty() || got->label.size() > 40 || cppdesk::ai::cleanText(got->label, 40) != got->label ||
        cppdesk::looksLikeApiKey(got->label) || got->label.find("[key removed]") != std::string::npos) std::abort();
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static const std::vector<PacketTarget> targets = packetTargets();
    if (size == 0) return 0;

    const size_t pick = data[0] % (targets.size() + 6);
    ++data;
    --size;
    if (pick < targets.size()) {
        targets[pick](data, size);
        return 0;
    }
    if (pick == targets.size() + 3) {
        readOwnPicture(data, size);
        return 0;
    }
    if (pick == targets.size() + 4) {
        checkPlanUsage({ reinterpret_cast<const char*>(data), size });
        return 0;
    }
    if (pick == targets.size() + 5) {
        checkPointLine({ reinterpret_cast<const char*>(data), size });
        return 0;
    }
    if (pick > targets.size()) {
        readAnswer(pick == targets.size() + 1 ? cppdesk::ai::Maker::OpenAI : cppdesk::ai::Maker::Claude, { reinterpret_cast<const char*>(data), size });
        return 0;
    }

    const std::string json(reinterpret_cast<const char*>(data), size);
    uint64_t assetSize = 0;
    std::string assetSha256;
    (void)cppdesk::AutoUpdater::extractJsonString(json, "tag_name");
    (void)cppdesk::AutoUpdater::extractAssetDownloadUrl(json, "CppDesk.exe", &assetSize, &assetSha256);
    return 0;
}
