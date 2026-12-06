#pragma once

#include <cstdint>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

struct WatchdogCommandArgs {
    bool isWatchdogMode = false;
    uint32_t parentPid = 0;
    uint32_t origTaskbarState = 0;
};

class WatchdogGuard {
public:
    // 解析命令行是否处于 "--watchdog <pid> [--orig-tb <state>]" 极轻量守护子模式
    static WatchdogCommandArgs ParseCommandLine(const wchar_t* cmdLine);

    // 提取 UTF-8 日志文本的最后 maxLines 行（自动跳过首部 UTF-8 BOM 并保留末尾换行）
    static std::string ExtractLastLinesUtf8(const std::string& rawUtf8, size_t maxLines = 200);

    // 将源日志文件的最后 maxLines 行写入 crashes 目录快照文件（返回成功写入路径，失败返回空）
    static std::wstring SnapshotRecentLogTail(const std::wstring& sourceLogPath,
                                              const std::wstring& destSnapshotPath,
                                              size_t maxLines = 200);

#ifdef _WIN32
    // 根据显示器物理矩形与原生任务栏矩形计算恢复后的标准工作区（纯函数，供单测验证四边任务栏与自动隐藏态）
    static RECT ComputeRestoredPrimaryWorkArea(const RECT& monitorRc,
                                               const RECT& trayRc,
                                               bool trayValid,
                                               bool trayAutoHide);

    // 生成指定 PID 对应的优雅退出事件名（遵循 MACDOCK_INSTANCE_TAG 隔离）
    static std::wstring GracefulExitEventName(DWORD pid);

    // 主进程启动后拉起零窗口、零 GPU 的自宿主守护子进程（MacDock.exe --watchdog <pid>）
    static void StartForCurrentProcess();

    // 主进程正常退出 / 热升级退让 / 系统关机前置位优雅退出事件，令守护进程静默退出
    static void NotifyGracefulExit();

    // 守护子进程入口：阻塞等待父进程结束，若非优雅退出则立即无条件恢复原生任务栏与工作区
    static int RunWatchdogMain(const WatchdogCommandArgs& args);

    // 立即无条件还原系统原生任务栏可见性、裁剪区与主屏 SPI_SETWORKAREA 工作区
    static void EmergencyRecoverDesktop(UINT origTaskbarState = 0);
#endif
};
