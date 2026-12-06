#pragma once

#include <string>
#include <vector>

// 双层安全苹果字体引擎（#12 一键替换为苹果字体）：
// • 第一层（默认即刻生效 · 100% 零系统风险）：基于 DirectWrite IDWriteFontFallback + 私有字体集加载器，
//   将 MacDock 全家桶（程序坞、菜单栏、灵动岛、启动台、通知中心、控制中心、台前调度、小组件、收纳框、设置）
//   实时切换为「英文/数字 SF Pro + 中文 PingFang SC（苹方）/ HarmonyOS Sans / MiSans」混合苹果级排版，
//   彻底消除微软雅黑带来的 Windows 视觉违和感，且通过系统字体兜底杜绝任何生僻字或 Emoji 方框乱码。
// • 第二层（可选当前用户级窗口度量同步）：修改前自动将原始 NONCLIENTMETRICSW + ICONMETRICSW 二进制备份至
//   %APPDATA%\MacDock\font_backup.bin，仅调整 HKCU 当前用户度量（绝不触碰 HKLM\...\Fonts Segoe UI 注册表），
//   支持随时一键 100% 无损还原 Windows 默认字体。
class FontManager {
public:
    static void Initialize(IDWriteFactory* factory, bool useAppleFont, bool syncSystemMetrics);

    static void SetUseAppleFont(IDWriteFactory* factory, bool enabled);
    static bool IsUsingAppleFont();

    // 重新扫描 %APPDATA%\MacDock\fonts 与软件目录 fonts\ 下的 .ttf/.ttc/.otf 字体文件并热加载至 DirectWrite。
    static size_t ReloadCustomFonts(IDWriteFactory* factory);
    static size_t CustomFontFileCount();
    static std::wstring ActiveFontSummary(IDWriteFactory* factory);
    static std::wstring UserFontsDir();

    // 弹出文件选择框导入苹果字体包 (.ttf/.ttc/.otf) 到用户私有字体库，可选写入当前用户 HKCU 字体供全局使用。
    static size_t ImportFontFilesInteractive(HWND ownerHwnd, IDWriteFactory* factory,
                                             bool installForCurrentUser);

    // 统一创建 DirectWrite 文本格式（所有 UI 模块共用此入口）。
    static winrt::com_ptr<IDWriteTextFormat> CreateTextFormat(
        IDWriteFactory* factory, float fontSizePx, DWRITE_FONT_WEIGHT weight,
        DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL, const wchar_t* locale = L"zh-CN");

    // 强制使用苹果级字体排版栈（SF Pro + PingFang SC / HarmonyOS / Segoe UI Variable，供桌面收纳框图标字标与 iOS 角标专用）。
    static winrt::com_ptr<IDWriteTextFormat> CreateAppleTextFormat(
        IDWriteFactory* factory, float fontSizePx, DWRITE_FONT_WEIGHT weight,
        DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_CENTER, bool ellipsis = true);

    // 第二层：安全调整或一键无损还原当前登录用户的窗口标题/图标/菜单字体度量（带二进制备份，零重启风险）。
    static bool ApplySystemWindowMetricsFont(bool enable);
    static bool RestoreSystemDefaultFont();
    static bool HasSystemFontBackup();
};
