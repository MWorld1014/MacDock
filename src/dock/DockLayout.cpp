#include "pch.h"

#include "core/MathUtil.h"
#include "dock/DockLayout.h"

namespace {

float SlotBaseExtent(DockSlotKind kind, float customW, bool vertical, const DockConfig& cfg) {
    if (kind == DockSlotKind::Separator) return 2.0f;
    if (!vertical && customW > 0.0f) return customW;
    return cfg.iconSize;
}

float ComputeGapBetween(const DockSlotInput& a, const DockSlotInput& b, const DockConfig& cfg) {
    const float sa = (a.customWidth > 0.0f) ? 1.0f : a.scale;
    const float sb = (b.customWidth > 0.0f) ? 1.0f : b.scale;
    const float avgScale = 0.5f * (sa + sb);
    const float factor = 1.0f + 0.25f * std::max(0.0f, avgScale - 1.0f);
    const float vis = std::min(a.appearance, b.appearance);
    return cfg.iconSpacing * factor * vis;
}

}  // namespace

DockOrientation DockLayout::ParseOrientation(const std::wstring& position) {
    if (position == L"top") return DockOrientation::Top;
    if (position == L"left") return DockOrientation::Left;
    if (position == L"right") return DockOrientation::Right;
    return DockOrientation::Bottom;
}

bool DockLayout::IsVertical(DockOrientation ori) {
    return ori == DockOrientation::Left || ori == DockOrientation::Right;
}

std::vector<float> DockLayout::ComputeRestCenters(const std::vector<DockSlotKind>& kinds,
                                                  const DockConfig& cfg,
                                                  const std::vector<float>& customWidths) {
    const size_t n = kinds.size();
    std::vector<float> centers(n, 0.0f);
    if (n == 0) return centers;
    const bool vertical = IsVertical(ParseOrientation(cfg.dockPosition));

    float total = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        const float cw = (i < customWidths.size()) ? customWidths[i] : 0.0f;
        total += SlotBaseExtent(kinds[i], cw, vertical, cfg);
        if (i + 1 < n) total += cfg.iconSpacing;
    }

    float c = -total * 0.5f;
    for (size_t i = 0; i < n; ++i) {
        const float cw = (i < customWidths.size()) ? customWidths[i] : 0.0f;
        const float w = SlotBaseExtent(kinds[i], cw, vertical, cfg);
        centers[i] = c + w * 0.5f;
        c += w + (i + 1 < n ? cfg.iconSpacing : 0.0f);
    }
    return centers;
}

std::vector<float> DockLayout::ComputeTargetScales(const std::vector<DockSlotKind>& kinds,
                                                   const std::vector<float>& centers,
                                                   float mouseAxisFromCenter, bool hovering,
                                                   const DockConfig& cfg) {
    const size_t n = std::min(kinds.size(), centers.size());
    std::vector<float> targets(kinds.size(), 1.0f);
    if (!hovering || n == 0 || cfg.magnification <= 1.0f) return targets;

    const float pitch = cfg.iconSize + cfg.iconSpacing;
    const float sigma = std::max(12.0f, cfg.sigmaIcons * pitch);
    const float invTwoSigmaSq = 1.0f / (2.0f * sigma * sigma);
    const float gain = cfg.magnification - 1.0f;

    for (size_t i = 0; i < n; ++i) {
        if (kinds[i] == DockSlotKind::Separator) {
            targets[i] = 1.0f;
            continue;
        }
        const float d = mouseAxisFromCenter - centers[i];
        const float factor = std::exp(-(d * d) * invTwoSigmaSq);
        targets[i] = 1.0f + gain * factor;
    }
    return targets;
}

