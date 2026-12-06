#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <unordered_set>

#include "core/StringUtil.h"

namespace desktop_box_logic {

constexpr float kCollapsedFolderWDip = 88.0f;
constexpr float kCollapsedFolderHDip = 102.0f;

enum class BoxResizeEdge : uint32_t {
    None = 0,
    Left = 1u << 0,
    Right = 1u << 1,
    Top = 1u << 2,
    Bottom = 1u << 3,
    TopLeft = Left | Top,
    TopRight = Right | Top,
    BottomLeft = Left | Bottom,
    BottomRight = Right | Bottom,
};

inline bool HasEdge(BoxResizeEdge mask, BoxResizeEdge bit) {
    return (static_cast<uint32_t>(mask) & static_cast<uint32_t>(bit)) != 0;
}

struct BoxRectDip {
    float x = 0.0f;
    float y = 0.0f;
    float w = 280.0f;
    float h = 236.0f;
};

// 八方向边缘与四角自由缩放命中检测（#11 像小组件一样自由调整大小）：
// 收起为桌面文件夹小图标状态（collapsed == true）时禁用边缘拉伸（支持自由拖拽位置与单击展开）；
// 展开状态支持上下左右及四个对角共 8 个方向自由拉伸。
inline BoxResizeEdge HitTestResizeEdge(float localX, float localY, float cardW, float cardH, bool collapsed,
                                       float gripDip = 8.5f) {
    if (collapsed) {
        return BoxResizeEdge::None;
    }
    if (localX < -4.0f || localY < -4.0f || localX > cardW + 4.0f || localY > cardH + 4.0f) {
        return BoxResizeEdge::None;
    }
    const float cornerDip = gripDip + 5.0f;
    const bool nearL = localX <= gripDip;
    const bool nearR = localX >= cardW - gripDip;
    const bool nearT = !collapsed && (localY <= gripDip);
    const bool nearB = !collapsed && (localY >= cardH - gripDip);

    if (!collapsed) {
        if (localX <= cornerDip && localY <= cornerDip && (nearL || nearT)) return BoxResizeEdge::TopLeft;
        if (localX >= cardW - cornerDip && localY <= cornerDip && (nearR || nearT)) return BoxResizeEdge::TopRight;
        if (localX <= cornerDip && localY >= cardH - cornerDip && (nearL || nearB))
            return BoxResizeEdge::BottomLeft;
        if (localX >= cardW - cornerDip && localY >= cardH - cornerDip && (nearR || nearB))
            return BoxResizeEdge::BottomRight;
    }

    uint32_t bits = 0;
    if (nearL) bits |= static_cast<uint32_t>(BoxResizeEdge::Left);
    else if (nearR) bits |= static_cast<uint32_t>(BoxResizeEdge::Right);
    if (nearT) bits |= static_cast<uint32_t>(BoxResizeEdge::Top);
    else if (nearB) bits |= static_cast<uint32_t>(BoxResizeEdge::Bottom);
    return static_cast<BoxResizeEdge>(bits);
}

// 计算八方向自由拖拽缩放后的矩形，锁死对侧锚边不漂移，并严格约束最小/最大宽高。
inline BoxRectDip ApplyBoxResizeDelta(const BoxRectDip& start, float dxDip, float dyDip, BoxResizeEdge edge,
                                      float minW = 196.0f, float maxW = 1120.0f, float minH = 132.0f,
                                      float maxH = 920.0f) {
    BoxRectDip out = start;
    const float rightAnchor = start.x + start.w;
    const float bottomAnchor = start.y + start.h;

    if (HasEdge(edge, BoxResizeEdge::Right)) {
        out.w = std::clamp(start.w + dxDip, minW, maxW);
    } else if (HasEdge(edge, BoxResizeEdge::Left)) {
        out.w = std::clamp(start.w - dxDip, minW, maxW);
        out.x = rightAnchor - out.w;
    }

    if (HasEdge(edge, BoxResizeEdge::Bottom)) {
        out.h = std::clamp(start.h + dyDip, minH, maxH);
    } else if (HasEdge(edge, BoxResizeEdge::Top)) {
        out.h = std::clamp(start.h - dyDip, minH, maxH);
        out.y = bottomAnchor - out.h;
    }
    return out;
}

// 根据当前收纳框宽度动态计算最佳图标网格列数（2 ~ 8 列自适应）。
inline int ComputeGridColumns(float boxWidthDip) {
    return std::clamp(static_cast<int>(std::floor((boxWidthDip - 20.0f) / 78.0f)), 2, 8);
}

// 展开框 <-> iOS 26 / macOS 桌面文件夹小图标切换时的智能锚点换算：
// 若收纳框位于屏幕右半侧，则以右上角锚定收起/展开，避免展开时超出屏幕右边界；左半侧则以左上角锚定。
inline void ComputeCollapseTogglePosition(float& ioX, float& ioY, float expandedW, float expandedH,
                                          bool toCollapsed, float monWidthDip, float monHeightDip) {
    const float safeMonW = std::max(640.0f, monWidthDip);
    const float safeMonH = std::max(480.0f, monHeightDip);
    if (toCollapsed) {
        const bool rightSide = (ioX + expandedW * 0.5f) > (safeMonW * 0.52f);
        if (rightSide) {
            ioX = ioX + expandedW - kCollapsedFolderWDip;
        }
        ioX = std::clamp(ioX, 8.0f, safeMonW - kCollapsedFolderWDip - 8.0f);
        ioY = std::clamp(ioY, 28.0f, safeMonH - kCollapsedFolderHDip - 24.0f);
    } else {
        const bool rightSide = (ioX + kCollapsedFolderWDip * 0.5f) > (safeMonW * 0.52f);
        if (rightSide) {
            ioX = ioX + kCollapsedFolderWDip - expandedW;
        }
        ioX = std::clamp(ioX, 8.0f, std::max(8.0f, safeMonW - expandedW - 8.0f));
        ioY = std::clamp(ioY, 28.0f, std::max(28.0f, safeMonH - expandedH - 24.0f));
    }
}

// 判断是否为 Windows 保留设备名（CON/PRN/AUX/NUL/COM1~COM9/LPT1~LPT9，忽略扩展名与大小写）。
inline bool IsReservedWindowsDeviceName(const std::wstring& name) {
    if (name.empty()) return false;
    const size_t dot = name.find(L'.');
    const std::wstring base = Str::ToLower(dot == std::wstring::npos ? name : name.substr(0, dot));
    if (base == L"con" || base == L"prn" || base == L"aux" || base == L"nul") return true;
    if (base.size() == 4 &&
        (base.compare(0, 3, L"com") == 0 || base.compare(0, 3, L"lpt") == 0) &&
        base[3] >= L'1' && base[3] <= L'9') {
        return true;
    }
    return false;
}

// 净化收纳框对应的真实桌面子文件夹名（过滤非法字符与 Windows 保留设备名，保证 100% 合法文件名）。
inline std::wstring SanitizeBoxFolderName(const std::wstring& rawTitle) {
    std::wstring out;
    out.reserve(rawTitle.size());
    for (wchar_t ch : rawTitle) {
        if (ch < 32 || ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' || ch == L'/' || ch == L'\\' ||
            ch == L'|' || ch == L'?' || ch == L'*') {
            continue;
        }
        out.push_back(ch);
    }
    out = Str::Trim(out);
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) {
        out.pop_back();
    }
    if (out.empty()) return L"工作收纳框";
    if (IsReservedWindowsDeviceName(out)) {
        out = L"收纳框_" + out;
    }
    return out;
}

