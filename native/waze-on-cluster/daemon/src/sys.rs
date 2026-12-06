// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
//! Files, clocks and text with the semantics of the Node calls the
//! JavaScript the daemons replace makes (fs.*Sync, Date, process.hrtime,
//! Buffer#toString), and errors worded as Node words them.

use std::ffi::CString;
use std::fs;
use std::io::{self, Read, Write};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};

/// An error as Node words it: code ("ENOENT"), message ("ENOENT: no such
/// file or directory, open '/x'").
#[derive(Clone, Debug, Default)]
pub struct Err {
    pub code: String,
    pub message: String,
}

impl std::fmt::Display for Err {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        f.write_str(&self.message)
    }
}

pub fn code_name(e: i32) -> &'static str {
    match e {
        libc::ENOENT => "ENOENT",
        libc::EACCES => "EACCES",
        libc::EPERM => "EPERM",
        libc::EROFS => "EROFS",
        libc::ENOSPC => "ENOSPC",
        libc::EEXIST => "EEXIST",
        libc::EISDIR => "EISDIR",
        libc::ENOTDIR => "ENOTDIR",
        libc::EIO => "EIO",
        libc::EBUSY => "EBUSY",
        libc::EDQUOT => "EDQUOT",
        libc::EINVAL => "EINVAL",
        libc::EMFILE => "EMFILE",
        libc::ENOTEMPTY => "ENOTEMPTY",
        libc::EXDEV => "EXDEV",
        libc::ELOOP => "ELOOP",
        libc::ENAMETOOLONG => "ENAMETOOLONG",
        libc::EAGAIN => "EAGAIN",
        _ => "EUNKNOWN",
    }
}

/// libuv's uv_strerror words
fn uv_words(e: i32) -> String {
    match e {
        libc::ENOENT => "no such file or directory".into(),
        libc::EACCES => "permission denied".into(),
        libc::EPERM => "operation not permitted".into(),
        libc::EROFS => "read-only file system".into(),
        libc::ENOSPC => "no space left on device".into(),
        libc::EEXIST => "file already exists".into(),
        libc::EISDIR => "illegal operation on a directory".into(),
        libc::ENOTDIR => "not a directory".into(),
        libc::EIO => "i/o error".into(),
        libc::EBUSY => "resource busy or locked".into(),
        libc::EDQUOT => "disk quota exceeded".into(),
        libc::EINVAL => "invalid argument".into(),
        libc::EMFILE => "too many open files".into(),
        libc::ENOTEMPTY => "directory not empty".into(),
        libc::EXDEV => "cross-device link not permitted".into(),
        libc::ELOOP => "too many symbolic links encountered".into(),
        _ => io::Error::from_raw_os_error(e).to_string().to_lowercase(),
    }
}

pub fn sys_err(e: &io::Error, syscall: &str, path: &str, dest: Option<&str>) -> Err {
    let n = e.raw_os_error().unwrap_or(libc::EIO);
    let code = code_name(n).to_string();
    let message = format!("{}: {}, {} '{}'{}", code, uv_words(n), syscall, path, dest.map(|d| format!(" -> '{}'", d)).unwrap_or_default());
    Err { code, message }
}

pub fn plain_err(m: &str) -> Err {
    Err { code: String::new(), message: m.to_string() }
}

pub fn errno() -> i32 {
    io::Error::last_os_error().raw_os_error().unwrap_or(0)
}

/// process.env[name] || def
pub fn env(name: &str, def: &str) -> String {
    match std::env::var(name) {
        Ok(v) if !v.is_empty() => v,
        _ => def.to_string(),
    }
}

/// parseInt(process.env[name], 10) || def
pub fn env_int(name: &str, def: i64) -> i64 {
    match std::env::var(name).ok().and_then(|v| parse_int_js(&v)) {
        Some(n) if n != 0 => n,
        _ => def,
    }
}

/// Number(process.env[name]) || def
pub fn env_number(name: &str, def: f64) -> f64 {
    match std::env::var(name).ok().map(|v| js_number_of(&v)) {
        Some(n) if n != 0.0 && !n.is_nan() => n,
        _ => def,
    }
}

