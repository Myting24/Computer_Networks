// =============================================================================
//  text.cpp  --  字符编码与格式化实现
// =============================================================================
#include "text.h"

#include <cstdarg>
#include <cwchar>

namespace text {

// 宽字符 -> UTF-8：先问一下需要多长的缓冲区（WideCharToMultiByte 传 nullptr 就是"只算长度"），再按这个长度分配并真正转换。这是 Windows 上转换编码的标准两步写法。
std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) {
        return std::string();
    }
    // 第一步：只算长度。n 是转成 UTF-8 后需要多少字节
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return std::string();
    }
    std::string out(static_cast<size_t>(n), '\0'); // 第二步：按这个长度开缓冲区
    ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n, nullptr, nullptr);
    return out;
}

// 简单的格式化输出
std::wstring Format(const wchar_t* fmt, ...) {
    wchar_t buffer[1024] = {0};
    va_list args;
    va_start(args, fmt);
    // 最多写 1024 个字符，超了就截断
    const int n = _vsnwprintf_s(buffer, _countof(buffer), _TRUNCATE, fmt, args);
    va_end(args);
    if (n < 0) {
        return std::wstring(buffer);
    }
    return std::wstring(buffer, static_cast<size_t>(n));
}

}
