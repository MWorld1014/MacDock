#pragma once

#include <d2d1_3.h>

// 1:1 macOS SF Symbols 风格 Direct2D 矢量图标库：
// 全部采用 ID2D1PathGeometry 真贝塞尔圆弧 + 圆角端点 (D2D1_CAP_STYLE_ROUND)，
// 统一应用于顶部菜单栏、控制中心及所有应用内独立子面板（Wi-Fi / 蓝牙 / 显示器 / 声音）。
namespace MacIcons {

void DrawWifi(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* activeBrush,
              ID2D1Brush* dimBrush, int bars = 3, bool disabled = false);

// macOS SF Symbols 风格联网/有线网络地球经纬标志（无 Wi-Fi 模块电脑专用）
void DrawEthernetNetwork(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* activeBrush,
                         ID2D1Brush* dimBrush, bool disconnected = false);

void DrawBluetooth(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush,
                   bool disabled = false);

// macOS / iOS SF Symbols 风格个人热点（双环互扣）矢量图标
void DrawPersonalHotspot(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawSun(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawDisplay(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawNightShift(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawTrueTone(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawDarkMode(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

// macOS SF Symbols 风格月牙（moon.fill）：专注 / 免打扰控制格用
void DrawMoon(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawStageManager(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawSpeaker(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush,
                 ID2D1Brush* dimBrush, float level, bool muted);

void DrawControlCenter(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush,
                       ID2D1Brush* dimBrush);

void DrawSearch(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawLock(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawChevron(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush,
                 bool right = true);

void DrawCheckmark(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawRefresh(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawTaskbarGlyph(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawMediaPrev(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);
void DrawMediaPlay(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);
void DrawMediaPause(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);
void DrawMediaNext(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush);

void DrawDeviceIcon(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush,
                    int deviceKind);  // 0=Audio, 1=Input, 2=Phone, 3=Other

// macOS SF Symbols 风格外接存储/U 盘弹出图标（⏏ + 盘体徽标）
void DrawExternalDrive(ID2D1DeviceContext* ctx, float cx, float cy, float sizePx, ID2D1Brush* brush,
                       ID2D1Brush* accentBrush = nullptr);

}  // namespace MacIcons
