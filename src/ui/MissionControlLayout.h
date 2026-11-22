#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

struct MissionTileRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

namespace MissionControlLayout {

// 纯数学无重叠窗口平铺网格算法（供单元测试与 MissionControlWindow 共用）。
inline std::vector<MissionTileRect> ComputeGrid(size_t count, float areaX, float areaY, float areaW,
                                                float areaH, float gap = 20.0f) {
    std::vector<MissionTileRect> out;
    if (count == 0 || areaW <= 20.0f || areaH <= 20.0f) return out;

    const int cols = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(count) * 1.35))));
    const int rows = static_cast<int>((count + cols - 1) / cols);

    const float cellW = std::max(80.0f, (areaW - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols));
    const float cellH = std::max(72.0f, (areaH - gap * static_cast<float>(rows - 1)) / static_cast<float>(rows));
    const float cardW = std::min(cellW, std::min(560.0f, areaW * 0.72f));
    const float cardH = std::min(cellH, std::min(380.0f, areaH * 0.72f));

    const float totalGridH = rows * cardH + (rows - 1) * gap;
    const float startY = areaY + std::max(0.0f, (areaH - totalGridH) * 0.5f);

    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const int r = static_cast<int>(i) / cols;
        const int c = static_cast<int>(i) % cols;
        const int itemsInRow = std::min(cols, static_cast<int>(count) - r * cols);
        const float rowW = itemsInRow * cardW + (itemsInRow - 1) * gap;
        const float rowStartX = areaX + std::max(0.0f, (areaW - rowW) * 0.5f);
        out.push_back({rowStartX + c * (cardW + gap), startY + r * (cardH + gap), cardW, cardH});
    }
    return out;
}

}  // namespace MissionControlLayout
