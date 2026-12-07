//! 位图共享内存的写端：段头描述尺寸与内容区，像素紧跟其后。
//!
//! 先写像素再写头（中间放一道 release 屏障），前端读到新头时像素已经就位。

use std::ffi::CString;
use std::io;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::ptr;
use std::sync::atomic::{Ordering, fence};

use qingjian_platform::protocol::linux::{
    PRESENT_FORMAT, PRESENT_HEADER_SIZE, PRESENT_MAGIC, PRESENT_SHM_PREFIX, PresentRect,
};
use qingjian_render::Pixmap;

/// 1 倍缩放下的起步段容量；`write` 实际按「它 × 缩放²」起步。
const INITIAL_CAPACITY: usize = 4 * 1024 * 1024;

/// 段容量上限：画不下的帧直接丢掉，不无限占 /dev/shm。
const MAX_CAPACITY: usize = 64 * 1024 * 1024;

const HEADER: usize = PRESENT_HEADER_SIZE as usize;

/// 段头各字段的偏移（字节），与前端 `frame_reader` 里的结构体逐字段对齐。
const OFF_MAGIC: usize = 0;
const OFF_FORMAT: usize = 4;
const OFF_SEQ: usize = 8;
const OFF_WIDTH: usize = 16;
const OFF_HEIGHT: usize = 20;
const OFF_STRIDE: usize = 24;
const OFF_CONTENT_X: usize = 28;
const OFF_CONTENT_Y: usize = 32;
const OFF_CONTENT_WIDTH: usize = 36;
const OFF_CONTENT_HEIGHT: usize = 40;
const OFF_SCALE: usize = 44;

/// 清掉同前缀但进程已不在的段；被信号杀掉的实例不会走 `Drop`。
fn sweep_stale() {
    let head = format!("{PRESENT_SHM_PREFIX}-{}-", unsafe { libc::geteuid() });
    let Ok(entries) = std::fs::read_dir("/dev/shm") else {
        return;
    };
    for entry in entries.flatten() {
        let name = entry.file_name();
        let Some(name) = name.to_str() else { continue };
        let Some(pid) = name
            .strip_prefix(head.as_str())
            .and_then(|rest| rest.parse::<i32>().ok())
        else {
            continue;
        };
        if pid == std::process::id() as i32 {
            continue;
        }
        // SAFETY: 信号 0 只探测进程是否存在，不投递信号
        if unsafe { libc::kill(pid, 0) } == -1
            && let Ok(cname) = CString::new(name)
        {
            unsafe { libc::shm_unlink(cname.as_ptr()) };
        }
    }
}

/// 一个共享内存段；进程内只建一段，重画时就地覆盖。
pub(super) struct ShmFrame {
    name: String,
    /// 持有 fd 让段在映射期间一直有效；扩段时用它重新 ftruncate / mmap。
    fd: OwnedFd,
    base: *mut u8,
    /// 当前映射长度；`write` 画不下时按倍数增长（见 `ensure_capacity`）。
    capacity: usize,
}

// SAFETY: `base` 指向本结构体独占的 mmap 区域，随结构体一起释放；不把裸指针交出去。
unsafe impl Send for ShmFrame {}

