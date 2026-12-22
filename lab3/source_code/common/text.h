// =============================================================================
//  text.h  --  字符编码与格式化工具
//  程序内部一律使用 UTF-16（Windows 宽字符），输出到控制台前转成 UTF-8，
//  这一层只负责这两件事，别的都不做。
// =============================================================================
#pragma once

#include "platform.h"

#include <string>

namespace text {

// 宽字符 -> UTF-8：输出日志前调用。控制台设成 CP_UTF8 后就能正常显示中文。
std::string WideToUtf8(const std::wstring& s);

// 简单格式化（printf 那一套的宽字符版），用来把数字拼进字符串，比如 "%.3f" 保留 3 位小数
std::wstring Format(const wchar_t* fmt, ...);

}  // namespace text