DockLayoutResult DockLayout::Compute(const std::vector<DockSlotInput>& inputs, float containerWidth,
                                     float containerHeight, const DockConfig& cfg, int insertGapSlot,
                                     float insertGapWidth) {
    DockLayoutResult out;
    out.orientation = ParseOrientation(cfg.dockPosition);
    const bool vertical = IsVertical(out.orientation);
    const size_t n = inputs.size();
    out.items.resize(n);

    const float clampedGapWidth = std::max(0.0f, insertGapWidth);

    std::vector<float> extents(n, 0.0f);
    std::vector<float> gaps(n > 1 ? n - 1 : 0, 0.0f);
    float innerLen = clampedGapWidth;

    for (size_t i = 0; i < n; ++i) {
        const auto& in = inputs[i];
        const float vis = mathx::Clamp(in.appearance, 0.0f, 1.0f);
        if (in.kind == DockSlotKind::Separator) {
            extents[i] = 2.0f;
        } else if (!vertical && in.customWidth > 0.0f) {
            // 水平 Dock 宽胶囊（音乐与歌词）：保持稳定宽度，轻微呼吸缩放避免整条 Dock 抖动
            const float gentle = 1.0f + 0.04f * std::max(0.0f, in.scale - 1.0f);
            extents[i] = in.customWidth * gentle * vis;
        } else {
            extents[i] = cfg.iconSize * in.scale * vis;
        }
        innerLen += extents[i];
        if (i + 1 < n) {
            gaps[i] = ComputeGapBetween(in, inputs[i + 1], cfg);
            innerLen += gaps[i];
        }
    }

    float plateLen = innerLen + cfg.paddingX * 2.0f;
    float fitScale = 1.0f;
    const float maxAllowedLen = std::max(160.0f, (vertical ? containerHeight : containerWidth) - 16.0f);
    if (plateLen > maxAllowedLen && innerLen > 1.0f) {
        // 防溢出自适应缩放：当应用数量较多超出屏幕宽度/高度时，等比收敛槽位与间距，确保所有应用图标始终留在可视屏幕内！
        fitScale = mathx::Clamp((maxAllowedLen - cfg.paddingX * 2.0f) / innerLen, 0.42f, 1.0f);
        innerLen = clampedGapWidth * fitScale;
        for (size_t i = 0; i < n; ++i) {
            if (inputs[i].kind != DockSlotKind::Separator) {
                extents[i] *= fitScale;
            }
            innerLen += extents[i];
            if (i + 1 < n) {
                gaps[i] *= fitScale;
                innerLen += gaps[i];
            }
        }
        plateLen = innerLen + cfg.paddingX * 2.0f;
    }
    const float effGapWidth = clampedGapWidth * fitScale;
    const float effIconSize = cfg.iconSize * fitScale;
    const float effPlateThick = effIconSize + cfg.paddingY * 2.0f;

    if (!vertical) {
        // ---- 底部 / 顶部水平 Dock ----
        const bool isTop = (out.orientation == DockOrientation::Top);
        const float plateY = isTop ? cfg.bottomMargin : (containerHeight - cfg.bottomMargin - effPlateThick);
        const float plateBottom = plateY + effPlateThick;
        const float baselineY = isTop ? (plateY + cfg.paddingY) : (plateBottom - cfg.paddingY);
        const float indicatorY = isTop ? (plateY + 4.6f) : (plateBottom - 4.6f);

        out.plateWidth = plateLen;
        out.plateHeight = effPlateThick;
        out.plateX = (containerWidth - out.plateWidth) * 0.5f;
        out.plateY = plateY;

        float cursorX = out.plateX + cfg.paddingX;
        float minTop = plateY;
        float maxBottom = plateBottom;
        bool gapApplied = false;

        for (size_t i = 0; i < n; ++i) {
            if (!gapApplied && insertGapSlot >= 0 && static_cast<size_t>(insertGapSlot) == i) {
                cursorX += effGapWidth;
                gapApplied = true;
            }

            const auto& in = inputs[i];
            DockItemLayout item;
            item.kind = in.kind;
            item.scale = in.scale;
            item.baseX = cursorX;

            if (in.kind == DockSlotKind::Separator) {
                const float sepH = std::max(16.0f, effPlateThick - 18.0f);
                item.baseSize = 2.0f;
                item.width = 1.5f;
                item.height = sepH;
                item.x = cursorX + in.shiftX;
                item.y = plateY + (effPlateThick - sepH) * 0.5f;
                item.centerX = item.x + item.width * 0.5f;
                item.centerY = item.y + item.height * 0.5f;
                item.indicatorX = item.centerX;
                item.indicatorY = indicatorY;
            } else if (in.customWidth > 0.0f) {
                const float vis = mathx::Clamp(in.appearance, 0.0f, 1.0f);
                const float gentleH = effIconSize * (1.0f + 0.06f * std::max(0.0f, in.scale - 1.0f));
                const float drawW = extents[i] * in.squashX;
                const float drawH = gentleH * vis * in.squashY;
                const float slotCenterX = cursorX + extents[i] * 0.5f + in.shiftX;
                const float lift = std::max(0.0f, in.scale - 1.0f) * 1.8f * vis;

                item.baseSize = gentleH;
                item.width = drawW;
                item.height = drawH;
                item.x = slotCenterX - drawW * 0.5f;
                if (isTop) {
                    item.y = baselineY + lift + in.jumpOffset;
                    maxBottom = std::max(maxBottom, item.y + drawH);
                } else {
                    item.y = baselineY - drawH - lift - in.jumpOffset;
                    minTop = std::min(minTop, item.y);
                }
                item.centerX = slotCenterX;
                item.centerY = item.y + drawH * 0.5f;
                item.indicatorX = slotCenterX;
                item.indicatorY = indicatorY;
            } else {
                const float sz = effIconSize * in.scale;
                const float vis = mathx::Clamp(in.appearance, 0.0f, 1.0f);
                const float drawW = sz * vis * in.squashX;
                const float drawH = sz * vis * in.squashY;
                const float slotCenterX = cursorX + extents[i] * 0.5f + in.shiftX;
                const float lift = std::max(0.0f, in.scale - 1.0f) * 3.0f * vis;

                item.baseSize = sz;
                item.width = drawW;
                item.height = drawH;
                item.x = slotCenterX - drawW * 0.5f;
                if (isTop) {
                    item.y = baselineY + lift + in.jumpOffset;
                    maxBottom = std::max(maxBottom, baselineY + sz * vis + lift);
                } else {
                    item.y = baselineY - drawH - lift - in.jumpOffset;
                    minTop = std::min(minTop, baselineY - sz * vis - lift);
                }
                item.centerX = slotCenterX;
                item.centerY = item.y + drawH * 0.5f;
                item.indicatorX = slotCenterX;
                item.indicatorY = indicatorY;
            }

            out.items[i] = item;
            cursorX += extents[i] + (i + 1 < n ? gaps[i] : 0.0f);
        }

        out.interactiveLeft = out.plateX;
        out.interactiveTop = minTop;
        out.interactiveRight = out.plateX + out.plateWidth;
        out.interactiveBottom = maxBottom;
        return out;
    }

    // ---- 左侧 / 右侧竖排 Dock ----
    const bool isLeft = (out.orientation == DockOrientation::Left);
    const float plateX = isLeft ? cfg.bottomMargin : (containerWidth - cfg.bottomMargin - effPlateThick);
    const float plateY = (containerHeight - plateLen) * 0.5f;
    const float baselineX = isLeft ? (plateX + cfg.paddingY) : (plateX + effPlateThick - cfg.paddingY);
    const float indicatorX = isLeft ? (plateX + 3.2f) : (plateX + effPlateThick - 3.2f);

    out.plateX = plateX;
    out.plateY = plateY;
    out.plateWidth = effPlateThick;
    out.plateHeight = plateLen;

    float cursorY = plateY + cfg.paddingX;
    float minLeft = plateX;
    float maxRight = plateX + effPlateThick;
    bool gapApplied = false;

    for (size_t i = 0; i < n; ++i) {
        if (!gapApplied && insertGapSlot >= 0 && static_cast<size_t>(insertGapSlot) == i) {
            cursorY += effGapWidth;
            gapApplied = true;
        }

        const auto& in = inputs[i];
        DockItemLayout item;
        item.kind = in.kind;
        item.scale = in.scale;
        item.baseX = cursorY;

        if (in.kind == DockSlotKind::Separator) {
            const float sepW = std::max(16.0f, effPlateThick - 18.0f);
            item.baseSize = 2.0f;
            item.width = sepW;
            item.height = 1.5f;
            item.x = plateX + (effPlateThick - sepW) * 0.5f;
            item.y = cursorY + in.shiftX;
            item.centerX = item.x + item.width * 0.5f;
            item.centerY = item.y + item.height * 0.5f;
            item.indicatorX = indicatorX;
            item.indicatorY = item.centerY;
        } else {
            const float sz = effIconSize * in.scale;
            const float vis = mathx::Clamp(in.appearance, 0.0f, 1.0f);
            const float drawW = sz * vis * in.squashY;
            const float drawH = sz * vis * in.squashX;
            const float slotCenterY = cursorY + extents[i] * 0.5f + in.shiftX;
            const float lift = std::max(0.0f, in.scale - 1.0f) * 3.0f * vis;

            item.baseSize = sz;
            item.width = drawW;
            item.height = drawH;
            if (isLeft) {
                item.x = baselineX + lift + in.jumpOffset;
                maxRight = std::max(maxRight, baselineX + sz * vis + lift);
            } else {
                item.x = baselineX - drawW - lift - in.jumpOffset;
                minLeft = std::min(minLeft, baselineX - sz * vis - lift);
            }
            item.y = slotCenterY - drawH * 0.5f;
            item.centerX = item.x + drawW * 0.5f;
            item.centerY = slotCenterY;
            item.indicatorX = indicatorX;
            item.indicatorY = slotCenterY;
        }

        out.items[i] = item;
        cursorY += extents[i] + (i + 1 < n ? gaps[i] : 0.0f);
    }

    out.interactiveLeft = minLeft;
    out.interactiveTop = plateY;
    out.interactiveRight = maxRight;
    out.interactiveBottom = plateY + plateLen;
    return out;
}

