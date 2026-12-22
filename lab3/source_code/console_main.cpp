// =============================================================================
//  console_main.cpp  --  可靠传输（终端版）
//
//  解析命令行参数、调用发送端或接收端、把结果打印出来。
//
//  用法：
//      发送端：rft.exe -send 文件 [-to 127.0.0.1] [-port 9100] [-window 8]
//      接收端：rft.exe -recv 文件 [-port 9100] [-window 8] [-drop 丢包百分比]
// =============================================================================
#include "common/platform.h"
#include "common/text.h"
#include "ting_protocol.h"
#include "receiver.h"
#include "sender.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

// 停止标志：Ctrl+C 不直接杀进程，只把它置为 true，让 sender / receiver 的主循环在下一轮自己安全退出（套接字能正常关闭）
std::atomic<bool> g_stop{false};

BOOL WINAPI OnCtrlC(DWORD) {
    g_stop.store(true);
    return TRUE;
}

// 统一输出：内部全用宽字符串（方便写中文），输出前转成 UTF-8 打到控制台。
void Out(const std::wstring& line) {
    const std::string utf8 = text::WideToUtf8(line);
    std::fwrite(utf8.data(), 1, utf8.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

void PrintUsage() {
    Out(L"用法：");
    Out(L"  发送端  rft.exe -send 文件 -to 对端IP [-port 9100] [-window 8]");
    Out(L"  接收端  rft.exe -recv 文件 [-port 9100] [-window 8] [-drop 丢包百分比]");
    Out(L"");
    Out(L"  -send       要发送的文件");
    Out(L"  -recv       接收后保存的文件");
    Out(L"  -to         对端 IP，默认 127.0.0.1");
    Out(L"  -port       端口，默认 9100，收发两端要一致");
    Out(L"  -window     窗口大小 1~1024，默认 8，收发两端要一致");
    Out(L"  -drop       接收端按百分比模拟丢包，例如 -drop 5 表示丢 5%");
    Out(L"  -timeout    发送端的初始超时毫秒数，默认 200，之后按实测 RTT 自适应调整");
    Out(L"");
    Out(L"例如：");
    Out(L"  rft.exe -recv received.bin -port 9100 -window 8");
    Out(L"  rft.exe -send test.bin -to 127.0.0.1 -port 9100 -window 8");
}

}

int wmain(int argc, wchar_t** argv) {
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCtrlHandler(OnCtrlC, TRUE);

    // ---------------- 参数默认值 ----------------
    std::wstring sendFile;                        // -send：要发的文件
    std::wstring recvFile;                        // -recv：接收后保存的文件
    std::wstring peerIp = L"127.0.0.1";           // -to：对端 IP（经 Router 时填 Router 的地址）
    int port = ting::kDefaultPort;                // -port
    int window = ting::kDefaultWindow;            // -window
    int dropPercent = 0;                          // -drop：接收端模拟丢包百分比
    int timeoutMs = 200;                          // -timeout：初始重传超时（之后自适应）

    // ---------------- 逐个别解析参数 ----------------
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"-send" && i + 1 < argc) {
            sendFile = argv[++i];
        } else if (arg == L"-recv" && i + 1 < argc) {
            recvFile = argv[++i];
        } else if (arg == L"-to" && i + 1 < argc) {
            peerIp = argv[++i];
        } else if (arg == L"-port" && i + 1 < argc) {
            port = _wtoi(argv[++i]);              // 宽字符转整数
        } else if (arg == L"-window" && i + 1 < argc) {
            window = _wtoi(argv[++i]);
        } else if (arg == L"-drop" && i + 1 < argc) {
            dropPercent = _wtoi(argv[++i]);
        } else if (arg == L"-timeout" && i + 1 < argc) {
            timeoutMs = _wtoi(argv[++i]);
        } else if (arg == L"-h" || arg == L"--help") {
            PrintUsage();
            return 0;
        } else {
            Out(L"无法识别的参数：" + arg);
            PrintUsage();
            return 1;
        }
    }

    Out(L"==================================================================");
    Out(L" 可靠传输程序");
    Out(L" 差错检测：每帧计算校验和  确认重传：选择确认 + 超时重传");
    Out(L" 窗口：收发两端使用相同的固定窗口大小");
    Out(L"==================================================================");
    Out(L"");

    // 给 -drop 模拟丢包用的随机数播种
    std::srand(static_cast<unsigned int>(::GetTickCount()));

    // ---------------- 发送端分支 ----------------
    if (!sendFile.empty()) {
        const std::string peer = text::WideToUtf8(peerIp);
        Out(L"发送：" + sendFile + L"  ->  " + peerIp + L":" + std::to_wstring(port) + L"，窗口 " + std::to_wstring(window));
        Out(L"");

        const ting::SendResult result = ting::SendFile(
            sendFile, peer, static_cast<uint16_t>(port), window,
            [](const std::wstring& line) { Out(line); }, &g_stop, timeoutMs);

        Out(L"");
        if (!result.ok) {
            Out(L"【失败】" + result.message);
        } else {
            Out(L"发送完成：" + ting::FormatBytes(result.fileBytes) + L"，用时 " +
                text::Format(L"%.3f", result.seconds) + L" 秒，平均吞吐率 " +
                ting::FormatSpeed(result.seconds > 0.0 ? static_cast<double>(result.fileBytes) / result.seconds : 0.0));
            Out(L"DATA 帧 " + std::to_wstring(result.dataPackets) + L" 个，其中重传 " +
                std::to_wstring(result.retransmits) + L" 个");
        }
    } 
    // ---------------- 接收端分支 ----------------
    else if (!recvFile.empty()) {
        Out(L"接收：" + recvFile + L"  <-  端口 " + std::to_wstring(port) + L"，窗口 " + std::to_wstring(window));
        Out(L"");

        const ting::RecvResult result = ting::ReceiveFile(
            recvFile, static_cast<uint16_t>(port), window, dropPercent,
            [](const std::wstring& line) { Out(line); }, &g_stop);

        Out(L"");
        if (!result.ok) {
            Out(L"【失败】" + result.message);
        } else {
            Out(L"接收完成：" + ting::FormatBytes(result.fileBytes) + L"，用时 " +
                text::Format(L"%.3f", result.seconds) + L" 秒，平均吞吐率 " +
                ting::FormatSpeed(result.seconds > 0.0 ? static_cast<double>(result.fileBytes) / result.seconds : 0.0));
            Out(L"DATA 帧 " + std::to_wstring(result.dataPackets) + L" 个，重复 " +
                std::to_wstring(result.duplicates) + L" 个，校验错 " +
                std::to_wstring(result.badChecksum) + L" 个，模拟丢弃 " +
                std::to_wstring(result.dropped) + L" 个");
        }
    } else {
        PrintUsage();
    }

    Out(L"");
    Out(L"按回车键退出 …");
    std::cin.get();
    return 0;
}
