// =============================================================================
//  receiver.cpp  --  接收端的实现
//
//  一次接收的完整流程，对应下面的代码顺序：
//      0. BuildAckMask / BuildAckBitmap / SendAck   三个小工具：生成并回 ACK
//      1. ReceiveFile 开头                           打开输出文件、建 UDP 套接字、bind 端口
//      2. 主循环 while(!finished)                    收一帧 -> 按类型分发处理
//           SYN   -> 回 SYN_ACK，解析"文件大小 + SHA256"，状态清零
//           ACK   -> 握手第 3 段，连接建立
//           FIN   -> 回 FIN_ACK、发自己的 FIN、进 TIME_WAIT 等最后的 ACK
//           DATA  -> 存进窗口缓冲区 -> 连续部分按序落盘 -> 回 ACK -> 打进度
//      3. 收尾                                        重读文件算 SHA256，和 SYN 里带的比对
//
//  连接管理：三次握手（SYN / SYN_ACK / 收 ACK）
//            四次挥手（收 FIN / 回 FIN_ACK / 发 FIN / 收 ACK）+ TIME_WAIT
// =============================================================================
#include "receiver.h" 

#include "ting_protocol.h"

#include <winsock2.h> 
#include <ws2tcpip.h>  

#include <chrono> 
#include <cstdio>
#include <cstdlib> 
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace ting {
namespace { 

// -----------------------------------------------------------------------------
// 小窗口（窗口 <= 32）用的 32 位选择确认位图：第 i 位 = 序号 rcvBase+i 是否已收到
// 返回的 mask 直接填进帧头的 ackMask 字段，4 个字节装 32 帧，不用额外负载
// -----------------------------------------------------------------------------
uint32_t BuildAckMask(const std::vector<char>& filled) {
    uint32_t mask = 0; 
    for (int i = 0; i < 32 && i < static_cast<int>(filled.size()); ++i) {
        if (filled[i] != 0) { // 这个槽位已经存到数据了
            mask |= (1u << i); // 把第 i 位置 1，其余位不动
        }
    }
    return mask; 
}

// -----------------------------------------------------------------------------
// 大窗口（窗口 > 32）用的变长位图：放进 ACK 的负载里，长度 = ceil(窗口/8) 字节
// 第 i 位表示"rcvBase+i 是否收到"，第 i 位落在第 i/8 个字节的第 i%8 位
// -----------------------------------------------------------------------------
std::vector<char> BuildAckBitmap(const std::vector<char>& filled, int window) {
    const int bytes = (window + 7) / 8;
    std::vector<char> bitmap(bytes, 0); // 开这么多个字节，清零
    for (int i = 0; i < window && i < static_cast<int>(filled.size()); ++i) {
        if (filled[i] != 0) { 
            // i/8 定位到哪个字节，i%8 定位到字节里的哪一位，按位或把那一位置 1
            bitmap[i / 8] = static_cast<char>(bitmap[i / 8] | (1 << (i % 8)));
        }
    }
    return bitmap;
}

// -----------------------------------------------------------------------------
// 回一个 ACK，seq = rcvBase 是"按序收到哪一块了"（累积确认），位图是"之后哪几块也收到了"（选择确认）
// -----------------------------------------------------------------------------
void SendAck(SOCKET sock, const sockaddr_in& peer, uint32_t rcvBase, const std::vector<char>& filled, int window) {
    std::vector<char> ack; // 组装好的 ACK 帧
    if (window <= 32) {
        ack = BuildFrame(FrameType::Ack, rcvBase, BuildAckMask(filled), nullptr, 0);
    } else {
        const std::vector<char> bitmap = BuildAckBitmap(filled, window);
        ack = BuildFrame(FrameType::Ack, rcvBase, 0, bitmap.data(), static_cast<int>(bitmap.size()));
    }
    ::sendto(sock, ack.data(), static_cast<int>(ack.size()), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
}

} 

// -----------------------------------------------------------------------------
// 接收端主函数
// -----------------------------------------------------------------------------
RecvResult ReceiveFile(const std::wstring& filePath, uint16_t port, int window, int dropPercent, const LogFn& log, const std::atomic<bool>* stopFlag) {
    RecvResult result; 

    if (window < 1) { 
        window = 1; 
    }
    if (window > kMaxWindow) {
        window = kMaxWindow; 
    }

    // ---- 打开输出文件：收到数据就往这里写 ----
    std::ofstream file(filePath, std::ios::binary); 
    if (!file) { 
        result.message = L"无法创建输出文件：" + filePath;
        return result; 
    }

    // ---- 建套接字并绑定端口 ----
    WSADATA wsa{}; // Winsock 版本信息
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { // 初始化 Winsock 2.2
        result.message = L"初始化 Winsock 失败";
        return result;
    }
    SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); // 向系统申请一个UDP套接字，系统返回一个句柄 sock
    if (sock == INVALID_SOCKET) { 
        result.message = L"创建套接字失败";
        WSACleanup(); // 清理 Winsock
        return result;
    }
    int bigBuffer = 8 * 1024 * 1024; 
    ::setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bigBuffer), sizeof(bigBuffer)); // 接收缓冲（OS内核给这个套接字分配的内存）：网卡收到的包先在这里排队
    ::setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bigBuffer), sizeof(bigBuffer)); // 发送缓冲：回 ACK 时也不会因为缓冲满而失败

    sockaddr_in local{}; // 本机地址结构
    local.sin_family = AF_INET; // IPv4
    local.sin_port = htons(port); // 监听端口，要转成网络字节序（大端）
    local.sin_addr.s_addr = htonl(INADDR_ANY); // 绑定本机所有网卡：发到本机任意 IP 的这个端口都能收到
    if (::bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        result.message = L"绑定端口失败：" + std::to_wstring(port) + L"（可能已被占用）";
        ::closesocket(sock);
        WSACleanup(); 
        return result;
    }

    // 给 recvfrom 设超时，200ms
    DWORD timeoutMs = kTimeoutMs;
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    // ---- 接收窗口状态----
    std::vector<std::string> windowBuffer(window); 
    std::vector<char> windowFilled(window, 0); // 窗口内各序号是否收到，0=空 1=已收
    uint32_t rcvBase = 0; 
    bool finished = false; 
    auto startTime = std::chrono::steady_clock::now(); 
    auto finishTime = startTime; 
    bool started = false; // 是否收到过数据帧
    int lastReportedPct = -1; // 上次打印的百分比
    uint32_t lastReportedBase = 0; // 上次打印时的 rcvBase

    // 握手时从 SYN 里拿到的"文件总大小 + 文件SHA256"
    bool haveExpectation = false; // 是否成功解析到了这两项
    uint64_t expectedBytes = 0; // 文件总字节数
    std::vector<std::uint8_t> expectedHash(32, 0); // 发送端声明的文件 SHA256

    if (log) {
        log(L"开始接收：监听端口 " + std::to_wstring(port) + L"，窗口 " +
            std::to_wstring(window) + L" 帧，每帧 " +
            std::to_wstring(kMaxPayload) + L" 字节" +
            (dropPercent > 0
                 ? L"，模拟丢包 " + std::to_wstring(dropPercent) + L"%" 
                 : L""));
    }

    // ---- 主循环 ----
    while (!finished) {
        if (stopFlag != nullptr && stopFlag->load()) { // 用户按了 Ctrl+C / 关了窗口
            break;
        }

        char buffer[kHeaderSize + kMaxPayload + 64] = {0}; 
        sockaddr_in peer{}; 
        int peerSize = sizeof(peer); 
        const int received = ::recvfrom(sock, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&peer), &peerSize); //通用的收包代码
        if (received <= 0) { // 超时或出错
            continue; // 回去看停止标志
        }

        Header header{}; 
        const char* payload = nullptr; 
        if (!ParseFrame(buffer, received, &header, &payload)) {
            ++result.badChecksum;
            continue;
        }

        // ---- 握手第 1、2 段：收到 SYN，回 SYN_ACK ----
        if (header.type == FrameType::Syn) {
            const std::vector<char> ack = BuildFrame(FrameType::SynAck, 0, 0, nullptr, 0); 
            ::sendto(sock, ack.data(), static_cast<int>(ack.size()), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)); 

            for (std::string& slot : windowBuffer) { // 逐个槽位清空上一轮的残留数据
                slot.clear();
            }
            std::fill(windowFilled.begin(), windowFilled.end(), 0); // 标记全部置回"没收到"
            rcvBase = 0; 
            started = false; // 重新等待第一个数据帧来计时

            // 解析 SYN 负载：文件总大小(8字节小端) + 文件SHA256(32字节)，共 40 字节
            haveExpectation = false; // 先假设没拿到
            if (header.payloadLen >= 40 && payload != nullptr) {
                expectedBytes = 0; 
                for (int i = 0; i < 8; ++i) {
                    // 小端还原：第 i 个字节左移 8*i 位，再按位或累加进 64 位整数
                    expectedBytes |= static_cast<uint64_t>( static_cast<unsigned char>(payload[i])) << (8 * i);
                }
                std::memcpy(expectedHash.data(), payload + 8, 32);
                haveExpectation = true; 
            }
            if (log) {
                log(L"握手第 1 段：收到 SYN");
                log(L"握手第 2 段：已回复 SYN_ACK" +
                    (haveExpectation ? L"；文件大小 " + FormatBytes(expectedBytes) + L"，SHA256 " + ToHex(expectedHash) : L""));
            }
            continue;
        }

        // ---- 握手第 3 段：收到发送端的 ACK，连接正式建立 ----
        if (header.type == FrameType::Ack) {
            if (log) {
                log(L"握手第 3 段：收到 ACK，连接已建立");
            }
            continue;
        }

        // ---- 四次挥手 ----
        if (header.type == FrameType::Fin) {
            // 第 2 段：回 FIN_ACK，告诉发送端"我这边数据收全了"
            const std::vector<char> ack = BuildFrame(FrameType::FinAck, 0, 0, nullptr, 0);
            ::sendto(sock, ack.data(), static_cast<int>(ack.size()), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
            // 第 3 段：紧跟着发自己的 FIN，关闭接收端这个方向
            const std::vector<char> myFin = BuildFrame(FrameType::Fin, 0, 0, nullptr, 0);
            ::sendto(sock, myFin.data(), static_cast<int>(myFin.size()), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
            finishTime = std::chrono::steady_clock::now();
            if (log) {
                log(L"挥手第 1 段：收到 FIN");
                log(L"挥手第 2 段：已回复 FIN_ACK");
                log(L"挥手第 3 段：已发送 FIN");
            }

            // ---- TIME_WAIT：等第 4 段的 ACK，最多 1 秒 ----
            const auto waitStart = std::chrono::steady_clock::now();
            DWORD shortTimeout = 100;
            ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&shortTimeout), sizeof(shortTimeout));
            auto lastFinSent = std::chrono::steady_clock::now(); // 上次补发 FIN 的时刻
            bool gotLastAck = false; // 是否收到了第 4 段的 ACK
            while (std::chrono::duration_cast<std::chrono::milliseconds>( std::chrono::steady_clock::now() - waitStart) .count() < 1000) { // 最多等 1000ms
                if (stopFlag != nullptr && stopFlag->load()) { // 等待期间响应中止
                    break;
                }
                char linger[kHeaderSize + 64] = {0};
                sockaddr_in from{}; // 包是谁发的
                int fromSize = sizeof(from);
                const int got = ::recvfrom( sock, linger, sizeof(linger), 0, reinterpret_cast<sockaddr*>(&from), &fromSize);
                if (got > 0) {
                    Header again{};
                    const char* againPayload = nullptr;
                    if (!ParseFrame(linger, got, &again, &againPayload)) {
                        continue; // 坏包直接丢
                    }
                    if (again.type == FrameType::Ack) {
                        gotLastAck = true; // 收到第 4 段 ACK，四次挥手完整完成
                        if (log) {
                            log(L"挥手第 4 段：收到 ACK，连接关闭");
                        }
                        break; 
                    }
                    if (again.type == FrameType::Fin) {
                        // 发送端没收到我的 FIN_ACK 或 FIN，又发了一遍 FIN：再回一次确认
                        const std::vector<char> repeatAck = BuildFrame(FrameType::FinAck, 0, 0, nullptr, 0);
                        ::sendto(sock, repeatAck.data(), static_cast<int>(repeatAck.size()), 0, reinterpret_cast<const sockaddr*>(&from), sizeof(from)); // 回到这个包的来源地址
                        ::sendto(sock, myFin.data(), static_cast<int>(myFin.size()), 0, reinterpret_cast<const sockaddr*>(&from), sizeof(from)); // 自己的 FIN 也补发一次
                    }
                }
                // 每 500ms 还没等到第 4 段 ACK，就补发一次 FIN
                if (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - lastFinSent).count() >= 500) {
                    ::sendto(sock, myFin.data(), static_cast<int>(myFin.size()), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
                    lastFinSent = std::chrono::steady_clock::now(); // 更新补发时刻
                }
            }
            if (!gotLastAck && log) { // 等满 1 秒还没收到最后的 ACK
                log(L"挥手第 4 段：没等到 ACK，TIME_WAIT 超时后关闭"); // 数据早已收全，不影响结果
            }
            finished = true; 
            break;                                    
        }

        // ---- DATA 帧 ----
        if (header.type != FrameType::Data) { // 既不是 SYN/ACK/FIN 也不是 DATA
            continue; // 不认识的类型直接忽略
        }

        // -drop：主动丢掉这个包，模拟网络丢包（什么都不做，等发送端超时重传）
        // rand() % 100 得到 0~99，小于 dropPercent 就丢，比如 dropPercent=5 约等于 5% 概率
        if (dropPercent > 0 && (std::rand() % 100) < dropPercent) {
            ++result.dropped; // 统计"模拟丢弃"次数
            continue;
        }

        const uint32_t seq = header.seq; // DATA 帧的 seq 就是本帧序号（0、1、2……）

        // 第一个数据帧开始计时
        if (!started) {
            startTime = std::chrono::steady_clock::now();
            finishTime = startTime;
            started = true;
            if (log) {
                log(L"收到第一个数据帧（序号 0）");
            }
        }

        // 重复帧（序号在 rcvBase 之前，说明早就交付过了）：丢弃，但必须回 ACK 让发送端别再重发
        if (seq < rcvBase) {
            ++result.duplicates;
            SendAck(sock, peer, rcvBase, windowFilled, window);
            continue;
        }

        // 落在窗口右边界之外的帧：说明 ACK 滞后太多，同样只回 ACK、不存数据
        if (seq >= rcvBase + static_cast<uint32_t>(window)) {
            SendAck(sock, peer, rcvBase, windowFilled, window);
            continue;
        }

        // ---- 正常数据帧：存进窗口缓冲区 ----
        const int slot = static_cast<int>(seq - rcvBase);   // 序号换算成窗口内的槽位下标
        if (windowFilled[slot] == 0) { // 这个槽位还空着，是第一次收到
            windowBuffer[slot].assign(payload, header.payloadLen); // 把负载整个存进槽位
            windowFilled[slot] = 1; // 标记已收到
            ++result.dataPackets; 
        } else {
            ++result.duplicates; // 槽位已经有了，是窗口内的重复帧
        }

        // 只要窗口头部连续交付就右移：rcvBase 指到第一个还没收到的位置，用 erase + push_back 整体前移一格
        while (windowFilled[0] != 0) { // 窗口最左边那格有数据
            file.write(windowBuffer[0].data(), windowBuffer[0].size());  // 按序写进文件
            result.fileBytes += windowBuffer[0].size(); // 累计已写字节数
            windowBuffer[0].clear(); // 清掉这一格的数据
            windowBuffer.erase(windowBuffer.begin());  // 左边界前移一格：删掉最左边
            windowBuffer.emplace_back();  // 右边补一个空槽
            windowFilled.erase(windowFilled.begin()); // 标记数组同步前移
            windowFilled.push_back(0);  // 右边补"未收到"
            ++rcvBase; // 窗口左边界序号 +1
        }

        // 回一个 ACK，发送端收到才能推进它的窗口
        SendAck(sock, peer, rcvBase, windowFilled, window);

        // 接收进度：知道文件总大小时每跨 10% 打一行，否则每 512 帧打一行
        if (log) {
            const int pct = (haveExpectation && expectedBytes > 0)
                                ? static_cast<int>(result.fileBytes * 100 / expectedBytes) // 先乘 100 再除，避免整数除法得 0
                                : -1; // 不知道总大小时用 -1 表示"算不出百分比"
            const bool hit = (pct >= 0)
                                 ? (lastReportedPct < 0 || pct / 10 != lastReportedPct / 10) // 跨过 10% 台阶才打
                                 : (rcvBase / 512 != lastReportedBase / 512); // 或者跨过 512 帧台阶
            if (hit) {
                lastReportedPct = pct; // 记住这次打过的百分比
                lastReportedBase = rcvBase; // 记住这次打过的位置
                log(L"已接收 " + FormatBytes(result.fileBytes) +
                    (haveExpectation && expectedBytes > 0
                         ? L" / " + FormatBytes(expectedBytes) + L"（" +
                           std::to_wstring(pct) + L"%）"           
                         : L"") +
                    L"，重复 " + std::to_wstring(result.duplicates) +
                    L"，校验错 " + std::to_wstring(result.badChecksum));
            }
        }
    }

    file.flush(); // 把缓冲区里的数据刷到磁盘
    file.close(); 

    // ---- 端到端完整性校验：把刚写好的文件重读一遍算 SHA256，和发送端在 SYN 里带的比对 ----
    if (started && result.message.empty() && haveExpectation) {
        std::ifstream in(filePath, std::ios::binary); // 重新打开刚写好的文件
        std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()); // 一次读完
        in.close();
        const std::vector<std::uint8_t> actual = Sha256(all.data(), all.size()); // 本地算一遍哈希
        const bool sizeOk = (all.size() == expectedBytes); // 字节数对不对
        const bool hashOk = (actual == expectedHash); // 32 字节哈希逐字节比对
        if (log) {
            log(L"端到端校验：字节数 " + std::to_wstring(all.size()) + L"/" +
                std::to_wstring(expectedBytes) + (sizeOk ? L"" : L" 不一致") +
                L"，SHA256 " + (hashOk ? L"PASS" : L"FAIL") +
                L"，本地 SHA256：" + ToHex(actual));
        }
    }

    // ---- 收尾统计 ----
    if (started && result.message.empty()) { // 真收到过数据且没出错
        result.ok = true; 
        result.seconds = std::chrono::duration<double>(finishTime - startTime).count(); // 第一个数据帧到最后一个 FIN 的秒数
    }
    if (result.fileBytes == 0 && result.message.empty()) { 
        result.message = L"没有收到任何数据（可能被 Ctrl+C 中止）";
    }

    ::closesocket(sock); // 关套接字，释放端口
    WSACleanup(); // 清理 Winsock
    return result; 
}

}