int DockLayout::HitTest(const DockLayoutResult& layout, float dipX, float dipY) {
    const bool vertical = IsVertical(layout.orientation);
    // 费茨定律（Fitts's Law）零死区外扩：贴底/贴边到屏幕最外像素及图标上下缘 12~24 DIP 均稳定命中，
    // 消除 bottomMargin 与图标间距造成的“点到但无反应”死区！
    const float crossExpandOuter = 24.0f;
    const float crossExpandInner = 12.0f;
    const float axisExpand = 10.0f;
    if (!vertical) {
        const bool isTop = (layout.orientation == DockOrientation::Top);
        const float minY = layout.interactiveTop - (isTop ? crossExpandOuter : crossExpandInner);
        const float maxY = layout.interactiveBottom + (isTop ? crossExpandInner : crossExpandOuter);
        if (dipY < minY || dipY > maxY) return -1;
        if (dipX < layout.interactiveLeft - axisExpand || dipX > layout.interactiveRight + axisExpand) return -1;
    } else {
        const float minX = layout.interactiveLeft - crossExpandOuter;
        const float maxX = layout.interactiveRight + crossExpandOuter;
        if (dipX < minX || dipX > maxX) return -1;
        if (dipY < layout.interactiveTop - axisExpand || dipY > layout.interactiveBottom + axisExpand) return -1;
    }

    int best = -1;
    float bestDist = 1e9f;
    int nearestFallback = -1;
    float nearestFallbackDist = 1e9f;
    for (size_t i = 0; i < layout.items.size(); ++i) {
        const auto& item = layout.items[i];
        if (item.kind == DockSlotKind::Separator) continue;
        if (!vertical) {
            const float d = std::fabs(dipX - item.centerX);
            if (dipX >= item.x - 6.0f && dipX <= item.x + item.width + 6.0f) {
                if (d < bestDist) {
                    bestDist = d;
                    best = static_cast<int>(i);
                }
            }
            if (d <= item.width * 0.65f + 10.0f && d < nearestFallbackDist) {
                nearestFallbackDist = d;
                nearestFallback = static_cast<int>(i);
            }
        } else {
            const float d = std::fabs(dipY - item.centerY);
            if (dipY >= item.y - 6.0f && dipY <= item.y + item.height + 6.0f) {
                if (d < bestDist) {
                    bestDist = d;
                    best = static_cast<int>(i);
                }
            }
            if (d <= item.height * 0.65f + 10.0f && d < nearestFallbackDist) {
                nearestFallbackDist = d;
                nearestFallback = static_cast<int>(i);
            }
        }
    }
    return (best >= 0) ? best : nearestFallback;
}

