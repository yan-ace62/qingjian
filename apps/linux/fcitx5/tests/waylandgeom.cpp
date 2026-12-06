//! Wayland 面板的纯几何：内容框裁剪、逻辑尺寸换算与命中。没有 Wayland / KWin 时也必须确定。
#include "present/wayland_geometry.h"

#include <cassert>
#include <cmath>
#include <vector>

namespace {

using qingjian::present::Box;
using qingjian::present::contentBox;
using qingjian::present::copyContent;
using qingjian::present::Frame;
using qingjian::present::Hit;
using qingjian::present::hitAt;
using qingjian::present::surfaceMetrics;

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

Frame makeFrame(uint32_t width, uint32_t height, uint32_t stride) {
    Frame frame;
    frame.width = width;
    frame.height = height;
    frame.stride = stride;
    return frame;
}

/// 每个像素只填第一个字节，值取 `y * 10 + x`，便于断言裁剪出的行列。
std::vector<uint8_t> makePixels(uint32_t width, uint32_t height, uint32_t stride) {
    std::vector<uint8_t> pixels(static_cast<size_t>(stride) * height, 0);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            pixels[static_cast<size_t>(stride) * y + x * 4] = static_cast<uint8_t>(y * 10 + x);
        }
    }
    return pixels;
}

}

int main() {
    // 内容区正常时原样返回；服务端带阴影外扩，内容框才是真正该显示的盒子
    Frame frame = makeFrame(240, 140, 240 * 4);
    frame.contentX = 18;
    frame.contentY = 9;
    frame.contentWidth = 200;
    frame.contentHeight = 120;
    Box box = contentBox(frame);
    assert(box.x == 18 && box.y == 9 && box.width == 200 && box.height == 120);

    // 内容区缺失/越界时退回整帧，不能拿 0 尺寸去建 surface
    frame.contentWidth = 0;
    box = contentBox(frame);
    assert(box.x == 0 && box.y == 0 && box.width == 240 && box.height == 140);
    frame.contentWidth = 200;
    frame.contentX = 240;
    box = contentBox(frame);
    assert(box.x == 0 && box.width == 240);

    // 内容框超出位图时按剩余部分裁掉，避免读到缓冲外
    frame.contentX = 200;
    frame.contentWidth = 100;
    box = contentBox(frame);
    assert(box.x == 200 && box.width == 40);
    frame.contentX = 0;
    frame.contentWidth = 200;
    frame.contentY = 130;
    frame.contentHeight = 50;
    box = contentBox(frame);
    assert(box.y == 130 && box.height == 10);

    // viewporter：分数缩放按精确倍数折逻辑尺寸，buffer_scale 固定 1
    auto metrics = surfaceMetrics(400, 200, 2.0, true);
    assert(metrics.logicalWidth == 200 && metrics.logicalHeight == 100);
    assert(metrics.bufferScale == 1 && near(metrics.pixelPerUnit, 2.0));
    metrics = surfaceMetrics(400, 200, 1.25, true);
    assert(metrics.logicalWidth == 320 && metrics.logicalHeight == 160);
    assert(metrics.bufferScale == 1 && near(metrics.pixelPerUnit, 1.25));

    // 没有 viewporter 时只能取整数倍率，1.5 会被抬到 2
    metrics = surfaceMetrics(400, 200, 1.5, false);
    assert(metrics.logicalWidth == 200 && metrics.logicalHeight == 100);
    assert(metrics.bufferScale == 2 && near(metrics.pixelPerUnit, 2.0));

    // 倍率缺失/为 0 按 1 处理，不能把候选窗缩没
    metrics = surfaceMetrics(400, 200, 0.0, false);
    assert(metrics.logicalWidth == 400 && metrics.bufferScale == 1);
    assert(near(metrics.pixelPerUnit, 1.0));

    // 小尺寸除完不能落到 0
    metrics = surfaceMetrics(3, 3, 4.0, true);
    assert(metrics.logicalWidth == 1 && metrics.logicalHeight == 1);
    assert(near(metrics.pixelPerUnit, 3.0));
    metrics = surfaceMetrics(3, 3, 4.0, false);
    assert(metrics.logicalWidth == 1 && metrics.bufferScale == 4);
    assert(near(metrics.pixelPerUnit, 3.0));
    metrics = surfaceMetrics(0, 100, 1.0, true);
    assert(metrics.logicalWidth == 0 && metrics.logicalHeight == 0);

    // 裁剪只拷内容框，且要按源 stride 跳行
    frame = makeFrame(4, 4, 20);
    frame.contentX = 1;
    frame.contentY = 1;
    frame.contentWidth = 2;
    frame.contentHeight = 2;
    const auto pixels = makePixels(4, 4, 20);
    uint8_t out[16] = {};
    assert(copyContent(frame, pixels, out, sizeof(out)));
    assert(out[0] == 11 && out[4] == 12);
    assert(out[8] == 21 && out[12] == 22);

    // 内容框缺失时整帧拷过去
    frame.contentWidth = 0;
    uint8_t full[64] = {};
    assert(copyContent(frame, pixels, full, sizeof(full)));
    assert(full[0] == 0 && full[60] == 33);

    // 缓冲不够、stride 不合法、像素不足都要拒绝，不能越界读
    uint8_t small[8] = {};
    assert(!copyContent(frame, pixels, small, sizeof(small)));
    frame.contentWidth = 2;
    frame.contentHeight = 2;
    Frame badStride = makeFrame(4, 4, 12);
    badStride.contentX = 1;
    badStride.contentY = 1;
    badStride.contentWidth = 2;
    badStride.contentHeight = 2;
    assert(!copyContent(badStride, pixels, out, sizeof(out)));
    assert(!copyContent(frame, std::vector<uint8_t>(10, 0), out, sizeof(out)));

    // 命中按内容区像素坐标，边界左闭右开，先匹配先返回
    std::vector<Hit> hits(2);
    hits[0].x = 10;
    hits[0].y = 5;
    hits[0].width = 20;
    hits[0].height = 10;
    hits[0].kind = "candidate";
    hits[0].index = 2;
    hits[1].x = 0;
    hits[1].y = 0;
    hits[1].width = 8;
    hits[1].height = 8;
    hits[1].kind = "candidate";
    hits[1].index = 0;
    assert(hitAt(hits, 10, 5) == &hits[0]);
    assert(hitAt(hits, 29, 14) == &hits[0]);
    assert(hitAt(hits, 30, 14) == nullptr);
    assert(hitAt(hits, 9, 5) == nullptr);
    assert(hitAt(hits, 0, 0) == &hits[1]);
    assert(hitAt(hits, 7, 7) == &hits[1]);
    assert(hitAt(hits, 8, 7) == nullptr);
    assert(hitAt({}, 0, 0) == nullptr);
    return 0;
}