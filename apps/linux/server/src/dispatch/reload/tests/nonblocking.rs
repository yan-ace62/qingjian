//! 配置读取被阻塞时，输入线程仍能处理按键。

use std::ffi::CString;
use std::io::Write;
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::{FileTypeExt, OpenOptionsExt};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};

use qingjian_platform::protocol::{
    ClientMessage, KeyEvent, KeyModifiers, PROTOCOL_VERSION, SessionId,
};

use super::{CONFIG_POLL_INTERVAL, poll, temp_dir, watched};

#[test]
fn blocked_config_read_does_not_block_keys() {
    let directory = temp_dir("blocked-config");
    let path = directory.join("config.toml");
    let (elapsed_tx, elapsed_rx) = mpsc::channel();
    let (release_tx, release_rx) = mpsc::channel();
    // Router 里的 Presenter 不是 Send（taffy 的样式表用指针值打标记），所以整条路由留在输入线程，
    // 只把耗时送回主线程；主线程只负责放行被 FIFO 卡住的那次配置读取。
    let input = thread::spawn({
        let directory = directory.clone();
        let path = path.clone();
        move || {
            let mut router = watched(&directory, "[general]\npage_size = 5\n");
            router.handle(ClientMessage::OpenSession {
                session: SessionId(1),
                app: None,
                protocol: PROTOCOL_VERSION,
            });
            std::fs::remove_file(&path).unwrap();
            let name = CString::new(path.as_os_str().as_bytes()).unwrap();
            assert_eq!(unsafe { libc::mkfifo(name.as_ptr(), 0o600) }, 0);
            router.reload.as_mut().unwrap().last_check = Instant::now() - CONFIG_POLL_INTERVAL;
            let started = Instant::now();
            router.tick();
            assert!(router.next_tick() <= Duration::from_millis(20));
            for _ in 0..20 {
                router.reload.as_mut().unwrap().last_check = Instant::now() - CONFIG_POLL_INTERVAL;
                router.tick();
            }
            router.handle(ClientMessage::Key {
                session: SessionId(1),
                event: KeyEvent::new(78, Some('n'), KeyModifiers::default()),
            });
            let elapsed = started.elapsed();
            // 主线程放行之后把 FIFO 换回普通文件，再确认新配置已经生效
            release_rx.recv_timeout(Duration::from_secs(3)).unwrap();
            std::fs::remove_file(&path).unwrap();
            std::fs::write(&path, "[general]\npage_size = 7\n").unwrap();
            poll(&mut router);
            assert_eq!(router.engine.composition().text(), "n");
            assert_eq!(router.config.page_size, 7);
            elapsed_tx.send(elapsed).unwrap();
        }
    });
    let deadline = Instant::now() + Duration::from_secs(3);
    let mut writer = loop {
        // 输入线程先建 Router（写普通 config.toml）再换成 FIFO，这里要等它两件事都做完：
        // 还是普通文件时 open 会成功，但那次读取卡不住 reload，必须继续等它换成 FIFO。
        match std::fs::metadata(&path) {
            Ok(metadata) if metadata.file_type().is_fifo() => {}
            Ok(_) => {
                assert!(
                    Instant::now() < deadline,
                    "reload never replaced the configuration with a fifo"
                );
                thread::sleep(Duration::from_millis(1));
                continue;
            }
            Err(_) => {
                assert!(
                    Instant::now() < deadline,
                    "reload never opened the configuration"
                );
                thread::sleep(Duration::from_millis(1));
                continue;
            }
        }
        match std::fs::OpenOptions::new()
            .write(true)
            .custom_flags(libc::O_NONBLOCK)
            .open(&path)
        {
            Ok(writer) => break writer,
            // FIFO 建好后没有读端是 ENXIO，稍等 reload 线程打开它。
            Err(error) if error.raw_os_error() == Some(libc::ENXIO) => {
                assert!(
                    Instant::now() < deadline,
                    "reload never opened the configuration"
                );
                thread::sleep(Duration::from_millis(1));
            }
            Err(error) => panic!("cannot release blocked configuration: {error}"),
        }
    };
    writer.write_all(b"[general]\npage_size = 7\n").unwrap();
    drop(writer);
    release_tx.send(()).unwrap();
    let elapsed = elapsed_rx
        .recv_timeout(Duration::from_secs(3))
        .expect("input thread did not finish");
    input.join().unwrap();
    std::fs::remove_dir_all(&directory).unwrap();
    assert!(
        elapsed < Duration::from_millis(100),
        "input blocked for {elapsed:?}"
    );
}