// 无损防重名目标路径生成：如目标目录已有 "周报.docx"，自动生成 "周报 (2).docx"，绝不覆盖丢失用户文件！
inline std::wstring ResolveUniqueDestPath(const std::wstring& destDir, const std::wstring& fileName,
                                          const std::function<bool(const std::wstring&)>& existsFn) {
    std::wstring cleanDir = destDir;
    while (!cleanDir.empty() && (cleanDir.back() == L'\\' || cleanDir.back() == L'/')) {
        cleanDir.pop_back();
    }
    const std::wstring firstCand = cleanDir + L"\\" + fileName;
    if (!existsFn || !existsFn(firstCand)) return firstCand;

    std::wstring stem = fileName;
    std::wstring ext;
    const size_t dot = fileName.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) {
        stem = fileName.substr(0, dot);
        ext = fileName.substr(dot);
    }

    for (int i = 2; i < 1000; ++i) {
        const std::wstring cand = cleanDir + L"\\" + stem + L" (" + std::to_wstring(i) + L")" + ext;
        if (!existsFn(cand)) return cand;
    }
    return cleanDir + L"\\" + stem + L"_" + std::to_wstring(GetTickCount64() & 0xFFFFu) + ext;
}

// macOS 台前桌面整理（Stacks / Folder Organizer）文件智能归类规则：
// 返回推荐归入的收纳框类别键："docs"（常用文档）| "media"（图片与素材）| "work"（工作收纳框）
inline std::wstring ClassifyDesktopFileCategory(const std::wstring& fileName, bool isDirectory) {
    if (isDirectory) return L"work";
    const std::wstring lower = Str::ToLower(fileName);
    const size_t dot = lower.find_last_of(L'.');
    const std::wstring ext = (dot != std::wstring::npos) ? lower.substr(dot) : L"";

    static const wchar_t* kDocExts[] = {
        L".doc", L".docx", L".pdf", L".xls", L".xlsx", L".ppt",  L".pptx", L".txt",
        L".md",  L".csv",  L".rtf", L".wps", L".et",   L".dps",  L".xmind",
    };
    for (const wchar_t* e : kDocExts) {
        if (ext == e) return L"docs";
    }

    static const wchar_t* kMediaExts[] = {
        L".png",  L".jpg", L".jpeg", L".webp", L".gif", L".bmp", L".svg", L".ico",
        L".mp4",  L".mov", L".mkv",  L".mp3",  L".wav", L".flac", L".psd", L".ai",
    };
    for (const wchar_t* e : kMediaExts) {
        if (ext == e) return L"media";
    }

    return L"work";
}

