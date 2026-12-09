#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "ui/LaunchpadLogic.h"

// 壁纸局部亮度采样（4.0.5 参考实现）：把整张壁纸降采样为 64×36 线性光域网格，
// 供菜单栏 / 桌面收纳筐 / 桌面小组件按自身所在屏幕矩形取背景亮度，决定文字与描边明暗。
// 纯计算、无窗口依赖，可单元测试；线性光域均值避免直接平均 sRGB 造成的对比度误判。
namespace wallpaper_luma {

constexpr int kCols = 64;
constexpr int kRows = 36;

struct Grid {
    int cols = 0;
    int rows = 0;
    std::vector<float> lr;  // 单元平均线性 R
    std::vector<float> lg;  // 单元平均线性 G
    std::vector<float> lb;  // 单元平均线性 B
    bool Valid() const {
        const size_t n = static_cast<size_t>(cols) * static_cast<size_t>(rows);
        return cols > 0 && rows > 0 && lr.size() == n && lg.size() == n && lb.size() == n;
    }
};

inline float Clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

inline uint8_t LinearToSrgb8(float lin) {
    const float l = std::max(0.0f, lin);
    const float s = (l <= 0.0031308f) ? (l * 12.92f) : (1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f);
    return static_cast<uint8_t>(std::clamp(std::lround(s * 255.0f), 0L, 255L));
}

// 预乘 BGRA 像素（每像素 4 字节）→ 线性 RGB 网格。壁纸一般不透明，仍反预乘以兼容透明 PNG。
inline Grid BuildFromBgra(const uint8_t* bgra, int width, int height, int strideBytes = 0,
                          int cols = kCols, int rows = kRows) {
    Grid g;
    if (!bgra || width <= 0 || height <= 0 || cols <= 0 || rows <= 0) return g;
    if (strideBytes <= 0) strideBytes = width * 4;

    const int n = cols * rows;
    g.cols = cols;
    g.rows = rows;
    g.lr.assign(n, 0.0f);
    g.lg.assign(n, 0.0f);
    g.lb.assign(n, 0.0f);
    std::vector<int> counts(static_cast<size_t>(n), 0);

    for (int y = 0; y < height; ++y) {
        const int cy = std::clamp(y * rows / height, 0, rows - 1);
        const uint8_t* row = bgra + static_cast<size_t>(y) * static_cast<size_t>(strideBytes);
        for (int x = 0; x < width; ++x) {
            const int cx = std::clamp(x * cols / width, 0, cols - 1);
            const uint8_t b = row[x * 4 + 0];
            const uint8_t gc = row[x * 4 + 1];
            const uint8_t r = row[x * 4 + 2];
            const uint8_t a = row[x * 4 + 3];
            if (a == 0) continue;
            const float af = static_cast<float>(a) / 255.0f;
            const auto unpremul = [af](uint8_t c) -> uint8_t {
                return static_cast<uint8_t>(std::clamp(std::lround(static_cast<float>(c) / af), 0L, 255L));
            };
            const int idx = cy * cols + cx;
            g.lr[idx] += launchpad_logic::SrgbChannelToLinear(unpremul(r));
            g.lg[idx] += launchpad_logic::SrgbChannelToLinear(unpremul(gc));
            g.lb[idx] += launchpad_logic::SrgbChannelToLinear(unpremul(b));
            ++counts[static_cast<size_t>(idx)];
        }
    }

    for (int i = 0; i < n; ++i) {
        if (counts[static_cast<size_t>(i)] > 0) {
            const float inv = 1.0f / static_cast<float>(counts[static_cast<size_t>(i)]);
            g.lr[static_cast<size_t>(i)] *= inv;
            g.lg[static_cast<size_t>(i)] *= inv;
            g.lb[static_cast<size_t>(i)] *= inv;
        }
    }
    return g;
}

// 归一化矩形（0..1，含跨屏任意位置）→ 平均 sRGB 字节；可选输出 0..255 相对亮度。
inline bool SampleRect(const Grid& g, float u0, float v0, float u1, float v1,
                       uint8_t& outR, uint8_t& outG, uint8_t& outB, uint8_t* outLuma255 = nullptr) {
    if (!g.Valid()) return false;

    u0 = Clamp01(u0);
    u1 = Clamp01(u1);
    v0 = Clamp01(v0);
    v1 = Clamp01(v1);
    if (u0 > u1) std::swap(u0, u1);
    if (v0 > v1) std::swap(v0, v1);

    const int c0 = std::clamp(static_cast<int>(std::floor(u0 * g.cols)), 0, g.cols - 1);
    const int c1 = std::clamp(static_cast<int>(std::ceil(u1 * g.cols)) - 1, c0, g.cols - 1);
    const int r0 = std::clamp(static_cast<int>(std::floor(v0 * g.rows)), 0, g.rows - 1);
    const int r1 = std::clamp(static_cast<int>(std::ceil(v1 * g.rows)) - 1, r0, g.rows - 1);

    double sr = 0.0, sg = 0.0, sb = 0.0;
    int count = 0;
    for (int r = r0; r <= r1; ++r) {
        for (int c = c0; c <= c1; ++c) {
            const size_t i = static_cast<size_t>(r) * static_cast<size_t>(g.cols) + static_cast<size_t>(c);
            sr += g.lr[i];
            sg += g.lg[i];
            sb += g.lb[i];
            ++count;
        }
    }
    if (count == 0) return false;

    const float ar = static_cast<float>(sr / count);
    const float ag = static_cast<float>(sg / count);
    const float ab = static_cast<float>(sb / count);
    outR = LinearToSrgb8(ar);
    outG = LinearToSrgb8(ag);
    outB = LinearToSrgb8(ab);
    if (outLuma255) {
        const float lum = 0.2126f * ar + 0.7152f * ag + 0.0722f * ab;
        *outLuma255 = static_cast<uint8_t>(std::clamp(std::lround(lum * 255.0f), 0L, 255L));
    }
    return true;
}

// 背景（壁纸区域平均色）叠上玻璃着色后，是否应使用浅色（白）文字。
// tintAlpha<=0 时按纯透桌面规则（亮度阈值 0.62）；有玻璃着色时用实底规则（阈值 0.50）。
inline bool ShouldUseLightText(uint8_t r, uint8_t g, uint8_t b,
                               uint8_t tintR, uint8_t tintG, uint8_t tintB, float tintAlpha,
                               bool pureTransparentOverDesktop) {
    uint8_t er = r, eg = g, eb = b;
    if (tintAlpha > 0.001f) {
        launchpad_logic::CompositeTintOverBackground(r, g, b, tintR, tintG, tintB, tintAlpha, er, eg, eb);
    }
    return launchpad_logic::ShouldUseWhiteMenuBarForeground(er, eg, eb, pureTransparentOverDesktop);
}

// 屏幕像素矩形 → 所在显示器归一化坐标（支持负坐标副屏；越界部分会被 SampleRect 夹取）。
inline bool NormalizeScreenRect(long left, long top, long right, long bottom,
                                long monLeft, long monTop, long monRight, long monBottom,
                                float& u0, float& v0, float& u1, float& v1) {
    const long mw = monRight - monLeft;
    const long mh = monBottom - monTop;
    if (mw <= 0 || mh <= 0) return false;
    u0 = static_cast<float>(left - monLeft) / static_cast<float>(mw);
    u1 = static_cast<float>(right - monLeft) / static_cast<float>(mw);
    v0 = static_cast<float>(top - monTop) / static_cast<float>(mh);
    v1 = static_cast<float>(bottom - monTop) / static_cast<float>(mh);
    return true;
}

}  // namespace wallpaper_luma