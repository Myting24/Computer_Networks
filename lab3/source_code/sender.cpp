// =============================================================================
//  sender.cpp  --  发送端的实现
//
//  这个文件从上到下对应一次发送的完整流程：
//      0. ReadWholeFile   把整个文件读进内存（本实验文件都不大，一次读完最简单）
//      1. SendFile        建 UDP 套接字、设目标地址
//      2. 自适应 RTO      UpdateRto：根据实测 RTT 动态调整重传超时
//      3. 三次握手        SYN / SYN_ACK / ACK，SYN 里附带 文件总大小 + 文件SHA256
//      4. 主循环          填窗口 -> 收 ACK(累积确认+选择确认位图) -> 推进 sendBase / 超时重传
//      5. 四次挥手        FIN / FIN_ACK / FIN / ACK
// =============================================================================
#include "sender.h" 

#include "ting_protocol.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm> 
#include <chrono> 
#include <cstdio> 
#include <cstring>
#include <fstream> 
#include <string>
#include <vector> 

namespace ting { 
namespace {

// ---------------- 0. 读文件 ----------------
bool ReadWholeFile(const std::wstring& path, std::string* out, std::wstring* err) {
    std::ifstream file(path, std::ios::binary);       
    if (!file) {                                  
        *err = L"打开文件失败：" + path;  
        return false;     
    }
    out->assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());   // 用一对流迭代器把整个文件一次性拷进字符串
    if (file.bad()) {
        *err = L"读取文件失败：" + path;
        return false; 
    }
    return true; 
}

// ---------------- 发一个 DATA 帧 ----------------
// sock=套接字，peer=目标地址，content=整个文件内容，seq=本帧序号，packetCount=发送总数
void SendDataFrame(SOCKET sock, const sockaddr_in& peer, const std::string& content, uint32_t seq, uint64_t* packetCount) {
    const size_t offset = static_cast<size_t>(seq) * kMaxPayload;// 本帧数据在文件里的起始偏移 = 序号 × 每帧最大负载
    const int length = static_cast<int>((offset + kMaxPayload <= content.size()) ? kMaxPayload : (content.size() - offset));// 再算出本帧实际要带多少字节
    const std::vector<char> frame = BuildFrame(FrameType::Data, seq, 0, content.data() + offset, length); 
    // 用 UDP 把这一整帧发出去，目标地址转成通用 sockaddr 指针，并给出它的长度
    ::sendto(sock, frame.data(), static_cast<int>(frame.size()), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)); 
    ++(*packetCount); // 发送计数 +1
}

} 

