//! `flock` on a lock file shared with the C++ (FD-8446, FD-8448): `/run/lock/mdd-*.lock`, on
//! tmpfs, never next to the data on /data (NTFS over FUSE).

use std::os::unix::fs::OpenOptionsExt;
use std::os::unix::io::AsRawFd;
use std::path::Path;

/// A held `flock`, released on drop.
pub struct FileLock(std::fs::File);

impl Drop for FileLock {
    fn drop(&mut self) {
        // SAFETY: the descriptor is owned by self.0 and still open.
        unsafe { libc::flock(self.0.as_raw_fd(), libc::LOCK_UN) };
    }
}

/// Blocks until this process holds `path` exclusively, or shared.
pub fn lock(path: &Path, exclusive: bool) -> std::io::Result<FileLock> {
    let f = std::fs::OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .mode(0o644)
        .custom_flags(libc::O_CLOEXEC)
        .open(path)?;
    let op = if exclusive {
        libc::LOCK_EX
    } else {
        libc::LOCK_SH
    };
    loop {
        // SAFETY: a valid descriptor owned by `f`.
        if unsafe { libc::flock(f.as_raw_fd(), op) } == 0 {
            return Ok(FileLock(f));
        }
        let e = std::io::Error::last_os_error();
        if e.kind() != std::io::ErrorKind::Interrupted {
            return Err(e);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn try_lock(path: &Path, op: i32) -> bool {
        let f = std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(path)
            .unwrap();
        // SAFETY: a valid descriptor owned by `f`.
        unsafe { libc::flock(f.as_raw_fd(), op | libc::LOCK_NB) == 0 }
    }

    #[test]
    fn shared_holders_coexist_and_keep_an_exclusive_one_out() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("x.lock");
        let shared = lock(&p, false).unwrap();
        assert!(try_lock(&p, libc::LOCK_SH), "another shared holder is fine");
        assert!(!try_lock(&p, libc::LOCK_EX), "an exclusive one waits");
        drop(shared);
        assert!(try_lock(&p, libc::LOCK_EX));
    }
}
