// =============================================================================
//  ting_protocol.cpp  --  校验和与帧的组装、解析
// =============================================================================
#include "ting_protocol.h"

#include <cstdio>
#include <cstring>
#include <windows.h> 
#include <bcrypt.h> 

namespace ting {

// 用 Windows BCrypt 算 SHA256
std::vector<std::uint8_t> Sha256(const void* data, std::size_t length) {
    std::vector<std::uint8_t> hash(32, 0); 
    BCRYPT_ALG_HANDLE hAlg = nullptr; 
    // 第 1 步：打开 SHA256 算法。
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return hash;
    }
    DWORD objLen = 0, cbData = 0; // objLen=哈希对象字节数，cbData=属性查询实际返回长度
    // 查询 BCRYPT_OBJECT_LENGTH 属性：&objLen 接收结果
    BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),sizeof(objLen), &cbData, 0);
    std::vector<std::uint8_t> hashObj(objLen, 0);   // 按查到的 objLen 分配哈希对象内存
    BCRYPT_HASH_HANDLE hHash = nullptr;      // 哈希对象句柄
    // 第 2 步：创建哈希对象，把 hashObj 这块内存交给它用
    if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), objLen, nullptr, 0, 0) >= 0) {
        // 第 3 步：喂数据
        BCryptHashData(hHash, reinterpret_cast<PUCHAR>(const_cast<void*>(data)),static_cast<ULONG>(length), 0);
        // 第 4 步：取结果，把算好的哈希写进 hash 这 32 字节
        BCryptFinishHash(hHash, hash.data(), 32, 0);
        BCryptDestroyHash(hHash);            // 用完销毁哈希对象
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);   // 关闭算法提供者，释放句柄
    return hash;                             // 返回 32 字节哈希
}

// 把一串字节转成十六进制字符串（宽字符），用于打印 SHA256
std::wstring ToHex(const std::vector<std::uint8_t>& bytes) {
    std::wstring s;  
    wchar_t buf[4];                        
    for (std::uint8_t b : bytes) { 
        swprintf_s(buf, L"%02x", b); 
        s += buf;
    }
    return s;    
}

// 16 位反码和
uint16_t Checksum(const void* data, int length) {
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    uint32_t sum = 0;

    // 每 16 位加一次
    for (int i = 0; i + 1 < length; i += 2) {
        sum += (static_cast<uint32_t>(bytes[i]) << 8) | bytes[i + 1];
    }
    if (length % 2 != 0) {
        sum += static_cast<uint32_t>(bytes[length - 1]) << 8;
    }
    // 把溢出的进位折回低 16 位
    while ((sum >> 16) != 0) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum);
}

// 组装一帧：填 20 字节头 + 拷负载 + 算校验和
std::vector<char> BuildFrame(FrameType type, uint32_t seq, uint32_t ackMask, const char* payload, int payloadLen) {
    // 负载长度先夹到合法范围，防止调用方传错导致越界
    if (payloadLen < 0) {
        payloadLen = 0;
    }
    if (payloadLen > kMaxPayload) {
        payloadLen = kMaxPayload;
    }

    Header header{};
    header.magic = kMagic;                             
    header.type = type;
    header.reserved = 0;
    header.payloadLen = static_cast<uint16_t>(payloadLen);
    header.seq = seq;
    header.ackMask = ackMask;
    header.checksum = 0;                        
    header.reserved2 = 0;

    std::vector<char> frame(kHeaderSize + payloadLen, 0);   // 一整帧 = 头 + 负载
    std::memcpy(frame.data(), &header, kHeaderSize);
    if (payloadLen > 0 && payload != nullptr) {
        std::memcpy(frame.data() + kHeaderSize, payload, payloadLen);
    }

    // 校验和覆盖“头部 + 负载”
    const uint16_t checksum = Checksum(frame.data(), static_cast<int>(frame.size()));
    // 把校验和这 2 个字节写回头部
    std::memcpy(frame.data() + offsetof(Header, checksum), &checksum, sizeof(checksum));
    return frame;
}

// 拆帧并校验
bool ParseFrame(const char* data, int length, Header* header, const char** payload) {
    // 检查 1：长度至少要有 20 字节的头
    if (data == nullptr || length < kHeaderSize) {
        return false;
    }

    Header temp{};
    std::memcpy(&temp, data, kHeaderSize);
    // 检查 2：magic 不对说明不是我们协议的包
    if (temp.magic != kMagic) {
        return false;
    }
    // 检查 3：负载长度不能超过协议上限
    if (temp.payloadLen > kMaxPayload) {
        return false;
    }
    // 检查 4：实际收到的字节数要够“头 + 负载”
    if (length < kHeaderSize + static_cast<int>(temp.payloadLen)) {
        return false;
    }

    // 检查 5：校验和
    const uint16_t received = temp.checksum;   // 记住对方填进来的校验和
    // 把“头部 + 负载”拷一份出来
    std::vector<char> copy(data, data + kHeaderSize + temp.payloadLen);
    // 把校验和字段清零
    reinterpret_cast<Header*>(copy.data())->checksum = 0;

    // 对副本重算一遍校验和
    if (Checksum(copy.data(), static_cast<int>(copy.size())) != received) {
        return false;   // 数据或头部被改坏了，丢包
    }

    // 全部通过：交出头信息，并给出负载在原始缓冲区里的起始位置
    temp.checksum = received;
    *header = temp;
    *payload = data + kHeaderSize; // 把指针往后挪 20 个字节，跳过帧头，指向负载的第一个字节
    return true;
}

// 把字节数格式化成好读的写法（B / KB / MB），只用于打印
std::wstring FormatBytes(uint64_t bytes) {
    wchar_t text[64] = {0};
    if (bytes < 1024ull) {
        swprintf_s(text, L"%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ull * 1024ull) {
        swprintf_s(text, L"%.1f KB", static_cast<double>(bytes) / 1024.0); // 目标缓冲，格式串，要填进格式串的值
    } else {
        swprintf_s(text, L"%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    }
    return text;
}

// 吞吐率同时给“MB/s”和“Mbps”两种单位：MB/s 按 1024×1024 换算（计算机口径），Mbps 按 1,000,000 换算（网络口径 1 Mbps = 10^6 bit/s）
std::wstring FormatSpeed(double bytesPerSecond) {
    wchar_t text[96] = {0};
    swprintf_s(text, L"%.2f MB/s（%.1f Mbps）", bytesPerSecond / (1024.0 * 1024.0), bytesPerSecond * 8.0 / 1000000.0);
    return text;
}

}  // namespace ting
