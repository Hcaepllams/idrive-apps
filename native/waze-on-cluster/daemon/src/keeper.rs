// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
//! woc-journal — the journal keeper (waze-on-cluster-journal.service, and
//! `woc-journal keep shutdown` from var-opt-ro.service's drop-in):
//! journal_keep.js rule for rule, on the same files. The tools' part of the
//! journal is kept in RAM, where it outlives the unit's volatile journal, and
//! on /var/opt only when there is something to keep: a short, condensed
//! window around a failure, and at each head-unit shutdown.
//!
//! It reads this boot's entries of UNITS, systemd's lines and the kernel's
//! (journalctl -o json), then follows them. Each becomes one line of at most
//! LINE_MAX bytes,
//!   2026-11-03T06:58:54.365447Z cluster-render.service cluster-render[1152]: <message>
//! appended to DIR/journal.log (tmpfs) every FLUSH_MS; a file that would pass
//! FILE_MAX becomes journal.log.1, the older ones move up and
//! journal.log.<FILES-1> is dropped. The tools' lines and the others each
//! have RATE / 2 bytes a minute, with a minute's worth in reserve; what comes
//! faster is dropped and counted in one line per flush. What this boot
//! logged before the start is written whole, the files' caps keeping its
//! newest lines. Only lines that can explain a failure are kept (Filter):
//! the units' own lines but for NOISE, systemd's lines about the units and
//! its SYSTEMD_KEEP lines about any other unit, the kernel's but for
//! KERNEL_NOISE, and of the kernel's first BOOT_S seconds only the version,
//! the command line's hardware fields, its first and last lines and those
//! that look like a failure, then a line saying how many were left out.
//!
//! Kept on /var/opt (keep(), into KEPT): a line that reports a failure
//! (trigger()) has the files' newest lines written KEEP_DELAY_MS later and
//! once more KEEP_AFTER_MS after that, at most one write every KEEP_GAP_MS; a
//! stop of the service writes them too, and so does `keep shutdown`. Each
//! write holds the lines after the last one written (DIR/kept-last), of the
//! newest KEEP_READ bytes and at most WINDOW_S older than the newest line,
//! condensed (of the lines that differ only in their numbers, the newest
//! REPEAT_KEEP; then the newest KEEP_MAX bytes), as one file,
//! journal-<UTC>-<why>.log, made whole under a temporary name, synced and
//! linked into place. Past KEEP_FILES files or KEEP_TOTAL bytes the oldest
//! of a stop or shutdown go first, then the oldest of a failure. As root
//! runs `keep`, it follows no link in the folders and creates only new files.
//!
//! Every LOAD_MS it logs a load line (to the journal, which brings it back):
//! the load averages, MemAvailable, the processes in D state and the TOP
//! processes by CPU over the interval, by name and pid, and how long the
//! sample took.
//!
//!   woc-journal              the service
//!   woc-journal keep <why>   the files' newest lines to KEPT
//!
//! WOC_JOURNAL_* and WOC_PROC point it elsewhere for tests, as for
//! journal_keep.js.

use std::collections::{HashMap, HashSet};
use std::fs;
use std::io::Write;
use std::os::unix::fs::{FileExt, MetadataExt, OpenOptionsExt};

use regex::{Regex, RegexSet};

use crate::evloop::{ExecOpts, Lp};
use crate::json::{js_number, Json};
use crate::sys::*;

const FILES: usize = 10;
const FILE_MAX: usize = 384 * 1024;
const LINE_MAX: usize = 1024;
const RATE: f64 = 256.0 * 1024.0;
const PENDING_MAX: usize = 256 * 1024;
const BOOT_S: f64 = 10.0;
const TOP: usize = 5;
const PIDS_MAX: usize = 4096;
const TICKS_PER_S: f64 = 100.0;
const MARK: &str = "kept-last";
const KEEP_READ: usize = 1024 * 1024;
const WINDOW_S: f64 = 600.0;
const REPEAT_KEEP: usize = 3;
const KEEP_MAX: usize = 256 * 1024;
const KEEP_FILES: usize = 16;
const KEEP_TOTAL: u64 = 2 * 1024 * 1024;

const UNITS: [&str; 14] = ["waze-on-cluster.service", "waze-on-cluster-patchd.service", "waze-on-cluster-boot.service", "waze-on-cluster-recovery.service",
    "waze-on-cluster-capture.service", "waze-on-cluster-journal.service", "waze-on-cluster-logs.service", "waze-on-cluster-logs-fw.service",
    "waze-on-cluster-aa-boot.service", "cluster-render.service", "carplay.service", "aapd.service", "recmgr.service", "crashhandler.service"];
/* units with no process of their own: only systemd's lines about them */
const QUIET: [&str; 4] = ["waze-on-cluster.socket", "waze-on-cluster-logs.socket", "cluster-render.socket", "waze-on-cluster-journal.timer"];

/// journal_keep.js's patterns; \d, \w and \b are ASCII there, as here
struct Patterns {
    noise: RegexSet,
    kernel_noise: RegexSet,
    systemd_keep: Regex,
    boot_keep: Regex,
    t_incident: Regex,
    t_crash: Regex,
    t_kernel: Regex,
    t_recovery: Regex,
    t_patch: Regex,
    kept_name: Regex,
    routine_name: Regex,
    repeat: Regex,
    unit_set: HashSet<&'static str>,
    known_unit_set: HashSet<&'static str>,
}

fn re(p: &str) -> Regex {
    Regex::new(p).expect("pattern")
}