impl ShmFrame {
    /// 建段并映射；名字带 uid 与进程号，同用户的前端才打得开。
    ///
    /// 名字必须按实例唯一：固定名字下另一个实例（测试用或调试版服务端）退出时会 `unlink`
    /// 掉正在运行那个实例还在写的段，此后前端按名字只能打开一块没人更新的旧段。
    pub(super) fn create() -> io::Result<Self> {
        let name = format!(
            "/{PRESENT_SHM_PREFIX}-{}-{}",
            unsafe { libc::geteuid() },
            std::process::id()
        );
        let cname = CString::new(name.clone())
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "共享内存段名不合法"))?;
        // 名字按实例唯一后，被信号杀掉的实例来不及 unlink；/dev/shm 是内存，先清掉死进程的段
        sweep_stale();
        // 进程号会被复用：先清掉同名残留，保证拿到的是本实例的新段
        unsafe { libc::shm_unlink(cname.as_ptr()) };
        let fd = unsafe {
            libc::shm_open(
                cname.as_ptr(),
                libc::O_CREAT | libc::O_RDWR | libc::O_CLOEXEC,
                0o600,
            )
        };
        if fd < 0 {
            return Err(io::Error::last_os_error());
        }
        // SAFETY: `fd` 刚由 shm_open 返回，归本结构体所有。
        let fd = unsafe { OwnedFd::from_raw_fd(fd) };
        if unsafe { libc::ftruncate(fd.as_raw_fd(), INITIAL_CAPACITY as libc::off_t) } != 0 {
            return Err(io::Error::last_os_error());
        }
        let base = unsafe {
            libc::mmap(
                ptr::null_mut(),
                INITIAL_CAPACITY,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd.as_raw_fd(),
                0,
            )
        };
        if base == libc::MAP_FAILED {
            return Err(io::Error::last_os_error());
        }
        let frame = Self {
            name,
            fd,
            base: base.cast(),
            capacity: INITIAL_CAPACITY,
        };
        // SAFETY: 段已映射可写，开头 HEADER 字节归本结构体。
        unsafe {
            ptr::write_bytes(frame.base, 0, HEADER);
            frame.put_u32(OFF_MAGIC, PRESENT_MAGIC);
            frame.put_u32(OFF_FORMAT, PRESENT_FORMAT);
        }
        Ok(frame)
    }

    /// 段名（不带前导斜杠），随帧下发给前端。
    pub(super) fn name(&self) -> &str {
        self.name.trim_start_matches('/')
    }

    /// 写一帧位图（RGBA 预乘转 BGRA）；超过容量上限返回 `false`。
    pub(super) fn write(
        &mut self,
        seq: u64,
        pixmap: &Pixmap,
        content: PresentRect,
        scale: f32,
    ) -> bool {
        let width = pixmap.width() as usize;
        let height = pixmap.height() as usize;
        let stride = width * 4;
        // 起步容量按缩放² 给：2 倍缩放下候选窗位图就是 1 倍的 4 倍，
        // 一开始就给足，避免前端在映射之后才遇上扩段。
        let budget = (INITIAL_CAPACITY as f64 * f64::from(scale).powi(2)) as usize;
        let needed = HEADER + stride * height;
        if width == 0 || height == 0 || !self.ensure_capacity(needed.max(budget.min(MAX_CAPACITY)))
        {
            return false;
        }
        let source = pixmap.data();
        let source_stride = source.len() / height;
        // SAFETY: 像素区在映射内且按 `width`/`height` 算过容量；源缓冲由 tiny-skia 保证行宽。
        unsafe {
            let destination = self.base.add(HEADER);
            for row in 0..height {
                let start = row * source_stride;
                let line = &source[start..start + stride];
                let out = destination.add(row * stride);
                for (index, pixel) in line.as_chunks::<4>().0.iter().enumerate() {
                    // X11 的 ARGB32（小端序的 BGRA）与 tiny-skia 的 RGBA 只差红蓝两字节
                    *out.add(index * 4) = pixel[2];
                    *out.add(index * 4 + 1) = pixel[1];
                    *out.add(index * 4 + 2) = pixel[0];
                    *out.add(index * 4 + 3) = pixel[3];
                }
            }
            fence(Ordering::Release);
            self.put_u32(OFF_WIDTH, width as u32);
            self.put_u32(OFF_HEIGHT, height as u32);
            self.put_u32(OFF_STRIDE, stride as u32);
            self.put_u32(OFF_CONTENT_X, content.x);
            self.put_u32(OFF_CONTENT_Y, content.y);
            self.put_u32(OFF_CONTENT_WIDTH, content.width);
            self.put_u32(OFF_CONTENT_HEIGHT, content.height);
            self.put_f32(OFF_SCALE, scale);
            // 序号最后写：前端读出非零序号即整帧可用
            self.put_u64(OFF_SEQ, seq);
        }
        true
    }

    /// 把段扩到至少 `needed` 字节；超过 `MAX_CAPACITY` 返回 `false`（该帧不显示）。
    ///
    /// 高缩放下候选窗会超过初始容量，前端按段头里的宽高读，扩段不改协议。
    fn ensure_capacity(&mut self, needed: usize) -> bool {
        if needed <= self.capacity {
            return true;
        }
        if needed > MAX_CAPACITY {
            return false;
        }
        let mut capacity = self.capacity;
        while capacity < needed {
            capacity = capacity.saturating_mul(2);
        }
        let capacity = capacity.min(MAX_CAPACITY);
        if unsafe { libc::ftruncate(self.fd.as_raw_fd(), capacity as libc::off_t) } != 0 {
            return false;
        }
        let base = unsafe {
            libc::mmap(
                ptr::null_mut(),
                capacity,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                self.fd.as_raw_fd(),
                0,
            )
        };
        if base == libc::MAP_FAILED {
            // 文件已变大但没换成新映射：旧映射仍然有效，本帧按容量不足丢掉
            return false;
        }
        // SAFETY: 新映射已就绪；旧区域只被本结构体访问过，换过去后不再用
        unsafe { libc::munmap(self.base.cast(), self.capacity) };
        self.base = base.cast();
        self.capacity = capacity;
        true
    }

    unsafe fn put_u32(&self, offset: usize, value: u32) {
        unsafe { ptr::write_unaligned(self.base.add(offset).cast::<u32>(), value) }
    }

    unsafe fn put_u64(&self, offset: usize, value: u64) {
        unsafe { ptr::write_unaligned(self.base.add(offset).cast::<u64>(), value) }
    }

    unsafe fn put_f32(&self, offset: usize, value: f32) {
        unsafe { ptr::write_unaligned(self.base.add(offset).cast::<f32>(), value) }
    }
}

