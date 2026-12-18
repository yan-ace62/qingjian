//! 读 Server 写好的位图共享内存段：校验段头后把像素拷到本地缓冲。
#ifndef QINGJIAN_PRESENT_SHM_READER_H
#define QINGJIAN_PRESENT_SHM_READER_H

#include "present/frame.h"
#include <cstdint>
#include <string>
#include <vector>

namespace qingjian {
namespace present {

class ShmReader {
public:
    ShmReader() = default;
    ~ShmReader();

    ShmReader(const ShmReader &) = delete;
    ShmReader &operator=(const ShmReader &) = delete;

    /// 按 `frame` 的段名与序号取一帧；像素按行紧凑放进 `pixels`（BGRA）。
    /// 段不存在、头对不上或序号不符返回 `false`；段被服务端扩过则重开映射再读一次。
    bool read(const Frame &frame, std::vector<uint8_t> &pixels);

private:
    bool mapSegment(const std::string &name);
    bool copyFrame(const Frame &frame, std::vector<uint8_t> &pixels);
    void unmap();

    int fd_ = -1;
    void *map_ = nullptr;
    size_t size_ = 0;
    std::string name_;
};

}
}

#endif
