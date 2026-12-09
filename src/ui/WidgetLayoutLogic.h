#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "app/Config.h"

namespace widget_layout {

inline constexpr float kStandardWidgetWidthDip = 280.0f;

struct WidgetSizeDip {
    float width = kStandardWidgetWidthDip;
    float height = 148.0f;
};

struct WidgetRectDip {
    std::wstring id;
    float x = 0.0f;
    float y = 0.0f;
    float w = kStandardWidgetWidthDip;
    float h = 148.0f;
};

struct SnapResult {
    float x = 0.0f;
    float y = 0.0f;
    bool snappedX = false;
    bool snappedY = false;
    float guideX = -1.0f;
    float guideY = -1.0f;
};

// 桌面小组件三档尺寸规格归一化：仅接受 "small" | "medium" | "large"，其余（含空值/旧配置缺失）一律回退 "medium"
inline std::wstring NormalizeWidgetSize(const std::wstring& size) {
    if (size == L"small" || size == L"medium" || size == L"large") return size;
    return L"medium";
}

// 桌面小组件三档尺寸表（width x height，内容尺寸 DIP）。
// 数据来源：MacDock 4.0.5 隔离运行 EnumWindows 实测窗口内容尺寸（已扣除 12px 阴影边距），
// 见 ai/tmp/batch3_widget_sizes.md；medium 一列与原 DimensionsForType 完全一致（即现有默认尺寸就是 4.0.5 中尺寸）。
struct WidgetSizeRow {
    const wchar_t* type;
    float smallW, smallH;
    float mediumW, mediumH;
    float largeW, largeH;
};

// 全系桌面小组件标准宽度 (280 DIP) 为中尺寸基准；按 size 档位返回 small/medium/large 实测尺寸。
inline WidgetSizeDip DimensionsForType(const std::wstring& type, const std::wstring& size = L"medium") {
    static const WidgetSizeRow kSizeTable[] = {
        {L"clock",     156.0f, 156.0f, 280.0f, 134.0f, 348.0f, 224.0f},
        {L"weather",   156.0f, 156.0f, 280.0f, 158.0f, 348.0f, 268.0f},
        {L"ai",        156.0f, 156.0f, 280.0f, 184.0f, 348.0f, 294.0f},
        {L"docs",      188.0f, 188.0f, 280.0f, 236.0f, 348.0f, 344.0f},
        {L"clipboard", 196.0f, 216.0f, 280.0f, 312.0f, 348.0f, 412.0f},
        {L"calendar",  168.0f, 174.0f, 280.0f, 214.0f, 348.0f, 288.0f},
        {L"sysmon",    156.0f, 156.0f, 280.0f, 152.0f, 348.0f, 236.0f},
        {L"note",      156.0f, 156.0f, 280.0f, 174.0f, 348.0f, 296.0f},
        {L"battery",   156.0f, 156.0f, 280.0f, 118.0f, 348.0f, 196.0f},
        {L"music",     156.0f, 156.0f, 280.0f, 144.0f, 348.0f, 226.0f},
        {L"pomodoro",  156.0f, 156.0f, 280.0f, 156.0f, 348.0f, 224.0f},
        {L"aviation",  252.0f, 236.0f, 348.0f, 366.0f, 436.0f, 428.0f},
    };
    const std::wstring sz = NormalizeWidgetSize(size);
    for (const auto& row : kSizeTable) {
        if (type == row.type) {
            if (sz == L"small") return {row.smallW, row.smallH};
            if (sz == L"large") return {row.largeW, row.largeH};
            return {row.mediumW, row.mediumH};
        }
    }
    // 未知类型沿用历史默认（280 宽、148 高）
    return {kStandardWidgetWidthDip, 148.0f};
}

// 桌面小组件拖动磁吸自动对齐算法：
// 1. 优先磁吸同屏其他小组件的左/右/中心 X、顶/底/中心 Y 以及标准 16 DIP 等间距边；
// 2. 未命中兄弟边时，自动轻吸至 16 DIP 桌面微网格；
// 3. 严密夹紧在工作区 [workLeft, workRight] x [workTop, workBottom] 内，防止拖出屏幕或盖住顶栏/Dock！
inline SnapResult SnapWidgetDragPosition(float rawX, float rawY, float w, float h,
                                         const std::vector<WidgetRectDip>& siblings,
                                         float workLeft, float workTop, float workRight, float workBottom,
                                         float gapDip = 16.0f, float snapThreshDip = 11.0f,
                                         float gridStepDip = 16.0f, bool bypassSnap = false) {
    SnapResult res;
    const float margin = 16.0f;
    const float minX = workLeft + margin;
    const float minY = workTop + margin;
    const float maxX = std::max(minX, workRight - w - margin);
    const float maxY = std::max(minY, workBottom - h - margin);

    if (bypassSnap) {
        res.x = std::round(std::clamp(rawX, minX, maxX));
        res.y = std::round(std::clamp(rawY, minY, maxY));
        return res;
    }

    float bestX = rawX;
    float bestDx = snapThreshDip + 1.0f;
    float guideX = -1.0f;

    float bestY = rawY;
    float bestDy = snapThreshDip + 1.0f;
    float guideY = -1.0f;

    auto trySnapX = [&](float candX, float gX) {
        const float d = std::fabs(rawX - candX);
        if (d < bestDx) {
            bestDx = d;
            bestX = candX;
            guideX = gX;
        }
    };
    auto trySnapY = [&](float candY, float gY) {
        const float d = std::fabs(rawY - candY);
        if (d < bestDy) {
            bestDy = d;
            bestY = candY;
            guideY = gY;
        }
    };

    // 工作区边缘吸附
    trySnapX(minX, minX);
    trySnapX(maxX, maxX + w);
    trySnapY(minY, minY);
    trySnapY(maxY, maxY + h);

    // 兄弟组件边缘对齐 & 标准间距对齐
    for (const auto& s : siblings) {
        trySnapX(s.x, s.x);                                  // 左对齐
        trySnapX(s.x + s.w - w, s.x + s.w);                  // 右对齐
        trySnapX(s.x + (s.w - w) * 0.5f, s.x + s.w * 0.5f);  // 中心对齐
        trySnapX(s.x + s.w + gapDip, s.x + s.w + gapDip);    // 紧贴其右侧
        trySnapX(s.x - w - gapDip, s.x - gapDip);            // 紧贴其左侧

        trySnapY(s.y, s.y);                                  // 顶对齐
        trySnapY(s.y + s.h - h, s.y + s.h);                  // 底对齐
        trySnapY(s.y + (s.h - h) * 0.5f, s.y + s.h * 0.5f);  // 垂直居中
        trySnapY(s.y + s.h + gapDip, s.y + s.h + gapDip);    // 紧贴其下方
        trySnapY(s.y - h - gapDip, s.y - gapDip);            // 紧贴其上方
    }

    if (bestDx <= snapThreshDip) {
        res.snappedX = true;
        res.guideX = guideX;
    } else if (gridStepDip >= 4.0f) {
        bestX = workLeft + margin + std::round((rawX - (workLeft + margin)) / gridStepDip) * gridStepDip;
    }

    if (bestDy <= snapThreshDip) {
        res.snappedY = true;
        res.guideY = guideY;
    } else if (gridStepDip >= 4.0f) {
        bestY = workTop + margin + std::round((rawY - (workTop + margin)) / gridStepDip) * gridStepDip;
    }

    res.x = std::round(std::clamp(bestX, minX, maxX));
    res.y = std::round(std::clamp(bestY, minY, maxY));
    return res;
}

// 一键自动整理对齐全部已启用的桌面小组件（macOS 风格靠右整齐多列瀑布流，完整保留堆叠组、零重叠、避开顶栏与 Dock）：
inline void AutoArrangeWidgets(std::vector<WidgetConfig>& widgets,
                               float workLeft, float workTop, float workRight, float workBottom,
                               bool anchorRight = true, float gapDip = 16.0f, float marginDip = 20.0f) {
    struct Group {
        std::vector<size_t> indices;
        float w = 252.0f;
        float h = 148.0f;
        float sortX = 0.0f;
        float sortY = 0.0f;
    };

    std::vector<Group> groups;
    std::unordered_map<std::wstring, size_t> stackToGroup;

    for (size_t i = 0; i < widgets.size(); ++i) {
        const auto& w = widgets[i];
        if (!w.enabled) continue;
        const auto dim = DimensionsForType(w.type);
        if (!w.stackId.empty()) {
            auto it = stackToGroup.find(w.stackId);
            if (it == stackToGroup.end()) {
                stackToGroup[w.stackId] = groups.size();
                groups.push_back({{i}, dim.width, dim.height, w.x, w.y});
            } else {
                auto& g = groups[it->second];
                g.indices.push_back(i);
                g.w = std::max(g.w, dim.width);
                g.h = std::max(g.h, dim.height);
            }
        } else {
            groups.push_back({{i}, dim.width, dim.height, w.x, w.y});
        }
    }

    if (groups.empty()) return;

    // 优先保持时钟/天气在第一列顶部，其余按原视觉位置自上而下排布
    auto typeRank = [&](const Group& g) -> int {
        const std::wstring& t = widgets[g.indices.front()].type;
        if (t == L"clock") return 0;
        if (t == L"weather") return 1;
        if (t == L"calendar") return 2;
        if (t == L"docs") return 3;
        if (t == L"clipboard") return 4;
        if (t == L"aviation") return 5;
        return 10;
    };
    std::stable_sort(groups.begin(), groups.end(), [&](const Group& a, const Group& b) {
        const int ra = typeRank(a);
        const int rb = typeRank(b);
        if (ra != rb) return ra < rb;
        if (std::fabs(a.sortY - b.sortY) > 24.0f) return a.sortY < b.sortY;
        return a.sortX < b.sortX;
    });

    const float topStart = workTop + marginDip;
    const float maxBottom = std::max(topStart + 240.0f, workBottom - marginDip);

    // 按列分配，计算每列最大宽度后统一定位 X，保证列内全部组件边缘严格对齐！
    struct Column {
        std::vector<size_t> groupIdx;
        float maxW = 0.0f;
    };
    std::vector<Column> cols;
    cols.push_back({});
    float curY = topStart;

    for (size_t gi = 0; gi < groups.size(); ++gi) {
        const auto& g = groups[gi];
        if (!cols.back().groupIdx.empty() && curY + g.h > maxBottom) {
            cols.push_back({});
            curY = topStart;
        }
        cols.back().groupIdx.push_back(gi);
        cols.back().maxW = std::max(cols.back().maxW, g.w);
        curY += g.h + gapDip;
    }

    float colAnchorX = anchorRight ? (workRight - marginDip) : (workLeft + marginDip);
    for (const auto& col : cols) {
        float colLeftX = anchorRight ? (colAnchorX - col.maxW) : colAnchorX;
        const float safeMargin = std::max(16.0f, marginDip);
        colLeftX = std::clamp(colLeftX, workLeft + safeMargin,
                              std::max(workLeft + safeMargin, workRight - col.maxW - safeMargin));
        float y = topStart;
        for (size_t gi : col.groupIdx) {
            const auto& g = groups[gi];
            const float alignedX = anchorRight ? (colLeftX + (col.maxW - g.w)) : colLeftX;
            for (size_t wi : g.indices) {
                widgets[wi].x = std::round(alignedX);
                widgets[wi].y = std::round(y);
            }
            y += g.h + gapDip;
        }
        if (anchorRight) {
            colAnchorX = colLeftX - gapDip;
        } else {
            colAnchorX = colLeftX + col.maxW + gapDip;
        }
    }
}

}  // namespace widget_layout
