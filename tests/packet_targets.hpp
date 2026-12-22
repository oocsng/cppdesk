#pragma once

// Every packet parser that reads bytes from a peer, shared by the hostile-input test and the fuzzer (fuzz_packets.cpp).

#include "../src/core/protocol.hpp"

#include <functional>
#include <vector>

using PacketTarget = std::function<void(const uint8_t*, size_t)>;

inline std::vector<PacketTarget> packetTargets() {
    using namespace cppdesk;
#define FUZZ_TARGET(fn, T) PacketTarget([](const uint8_t* d, size_t n) { T out; (void)fn(d, n, out); })
    return {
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