SendResult SendFile(const std::wstring& filePath, const std::string& peerIp, uint16_t port, int window, const LogFn& log, const std::atomic<bool>* stopFlag, int timeoutMs) {
    SendResult result;  

    // ---- 读文件，把整个文件的 SHA256 算出来----
    std::string content;
    if (!ReadWholeFile(filePath, &content, &result.message)) {
        return result;
    }
    if (content.empty()) { 
        result.message = L"文件是空的（0 字节），请检查路径是否指向真正的文件：" + filePath;
        return result;
    }
    result.fileBytes = content.size(); // 文件总字节数

    if (window < 1) {
        window = 1;
    }
    if (window > kMaxWindow) { // 超过协议上限（1024）
        window = kMaxWindow;
    }

    // ---- 1. 建套接字 ----
    WSADATA wsa{}; // 接收 Winsock 的版本信息
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { // 初始化 Winsock 2.2
        result.message = L"初始化 Winsock 失败"; 
        return result; 
    }
    SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); // 建 IPv4 + UDP 套接字：数据报方式（一个包一个包独立发送）
    if (sock == INVALID_SOCKET) { 
        result.message = L"创建套接字失败";
        WSACleanup(); // 清理已经初始化过 Winsock
        return result; 
    }
    // 收发缓冲
    int bigBuffer = 8 * 1024 * 1024;
    ::setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bigBuffer), sizeof(bigBuffer));   // 发送缓冲设大，避免 sendto 因缓冲满而失败
    ::setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bigBuffer), sizeof(bigBuffer));   // 接收缓冲也设大，防止短时间内大量 ACK 被本地丢掉

    // ---- 目标地址 ----
    sockaddr_in peer{}; // 目标地址结构体
    peer.sin_family = AF_INET; // IPv4
    peer.sin_port = htons(port); // 端口要转成网络字节序（大端）
    if (::inet_pton(AF_INET, peerIp.c_str(), &peer.sin_addr) != 1) { // 把 "127.0.0.1" 这种字符串转成 4 字节二进制 IP
        result.message = L"对端地址不合法：" + std::wstring(peerIp.begin(), peerIp.end());  
        ::closesocket(sock); 
        WSACleanup(); 
        return result;
    }

    sockaddr_in replyFrom{}; // 回包的源地址
    int replyFromSize = sizeof(replyFrom); 
    bool haveReplyAddress = false; // 是否已经知道回程地址

    // 目标是本机回环地址（127.x）时，把套接字绑到同一地址
    if ((ntohl(peer.sin_addr.s_addr) >> 24) == 127) {
        sockaddr_in local{}; // 准备本机地址结构
        local.sin_family = AF_INET; 
        local.sin_port = 0;
        local.sin_addr = peer.sin_addr; // 绑定到和 Router 同一个 IP
        ::bind(sock, reinterpret_cast<const sockaddr*>(&local), sizeof(local)); // 绑定
    }

    DWORD pollMs = 20; // 接收超时 20 毫秒
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&pollMs), sizeof(pollMs)); // 传超时值（必须是 char* + 长度）

    // ---- 2. 自适应 RTO----
    const uint32_t rtoFloor = static_cast<uint32_t>(timeoutMs > 0 ? timeoutMs : kTimeoutMs); // 默认 200ms
    uint32_t rtoMs = rtoFloor; 
    double srtt = -1.0; // 平滑 RTT
    double rttvar = 0.0; // RTT 抖动
    auto UpdateRto = [&](double sampleMs) { // 每拿到一个 RTT 样本就调用一次
        if (srtt < 0.0) {
            srtt = sampleMs; 
            rttvar = sampleMs / 2.0; 
        } else {
            const double diff = sampleMs > srtt ? sampleMs - srtt : srtt - sampleMs;
            rttvar = 0.75 * rttvar + 0.25 * diff; 
            srtt = 0.875 * srtt + 0.125 * sampleMs; 
        }
        double next = srtt + 4.0 * rttvar; // RTO = 平滑RTT + 4倍抖动
        if (next < static_cast<double>(rtoFloor)) { 
            next = static_cast<double>(rtoFloor);
        }
        if (next > 2000.0) { // 2 秒上限
            next = 2000.0;
        }
        rtoMs = static_cast<uint32_t>(next); 
    };

    // ---- 把文件分帧 ----
    const int totalChunks = static_cast<int>((content.size() + kMaxPayload - 1) / kMaxPayload); // 整个文件切成多少帧，向上取整
    std::vector<char> acked(totalChunks > 0 ? totalChunks : 1, 0); // 每帧是否已被确认，0=没确认 1=已确认；至少留 1 个元素防越界
    std::vector<uint8_t> sendCount(totalChunks > 0 ? totalChunks : 1, 0); 

    uint32_t sendBase = 0; 
    uint32_t nextSeq = 0; 
    int lastPercent = -1; // 上一次打印的百分比
    bool aborted = false; // 是否被用户中途叫停
    const auto startTime = std::chrono::steady_clock::now(); 
    std::vector<uint64_t> lastSentMs(totalChunks > 0 ? totalChunks : 1, 0);
    auto nowMs = []() { // 取"从某固定起点到现在的毫秒数"
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    uint64_t lastProgressMs = nowMs(); // 上一次窗口有推进的时刻
    uint32_t lastBaseSeen = 0; // 记录 sendBase 的历史值

    // ---- 算文件 SHA256，并组装 SYN 的负载 ----
    // SYN 负载 = 文件总大小(8字节,小端) + 文件SHA256(32字节)
    const std::vector<std::uint8_t> fileHash = Sha256(content.data(), content.size()); 
    std::vector<char> synPayload(40, 0); // SYN 的负载缓冲
    const uint64_t fileSize = static_cast<uint64_t>(content.size()); // 文件总字节数，转成 64 位再用
    for (int i = 0; i < 8; ++i) { // 逐字节写文件大小（小端）
        synPayload[i] = static_cast<char>((fileSize >> (8 * i)) & 0xFF); 
    }
    std::memcpy(synPayload.data() + 8, fileHash.data(), 32); // 后 32 字节是 SHA256

    if (log) { 
        log(L"开始发送：" + FormatBytes(result.fileBytes) + L"，窗口 " + 
            std::to_wstring(window) + L"，每帧 " +
            std::to_wstring(kMaxPayload) + L" 字节，共 " + 
            std::to_wstring(totalChunks) + L" 帧，初始超时 " +
            std::to_wstring(rtoMs) + L" ms"); 
        log(L"文件 SHA256：" + ToHex(fileHash)); 
    }

    // ---- 6. 建立连接：三次握手 SYN -> SYN_ACK -> ACK ----
    bool connected = false; // 是否已收到 SYN_ACK
    const uint32_t helloRto = rtoMs < 300 ? 300 : rtoMs; // 握手用的超时，至少 300ms
    for (int attempt = 0; attempt < 10 && !connected; ++attempt) { 
        const uint64_t sentAt = nowMs(); // 记下这次 SYN 发出的时刻
        const std::vector<char> start = BuildFrame(FrameType::Syn, 0, 0, synPayload.data(), 40); // 握手第 1 段：SYN 带大小+哈希
        ::sendto(sock, start.data(), static_cast<int>(start.size()), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)); 
        if (log) { 
            log(L"握手第 1 段：发送 SYN（文件大小 + SHA256）");
        }

        const uint64_t deadline = sentAt + helloRto; // 这一轮的等待截止时刻
        while (!connected && nowMs() < deadline) { // 在截止时刻前反复收包，收到 SYN_ACK 就走
            char buffer[kHeaderSize + kMaxPayload + 64] = {0}; 
            sockaddr_in from{}; // 记住这个包是谁发的
            int fromSize = sizeof(from); 
            const int received = ::recvfrom(sock, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &fromSize);// 收一个 UDP 包，最多阻塞 20ms
            if (received > 0) {
                Header header{}; 
                const char* payload = nullptr; 
                if (ParseFrame(buffer, received, &header, &payload) && header.type == FrameType::SynAck) { // 握手第 2 段：只认 SYN_ACK
                    connected = true;
                    replyFrom = from; 
                    replyFromSize = fromSize; 
                    haveReplyAddress = true; // 之后所有包都往这个地址发
                    UpdateRto(static_cast<double>(nowMs() - sentAt)); // 握手往返当第一个 RTT 样本
                }
            }
        }
    }
    if (!connected) {
        result.message = L"接收端没有响应（连接未建立）";
        ::closesocket(sock);
        WSACleanup(); 
        return result; 
    }
    // 握手第 3 段：回一个 ACK，接收端收到它才正式确认连接建立
    const std::vector<char> openAck = BuildFrame(FrameType::Ack, 0, 0, nullptr, 0); 
    ::sendto(sock, openAck.data(), static_cast<int>(openAck.size()), 0, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)); 
    if (log) { 
        log(L"握手第 2 段：收到 SYN_ACK"); 
        log(L"握手第 3 段：已回复 ACK，连接建立");
    }

    // ---- 7. 主循环 ----
    while (sendBase < static_cast<uint32_t>(totalChunks)) { // 所有帧都被确认前一直循环
        if (stopFlag != nullptr && stopFlag->load()) { // 用户按了 Ctrl+C 之类
            aborted = true; // 标记为中止
            break;
        }

        // 7.1 填窗口：把 [sendBase, sendBase+window) 里还没发过的帧全部发出去
        while (nextSeq < static_cast<uint32_t>(totalChunks) && nextSeq < sendBase + static_cast<uint32_t>(window)) { // 还有没发过的帧而且还在窗口允许的范围内
            SendDataFrame(sock, peer, content, nextSeq, &result.dataPackets); 
            lastSentMs[nextSeq] = nowMs(); 
            ++sendCount[nextSeq]; 
            ++nextSeq; 
        }

        // 7.2 收确认
        char buffer[kHeaderSize + kMaxPayload + 64] = {0}; 
        sockaddr_in from{};
        int fromSize = sizeof(from); 
        // 收一个包，最多等 20ms 就返回
        const int received = ::recvfrom(sock, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &fromSize); 
        bool gotAnyReply = false;  // 这一轮有没有收到任何合法 ACK

        if (received > 0) { 
            Header header{}; 
            const char* payload = nullptr; 
            if (ParseFrame(buffer, received, &header, &payload) && header.type == FrameType::Ack) { // 校验通过而且是 ACK
                gotAnyReply = true; // 记录"有回应"
                const sockaddr_in& peerAddr = haveReplyAddress ? replyFrom : peer; // 有回程地址就用它，否则用原目标
                const int peerAddrSize = haveReplyAddress ? replyFromSize : sizeof(peer); 

                // 把单个序号标成已确认，顺便拿一个干净的 RTT 样本去更新 RTO
                auto markAcked = [&](uint32_t seq) { 
                    if (seq < sendBase || seq >= static_cast<uint32_t>(totalChunks)) { // 超出当前窗口或超出文件范围
                        return; // 忽略
                    }
                    if (acked[seq]) {
                        return; 
                    }
                    acked[seq] = 1; 
                    if (sendCount[seq] == 1 && rtoMs < 2000) { // 只采"第一次发送"的样本，重传过的帧不采
                        UpdateRto(static_cast<double>(nowMs() - lastSentMs[seq]));   // 用"现在 - 发出时刻"作为 RTT 样本
                    }
                };

                // (a) 累积确认
                uint32_t base = header.seq; // 接收端发回来的累积确认号
                if (base > static_cast<uint32_t>(totalChunks)) { // 对方给的数超过总帧数
                    base = totalChunks; // 修正到合法上界
                }
                for (uint32_t seq = sendBase; seq < base; ++seq) { // sendBase 到 base-1 之间的帧全部确认
                    markAcked(seq); // 逐个标记
                }

                // (b) 选择确认
                const int maskBits = header.payloadLen > 0 ? std::min(window, std::min(header.payloadLen * 8, kMaxWindow)): 32;   // 大窗口：位数取窗口（我这边设的窗口帧数）、负载位数（对方位图最多覆盖多少帧）、上限1024三者最小                  
                for (int i = 0; i < maskBits; ++i) {
                    bool bit = false;
                    if (header.payloadLen > 0) { // 大窗口
                        if (i / 8 < header.payloadLen) { 
                            bit = (static_cast<unsigned char>(payload[i / 8]) & (1u << (i % 8))) != 0;   // 第 i 位在第 i/8 字节的第 i%8 位
                        }
                    } else {
                        bit = (header.ackMask & (1u << i)) != 0;  // 按位与取出第 i 位
                    }
                    if (bit) { // 这一位为 1 表示对应序号收到了
                        markAcked(base + static_cast<uint32_t>(i));  // 标记 base+i 这个序号
                    }
                }

                // 7.4 推进窗口：sendBase 一直右移到第一个"还没被确认"的帧为止
                const uint32_t oldBase = sendBase; 
                while (sendBase < static_cast<uint32_t>(totalChunks) && acked[sendBase]) { // 连续已确认就往前走
                    ++sendBase;
                }
                if (sendBase != oldBase) {
                    lastBaseSeen = sendBase; 
                    lastProgressMs = nowMs();
                }
            }
        }

        // 7.5 单帧超时重传
        bool timedOut = false; 
        // 从窗口左边界开始，只扫已经发出去的、还在窗口内的
        for (uint32_t seq = sendBase; seq < nextSeq && seq < sendBase + static_cast<uint32_t>(window); ++seq) {
            if (acked[seq]) {
                continue; 
            }
            if (nowMs() - lastSentMs[seq] >= rtoMs) { 
                const sockaddr_in& peerAddr = haveReplyAddress ? replyFrom : peer; // 选回程地址
                SendDataFrame(sock, peerAddr, content, seq, &result.dataPackets); // 重发这一帧
                ++result.retransmits;
                lastSentMs[seq] = nowMs();
                ++sendCount[seq];
                timedOut = true; 
            }
        }
        if (timedOut) { 
            rtoMs = rtoMs < 1000 ? rtoMs * 2 : 2000; 
        }

        // 停滞检测：一个回应都没有且连续 15 个 RTO + 3 秒没有任何进展，认为对端没了，报错退出
        if (!gotAnyReply && nowMs() - lastProgressMs > static_cast<uint64_t>(rtoMs) * 15 + 3000) {
            result.message = L"接收端长时间没有回应，传输中止";  
            break;  
        }

        // 7.6 进度日志：大文件每跨过一个 10% 打一行，小文件（<50 帧）每 1% 打一行
        const int percent = static_cast<int>(sendBase * 100 / (totalChunks > 0 ? totalChunks : 1));   // 已确认帧占比
        const bool bigFile = totalChunks >= 50; 
        // 大文件的里程碑判断-第一次 / 跨过 10% 台阶 / 到 100%；小文件每次百分比变化都算里程碑
        const bool milestone = bigFile ? (lastPercent < 0 || (percent / 10) != (lastPercent / 10) || percent == 100) : (percent != lastPercent);
        if (log != nullptr && milestone && percent != lastPercent) {
            lastPercent = percent;
            const uint64_t confirmedBytes = static_cast<uint64_t>(sendBase) * kMaxPayload; // 已确认的字节数 = 已确认帧数 × 每帧大小
            log(L"已确认 " + std::to_wstring(percent) + L"%（" + 
                FormatBytes(confirmedBytes > result.fileBytes ? result.fileBytes : confirmedBytes) +
                L" / " + FormatBytes(result.fileBytes) + L"），重传 " +
                std::to_wstring(result.retransmits) + L" 次，当前超时 " +
                std::to_wstring(rtoMs) + L" ms"); 
        }
    }

    // ---- 8. 关闭连接：四次挥手 FIN -> FIN_ACK -> FIN -> ACK ----
    if (result.message.empty() && !aborted) { // 只有正常发完（没出错、没被中止）才走挥手
        bool finishAcked = false;  // 是否收到对方的 FIN_ACK
        const uint32_t finRto = rtoMs < 300 ? 300 : rtoMs; // 挥手用的超时，至少 300ms
        const sockaddr_in& peerAddr = haveReplyAddress ? replyFrom : peer;
        const int peerAddrSize = haveReplyAddress ? replyFromSize : sizeof(peer); 

        for (int attempt = 0; attempt < 10 && !finishAcked; ++attempt) { 
            const std::vector<char> finish = BuildFrame(FrameType::Fin, 0, 0, nullptr, 0);   // 挥手第 1 段：FIN，无负载，seq 填 0
            ::sendto(sock, finish.data(), static_cast<int>(finish.size()), 0, reinterpret_cast<const sockaddr*>(&peerAddr), peerAddrSize); // 发往回程地址
            if (log) { 
                log(L"挥手第 1 段：已发送 FIN"); // 第 1 段
            }

            const uint64_t deadline = nowMs() + finRto; // 这一轮等的截止时刻
            while (!finishAcked && nowMs() < deadline) { // 等 FIN_ACK
                char buffer[kHeaderSize + 64] = {0}; 
                sockaddr_in from{}; 
                int fromSize = sizeof(from);
                const int received = ::recvfrom(sock, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &fromSize);// 收一个包，最多 20ms
                if (received > 0) { 
                    Header header{};
                    const char* payload = nullptr; 
                    if (ParseFrame(buffer, received, &header, &payload) && header.type == FrameType::FinAck) { // 挥手第 2 段：FIN_ACK
                        finishAcked = true; 
                        if (log) { 
                            log(L"挥手第 2 段：收到 FIN_ACK");
                        }
                    }
                }
            }
        }
        if (!finishAcked) { 
            result.message = L"接收端没有确认结束（FIN_ACK 未收到）"; 
        } else { 
            bool peerFin = false; // 是否收到对方的 FIN
            uint32_t closeWait = finRto < 500 ? 500 : finRto; // 等对方 FIN 的时间基准，至少 500ms
            const uint64_t closeDeadline = nowMs() + closeWait * 4; // 给 4 倍余量
            while (!peerFin && nowMs() < closeDeadline) { // 等对方 FIN
                char buffer[kHeaderSize + 64] = {0};  
                sockaddr_in from{}; 
                int fromSize = sizeof(from); 
                const int received = ::recvfrom(sock, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &fromSize); // 收包
                if (received > 0) { 
                    Header header{}; 
                    const char* payload = nullptr;
                    if (ParseFrame(buffer, received, &header, &payload) && header.type == FrameType::Fin) { // 挥手第 3 段：接收端的 FIN
                        peerFin = true; 
                        const std::vector<char> ack = BuildFrame(FrameType::Ack, 0, 0, nullptr, 0); // 挥手第 4 段：ACK
                        ::sendto(sock, ack.data(), static_cast<int>(ack.size()), 0, reinterpret_cast<const sockaddr*>(&from), fromSize); 
                        if (log) { 
                            log(L"挥手第 3 段：收到接收端的 FIN"); 
                            log(L"挥手第 4 段：已回复 ACK，连接关闭"); 
                        }
                    }
                }
            }
        }
    }

    ::closesocket(sock); // 关套接字
    WSACleanup(); // 清理 Winsock

    // ---- 收尾统计 ----
    if (result.message.empty() && !aborted) { // 一路没出错，正常发完
        result.ok = true; 
        const auto elapsed = std::chrono::steady_clock::now() - startTime; // 总耗时
        result.seconds = std::chrono::duration<double>(elapsed).count(); // 换算成秒
    } else if (aborted && result.message.empty()) { // 被用户中止且没别的原因
        result.message = L"用户中止"; 
    }
    return result; 
}

} 