impl Patterns {
    fn new() -> Patterns {
        let w = "[A-Za-z0-9_]";
        Patterns {
            noise: RegexSet::new([
                format!(r"^\[{}+\] (Intercepting function|Blocked function|Notice in function: findThreadByName)", w),
                r"^Coding base: Shm object data is available".into(),
                r"^\s*ipcLib:".into(),
                r"^DLT ~(FIFO .* cannot be opened|Logging \(re-\)enabled|Buffer: )".into(),
            ])
            .expect("pattern"),
            kernel_noise: RegexSet::new([
                r"^Blocking unknown connection(?-u:\b)",
                r"^CFG80211-ERROR\) wl_run_escan :", r"LEGACY_SCAN sync ID|LEGACY E-SCAN START",
                r"^dhd_prot_(flow_ring_|ioctl: status ret value)", r"^dhd_bus_cmn_writeshared:", r"^dhd_flow_rings_delete_for_peer:",
                r"^WLC_E_IF: NO_IF set, event Ignored", r"^ignore event [0-9]+, not interested", r"^Previous IW IE is equals to current IE",
                r"^(Set|Clean) : op_mode=", r"^Set AC=[0-9]+, txop=", r"^Can not set data rate in disconnected state",
                r"^DHD-MON: dhd_del_monitor IF not found", r"^netdev_ifidx\([0-9]+\), chan_type",
                r"^\s*([0-9a-f]{4}: )?([0-9a-f]{2} ?)+$", r"^\s*$", r"^ring_info_raw:",
                r"^PKCS7: Unknown OID", r"^keystore: Ignoring secure boot status", r"^HTB: quantum of class [0-9]+ is big",
                r"^audit: type=(1300|1302|1307|1325|1327|1415|1702) ", r"^kauditd_printk_skb: [0-9]+ callbacks suppressed",
            ])
            .expect("pattern"),
            systemd_keep: re(r"Failed with result|Main process exited|^Started |^Stopped |^Failed to start |Killing|[Ww]atchdog"),
            /* the boot's kernel lines kept: failures */
            boot_keep: re(r"(?i)(?-u:\b)(errors?|fail(s|ed|ure)?|faults?|oom|out of memory|killed|segfault|panic|BUG|call trace|timed out|timeout|hung|corrupt(ed|ion)?|denied)(?-u:\b)|RDONLY-ALERT|^Linux version "),
            t_incident: re(r"(?-u:\b)INCIDENT(?-u:\b)"),
            t_crash: re(r"Main process exited, code=(killed|dumped)|Failed with result|[Ww]atchdog"),
            t_kernel: re(r"(?-u:\b)segfault(?-u:\b)|Out of memory|oom-kill|Killed process"),
            t_recovery: re(r"boot check: (restored|restore-failed|crash|killed)|restor(ing|ed) the original|restore failed|crashes while patched|failed patched boots|stays down|was killed|starting \S+ failed"),
            t_patch: re(r"patch removed|removed the patch"),
            kept_name: re(r"^journal-[0-9]{8}T[0-9]{6}Z-[A-Za-z0-9_-]+\.log$"),
            routine_name: re(r"^journal-[A-Za-z0-9_]+-(stop|shutdown)(-[0-9]+)?\.log$"),
            repeat: re(r"[0-9a-fA-F]*[0-9][0-9a-fA-F.:x]*"),
            unit_set: UNITS.iter().copied().collect(),
            known_unit_set: UNITS.iter().chain(QUIET.iter()).copied().collect(),
        }
    }
}

/// /^(waze-on-cluster|cluster-render)[.-]/
fn tool_unit(u: &str) -> bool {
    ["waze-on-cluster", "cluster-render"].iter().any(|p| u.strip_prefix(p).map(|r| r.starts_with('.') || r.starts_with('-')).unwrap_or(false))
}

/// text(v): a field's text (an array is its bytes, as UTF-8)
fn text(v: &Json) -> String {
    match v {
        Json::Arr(a) => utf8(&a.iter().map(|x| (x.num().unwrap_or(0.0) as i64 & 0xff) as u8).collect::<Vec<u8>>()),
        Json::Undef | Json::Null => String::new(),
        _ => v.js_string(),
    }
}

/// msg with each run of \r and \n as one space
fn one_line(m: &str) -> String {
    let mut out = String::with_capacity(m.len());
    let mut in_run = false;
    for c in m.chars() {
        if c == '\r' || c == '\n' {
            if !in_run {
                out.push(' ');
            }
            in_run = true;
        } else {
            out.push(c);
            in_run = false;
        }
    }
    out
}

fn iso_us(us: i64) -> String {
    format!("{}.{:06}Z", &iso_time((us / 1000) as f64)[..19], us % 1_000_000)
}

fn unit_of(e: &Json) -> String {
    if e.get("_TRANSPORT").str_is("kernel") {
        return String::new();
    }
    let u = e.get("_SYSTEMD_UNIT");
    if u.truthy() && !u.str_is("init.scope") {
        return u.js_string();
    }
    let t = text(e.get("UNIT"));
    if t.is_empty() { "-".into() } else { t }
}

#[derive(Clone)]
struct Line {
    us: i64,
    /// with its newline
    line: Vec<u8>,
    tool: bool,
}

/// format(entry, msg): the entry as one line, None when it has no time
fn format(e: &Json, msg: Option<&str>) -> Option<Line> {
    let us = e.get("__REALTIME_TIMESTAMP").to_number();
    #[allow(clippy::neg_cmp_op_on_partial_ord)] /* NaN too, as in the JavaScript */
    if !(us > 0.0) {
        return None;
    }
    let msg = match msg {
        Some(m) => m.to_string(),
        None => one_line(&text(e.get("MESSAGE"))),
    };
    let unit = unit_of(e);
    let head = if !unit.is_empty() {
        format!("{} {}{}:", unit, if e.get("SYSLOG_IDENTIFIER").truthy() { text(e.get("SYSLOG_IDENTIFIER")) } else { "?".into() },
            if e.get("_PID").truthy() { format!("[{}]", text(e.get("_PID"))) } else { String::new() })
    } else {
        "kernel:".into()
    };
    let s = format!("{} {} {}", iso_us(us as i64), head, msg);
    let mut b = s.into_bytes();
    b.truncate(LINE_MAX - 1);
    b.push(b'\n');
    Some(Line { us: us as i64, line: b, tool: tool_unit(&unit) })
}

const CMDLINE_KEEP: [&str; 11] = ["bootmode", "hwtype", "hwrevision", "hwvariant", "config_version", "ifwi", "ABL.version", "ABL.hwver", "ABL.reset", "ABL.boot", "ABL.status"];

/// the command line's hardware fields only, no serial or key
fn cmdline(msg: &str) -> String {
    let at = if msg.starts_with("Kernel ") { 7 } else { 0 };
    let rest = &msg[at..];
    if !(rest.starts_with("command line: ") || rest.starts_with("Command line: ")) {
        return msg.to_string();
    }
    let pre = &msg[..at + 14];
    let fields: Vec<&str> = msg[at + 14..].split(is_js_space).collect();
    let kept: Vec<&str> = fields.into_iter().filter(|f| CMDLINE_KEEP.contains(&f.split('=').next().unwrap_or(""))).collect();
    format!("{}{}", pre, kept.join(" "))
}

/// which entries are kept and how; lines(entry) gives none to several
#[derive(Default)]
struct Filter {
    in_boot_log: bool,
    left: i64,
    bytes: i64,
    last: Option<Line>,
}

