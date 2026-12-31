//! Wayland 面板的纯几何：内容框裁剪、逻辑尺寸换算、命中判断。不依赖 Wayland / fcitx。
#ifndef QINGJIAN_PRESENT_WAYLAND_GEOMETRY_H
#define QINGJIAN_PRESENT_WAYLAND_GEOMETRY_H

#include "present/frame.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace qingjian {
namespace present {

/// 位图里真正该显示的盒子（去掉阴影外扩）；内容区为空或越界时退回整帧。
struct Box {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

Box contentBox(const Frame &frame);

/// 贴到 surface 上的逻辑尺寸与「像素 / surface 单位」之比。
struct SurfaceMetrics {
    uint32_t logicalWidth = 0;
    uint32_t logicalHeight = 0;
    /// 乘 `wl_surface_set_buffer_scale` 的整数倍率；用 viewporter 时为 1。
    int bufferScale = 1;
    double pixelPerUnit = 1;
};

/// `hasViewport` 为真时按精确缩放折逻辑尺寸；否则按整数缩放下取整。
SurfaceMetrics surfaceMetrics(uint32_t pixelWidth, uint32_t pixelHeight, double scale,
                              bool hasViewport);

/// 把内容框按行拷进紧凑缓冲（stride = width * 4）。参数不合法返回 `false`。
bool copyContent(const Frame &frame, const std::vector<uint8_t> &pixels, uint8_t *out,
                 size_t outSize);

/// 按内容区像素坐标找第一个命中的区域；没命中返回 `nullptr`。
const Hit *hitAt(const std::vector<Hit> &hits, int px, int py);

}
}

#endif