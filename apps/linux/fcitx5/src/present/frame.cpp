#include "present/frame.h"

#include <algorithm>

namespace qingjian {
namespace present {
namespace {

/// 段名直接拼进 `/dev/shm`，只放行安全字符，避免拼出别的路径。
bool safeShmName(const std::string &name) {
    if (name.empty() || name.size() > 64 || name.front() == '/' || name.front() == '.') return false;
    for (const char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
              c == '_' || c == '.'))
            return false;
    }
    return true;
}

int number(const nlohmann::json &value, const char *key, int fallback = 0) {
    const auto it = value.find(key);
    return it != value.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

}

bool parseFrame(const nlohmann::json &value, Frame &frame) {
    try {
        frame.seq = value.at("seq").get<uint64_t>();
        frame.shm = value.at("shm").get<std::string>();
        frame.width = value.at("width").get<uint32_t>();
        frame.height = value.at("height").get<uint32_t>();
        frame.stride = value.at("stride").get<uint32_t>();
        const auto &content = value.at("content");
        frame.contentX = content.at("x").get<uint32_t>();
        frame.contentY = content.at("y").get<uint32_t>();
        frame.contentWidth = content.at("width").get<uint32_t>();
        frame.contentHeight = content.at("height").get<uint32_t>();
        frame.overhangTop =
            static_cast<uint32_t>(std::max(0, number(value, "overhang_top", 0)));
        frame.overhangBottom =
            static_cast<uint32_t>(std::max(0, number(value, "overhang_bottom", 0)));
        frame.scale = value.value("scale", 1.0);
        frame.status = value.value("kind", "panel") == "status";
        frame.hits.clear();
        const auto &hits = value.at("hits");
        if (!hits.is_array()) return false;
        for (const auto &entry : hits) {
            Hit hit;
            hit.x = number(entry, "x");
            hit.y = number(entry, "y");
            hit.width = number(entry, "width");
            hit.height = number(entry, "height");
            const auto &target = entry.at("target");
            hit.kind = target.at("kind").get<std::string>();
            if (hit.kind == "candidate") {
                hit.index = number(target, "index");
            } else if (hit.kind == "translation") {
                hit.index = number(target, "candidate");
                hit.sense = number(target, "sense");
            } else if (hit.kind == "page") {
                hit.delta = number(target, "delta");
            } else {
                continue;
            }
            frame.hits.push_back(hit);
        }
        return safeShmName(frame.shm) && frame.width > 0 && frame.height > 0 &&
               frame.stride >= frame.width * 4 && frame.contentWidth > 0 && frame.contentHeight > 0;
    } catch (const std::exception &) {
        return false;
    }
}

}
}