impl Filter {
    fn end_boot(&mut self, out: &mut Vec<Line>) {
        self.in_boot_log = false;
        let last = match self.last.take() {
            Some(l) => l,
            None => return,
        };
        self.left -= 1;
        self.bytes -= last.line.len() as i64;
        out.push(last.clone());
        if self.left > 0 {
            let l = format!("{} journal-keep: the kernel's first {} s: {} lines ({} KiB) left out\n", iso_us(last.us), BOOT_S as i64, self.left,
                (self.bytes as f64 / 1024.0).ceil() as i64);
            out.push(Line { us: last.us, line: l.into_bytes(), tool: false });
        }
    }

    fn lines(&mut self, p: &Patterns, e: &Json) -> Vec<Line> {
        let mut out = Vec::new();
        let msg = one_line(&text(e.get("MESSAGE")));
        let kernel = e.get("_TRANSPORT").str_is("kernel");
        let src = e.get("_SOURCE_MONOTONIC_TIMESTAMP").to_number();
        let in_boot = kernel && (0.0..BOOT_S * 1e6).contains(&src);
        if self.in_boot_log && !in_boot && e.get("__MONOTONIC_TIMESTAMP").to_number() >= BOOT_S * 1e6 {
            self.end_boot(&mut out);
        }
        if kernel {
            if p.kernel_noise.is_match(&msg) {
                return out;
            }
            if !in_boot {
                out.extend(format(e, Some(&msg)));
                return out;
            }
            let first = !self.in_boot_log;
            if first {
                *self = Filter { in_boot_log: true, ..Default::default() };
            }
            if msg.starts_with("Kernel command line: ") {
                return out;
            }
            let prio = if e.get("PRIORITY").is_undef() { 6.0 } else { e.get("PRIORITY").to_number() };
            if first || prio <= 3.0 || p.boot_keep.is_match(&msg) || msg.starts_with("Command line: ") {
                out.extend(format(e, Some(&cmdline(&msg))));
                self.last = None;
            } else if let Some(f) = format(e, Some(&msg)) {
                self.left += 1;
                self.bytes += f.line.len() as i64;
                self.last = Some(f);
            }
            return out;
        }
        let unit = unit_of(e);
        if text(e.get("_PID")) == "1" && !p.known_unit_set.contains(unit.as_str()) {
            if p.systemd_keep.is_match(&msg) {
                out.extend(format(e, Some(&msg)));
            }
            return out;
        }
        if !tool_unit(&unit) && p.noise.is_match(&msg) {
            return out;
        }
        out.extend(format(e, Some(&msg)));
        out
    }
}

/// a token bucket of rate bytes a minute holding at most a minute's worth
struct Limiter {
    rate: f64,
    tokens: f64,
    at: f64,
    dropped_lines: i64,
    dropped_bytes: i64,
}

impl Limiter {
    fn new(rate: f64) -> Limiter {
        Limiter { rate, tokens: rate, at: mono_ms(), dropped_lines: 0, dropped_bytes: 0 }
    }
    /// on the monotonic clock: the unit's wall clock steps at boot
    fn take(&mut self, n: usize) -> bool {
        let t = mono_ms();
        self.tokens = self.rate.min(self.tokens + (t - self.at) * self.rate / 60000.0);
        self.at = t;
        if self.tokens >= n as f64 {
            self.tokens -= n as f64;
            return true;
        }
        self.dropped_lines += 1;
        self.dropped_bytes += n as i64;
        false
    }
    /// the line saying what of kind was dropped since the last call
    fn summary(&mut self, us: i64, kind: &str) -> Option<Vec<u8>> {
        if self.dropped_lines == 0 {
            return None;
        }
        let l = format!("{} journal-keep: dropped {} {} lines ({} KiB) over the rate limit\n", iso_us(us), self.dropped_lines, kind,
            (self.dropped_bytes as f64 / 1024.0).ceil() as i64);
        self.dropped_lines = 0;
        self.dropped_bytes = 0;
        Some(l.into_bytes())
    }
}

fn io_err(e: &std::io::Error, call: &str, p: &str, dest: Option<&str>) -> String {
    sys_err(e, call, p, dest).message
}

/// the files: dir/journal.log and its rotations .1 .. .<FILES-1>
struct Ring {
    dir: String,
    /// None: unknown
    size: Option<usize>,
}

