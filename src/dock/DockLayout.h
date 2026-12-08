#pragma once

#include <string>
#include <vector>

#include "app/Config.h"

enum class DockOrientation {
    Bottom,
    Top,
    Left,
    Right,
};

enum class DockSlotKind {
    Launchpad,     // 左侧固定启动台入口
    Pinned,        // 用户固定应用
    Separator,     // 竖向/横向分割线
    Recent,        // 未固定运行中应用
    Minimized,     // 最小化窗口缩略图
    Music,         // Dock 整合音乐与实时歌词模块（悬停弹出控制卡片）
    IPhoneMirror,  // iOS (iPhone) 屏幕镜像快捷入口
    Stack,         // 文件夹堆栈（如下载）
    Tray,          // Dock 系统托盘与快捷操作抽屉
    Power,         // Dock 关机/重启/睡眠/锁屏电源中心入口
    Clock,         // Dock 时间与日期胶囊（点击查看含农历日历）
    Trash,         // 系统回收站
};

struct DockSlotInput {
    DockSlotKind kind = DockSlotKind::Pinned;
    float scale = 1.0f;           // 鱼眼缩放倍率
    float appearance = 1.0f;      // 出现/消失过渡宽度比例 [0, 1]
    float shiftX = 0.0f;          // 重排让位瞬态主轴偏移（DIP：水平 Dock 为 X，竖直 Dock 为 Y）
    float jumpOffset = 0.0f;      // Bounce 朝桌面内侧跳起偏移（DIP）
    float squashX = 1.0f;         // 弹跳挤压主轴倍率
    float squashY = 1.0f;         // 弹跳挤压副轴倍率
    float customWidth = 0.0f;     // 可选自定义宽度（DIP，仅底部水平 Dock 生效，用于 Music 歌词胶囊）
};

struct DockItemLayout {
    DockSlotKind kind = DockSlotKind::Pinned;
    float x = 0.0f;               // 绘制左上角 X（DIP）
    float y = 0.0f;               // 绘制左上角 Y（DIP，含跳动与挤压）
    float width = 48.0f;          // 绘制宽（DIP）
    float height = 48.0f;         // 绘制高（DIP）
    float baseX = 0.0f;           // 兼容字段：主轴槽位起点（Bottom 为 X，Left/Right 为 Y）
    float baseSize = 48.0f;       // 未挤压的鱼眼目标尺寸
    float scale = 1.0f;
    float centerX = 0.0f;         // 视觉中心 X（DIP）
    float centerY = 0.0f;         // 视觉中心 Y（DIP）
    float indicatorX = 0.0f;      // 状态小圆点中心 X（DIP）
    float indicatorY = 0.0f;      // 状态小圆点中心 Y（DIP）
};

struct DockLayoutResult {
    DockOrientation orientation = DockOrientation::Bottom;
    float plateX = 0.0f;
    float plateY = 0.0f;
    float plateWidth = 0.0f;
    float plateHeight = 0.0f;
    float interactiveLeft = 0.0f;
    float interactiveTop = 0.0f;
    float interactiveRight = 0.0f;
    float interactiveBottom = 0.0f;
    std::vector<DockItemLayout> items;
};

struct BounceSample {
    float jumpY = 0.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
};

namespace DockLayout {

DockOrientation ParseOrientation(const std::wstring& position);
bool IsVertical(DockOrientation ori);

// 计算带分割线的未放大槽位主轴中心坐标（相对于容器主轴中心）。
std::vector<float> ComputeRestCenters(const std::vector<DockSlotKind>& kinds, const DockConfig& cfg,
                                      const std::vector<float>& customWidths = {});

// 根据鼠标主轴位置（相对于容器主轴中心）与是否悬停，计算每个槽位的目标缩放倍率（高斯鱼眼曲线）。
std::vector<float> ComputeTargetScales(const std::vector<DockSlotKind>& kinds,
                                       const std::vector<float>& centers, float mouseAxisFromCenter,
                                       bool hovering, const DockConfig& cfg);

// 根据各槽位输入状态及可选的拖拽占位空隙，计算完整布局（支持 Bottom / Left / Right，单位：DIP）。
DockLayoutResult Compute(const std::vector<DockSlotInput>& inputs, float containerWidth,
                         float containerHeight, const DockConfig& cfg, int insertGapSlot = -1,
                         float insertGapWidth = 0.0f);

// 命中测试：返回鼠标所在可点击图标索引（跳过分割线），未命中返回 -1。
int HitTest(const DockLayoutResult& layout, float dipX, float dipY);

// 根据指针主轴坐标计算拖拽应插入的槽位下标（自动处理最左侧/穿插的 Launchpad，落在 Pinned 区间内）。
int ComputeDragInsertSlot(const DockLayoutResult& layout, float dipAxisCoord, size_t pinnedCount);

// 根据指针主轴坐标在指定槽位区间 [minSlot, maxSlot] 内计算插入下标（用于右侧可拖拽编辑模块重排）。
int ComputeDragInsertSlotInRange(const DockLayoutResult& layout, float dipAxisCoord, int minSlot,
                                 int maxSlot);

// 采样 macOS 风格弹跳 + 落地挤压曲线。
BounceSample SampleBounce(float elapsedSec, float maxJumpHeight, float periodSec = 0.62f);

}  // namespace DockLayout
