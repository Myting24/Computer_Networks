// =============================================================================
//  ting_protocol.h  --  协议：帧格式与校验和
// =============================================================================
#pragma once

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace ting {

constexpr uint32_t kMagic = 0x54474E49;   // 'TING'
constexpr int kHeaderSize = 20;
constexpr int kMaxPayload = 12288;        // 每个 DATA 帧最多带 12 KB 数据
constexpr int kMaxWindow = 1024;          // 窗口上限：ACK 负载位图最多 1024/8 = 128 字节
constexpr int kDefaultPort = 9100;
constexpr int kDefaultWindow = 8;
constexpr int kTimeoutMs = 200;           // 初始重传超时（之后按 RTT 自适应调整）

// 帧类型
enum class FrameType : uint8_t {
    Data = 1,      // 数据帧：seq 是本帧序号
    Ack = 2,       // 确认帧：数据 ACK（带位图）/ 握手第3段 / 挥手第4段
    Fin = 3,       // 挥手第1段（发送端发）/ 第3段（接收端发，关闭自己这个方向）
    FinAck = 4,    // 挥手第2段：接收端确认收到对方的 FIN
    Syn = 5,       // 握手第1段：请求建立连接（负载带 文件总大小8字节 + SHA256 32字节）
    SynAck = 6,    // 握手第2段：同意建立连接
};

#pragma pack(push, 1)
struct Header {
    uint32_t magic;        // 固定为 'TING'
    FrameType type;        // 帧类型
    uint8_t reserved;      // 保留，填 0
    uint16_t payloadLen;   // 数据长度，字节
    uint32_t seq;          // DATA 是序号，ACK 是位图起点
    uint32_t ackMask;      // 窗口 <= 32 时的 32 位选择确认位图；大窗口时填 0
    uint16_t checksum;     // 头部（本字段按 0 计算）+ 负载的校验和
    uint16_t reserved2;    // 保留，填 0
};
#pragma pack(pop)

static_assert(sizeof(Header) == kHeaderSize, "帧头必须是 20 字节");

// 16 位反码和：把数据按 16 位累加，进位回卷，最后取反
uint16_t Checksum(const void* data, int length);

// 组装一帧，结果放进 out（头部 + 负载，校验和已经算好）
std::vector<char> BuildFrame(FrameType type, uint32_t seq, uint32_t ackMask, const char* payload, int payloadLen);

// 拆帧并校验：成功返回 true，并填好 header 和 payload 指针
bool ParseFrame(const char* data, int length, Header* header, const char** payload);

// 计算数据的 SHA256，返回 32 字节（用 Windows 自带的 BCrypt API，不用自己写算法）。
// 用于端到端完整性校验：发送端在 SYN 里带上文件哈希，接收端收完后自己算一遍比对。
std::vector<std::uint8_t> Sha256(const void* data, std::size_t length);

// 把哈希字节转成十六进制字符串，用于打印对照
std::wstring ToHex(const std::vector<std::uint8_t>& bytes);

// 显示用的格式化：把字节数写成 KB / MB，把速率写成 MB/s 与 Mbps
std::wstring FormatBytes(uint64_t bytes);
std::wstring FormatSpeed(double bytesPerSecond);

}  // namespace ting