impl Ring {
    fn new(dir: &str) -> Ring {
        Ring { dir: dir.to_string(), size: None }
    }
    fn name(&self, i: usize) -> String {
        join(&self.dir, &if i > 0 { format!("journal.log.{}", i) } else { "journal.log".into() })
    }
    fn rotate(&mut self) -> Result<(), String> {
        for i in (1..FILES).rev() {
            if let Err(e) = fs::rename(self.name(i - 1), self.name(i)) {
                if e.raw_os_error() != Some(libc::ENOENT) {
                    return Err(io_err(&e, "rename", &self.name(i - 1), Some(&self.name(i))));
                }
            }
        }
        self.size = Some(0);
        Ok(())
    }
    /// drops rotations past the cap, and rotates a file already past it
    fn trim(&mut self) -> Result<(), String> {
        for n in readdir_sorted(&self.dir).map_err(|e| io_err(&e, "scandir", &self.dir, None))? {
            if let Some(num) = n.strip_prefix("journal.log.") {
                if !num.is_empty() && num.bytes().all(|c| c.is_ascii_digit()) && num.parse::<f64>().unwrap_or(0.0) >= FILES as f64 {
                    let p = join(&self.dir, &n);
                    fs::remove_file(&p).map_err(|e| io_err(&e, "unlink", &p, None))?;
                }
            }
        }
        self.size = Some(fs::metadata(self.name(0)).map(|m| m.len() as usize).unwrap_or(0));
        if self.size.unwrap() > FILE_MAX {
            self.rotate()?;
        }
        Ok(())
    }
    /// appends lines, rotating between lines so no file passes FILE_MAX
    fn append(&mut self, lines: &[Vec<u8>]) -> Result<(), String> {
        if self.size.is_none() {
            self.trim()?;
        }
        let mut batch: Vec<u8> = Vec::new();
        for b in lines {
            if self.size.unwrap() + batch.len() + b.len() > FILE_MAX {
                self.write(&mut batch)?;
                self.rotate()?;
            }
            batch.extend_from_slice(b);
        }
        self.write(&mut batch)
    }
    fn write(&mut self, batch: &mut Vec<u8>) -> Result<(), String> {
        if batch.is_empty() {
            return Ok(());
        }
        let p = self.name(0);
        let mut f = fs::OpenOptions::new().append(true).create(true).mode(0o660).open(&p).map_err(|e| io_err(&e, "open", &p, None))?;
        f.write_all(batch).map_err(|e| io_err(&e, "write", &p, None))?;
        self.size = Some(self.size.unwrap_or(0) + batch.len());
        batch.clear();
        Ok(())
    }
    /// the newest journal line the files hold, decoded, with its newline;
    /// an error reading one ends the search, as it throws in the JavaScript
    fn newest(&self) -> Result<Option<String>, String> {
        for i in 0..FILES {
            let p = self.name(i);
            let f = match fs::File::open(&p) {
                Ok(f) => f,
                Err(_) => continue,
            };
            let size = f.metadata().map_err(|e| io_err(&e, "fstat", &p, None))?.len() as usize;
            let n = size.min(2 * LINE_MAX);
            let mut b = vec![0u8; n];
            let got = read_full_at(&f, &mut b, (size - n) as u64).map_err(|e| io_err(&e, "read", &p, None))?;
            b.truncate(got);
            let text = utf8(&b);
            for l in text.split('\n').rev() {
                if !l.is_empty() && is_line_start(l) && !is_own_line(l) {
                    return Ok(Some(format!("{}\n", l)));
                }
            }
        }
        Ok(None)
    }
    /// the files' newest lines, oldest first, from at most max bytes
    fn tail(&self, max: usize) -> Result<Vec<String>, String> {
        let mut parts: Vec<Vec<u8>> = Vec::new();
        let mut bytes = 0;
        for i in 0..FILES {
            if bytes >= max {
                break;
            }
            if let Some(b) = read_end(&self.name(i), max - bytes)? {
                bytes += b.len();
                parts.insert(0, b);
            }
        }
        let all: Vec<u8> = parts.concat();
        let mut lines: Vec<String> = utf8(&all).split('\n').map(|s| s.to_string()).collect();
        lines.pop();
        if bytes >= max && !lines.is_empty() {
            lines.remove(0);
        }
        Ok(lines)
    }
}

/// /^\d{4}-\d\d-\d\dT[\d:.]+Z /
fn is_line_start(l: &str) -> bool {
    let b = l.as_bytes();
    if b.len() < 13 || ![0, 1, 2, 3, 5, 6, 8, 9].iter().all(|&k| b[k].is_ascii_digit()) || b[4] != b'-' || b[7] != b'-' || b[10] != b'T' {
        return false;
    }
    let mut i = 11;
    while i < b.len() && (b[i].is_ascii_digit() || b[i] == b':' || b[i] == b'.') {
        i += 1;
    }
    i > 11 && i + 1 < b.len() && b[i] == b'Z' && b[i + 1] == b' '
}

/// /^\S+ journal-keep: /
fn is_own_line(l: &str) -> bool {
    match l.find(is_js_space) {
        Some(i) if i > 0 => l[i..].starts_with(" journal-keep: "),
        _ => false,
    }
}

/// the newest max bytes of a regular file, opened without following a link
fn read_end(file: &str, max: usize) -> Result<Option<Vec<u8>>, String> {
    let f = match fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(file) {
        Ok(f) => f,
        Err(e) if e.raw_os_error() == Some(libc::ENOENT) => return Ok(None),
        Err(e) => return Err(io_err(&e, "open", file, None)),
    };
    let m = f.metadata().map_err(|e| io_err(&e, "fstat", file, None))?;
    if !m.is_file() {
        return Err(format!("{} is not a file", file));
    }
    let size = m.len() as usize;
    let n = size.min(max);
    let mut b = vec![0u8; n];
    let got = read_full_at(&f, &mut b, (size - n) as u64).map_err(|e| io_err(&e, "read", file, None))?;
    b.truncate(got);
    Ok(Some(b))
}

/// why a line is worth writing to /var/opt
fn trigger(p: &Patterns, e: &Json) -> Option<&'static str> {
    let msg = text(e.get("MESSAGE"));
    let unit = unit_of(e);
    if e.get("_TRANSPORT").str_is("kernel") {
        return if p.t_kernel.is_match(&msg) { Some("crash") } else { None };
    }
    if !p.unit_set.contains(unit.as_str()) {
        return None;
    }
    if text(e.get("_PID")) == "1" {
        return if p.t_crash.is_match(&msg) { Some("crash") } else { None };
    }
    if !tool_unit(&unit) {
        return None;
    }
    if p.t_incident.is_match(&msg) {
        Some("incident")
    } else if p.t_recovery.is_match(&msg) {
        Some("recovery")
    } else if p.t_patch.is_match(&msg) {
        Some("patch")
    } else {
        None
    }
}

/// of the lines, the newest REPEAT_KEEP of those alike but for their numbers
fn condense(p: &Patterns, lines: &[String]) -> (Vec<String>, usize, usize) {
    let mut seen: HashMap<String, usize> = HashMap::new();
    let (mut out, mut left, mut left_bytes) = (Vec::new(), 0, 0);
    for l in lines.iter().rev() {
        /* line.replace(/^\S+ /, '') */
        let body = match l.find(is_js_space) {
            Some(i) if i > 0 && l[i..].starts_with(' ') => &l[i + 1..],
            _ => l.as_str(),
        };
        let key = p.repeat.replace_all(body, "#").into_owned();
        let n = seen.entry(key).or_insert(0);
        *n += 1;
        if *n > REPEAT_KEEP {
            left += 1;
            left_bytes += l.len() + 1;
            continue;
        }
        out.push(l.clone());
    }
    out.reverse();
    (out, left, left_bytes)
}

/// Date.parse of a line's first field
fn line_time(l: &str) -> Option<f64> {
    let t = l.split(' ').next().unwrap_or("");
    let b = t.as_bytes();
    if b.len() < 20 || b[4] != b'-' || b[7] != b'-' || b[10] != b'T' || b[13] != b':' || b[16] != b':' {
        return None;
    }
    let n = |r: std::ops::Range<usize>| -> Option<i64> { t.get(r).filter(|s| s.bytes().all(|c| c.is_ascii_digit())).and_then(|s| s.parse().ok()) };
    let (y, mo, d, h, mi, s) = (n(0..4)?, n(5..7)?, n(8..10)?, n(11..13)?, n(14..16)?, n(17..19)?);
    let mut rest = &t[19..];
    let mut milli = 0i64;
    if let Some(f) = rest.strip_prefix('.') {
        let digits: String = f.chars().take_while(|c| c.is_ascii_digit()).collect();
        if digits.is_empty() {
            return None;
        }
        milli = format!("{}00", digits)[..3].parse().ok()?;
        rest = &f[digits.len()..];
    }
    if rest != "Z" || !(1..=12).contains(&mo) || !(1..=31).contains(&d) || h > 24 || mi > 59 || s > 59 {
        return None;
    }
    Some(((days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s) * 1000 + milli) as f64)
}