pub fn dirname(p: &str) -> String {
    match p.rfind('/') {
        None => ".".into(),
        Some(0) => "/".into(),
        Some(k) => p[..k].to_string(),
    }
}

pub fn basename(p: &str) -> &str {
    match p.rfind('/') {
        None => p,
        Some(k) => &p[k + 1..],
    }
}

pub fn join(a: &str, b: &str) -> String {
    if a.is_empty() {
        b.to_string()
    } else if a.ends_with('/') {
        format!("{}{}", a, b)
    } else {
        format!("{}/{}", a, b)
    }
}

pub fn read_file(p: &str) -> io::Result<Vec<u8>> {
    let mut f = fs::File::open(p)?;
    let mut v = Vec::new();
    f.read_to_end(&mut v)?;
    Ok(v)
}

/// Buffer#toString('utf8'): each ill-formed sequence as U+FFFD
pub fn utf8(b: &[u8]) -> String {
    String::from_utf8_lossy(b).into_owned()
}

/// readFileSync(f, 'utf8'), "" when it cannot be read
pub fn read_text(p: &str) -> String {
    read_file(p).map(|b| utf8(&b)).unwrap_or_default()
}

/// fs.existsSync
pub fn exists(p: &str) -> bool {
    fs::metadata(p).is_ok()
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Stat {
    pub ino: u64,
    pub dev: u64,
    pub size: i64,
    /// mtime.getTime() as fs.Stats gives it: the time in ms as a double, rounded
    pub mtime_ms: f64,
}

pub fn stat_of(m: &fs::Metadata) -> Stat {
    Stat {
        ino: m.ino(),
        dev: m.dev(),
        size: m.size() as i64,
        mtime_ms: (m.mtime() as f64 * 1e3 + m.mtime_nsec() as f64 / 1e6 + 0.5).floor(),
    }
}

pub fn stat(p: &str) -> Option<Stat> {
    fs::metadata(p).ok().map(|m| stat_of(&m))
}

pub fn fsync_path(p: &str) -> io::Result<()> {
    fs::File::open(p)?.sync_all()
}

/// mkdirSync(d, mode); an existing one is no error
pub fn mkdir_one(d: &str, mode: u32) -> Result<(), Err> {
    let c = CString::new(d).map_err(|_| plain_err("bad path"))?;
    if unsafe { libc::mkdir(c.as_ptr(), mode as libc::mode_t) } == 0 || errno() == libc::EEXIST {
        return Ok(());
    }
    Err(sys_err(&io::Error::last_os_error(), "mkdir", d, None))
}

pub fn chmod(p: &str, mode: u32) -> io::Result<()> {
    use std::os::unix::fs::PermissionsExt;
    fs::set_permissions(p, fs::Permissions::from_mode(mode))
}

/// The file written whole: <file>.tmp.<pid> with mode, fsynced unless !sync,
/// renamed over it, the folder fsynced.
pub fn write_whole(file: &str, data: &[u8], mode: u32, sync: bool) -> Result<(), Err> {
    let tmp = format!("{}.tmp.{}", file, std::process::id());
    let r = (|| -> Result<(), Err> {
        let mut f = fs::OpenOptions::new()
            .write(true)
            .create(true)
            .truncate(true)
            .mode(mode)
            .open(&tmp)
            .map_err(|e| sys_err(&e, "open", &tmp, None))?;
        f.write_all(data).map_err(|e| sys_err(&e, "write", &tmp, None))?;
        drop(f);
        chmod(&tmp, mode).map_err(|e| sys_err(&e, "chmod", &tmp, None))?;
        if sync {
            fsync_path(&tmp).map_err(|e| sys_err(&e, "fsync", &tmp, None))?;
        }
        fs::rename(&tmp, file).map_err(|e| sys_err(&e, "rename", &tmp, Some(file)))
    })();
    if r.is_err() {
        let _ = fs::remove_file(&tmp);
        return r;
    }
    if sync {
        let _ = fsync_path(&dirname(file));
    }
    Ok(())
}

/// process.hrtime in ms
pub fn mono_ms() -> f64 {
    let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) };
    ts.tv_sec as f64 * 1000.0 + ts.tv_nsec as f64 / 1e6
}

