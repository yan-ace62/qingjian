//! 自绘候选窗的一帧：Server 画好的位图描述与点击区，来自响应帧里的 `present` 字段。
#ifndef QINGJIAN_PRESENT_FRAME_H
#define QINGJIAN_PRESENT_FRAME_H

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace qingjian {
namespace present {

/// 一块可点区域与它对应的动作。`kind` 只做转发，语义由 Server 定。
struct Hit {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    std::string kind;

    /// `candidate` / `translation`：页内候选下标。
    int index = 0;

    /// `translation`：第几条译词。
    int sense = 0;

    /// `page`：-1 上一页、1 下一页。
    int delta = 0;
};

/// 一帧位图；像素在共享内存里，用 `shm` 段名与 `seq` 取。
struct Frame {
    uint64_t seq = 0;
    std::string shm;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t contentX = 0;
    uint32_t contentY = 0;
    uint32_t contentWidth = 0;
    uint32_t contentHeight = 0;
    /// 内容区上下看得见的阴影像素；旧 Server 不带时为 0，落位退化为内容区直接贴光标。
    uint32_t overhangTop = 0;
    uint32_t overhangBottom = 0;
    double scale = 1.0;
    std::vector<Hit> hits;

    /// 中英提示帧：显示片刻后由前端收起，不当候选窗用（不挡框架面板）。
    bool status = false;
};

/// 解析响应帧里的 `present`；字段缺失、动作不认识或段名不合法返回 `false`。
bool parseFrame(const nlohmann::json &value, Frame &frame);

}
}

#endif