/// "20261103T065854Z"
fn stamp_of(ms: f64) -> String {
    let iso = iso_time(ms);
    format!("{}Z", iso[..19].replace(['-', ':'], ""))
}

/// a new file at p (one left there, or a link, removed first, never followed)
fn new_file(p: &str, mode: u32) -> Result<fs::File, String> {
    if let Err(e) = fs::remove_file(p) {
        if e.raw_os_error() != Some(libc::ENOENT) {
            return Err(io_err(&e, "unlink", p, None));
        }
    }
    fs::OpenOptions::new().write(true).create_new(true).mode(mode).open(p).map_err(|e| io_err(&e, "open", p, None))
}

fn boot_id_text() -> String {
    trim(&read_text(&env("WOC_BOOT_ID", "/proc/sys/kernel/random/boot_id"))).to_string()
}
fn uptime_s() -> f64 {
    read_text("/proc/uptime").split(' ').next().and_then(|s| s.trim().parse().ok()).unwrap_or(0.0)
}

/// keep(): the ring's newest lines not written yet, as journal-<UTC>-<why>.log
/// in kept; its name, or None with nothing new
fn keep(p: &Patterns, ring: &Ring, kept: &str, why: &str, now: f64) -> Result<Option<String>, String> {
    let mark_file = join(&ring.dir, MARK);
    let mark = read_end(&mark_file, 2 * LINE_MAX)?.map(|m| {
        let s = utf8(&m);
        s.strip_suffix('\n').map(|x| x.to_string()).unwrap_or(s)
    });
    let mut lines = ring.tail(KEEP_READ)?;
    if let Some(mark) = mark.filter(|m| !m.is_empty()) {
        if let Some(at) = lines.iter().rposition(|l| *l == mark) {
            lines.drain(..=at);
        }
    }
    lines.retain(|l| !l.is_empty());
    if lines.is_empty() {
        return Ok(None);
    }
    let last = lines.last().unwrap().clone();
    let newest = lines.iter().rev().find_map(|l| line_time(l).filter(|t| *t != 0.0));
    if let Some(newest) = newest {
        lines.retain(|l| match line_time(l).filter(|t| *t != 0.0) {
            None => true,
            Some(t) => t >= newest - WINDOW_S * 1000.0,
        });
    }
    let total = lines.len();
    let (cl, left, left_bytes) = condense(p, &lines);
    let mut bytes = 0;
    let mut from = cl.len();
    while from > 0 && bytes + cl[from - 1].len() < KEEP_MAX {
        from -= 1;
        bytes += cl[from].len() + 1;
    }
    let body = &cl[from..];
    let iso = iso_time(now);
    let iso = format!("{}000Z", &iso[..iso.len() - 1]);
    let head = format!(
        "{iso} journal-keep: boot {}, up {} s\n{iso} journal-keep: kept for {}: {} of the last {} lines; {} repeated lines ({} KiB) and {} older lines left out\n",
        boot_id_text().chars().take(8).collect::<String>(),
        uptime_s().round() as i64,
        why,
        body.len(),
        total,
        left,
        (left_bytes as f64 / 1024.0).ceil() as i64,
        cl.len() - body.len(),
        iso = iso
    );
    let data = format!("{}{}\n", head, body.join("\n"));
    let base = format!("journal-{}-{}", stamp_of(now), why);
    let tmp = join(kept, &format!(".{}.{}.tmp", base, std::process::id()));
    let written = new_file(&tmp, 0o640).and_then(|mut f| {
        f.write_all(data.as_bytes()).map_err(|e| io_err(&e, "write", &tmp, None))?;
        f.sync_all().map_err(|e| io_err(&e, "fsync", &tmp, None))
    });
    if let Err(e) = written {
        let _ = fs::remove_file(&tmp);
        return Err(e);
    }
    let mut name = format!("{}.log", base);
    let linked = (|| {
        for n in 1.. {
            match fs::hard_link(&tmp, join(kept, &name)) {
                Ok(()) => return Ok(()),
                Err(e) if e.raw_os_error() == Some(libc::EEXIST) && n <= 9 => name = format!("{}-{}.log", base, n),
                Err(e) => return Err(io_err(&e, "link", &tmp, Some(&join(kept, &name)))),
            }
        }
        Ok(())
    })();
    let _ = fs::remove_file(&tmp);
    linked?;
    fsync_path(kept).map_err(|e| io_err(&e, "open", kept, None))?;
    let mtmp = format!("{}.{}.tmp", mark_file, std::process::id());
    let marked = new_file(&mtmp, 0o660)
        .and_then(|mut f| f.write_all(format!("{}\n", last).as_bytes()).map_err(|e| io_err(&e, "write", &mtmp, None)))
        .and_then(|_| fs::rename(&mtmp, &mark_file).map_err(|e| io_err(&e, "rename", &mtmp, Some(&mark_file))));
    if let Err(e) = marked {
        let _ = fs::remove_file(&mtmp);
        return Err(e);
    }
    prune(p, kept, &name)?;
    Ok(Some(name))
}

/// kept files past KEEP_FILES or KEEP_TOTAL bytes deleted, never keep_name:
/// the oldest of a stop or shutdown first, then the oldest of a failure;
/// and temporary files over a minute old
fn prune(p: &Patterns, dir: &str, keep_name: &str) -> Result<(), String> {
    let mut list: Vec<(String, u64, bool)> = Vec::new();
    let mut total = 0u64;
    for n in readdir_sorted(dir).map_err(|e| io_err(&e, "scandir", dir, None))? {
        let path = join(dir, &n);
        let m = match fs::symlink_metadata(&path) {
            Ok(m) => m,
            Err(_) => continue,
        };
        if n.starts_with(".journal-") && n.ends_with(".tmp") {
            let mt = (m.mtime() as f64 * 1e3 + m.mtime_nsec() as f64 / 1e6 + 0.5).floor();
            if wall_ms() - mt > 60000.0 {
                let _ = fs::remove_file(&path);
            }
        } else if p.kept_name.is_match(&n) && m.is_file() {
            list.push((n.clone(), m.len(), p.routine_name.is_match(&n)));
            total += m.len();
        }
    }
    list.sort_by(|a, b| b.2.cmp(&a.2).then_with(|| a.0.cmp(&b.0)));
    list.retain(|x| x.0 != keep_name);
    let mut count = list.len() + if keep_name.is_empty() { 0 } else { 1 };
    for (n, size, _) in list {
        if !(count > KEEP_FILES || total > KEEP_TOTAL) {
            break;
        }
        count -= 1;
        total -= size;
        let _ = fs::remove_file(join(dir, &n));
    }
    Ok(())
}