impl Drop for ShmFrame {
    fn drop(&mut self) {
        unsafe { libc::munmap(self.base.cast(), self.capacity) };
        if let Ok(name) = CString::new(format!("/{}", self.name)) {
            unsafe { libc::shm_unlink(name.as_ptr()) };
        }
    }
}

#[cfg(all(test, target_os = "linux"))]
mod tests {
    use super::*;

    /// 段名按进程唯一，同进程里两个测试并发建段会互相当成残留 unlink 掉，串行跑。
    static SHM_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

    /// 头字段偏移与 BGRA 转换是插件的硬约定，改这里必须同步 `present/shm_reader.cpp`。
    #[test]
    fn writes_header_and_bgra_pixels() {
        let _guard = SHM_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let mut frame = ShmFrame::create().unwrap();
        let mut pixmap = Pixmap::new(2, 1).unwrap();
        pixmap.data_mut()[0..8].copy_from_slice(&[10, 20, 30, 40, 50, 60, 70, 80]);
        let content = PresentRect {
            x: 3,
            y: 4,
            width: 5,
            height: 6,
        };
        assert!(frame.write(9, &pixmap, content, 1.5));
        let bytes = std::fs::read(format!("/dev/shm/{}", frame.name())).unwrap();
        let u32_at =
            |offset: usize| u32::from_le_bytes(bytes[offset..offset + 4].try_into().unwrap());
        assert_eq!(u32_at(OFF_MAGIC), PRESENT_MAGIC);
        assert_eq!(u32_at(OFF_FORMAT), PRESENT_FORMAT);
        assert_eq!(
            u64::from_le_bytes(bytes[OFF_SEQ..OFF_SEQ + 8].try_into().unwrap()),
            9
        );
        assert_eq!(u32_at(OFF_WIDTH), 2);
        assert_eq!(u32_at(OFF_HEIGHT), 1);
        assert_eq!(u32_at(OFF_STRIDE), 8);
        assert_eq!(u32_at(OFF_CONTENT_X), 3);
        assert_eq!(u32_at(OFF_CONTENT_HEIGHT), 6);
        assert_eq!(
            f32::from_le_bytes(bytes[OFF_SCALE..OFF_SCALE + 4].try_into().unwrap()),
            1.5
        );
        // tiny-skia 的 RGBA 在这里换成 X11 的 BGRA
        assert_eq!(
            &bytes[HEADER..HEADER + 8],
            &[30, 20, 10, 40, 70, 60, 50, 80]
        );
    }

    /// 2 倍缩放下候选窗位图会超过 1 倍的起步容量；不扩段前端就整帧读不到，退化成框架面板。
    #[test]
    fn grows_beyond_initial_capacity() {
        let _guard = SHM_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let (width, height) = (1967, 541);
        let mut frame = ShmFrame::create().unwrap();
        let mut pixmap = Pixmap::new(width, height).unwrap();
        pixmap.data_mut().fill(0x40);
        let content = PresentRect {
            x: 0,
            y: 0,
            width,
            height,
        };
        assert!(frame.write(1, &pixmap, content, 2.0));
        assert_eq!(frame.capacity, INITIAL_CAPACITY * 4);
        assert!(frame.capacity >= HEADER + width as usize * height as usize * 4);
        let bytes = std::fs::read(format!("/dev/shm/{}", frame.name())).unwrap();
        assert_eq!(bytes.len(), frame.capacity);
    }
}