/// Date.now()
pub fn wall_ms() -> f64 {
    let d = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
    (d.as_millis()) as f64
}

/// days since 1970-01-01 to (year, month, day) (H. Hinnant's civil_from_days)
fn civil(z: i64) -> (i64, i64, i64) {
    let z = z + 719468;
    let era = if z >= 0 { z } else { z - 146096 } / 146097;
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    (if m <= 2 { y + 1 } else { y }, m, d)
}

/// (year, month, day) to days since 1970-01-01
pub fn days_from_civil(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = if y >= 0 { y } else { y - 399 } / 400;
    let yoe = y - era * 400;
    let mp = if m > 2 { m - 3 } else { m + 9 };
    let doy = (153 * mp + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146097 + doe - 719468
}

/// new Date(ms).toISOString()
pub fn iso_time(ms: f64) -> String {
    let ms = ms.floor() as i64;
    let secs = ms.div_euclid(1000);
    let milli = ms.rem_euclid(1000);
    let days = secs.div_euclid(86400);
    let sod = secs.rem_euclid(86400);
    let (y, m, d) = civil(days);
    format!("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", y, m, d, sod / 3600, sod % 3600 / 60, sod % 60, milli)
}

pub fn iso_now() -> String {
    iso_time(wall_ms())
}

/// JavaScript's whitespace (\s)
pub fn is_js_space(c: char) -> bool {
    matches!(c, ' ' | '\t' | '\n' | '\u{b}' | '\u{c}' | '\r' | '\u{a0}' | '\u{1680}' | '\u{2000}'..='\u{200a}' | '\u{2028}' | '\u{2029}' | '\u{202f}' | '\u{205f}' | '\u{3000}' | '\u{feff}')
}

/// String.prototype.trim
pub fn trim(s: &str) -> &str {
    s.trim_matches(is_js_space)
}

/// s.slice(0, n) by UTF-16 code units
pub fn slice_units(s: &str, n: usize) -> String {
    let mut units = 0;
    let mut end = 0;
    for (i, c) in s.char_indices() {
        let u = c.len_utf16();
        if units + u > n {
            return s[..i].to_string();
        }
        units += u;
        end = i + c.len_utf8();
    }
    s[..end].to_string()
}

/// parseInt(s, 10): the leading integer, None for NaN
pub fn parse_int_js(s: &str) -> Option<i64> {
    let t = s.trim_start_matches(is_js_space);
    let (neg, rest) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    if digits.is_empty() {
        return None;
    }
    let v = digits.parse::<f64>().ok()?;
    let v = if v > 9e15 { 9e15 } else { v } as i64;
    Some(if neg { -v } else { v })
}

/// Number(s): NaN when it is not a number
pub fn js_number_of(s: &str) -> f64 {
    let t = trim(s);
    if t.is_empty() {
        return 0.0;
    }
    if let Some(h) = t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")) {
        return u64::from_str_radix(h, 16).map(|v| v as f64).unwrap_or(f64::NAN);
    }
    if t == "Infinity" || t == "+Infinity" {
        return f64::INFINITY;
    }
    if t == "-Infinity" {
        return f64::NEG_INFINITY;
    }
    if !t.bytes().all(|c| c.is_ascii_digit() || matches!(c, b'.' | b'e' | b'E' | b'+' | b'-')) {
        return f64::NAN;
    }
    t.parse::<f64>().unwrap_or(f64::NAN)
}

/// a decimal number of digits only that fits an i64
pub fn digits_to_i64(s: &str) -> Option<i64> {
    if s.is_empty() || s.len() > 18 || !s.bytes().all(|c| c.is_ascii_digit()) {
        return None;
    }
    s.parse().ok()
}

/// fs.readdirSync: the names, sorted as libuv's scandir sorts them
pub fn readdir_sorted(d: &str) -> io::Result<Vec<String>> {
    let mut v: Vec<String> = fs::read_dir(d)?.filter_map(|e| e.ok()).map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    v.sort();
    Ok(v)
}

