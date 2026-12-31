#pragma once

// Every packet parser that reads bytes from a peer, shared by the hostile-input test and the fuzzer (fuzz_packets.cpp).

#include "../src/core/protocol.hpp"
#include "../src/ai/office.hpp"

#include <functional>
#include <string>
#include <vector>

using PacketTarget = std::function<void(const uint8_t*, size_t)>;

// The bytes as the parts of a small stored zip, so that the XML readers of an Office file are reached
inline std::vector<uint8_t> officeAround(const uint8_t* d, size_t n, int kind) {
    const std::string in(reinterpret_cast<const char*>(d), n);
    std::vector<std::pair<std::string, std::string>> parts;
    if (kind == 0) parts = { { "word/document.xml", in } };
    else if (kind == 1) parts = { { "xl/workbook.xml", "<workbook><sheet name=\"a\" r:id=\"r\"/></workbook>" }, { "xl/_rels/workbook.xml.rels", "<Relationship Id=\"r\" Target=\"s.xml\"/>" }, { "xl/s.xml", in }, { "xl/sharedStrings.xml", in } };
    else parts = { { "ppt/presentation.xml", "<p><sldId r:id=\"r\"/></p>" }, { "ppt/_rels/presentation.xml.rels", "<Relationship Id=\"r\" Target=\"s.xml\"/>" }, { "ppt/s.xml", in } };
    std::vector<uint8_t> out, list;
    const auto put = [](std::vector<uint8_t>& to, uint64_t v, int bytes) { for (int i = 0; i < bytes; ++i) to.push_back(static_cast<uint8_t>(i < 8 ? v >> (8 * i) : 0)); };
    for (const auto& [name, text] : parts) {
        const size_t at = out.size();
        put(out, 0x04034B50, 4); put(out, 0, 22); put(out, name.size(), 2); put(out, 0, 2);
        out.insert(out.end(), name.begin(), name.end());
        out.insert(out.end(), text.begin(), text.end());
        put(list, 0x02014B50, 4); put(list, 0, 16); put(list, text.size(), 4); put(list, text.size(), 4); put(list, name.size(), 2); put(list, 0, 12); put(list, at, 4);
        list.insert(list.end(), name.begin(), name.end());
    }
    const size_t at = out.size();
    out.insert(out.end(), list.begin(), list.end());
    put(out, 0x06054B50, 4); put(out, 0, 4); put(out, parts.size(), 2); put(out, parts.size(), 2); put(out, list.size(), 4); put(out, at, 4); put(out, 0, 2);
    return out;
}

inline std::vector<PacketTarget> packetTargets() {
    using namespace cppdesk;
#define FUZZ_TARGET(fn, T) PacketTarget([](const uint8_t* d, size_t n) { T out; (void)fn(d, n, out); })
    return {
        // The files a person adds to a question: a zip as it comes, its deflate, and the three readers
        PacketTarget([](const uint8_t* d, size_t n) { (void)ai::readOffice(std::vector<uint8_t>(d, d + n), 100000); }),
        PacketTarget([](const uint8_t* d, size_t n) { std::vector<uint8_t> out; (void)ai::detail::inflateRaw(d, n, out, 1u << 20); }),
        PacketTarget([](const uint8_t* d, size_t n) { (void)ai::readOffice(officeAround(d, n, 0), 100000); }),
        PacketTarget([](const uint8_t* d, size_t n) { (void)ai::readOffice(officeAround(d, n, 1), 100000); }),
        PacketTarget([](const uint8_t* d, size_t n) { (void)ai::readOffice(officeAround(d, n, 2), 100000); }),
        FUZZ_TARGET(deserializeSystemDiagnostics, SystemDiagnosticsPayload),
        FUZZ_TARGET(deserializePerformanceHud, PerformanceHudPayload),
        FUZZ_TARGET(deserializeChatMedia, ChatMediaPayload),
        FUZZ_TARGET(deserializeRemoteRebootRequest, RemoteRebootRequestPayload),
        FUZZ_TARGET(deserializeRemoteRebootConfirm, RemoteRebootConfirmPayload),
        FUZZ_TARGET(deserializeRemoteRebootReconnect, RemoteRebootReconnectPayload),
        FUZZ_TARGET(deserializeVirtualDisplayCmd, VirtualDisplayCmdPayload),
        FUZZ_TARGET(deserializeVirtualDisplayStatus, VirtualDisplayStatusPayload),
        FUZZ_TARGET(deserializePrivacyModeConfig, PrivacyModeConfigPayload),
        FUZZ_TARGET(deserializeMonitorList, std::vector<MonitorDesc>),
        FUZZ_TARGET(deserializeTotpVerify, TotpVerifyPacket),
        FUZZ_TARGET(deserializeSyncScanReq, SyncScanReqPayload),
        FUZZ_TARGET(deserializeSyncScanResp, SyncScanRespPayload),
        FUZZ_TARGET(deserializeSyncHashReq, SyncHashReqPayload),
        FUZZ_TARGET(deserializeSyncHashResp, SyncHashRespPayload),
        FUZZ_TARGET(deserializeSyncDeltaBlock, SyncDeltaBlockPayload),
        FUZZ_TARGET(deserializeSyncStatusUpdate, SyncStatusUpdatePayload),
        FUZZ_TARGET(deserializeSyncActionReq, SyncActionReqPayload),
        FUZZ_TARGET(deserializeSyncActionResp, SyncActionRespPayload),
        FUZZ_TARGET(deserializeVersionUpgradeNotice, VersionUpgradeNoticePayload),
        FUZZ_TARGET(deserializeScratchpadUpdate, ScratchpadUpdatePayload),
        FUZZ_TARGET(deserializeCommandPaletteExec, CommandPaletteExecPayload),
        FUZZ_TARGET(deserializeCommandPaletteOutput, CommandPaletteOutputPayload),
        FUZZ_TARGET(deserializeProcessLaunchReq, ProcessLaunchReqPayload),
        FUZZ_TARGET(deserializeProcessLaunchResp, ProcessLaunchRespPayload),
        FUZZ_TARGET(deserializeFileBrowserListReq, FileBrowserListReqPayload),
        FUZZ_TARGET(deserializeFileBrowserListResp, FileBrowserListRespPayload),
        FUZZ_TARGET(deserializeFileBrowserActionReq, FileBrowserActionReqPayload),
        FUZZ_TARGET(deserializeFileBrowserActionResp, FileBrowserActionRespPayload),
        FUZZ_TARGET(deserializeFileBrowserDownloadReq, FileBrowserDownloadReqPayload),
        PacketTarget([](const uint8_t* d, size_t n) {
            uint32_t id = 0;
            std::vector<VirtualFileEntry> files;
            (void)deserializeClipboardFileList(d, n, id, files);
        }),
    };
#undef FUZZ_TARGET
}
