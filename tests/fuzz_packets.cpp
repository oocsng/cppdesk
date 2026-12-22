// libFuzzer entry point for the parsers of peer packets and of the update JSON (CMake option CPPDESK_FUZZ).
// The first byte picks the parser and the rest is its input, so a saved crash file replays as it is.

#include "packet_targets.hpp"
#include "../src/net/updater.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static const std::vector<PacketTarget> targets = packetTargets();
    if (size == 0) return 0;

    const size_t pick = data[0] % (targets.size() + 1);
    ++data;
    --size;
    if (pick < targets.size()) {
        targets[pick](data, size);
        return 0;
    }

    const std::string json(reinterpret_cast<const char*>(data), size);
    uint64_t assetSize = 0;
    std::string assetSha256;
    (void)cppdesk::AutoUpdater::extractJsonString(json, "tag_name");
    (void)cppdesk::AutoUpdater::extractAssetDownloadUrl(json, "CppDesk.exe", &assetSize, &assetSha256);
    return 0;
}