int DockLayout::ComputeDragInsertSlot(const DockLayoutResult& layout, float dipAxisCoord, size_t pinnedCount) {
    const bool vertical = IsVertical(layout.orientation);
    size_t firstPinned = 0;
    while (firstPinned < layout.items.size() && layout.items[firstPinned].kind == DockSlotKind::Launchpad) {
        ++firstPinned;
    }
    if (pinnedCount == 0 || firstPinned >= layout.items.size()) return static_cast<int>(firstPinned);

    // 固定区里可能穿插「启动台」槽位（默认访达在左、启动台紧随其后），
    // 因此区间终点按类型统计，而不是简单地 firstPinned + pinnedCount。
    size_t end = firstPinned;
    for (size_t i = firstPinned; i < layout.items.size(); ++i) {
        const auto k = layout.items[i].kind;
        if (k == DockSlotKind::Pinned || k == DockSlotKind::Launchpad) {
            end = i + 1;
        } else {
            break;
        }
    }

    int slot = static_cast<int>(firstPinned);
    for (size_t i = firstPinned; i < end; ++i) {
        const float center = vertical ? layout.items[i].centerY : layout.items[i].centerX;
        if (dipAxisCoord > center) {
            slot = static_cast<int>(i + 1);
        }
    }
    return std::clamp(slot, static_cast<int>(firstPinned), static_cast<int>(end));
}

