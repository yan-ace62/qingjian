#include "present/wayland_geometry.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace qingjian {
namespace present {

namespace {

int integerScale(double scale) {
    if (!(scale > 0)) return 1;
    return std::clamp(static_cast<int>(std::lround(scale)), 1, 4);
}

} // namespace

Box contentBox(const Frame &frame) {
    Box box{frame.contentX, frame.contentY, frame.contentWidth, frame.contentHeight};
    if (box.width == 0 || box.height == 0 || box.x >= frame.width || box.y >= frame.height) {
        return {0, 0, frame.width, frame.height};
    }
    box.width = std::min(box.width, frame.width - box.x);
    box.height = std::min(box.height, frame.height - box.y);
    return box;
}

SurfaceMetrics surfaceMetrics(uint32_t pixelWidth, uint32_t pixelHeight, double scale,
                              bool hasViewport) {
    SurfaceMetrics metrics;
    if (pixelWidth == 0 || pixelHeight == 0) return metrics;
    const double effective = scale > 0 ? std::min(scale, 4.0) : 1.0;
    if (hasViewport) {
        metrics.bufferScale = 1;
        metrics.logicalWidth =
            std::max(1u, static_cast<uint32_t>(std::lround(pixelWidth / effective)));
        metrics.logicalHeight =
            std::max(1u, static_cast<uint32_t>(std::lround(pixelHeight / effective)));
    } else {
        metrics.bufferScale = integerScale(effective);
        metrics.logicalWidth =
            std::max(1u, pixelWidth / static_cast<uint32_t>(metrics.bufferScale));
        metrics.logicalHeight =
            std::max(1u, pixelHeight / static_cast<uint32_t>(metrics.bufferScale));
    }
    metrics.pixelPerUnit = static_cast<double>(pixelWidth) / metrics.logicalWidth;
    return metrics;
}

bool copyContent(const Frame &frame, const std::vector<uint8_t> &pixels, uint8_t *out,
                 size_t outSize) {
    if (!out || frame.width == 0 || frame.height == 0 || frame.stride < frame.width * 4) {
        return false;
    }
    if (pixels.size() < static_cast<size_t>(frame.stride) * frame.height) return false;
    const Box box = contentBox(frame);
    const size_t stride = static_cast<size_t>(box.width) * 4;
    if (box.width == 0 || box.height == 0 || outSize < stride * box.height) return false;
    for (uint32_t y = 0; y < box.height; ++y) {
        std::memcpy(out + stride * y,
                    pixels.data() + static_cast<size_t>(frame.stride) * (box.y + y) + box.x * 4,
                    stride);
    }
    return true;
}

const Hit *hitAt(const std::vector<Hit> &hits, int px, int py) {
    for (const auto &hit : hits) {
        if (px >= hit.x && px < hit.x + hit.width && py >= hit.y && py < hit.y + hit.height) {
            return &hit;
        }
    }
    return nullptr;
}

}
}