/// readSync at at until buf is full or the file ends, EINTR retried: the
/// bytes read (the rest of buf stays as it was)
pub fn read_full_at(f: &fs::File, buf: &mut [u8], at: u64) -> io::Result<usize> {
    use std::os::unix::fs::FileExt;
    let mut got = 0;
    while got < buf.len() {
        let pos = at.checked_add(got as u64).ok_or_else(|| io::Error::from_raw_os_error(libc::EINVAL))?;
        match f.read_at(&mut buf[got..], pos) {
            Ok(0) => break,
            Ok(n) => got += n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(e),
        }
    }
    Ok(got)
}

/// child_process.spawnSync / execFileSync of file with args: stdin empty,
/// stdout read whole, stderr the parent's (or none), run in cwd; killed with
/// kill_sig past timeout_ms, and SIGKILL KILL_GRACE_MS later if that did not
/// end it, so the bound is hard. (exit status or None when a signal ended it
/// or it was killed, stdout), or None when it could not be started.
pub fn run_sync(file: &str, args: &[&str], cwd: Option<&str>, timeout_ms: u64, kill_sig: i32, stderr: bool) -> Option<(Option<i32>, Vec<u8>)> {
    const KILL_GRACE_MS: f64 = 500.0;
    use std::os::unix::io::AsRawFd;
    use std::process::{Command, Stdio};
    let mut c = Command::new(file);
    c.args(args).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(if stderr { Stdio::inherit() } else { Stdio::null() });
    if let Some(d) = cwd {
        c.current_dir(d);
    }
    let mut child = c.spawn().ok()?;
    let mut out = child.stdout.take()?;
    let fd = out.as_raw_fd();
    unsafe { libc::fcntl(fd, libc::F_SETFL, libc::fcntl(fd, libc::F_GETFL) | libc::O_NONBLOCK) };
    let mut buf = Vec::new();
    /* what the pipe holds now, a bounded amount per call, so a child that
     * writes without end cannot keep the deadline from being checked */
    let drain = |out: &mut std::process::ChildStdout, buf: &mut Vec<u8>| {
        let mut chunk = [0u8; 4096];
        for _ in 0..64 {
            match out.read(&mut chunk) {
                Ok(0) => break,
                Ok(n) => buf.extend_from_slice(&chunk[..n]),
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                Err(_) => break,
            }
        }
    };
    let deadline = mono_ms() + timeout_ms as f64;
    let status = loop {
        drain(&mut out, &mut buf);
        match child.try_wait() {
            Ok(Some(st)) => break Some(st),
            Ok(None) => {}
            Err(_) => break None,
        }
        if mono_ms() >= deadline {
            unsafe { libc::kill(child.id() as i32, kill_sig) };
            let grace = mono_ms() + KILL_GRACE_MS;
            while !matches!(child.try_wait(), Ok(Some(_)) | Err(_)) {
                if mono_ms() >= grace {
                    let _ = child.kill();
                    let _ = child.wait();
                    break;
                }
                drain(&mut out, &mut buf);
                std::thread::sleep(std::time::Duration::from_millis(5));
            }
            drain(&mut out, &mut buf);
            return Some((None, buf));
        }
        std::thread::sleep(std::time::Duration::from_millis(5));
    };
    drain(&mut out, &mut buf);
    Some((status.and_then(|s| s.code()), buf))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn iso_and_civil() {
        assert_eq!(iso_time(0.0), "1970-01-01T00:00:00.000Z");
        assert_eq!(iso_time(1793689134365.0), "2026-11-03T06:58:54.365Z");
        assert_eq!(days_from_civil(2026, 11, 3) * 86400, 1793664000);
        assert_eq!(slice_units("ab💥c", 3), "ab");
        assert_eq!(parse_int_js(" 123.4 x"), Some(123));
        assert_eq!(js_number_of(""), 0.0);
        assert!(js_number_of("1x").is_nan());
    }
}