int DockLayout::ComputeDragInsertSlotInRange(const DockLayoutResult& layout, float dipAxisCoord, int minSlot,
                                             int maxSlot) {
    if (minSlot > maxSlot) return minSlot;
    const bool vertical = IsVertical(layout.orientation);
    int slot = minSlot;
    const int end = std::min<int>(static_cast<int>(layout.items.size()), maxSlot);
    for (int i = std::max(0, minSlot); i < end; ++i) {
        const float center = vertical ? layout.items[i].centerY : layout.items[i].centerX;
        if (dipAxisCoord > center) {
            slot = i + 1;
        }
    }
    return std::clamp(slot, minSlot, maxSlot);
}

BounceSample DockLayout::SampleBounce(float elapsedSec, float maxJumpHeight, float periodSec) {
    if (elapsedSec < 0.0f || periodSec <= 0.01f) return {};
    const float u = std::fmod(elapsedSec, periodSec) / periodSec;
    constexpr float kAirRatio = 0.84f;
    if (u <= kAirRatio) {
        const float p = u / kAirRatio;
        const float arc = 4.0f * p * (1.0f - p);
        const float mid = std::sin(p * mathx::kPi);
        return {arc * maxJumpHeight, 1.0f - 0.04f * mid, 1.0f + 0.05f * mid};
    }
    const float q = (u - kAirRatio) / (1.0f - kAirRatio);
    const float squash = std::sin(q * mathx::kPi);
    return {0.0f, 1.0f + 0.12f * squash, 1.0f - 0.14f * squash};
}
