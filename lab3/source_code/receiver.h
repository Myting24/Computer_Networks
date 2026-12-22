// =============================================================================
//  receiver.h  --  接收端：乱序缓存 + 按序写文件 + 发送选择确认
// =============================================================================
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace ting {

struct RecvResult {
    bool ok = false;
    uint64_t fileBytes = 0;     // 写进文件的字节数
    uint64_t dataPackets = 0;   // 收到的 DATA 帧总数
    uint64_t duplicates = 0;    // 重复收到的帧
    uint64_t badChecksum = 0;   // 校验失败被丢掉的帧
    uint64_t dropped = 0;       // 为了模拟丢包主动丢掉的帧
    double seconds = 0.0;
    std::wstring message;
};

using LogFn = std::function<void(const std::wstring&)>;

RecvResult ReceiveFile(const std::wstring& filePath, uint16_t port, int window, int dropPercent, const LogFn& log, const std::atomic<bool>* stopFlag);

}