// 一键归类整理桌面文件时应跳过的系统项与收纳框自身目录。
inline bool ShouldSkipDesktopAutoOrganize(const std::wstring& fileName,
                                          const std::unordered_set<std::wstring>& boxFolderNamesLower) {
    if (fileName.empty()) return true;
    const std::wstring lower = Str::ToLower(fileName);
    if (lower == L"desktop.ini" || lower == L"thumbs.db" || lower[0] == L'~') return true;
    if (boxFolderNamesLower.count(lower) > 0) return true;
    return false;
}

constexpr float kRolledUpBarHDip = 42.0f;

// Pecofence 风格磁吸对齐算法：支持屏幕四边安全边距磁吸 + 多收纳盒之间边缘对齐与 12 DIP 等距拼接磁吸
inline bool SnapBoxMovePosition(float& ioX, float& ioY, float boxW, float boxH, float monW, float monH,
                                const std::vector<BoxRectDip>& otherBoxes, float snapThresholdDip = 14.0f) {
    bool snappedX = false;
    bool snappedY = false;
    float bestDx = snapThresholdDip + 0.01f;
    float bestDy = snapThresholdDip + 0.01f;
    float targetX = ioX;
    float targetY = ioY;

    auto trySnapX = [&](float candidateX) {
        const float d = std::fabs(ioX - candidateX);
        if (d < bestDx) {
            bestDx = d;
            targetX = candidateX;
            snappedX = true;
        }
    };
    auto trySnapY = [&](float candidateY) {
        const float d = std::fabs(ioY - candidateY);
        if (d < bestDy) {
            bestDy = d;
            targetY = candidateY;
            snappedY = true;
        }
    };

    // 1. 屏幕边缘安全区磁吸（左边距 16、右边距 16、顶部菜单栏下方 38、底部 Dock 上方 84）
    const float safeMonW = std::max(640.0f, monW);
    const float safeMonH = std::max(480.0f, monH);
    trySnapX(16.0f);
    trySnapX(safeMonW - boxW - 16.0f);
    trySnapY(38.0f);
    trySnapY(safeMonH - boxH - 84.0f);

    // 2. 其他收纳盒边缘对齐与 12 DIP 间距拼接磁吸
    constexpr float kBoxGapDip = 12.0f;
    for (const auto& ob : otherBoxes) {
        trySnapX(ob.x);
        trySnapX(ob.x + ob.w - boxW);
        trySnapX(ob.x + ob.w + kBoxGapDip);
        trySnapX(ob.x - boxW - kBoxGapDip);

        trySnapY(ob.y);
        trySnapY(ob.y + ob.h - boxH);
        trySnapY(ob.y + ob.h + kBoxGapDip);
        trySnapY(ob.y - boxH - kBoxGapDip);
    }

    if (snappedX) ioX = targetX;
    if (snappedY) ioY = targetY;
    // UX-19：拖拽磁吸后始终钳制在屏幕可见范围内，绝不允许拖出屏幕外丢失
    ioX = std::clamp(ioX, 6.0f, std::max(6.0f, safeMonW - boxW - 6.0f));
    ioY = std::clamp(ioY, 28.0f, std::max(28.0f, safeMonH - boxH - 12.0f));
    return snappedX || snappedY;
}

// 桌面收纳框前景黑白字自适应判定（带滞回防临界闪烁）：
// • 未开启透明毛玻璃或底托不透明度较高 (>=0.52) 时，跟随底托自身预设明暗；
// • 透明/低浓度毛玻璃下，结合收纳框所在桌面区域采样与底托叠加亮度自动切换纯白字 / 深炭黑字。
inline bool ResolveBoxAdaptiveDark(bool glassEnabled, float tintAlpha, bool presetDark,
                                   float compositedLinearLuminance, bool hasValidSample,
                                   bool prevEffectiveDark, bool sysThemeDark) {
    if (!glassEnabled || tintAlpha >= 0.52f) {
        return presetDark;
    }
    if (!hasValidSample) {
        return (tintAlpha >= 0.28f) ? presetDark : sysThemeDark;
    }
    const float threshold = prevEffectiveDark ? 0.58f : 0.48f;
    return compositedLinearLuminance < threshold;
}

}  // namespace desktop_box_logic