/// Number#toFixed(1) of a non-negative finite number
fn to_fixed1(x: f64) -> String {
    let s = format!("{:.40}", x);
    let (ip, fp) = s.split_once('.').unwrap();
    let fb = fp.as_bytes();
    let mut d1 = (fb[0] - b'0') as u32;
    let mut ip: Vec<u8> = ip.bytes().collect();
    if fb[1] >= b'5' {
        d1 += 1;
        if d1 == 10 {
            d1 = 0;
            let mut k = ip.len();
            loop {
                if k == 0 {
                    ip.insert(0, b'1');
                    break;
                }
                k -= 1;
                if ip[k] == b'9' {
                    ip[k] = b'0';
                } else {
                    ip[k] += 1;
                    break;
                }
            }
        }
    }
    format!("{}.{}", String::from_utf8(ip).unwrap(), d1)
}

/// the load line's sampler over PROC
/// (at, [(key, name, pid, ticks)], processes in D state)
type Sample = (f64, Vec<(String, String, String, f64)>, usize);

struct LoadSampler {
    proc: String,
    prev: Option<Sample>,
}

impl LoadSampler {
    /// None when PROC cannot be read
    fn sample(&self) -> Option<Sample> {
        let names = readdir_sorted(&self.proc).ok()?;
        let (mut procs, mut d, mut n) = (Vec::new(), 0, 0);
        for nm in names {
            if n >= PIDS_MAX {
                break;
            }
            if nm.is_empty() || !nm.bytes().all(|c| c.is_ascii_digit()) {
                continue;
            }
            let mut buf = [0u8; 1024];
            let r = match fs::File::open(format!("{}/{}/stat", self.proc, nm)).and_then(|f| f.read_at(&mut buf, 0)) {
                Ok(r) => r,
                Err(_) => continue,
            };
            let s: String = buf[..r].iter().map(|&c| c as char).collect();
            let (open, close) = match (s.find('('), s.rfind(')')) {
                (Some(o), Some(c)) if c >= o => (o, c),
                _ => continue,
            };
            let f: Vec<&str> = s.get(close + 2..).unwrap_or("").splitn(21, ' ').take(20).collect();
            n += 1;
            if f.first() == Some(&"D") {
                d += 1;
            }
            let name: String = s[open + 1..close].chars().map(|c| if (c as u32) < 0x21 || (c as u32) > 0x7e { '_' } else { c }).collect();
            let num = |k: usize| f.get(k).map(|x| js_number_of(x)).unwrap_or(f64::NAN);
            let start = f.get(19).copied().unwrap_or("undefined");
            procs.push((format!("{}/{}", nm, start), name, nm.clone(), num(11) + num(12)));
        }
        Some((mono_ms(), procs, d))
    }

    fn line(&mut self) -> Option<String> {
        let t0 = mono_ms();
        let cur = self.sample()?;
        let prev = self.prev.replace(cur.clone());
        let prev = prev?;
        if cur.0 <= prev.0 {
            return None;
        }
        let secs = (cur.0 - prev.0) / 1000.0;
        let before: HashMap<&str, f64> = prev.1.iter().map(|p| (p.0.as_str(), p.3)).collect();
        let mut top: Vec<(&str, &str, f64)> = Vec::new();
        for p in &cur.1 {
            let dt = p.3 - before.get(p.0.as_str()).copied().unwrap_or(0.0);
            if dt > 0.0 {
                top.push((&p.1, &p.2, dt / TICKS_PER_S / secs * 100.0));
            }
        }
        top.sort_by(|a, b| b.2.partial_cmp(&a.2).unwrap_or(std::cmp::Ordering::Equal));
        let load = match read_file(&format!("{}/loadavg", self.proc)) {
            Ok(b) => utf8(&b).split(' ').take(3).collect::<Vec<_>>().join(" "),
            Err(_) => "?".into(),
        };
        let avail = read_file(&format!("{}/meminfo", self.proc))
            .ok()
            .and_then(|b| {
                let t = utf8(&b);
                t.split('\n').find_map(|l| l.strip_prefix("MemAvailable:").map(|r| r.trim_start_matches([' ', '\t']).chars().take_while(|c| c.is_ascii_digit()).collect::<String>()))
            })
            .filter(|d| !d.is_empty())
            .map(|d| format!("{} MiB", (d.parse::<f64>().unwrap_or(0.0) / 1024.0).round() as i64))
            .unwrap_or_else(|| "?".into());
        let list: Vec<String> = top.iter().take(TOP).map(|(name, pid, pct)| format!("{}[{}] {}%", name, pid, to_fixed1(*pct))).collect();
        Some(format!("load {}; MemAvailable {}; D state {}; CPU over {} s: {}; sampled in {} ms", load, avail, cur.2, secs.round() as i64,
            if list.is_empty() { "none".into() } else { list.join(", ") }, (mono_ms() - t0).round() as i64))
    }
}

fn out(l: &str) {
    let mut o = std::io::stdout();
    let _ = o.write_all(format!("{}\n", l).as_bytes());
    let _ = o.flush();
}

/* ---- the service (journal_keep.js main) ---- */

struct Cfg {
    dir: String,
    kept: String,
    journalctl: String,
    flush_ms: f64,
    respawn_ms: f64,
    load_ms: f64,
    keep_delay_ms: f64,
    keep_after_ms: f64,
    keep_gap_ms: f64,
}

pub struct K {
    p: Patterns,
    cfg: Cfg,
    ring: Ring,
    tool_limit: Limiter,
    other_limit: Limiter,
    filter: Filter,
    pending: Vec<Vec<u8>>,
    pending_bytes: usize,
    flush_timer: Option<u64>,
    keep_timer: Option<u64>,
    cursor: Option<String>,
    quitting: bool,
    child: Option<u32>,
    warned: String,
    keep_why: String,
    last_keep: f64,
    sampler: LoadSampler,
}

