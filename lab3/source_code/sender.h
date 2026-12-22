// =============================================================================
//  sender.h  --  发送端：滑动窗口 + 超时重传 + 处理选择确认
// =============================================================================
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace ting {

// 一次发送结束后要显示的数据
struct SendResult {
    bool ok = false;
    uint64_t fileBytes = 0;      // 文件大小
    uint64_t dataPackets = 0;    // 一共发出多少个 DATA 帧（包含重传）
    uint64_t retransmits = 0;    // 其中重传的帧数
    double seconds = 0.0;        // 传输耗时
    std::wstring message;        // 出错时的原因
};

using LogFn = std::function<void(const std::wstring&)>;

// 把 filePath 发给 peerIp:port，window 是窗口大小（1~1024）
// timeoutMs 是初始重传超时，默认 200 毫秒；之后会根据测到的 RTT 自适应调整
SendResult SendFile(const std::wstring& filePath, const std::string& peerIp, uint16_t port, int window, const LogFn& log, const std::atomic<bool>* stopFlag, int timeoutMs = 200);

} 
