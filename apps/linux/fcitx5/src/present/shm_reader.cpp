#include "present/shm_reader.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace qingjian {
namespace present {
namespace {

/// 与 Server 的 `present::shm` 逐字段对齐。
struct Header {
    uint32_t magic;
    uint32_t format;
    uint64_t seq;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t contentX;
    uint32_t contentY;
    uint32_t contentWidth;
    uint32_t contentHeight;
    float scale;
    uint32_t reserved[4];
};
static_assert(sizeof(Header) == 64, "段头布局必须与 Server 一致");

constexpr uint32_t kMagic = 0x5246'4A51; // 「QJFR」
constexpr uint32_t kFormat = 1;
constexpr size_t kHeaderSize = sizeof(Header);
constexpr uint32_t kMaxSide = 16384;

}

ShmReader::~ShmReader() { unmap(); }

void ShmReader::unmap() {
    if (map_) munmap(map_, size_);
    map_ = nullptr;
    size_ = 0;
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
    name_.clear();
}

bool ShmReader::mapSegment(const std::string &name) {
    unmap();
    // POSIX shm 名带前导斜杠；Server 下发的是不带斜杠的段名
    fd_ = shm_open(("/" + name).c_str(), O_RDONLY | O_CLOEXEC, 0);
    if (fd_ < 0) return false;
    struct stat info {};
    if (fstat(fd_, &info) != 0 || info.st_size < static_cast<off_t>(kHeaderSize)) {
        unmap();
        return false;
    }
    map_ = mmap(nullptr, static_cast<size_t>(info.st_size), PROT_READ, MAP_SHARED, fd_, 0);
    if (map_ == MAP_FAILED) {
        map_ = nullptr;
        unmap();
        return false;
    }
    size_ = static_cast<size_t>(info.st_size);
    name_ = name;
    return true;
}

bool ShmReader::read(const Frame &frame, std::vector<uint8_t> &pixels) {
    // 段只在第一帧时开一次；同名就一直复用
    if (fd_ < 0 || name_ != frame.shm) {
        if (!mapSegment(frame.shm)) return false;
    }
    if (copyFrame(frame, pixels)) return true;
    // 段可能在映射之后被服务端长大后重写（高缩放下的大候选窗），或名字指向同名旧段：
    // 重开一次取到新长度再读，否则这一帧连同之后每一帧都会被容量判掉。
    unmap();
    if (!mapSegment(frame.shm)) return false;
    return copyFrame(frame, pixels);
}

bool ShmReader::copyFrame(const Frame &frame, std::vector<uint8_t> &pixels) {
    Header header {};
    memcpy(&header, map_, kHeaderSize);
    if (header.magic != kMagic || header.format != kFormat) return false;
    if (header.seq != frame.seq || header.width != frame.width || header.height != frame.height ||
        header.stride != frame.stride)
        return false;
    if (header.width > kMaxSide || header.height > kMaxSide || header.stride < header.width * 4)
        return false;
    const size_t bytes = static_cast<size_t>(header.stride) * header.height;
    if (kHeaderSize + bytes > size_) return false;
    pixels.resize(static_cast<size_t>(header.width) * 4 * header.height);
    const auto *source = static_cast<const uint8_t *>(map_) + kHeaderSize;
    for (uint32_t row = 0; row < header.height; ++row) {
        memcpy(pixels.data() + static_cast<size_t>(row) * header.width * 4,
               source + static_cast<size_t>(row) * header.stride, header.width * 4);
    }
    return true;
}

}
}