#[derive(Default)]
struct Backlog {
    newest: Option<String>,
    read: Option<String>,
    why: Option<&'static str>,
    past: bool,
    lines: std::collections::VecDeque<Vec<u8>>,
    bytes: usize,
}

impl K {
    fn warn(&mut self, m: &str) {
        if m == self.warned {
            return;
        }
        self.warned = m.to_string();
        let mut e = std::io::stderr();
        let _ = e.write_all(format!("journal-keep: {}\n", m).as_bytes());
    }
}

fn keep_now(k: &mut K, lp: &mut Lp<K>, why: &str) {
    flush(k, lp);
    match keep(&k.p, &k.ring, &k.cfg.kept, why, wall_ms()) {
        Ok(Some(name)) => out(&format!("journal-keep: kept {}", name)),
        Ok(None) => {}
        Err(e) => {
            let m = format!("cannot keep in {}: {}", k.cfg.kept, e);
            k.warn(&m);
        }
    }
    k.last_keep = mono_ms();
}

fn later(k: &mut K, lp: &mut Lp<K>, ms: f64) {
    k.keep_timer = Some(lp.after(ms.max(0.0), |k, lp| {
        k.keep_timer = None;
        let why = std::mem::take(&mut k.keep_why);
        keep_now(k, lp, &why);
        if why != "after" {
            k.keep_why = "after".into();
            let ms = k.cfg.keep_after_ms;
            later(k, lp, ms);
        }
    }));
}

/// a line worth keeping: the next write within KEEP_DELAY_MS, at most one every KEEP_GAP_MS
fn want(k: &mut K, lp: &mut Lp<K>, why: &str) {
    if k.keep_why.is_empty() || k.keep_why == "after" {
        k.keep_why = why.to_string();
    }
    if k.keep_timer.is_none() {
        let ms = k.cfg.keep_delay_ms.max(k.last_keep + k.cfg.keep_gap_ms - mono_ms());
        later(k, lp, ms);
    }
}

fn schedule_flush(k: &mut K, lp: &mut Lp<K>) {
    if k.flush_timer.is_none() && !k.quitting {
        let ms = k.cfg.flush_ms;
        k.flush_timer = Some(lp.after(ms, |k, lp| {
            k.flush_timer = None;
            flush(k, lp);
        }));
    }
}

fn flush(k: &mut K, lp: &mut Lp<K>) {
    if let Some(t) = k.flush_timer.take() {
        lp.cancel(t);
    }
    let us = wall_ms() as i64 * 1000;
    if let Some(s) = k.tool_limit.summary(us, "tool") {
        k.pending.push(s);
    }
    if let Some(s) = k.other_limit.summary(us, "other") {
        k.pending.push(s);
    }
    if k.pending.is_empty() {
        return;
    }
    let lines = std::mem::take(&mut k.pending);
    k.pending_bytes = 0;
    match k.ring.append(&lines) {
        Ok(()) => k.warned.clear(),
        Err(e) => {
            k.ring.size = None;
            let m = format!("cannot write {}: {}", k.cfg.dir, e);
            k.warn(&m);
        }
    }
}

fn take(k: &mut K, lp: &mut Lp<K>, e: &Json) {
    if e.get("__CURSOR").truthy() {
        k.cursor = Some(e.get("__CURSOR").js_string());
    }
    if let Some(why) = trigger(&k.p, e) {
        want(k, lp, why);
    }
    let mut dropped = false;
    let lines = k.filter.lines(&k.p, e);
    for f in lines {
        let lim = if f.tool { &mut k.tool_limit } else { &mut k.other_limit };
        if !lim.take(f.line.len()) {
            dropped = true;
            continue;
        }
        k.pending_bytes += f.line.len();
        k.pending.push(f.line);
    }
    if k.pending_bytes > PENDING_MAX {
        flush(k, lp);
    } else if !k.pending.is_empty() || dropped {
        schedule_flush(k, lp);
    }
}

/// this boot so far: the lines after the files' newest one
fn backlog(k: &mut K, lp: &mut Lp<K>, done: fn(&mut K, &mut Lp<K>, bool)) {
    let b = std::rc::Rc::new(std::cell::RefCell::new(Backlog::default()));
    {
        let mut bl = b.borrow_mut();
        match k.ring.newest() {
            Ok(n) => bl.newest = n,
            Err(e) => k.warn(&e),
        }
        bl.past = bl.newest.is_none();
    }
    k.filter = Filter::default();
    let b2 = b.clone();
    run(k, lp, false, Box::new(move |k, _lp, e| {
        let mut bl = b2.borrow_mut();
        if e.get("__CURSOR").truthy() {
            bl.read = Some(e.get("__CURSOR").js_string());
        }
        if bl.newest.is_some() && !bl.past {
            if let Some(whole) = format(e, None) {
                if Some(utf8(&whole.line)) == bl.newest {
                    bl.lines.clear();
                    bl.bytes = 0;
                    bl.past = true;
                    bl.why = None;
                }
            }
        }
        for f in k.filter.lines(&k.p, e) {
            if bl.newest.is_some() && Some(utf8(&f.line)) == bl.newest {
                bl.lines.clear();
                bl.bytes = 0;
                bl.past = true;
                bl.why = None;
                continue;
            }
            bl.bytes += f.line.len();
            bl.lines.push_back(f.line);
            while bl.bytes > FILES * FILE_MAX {
                let l = bl.lines.pop_front().unwrap();
                bl.bytes -= l.len();
            }
        }
        if bl.why.is_none() {
            bl.why = trigger(&k.p, e);
        }
    }), Box::new(move |k, lp, ok| {
        let mut bl = b.borrow_mut();
        if ok || bl.past {
            k.pending.extend(bl.lines.drain(..));
            flush(k, lp);
            if let Some(r) = bl.read.clone() {
                k.cursor = Some(r);
            }
            if let Some(why) = bl.why {
                want(k, lp, why);
            }
        }
        let res = ok || (bl.past && bl.read.is_some());
        drop(bl);
        done(k, lp, res);
    }));
}

fn start(k: &mut K, lp: &mut Lp<K>) {
    if k.quitting {
        return;
    }
    if k.cursor.is_none() {
        backlog(k, lp, |k, lp, ok| {
            if ok {
                follow(k, lp);
            } else {
                again(k, lp);
            }
        });
    } else {
        follow(k, lp);
    }
}

fn follow(k: &mut K, lp: &mut Lp<K>) {
    run(k, lp, true, Box::new(take), Box::new(|k, lp, _| again(k, lp)));
}

fn again(k: &mut K, lp: &mut Lp<K>) {
    if k.quitting {
        return;
    }
    let m = format!("journalctl ended; again in {} s", js_number(k.cfg.respawn_ms / 1000.0));
    k.warn(&m);
    let ms = k.cfg.respawn_ms;
    lp.after(ms, start);
}

type OnEntry = Box<dyn FnMut(&mut K, &mut Lp<K>, &Json)>;
type Ended = Box<dyn FnOnce(&mut K, &mut Lp<K>, bool)>;

/// journalctl, each entry to on_entry; ended(ok)
fn run(k: &mut K, lp: &mut Lp<K>, follow: bool, mut on_entry: OnEntry, ended: Ended) {
    let mut args: Vec<String> = ["-b", "--no-pager", "-o", "json",
        "--output-fields=MESSAGE,_SYSTEMD_UNIT,UNIT,SYSLOG_IDENTIFIER,_PID,_TRANSPORT,PRIORITY,_SOURCE_MONOTONIC_TIMESTAMP"].iter().map(|s| s.to_string()).collect();
    if follow {
        args.push("-f".into());
        args.push(match &k.cursor {
            Some(c) if !c.is_empty() => format!("--after-cursor={}", c),
            _ => "--no-tail".into(),
        });
    }
    for u in UNITS {
        args.push(format!("_SYSTEMD_UNIT={}", u));
    }
    args.extend(["+", "_PID=1", "+", "_TRANSPORT=kernel"].iter().map(|s| s.to_string()));
    let o = ExecOpts {
        out_line_max: 64 * LINE_MAX,
        on_out_line: Some(Box::new(move |k: &mut K, lp: &mut Lp<K>, l: &[u8]| {
            if let Some(e) = Json::parse(&utf8(l)) {
                if e.truthy() {
                    on_entry(k, lp, &e);
                }
            }
        })),
        on_err: Some(Box::new(|k: &mut K, _lp: &mut Lp<K>, d: &[u8]| {
            let m = format!("journalctl: {}", slice_units(trim(&utf8(d)), 200));
            k.warn(&m);
        })),
        ..Default::default()
    };
    let jc = k.cfg.journalctl.clone();
    k.child = lp.exec(&jc, &args, o, move |k, lp, r| {
        k.child = None;
        if let Some(e) = &r.spawn_err {
            let m = format!("journalctl: {}", e.message);
            k.warn(&m);
        }
        if !k.quitting {
            ended(k, lp, r.spawn_err.is_none() && r.code == Some(0));
        }
    });
}

fn quit(k: &mut K, lp: &mut Lp<K>) {
    k.quitting = true;
    if let Some(t) = k.flush_timer.take() {
        lp.cancel(t);
    }
    if let Some(t) = k.keep_timer.take() {
        lp.cancel(t);
    }
    if let Some(c) = k.child {
        unsafe { libc::kill(c as libc::pid_t, libc::SIGTERM) };
    }
    keep_now(k, lp, "stop");
    lp.exit(0);
}

fn load_tick(k: &mut K, lp: &mut Lp<K>) {
    let ms = k.cfg.load_ms;
    lp.after(ms, |k, lp| {
        load_tick(k, lp);
        if let Some(l) = k.sampler.line() {
            out(&l);
        }
    });
}

pub fn main() -> ! {
    let args: Vec<String> = std::env::args().collect();
    let cfg = Cfg {
        dir: env("WOC_JOURNAL_DIR", "/run/waze-on-cluster-journal"),
        kept: env("WOC_JOURNAL_KEPT", "/var/opt/waze-on-cluster/journal"),
        journalctl: env("WOC_JOURNALCTL", "journalctl"),
        flush_ms: env_number("WOC_JOURNAL_FLUSH_MS", 1000.0),
        respawn_ms: env_number("WOC_JOURNAL_RESPAWN_MS", 10000.0),
        load_ms: env_number("WOC_JOURNAL_LOAD_MS", 30000.0),
        keep_delay_ms: env_number("WOC_JOURNAL_KEEP_DELAY_MS", 5000.0),
        keep_after_ms: env_number("WOC_JOURNAL_KEEP_AFTER_MS", 60000.0),
        keep_gap_ms: env_number("WOC_JOURNAL_KEEP_GAP_MS", 60000.0),
    };
    let p = Patterns::new();
    unsafe { libc::signal(libc::SIGPIPE, libc::SIG_IGN) };
    if args.len() == 3 && args[1] == "keep" && !args[2].is_empty() && args[2].bytes().all(|c| c.is_ascii_lowercase()) {
        match keep(&p, &Ring::new(&cfg.dir), &cfg.kept, &args[2], wall_ms()) {
            Ok(name) => {
                out(&name.map(|n| format!("journal-keep: kept {}", n)).unwrap_or_else(|| "journal-keep: nothing new to keep".into()));
                std::process::exit(0);
            }
            Err(e) => {
                eprintln!("journal-keep: {}", e);
                std::process::exit(1);
            }
        }
    }
    if args.len() >= 2 {
        eprintln!("usage: woc-journal [keep <why>]");
        std::process::exit(2);
    }
    let proc = env("WOC_PROC", "/proc");
    let mut k = K {
        ring: Ring::new(&cfg.dir),
        p,
        cfg,
        tool_limit: Limiter::new(RATE / 2.0),
        other_limit: Limiter::new(RATE / 2.0),
        filter: Filter::default(),
        pending: Vec::new(),
        pending_bytes: 0,
        flush_timer: None,
        keep_timer: None,
        cursor: None,
        quitting: false,
        child: None,
        warned: String::new(),
        keep_why: String::new(),
        last_keep: f64::NEG_INFINITY,
        sampler: LoadSampler { proc, prev: None },
    };
    let mut lp: Lp<K> = Lp::new();
    if let Err(e) = k.ring.trim() {
        k.warn(&e);
    }
    load_tick(&mut k, &mut lp);
    out(&format!("journal-keep: boot {}, up {} s", boot_id_text().chars().take(8).collect::<String>(), uptime_s().round() as i64));
    k.sampler.line();
    lp.on_stop(quit);
    start(&mut k, &mut lp);
    lp.run(&mut k)
}
