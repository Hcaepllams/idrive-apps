// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
//! What boot recovery reads and writes beside its state files, each the same
//! rule and the same files as the JavaScript module named, which every
//! release shares (patch/<module>.js):
//!   boot_id.js       this boot's id and start time
//!   recmgr_list.js   whether recmgr loaded a service's restart entry
//!   patch_record.js  <target>.woc-patch.json, a patch written to a file
//!   remount_lock.js  the remount lock shared with patchd, and whether a
//!                    process runs a file
//!   inmem.js         the patch in memory: its record, plan, this boot's
//!                    arming and what a run applied
//! WOC_* variables point them elsewhere for tests, as for the modules.

use std::fs;
use std::io::Write;
use std::os::unix::fs::OpenOptionsExt;

use crate::json::Json;
use crate::sha256::sha256_hex;
use crate::sys::*;

pub fn proc_dir() -> String {
    env("WOC_PROC", "/proc")
}

fn read_json(f: &str) -> Json {
    match read_file(f) {
        Ok(b) => Json::parse(&utf8(&b)).unwrap_or(Json::Undef),
        Err(_) => Json::Null,
    }
}

fn all_digits(s: &str) -> bool {
    !s.is_empty() && s.bytes().all(|c| c.is_ascii_digit())
}

/// s.split(/\s+/)
fn split_ws(s: &str) -> Vec<String> {
    let mut out = vec![String::new()];
    let mut in_ws = false;
    for c in s.chars() {
        if is_js_space(c) {
            if !in_ws {
                out.push(String::new());
            }
            in_ws = true;
        } else {
            out.last_mut().unwrap().push(c);
            in_ws = false;
        }
    }
    out
}

/* ---- boot_id.js ---- */

pub fn boot_id() -> String {
    trim(&read_text(&env("WOC_BOOT_ID", "/proc/sys/kernel/random/boot_id"))).to_string()
}

/// ms since the epoch
pub fn boot_time() -> Option<f64> {
    for l in read_text(&env("WOC_PROC_STAT", "/proc/stat")).split('\n') {
        if let Some(v) = l.strip_prefix("btime ") {
            if let Some(s) = digits_to_i64(v) {
                return Some(s as f64 * 1000.0);
            }
        }
    }
    None
}

/* ---- recmgr_list.js ---- */

pub fn recmgr_has(text: &str, name: &str) -> bool {
    let (mut wl, mut wles, mut section) = (false, false, String::new());
    for line in text.split('\n') {
        let line = trim(line);
        if line.len() >= 2 && line.starts_with('[') && line.ends_with(']') {
            section = line[1..line.len() - 1].to_string();
            continue;
        }
        if line == name {
            if section == "Whitelist" {
                wl = true;
            }
            if section == "WhitelistExitSuccess" {
                wles = true;
            }
        }
    }
    wl && wles
}

pub fn recmgr_loaded_or_seen(name: &str) -> bool {
    let conf = env("WOC_RECMGR_CONF", "/etc/recmgr-restartlist.conf");
    let cur = match read_file(&conf) {
        Ok(b) => utf8(&b),
        Err(_) => return false,
    };
    if !recmgr_has(&cur, name) {
        return false;
    }
    let at = read_json(&env("WOC_RECMGR_AT_BOOT", "/var/opt/mgu-deploy/recmgr-at-boot.json"));
    let id = boot_id();
    if at.truthy() && at.get("boot").truthy() && at.get("boot").str_is(&id) {
        return recmgr_has(at.get("text").as_str().unwrap_or(""), name);
    }
    let seen = read_json(&env("WOC_RECMGR_SEEN", "/var/opt/mgu-deploy/recmgr-seen.json"));
    if !id.is_empty()
        && seen.truthy()
        && seen.get("boot").as_str().map(|b| !b.is_empty() && b != id).unwrap_or(false)
        && seen.get("sha256").str_is(&sha256_hex(cur.as_bytes()))
    {
        return true;
    }
    match (boot_time(), stat(&conf)) {
        (Some(bt), Some(st)) => st.mtime_ms < bt,
        _ => false,
    }
}

/* ---- patch_record.js ---- */

/// the record while it describes target as it is
pub fn patch_record(target: &str) -> Option<Json> {
    let rec = Json::parse(&utf8(&read_file(&format!("{}.woc-patch.json", target)).ok()?))?;
    let st = stat(target)?;
    if !rec.object_like() || !matches!(rec.get("patched"), Json::Bool(_)) {
        return None;
    }
    if !rec.get("ino").num_is(st.ino as f64) || !rec.get("size").num_is(st.size as f64) || !rec.get("mtime").num_is(st.mtime_ms) {
        return None;
    }
    Some(rec)
}

/* ---- remount_lock.js ---- */

fn lock_path() -> String {
    env("WOC_REMOUNT_LOCK", "/dev/shm/waze-on-cluster/remount.lock")
}

/// field 22 of /proc/<pid>/stat
fn proc_start_time(pid: u32) -> Option<String> {
    let s = read_text(&format!("{}/{}/stat", proc_dir(), pid));
    let rp = s.rfind(')')?;
    let f: Vec<&str> = s.get(rp + 2..).unwrap_or("").split(' ').collect();
    f.get(19).filter(|x| all_digits(x)).map(|x| x.to_string())
}

/// whether a process is pid (EPERM: one of another user). A pid past i32
/// is none: Node's process.kill throws for a pid that is no int32, which the
/// locks read as not alive. Both locks look only at pids above 0 (kill of 0
/// or a negative pid signals a process group); those are none here too.
pub fn process_exists(pid: i64) -> bool {
    if pid <= 0 || pid > i32::MAX as i64 {
        return false;
    }
    let r = unsafe { libc::kill(pid as libc::pid_t, 0) };
    r == 0 || std::io::Error::last_os_error().raw_os_error() == Some(libc::EPERM)
}

fn pid_alive(pid: i64, expected: Option<&str>) -> bool {
    if !process_exists(pid) {
        return false;
    }
    if let Some(exp) = expected {
        if let Some(cur) = proc_start_time(pid as u32) {
            return cur == exp;
        }
        if proc_start_time(std::process::id()).is_some() {
            return false;
        }
    }
    true
}

fn runs(st: &Stat) -> bool {
    let d = (st.dev & 0xffff_ffff) as u32 as i32;
    let hex2 = |n: i32| format!("{}{:x}", if n < 16 { "0" } else { "" }, n);
    let mapped = format!(" {}:{} {} ", hex2((d >> 8) & 0xfff), hex2((d & 0xff) | ((d >> 12) & 0xfff00)), st.ino);
    let proc = proc_dir();
    let pids: Vec<String> = match fs::read_dir(&proc) {
        Ok(rd) => rd.filter_map(|e| e.ok()).map(|e| e.file_name().to_string_lossy().into_owned()).filter(|n| all_digits(n)).collect(),
        Err(_) => return false,
    };
    pids.iter().any(|pid| {
        if let Some(x) = stat(&format!("{}/{}/exe", proc, pid)) {
            if x.ino == st.ino && x.dev == st.dev {
                return true;
            }
        }
        read_file(&format!("{}/{}/maps", proc, pid)).map(|m| m.windows(mapped.len()).any(|w| w == mapped.as_bytes())).unwrap_or(false)
    })
}

pub fn remount_try_acquire() -> bool {
    let lock = lock_path();
    for _ in 0..64 {
        match fs::OpenOptions::new().write(true).create_new(true).mode(0o666).open(&lock) {
            Ok(mut f) => {
                let start = proc_start_time(std::process::id());
                let line = format!("{}{} {}\n", std::process::id(), start.map(|s| format!(" {}", s)).unwrap_or_default(), iso_now());
                let ok = f.write_all(line.as_bytes()).is_ok();
                drop(f);
                /* a lock that names no holder would hold everyone off for STALE_MS */
                if !ok {
                    let _ = fs::remove_file(&lock);
                }
                return ok;
            }
            Err(e) => match e.raw_os_error() {
                Some(libc::ENOENT) => {
                    if mkdir_one(&dirname(&lock), 0o755).is_err() {
                        return false;
                    }
                    continue;
                }
                Some(libc::EEXIST) => {}
                _ => return false,
            },
        }
        let (st, text) = match (stat(&lock), read_file(&lock)) {
            (Some(s), Ok(t)) => (s, utf8(&t)),
            _ => return false,
        };
        let parts = split_ws(trim(&text));
        let pid = parse_int_js(&parts[0]).filter(|p| *p > 0);
        let lock_start = parts.get(1).filter(|x| all_digits(x)).cloned();
        if let Some(pid) = pid {
            if pid_alive(pid, lock_start.as_deref()) {
                return false;
            }
            match (stat(&lock), read_file(&lock)) {
                (Some(st1), Ok(again)) if st1.ino == st.ino && utf8(&again) == text => {
                    if fs::remove_file(&lock).is_err() {
                        return false;
                    }
                }
                (Some(_), Ok(_)) => {}
                _ => return false,
            }
            continue;
        }
        let stale = env_int("WOC_REMOUNT_LOCK_STALE_MS", 120000) as f64;
        if wall_ms() - st.mtime_ms > stale {
            if fs::remove_file(&lock).is_err() {
                return false;
            }
            continue;
        }
        return false;
    }
    false
}

pub fn remount_release() {
    let lock = lock_path();
    let text = match read_file(&lock) {
        Ok(t) => utf8(&t),
        Err(_) => return,
    };
    let parts = split_ws(trim(&text));
    if parts[0] != std::process::id().to_string() {
        return;
    }
    if let Some(me) = proc_start_time(std::process::id()) {
        if parts.get(1).map(|p| all_digits(p) && *p != me).unwrap_or(false) {
            return;
        }
    }
    let _ = fs::remove_file(&lock);
}

pub fn in_use(file: &str) -> bool {
    stat(file).map(|st| runs(&st)).unwrap_or(false)
}

/* ---- inmem.js ---- */

pub struct InmemTarget {
    pub target: String,
    pub inputs: Vec<String>,
    /// (key, its place in /run, its copy on /var/opt)
    pub copies: Vec<(String, String, String)>,
    pub record: String,
    pub plan: String,
    pub env: String,
    pub run_plan: String,
    pub result: String,
}

pub fn inmem_target(name: &str) -> InmemTarget {
    let state = env("WOC_STATE_DIR", "/var/opt/waze-on-cluster");
    let run = env("WOC_PRELOAD_DIR", "/run/woc-preload");
    let aapd = name == "aapd";
    InmemTarget {
        target: if aapd { env("WOC_AAPD", "/usr/bin/aapd") } else { env("WOC_CARPLAY", "/usr/bin/carplay") },
        inputs: if aapd { vec![env("WOC_AAPD_CONF", "/etc/aapd.conf")] } else { vec![] },
        copies: if aapd { vec![("conf".into(), env("WOC_AAPD_RUN_CONF", "/run/aapd.conf"), join(&state, "inmem-aapd.conf"))] } else { vec![] },
        record: join(&state, &format!("inmem-{}.json", name)),
        plan: join(&state, &format!("inmem-{}.plan", name)),
        env: join(&run, &format!("{}.env", name)),
        run_plan: join(&run, &format!("{}.plan", name)),
        result: join(&run, &format!("{}.result", name)),
    }
}

/// readRecord: v 1, 2 or 3
pub fn inmem_read_record(name: &str) -> Option<Json> {
    let r = Json::parse(&utf8(&read_file(&inmem_target(name).record).ok()?))?;
    if !r.object_like() || !(r.get("v").num_is(1.0) || r.get("v").num_is(2.0) || r.get("v").num_is(3.0)) {
        return None;
    }
    Some(r)
}

pub fn inmem_describes(name: &str, rec: &Json) -> bool {
    let t = inmem_target(name);
    let st = match stat(&t.target) {
        Some(s) => s,
        None => return false,
    };
    let plan = match read_file(&t.plan) {
        Ok(p) => p,
        Err(_) => return false,
    };
    if !rec.truthy() || !rec.get("ino").num_is(st.ino as f64) || !rec.get("size").num_is(st.size as f64) || !rec.get("mtime").num_is(st.mtime_ms)
        || !rec.get("planSha256").str_is(&sha256_hex(&plan))
    {
        return false;
    }
    let ins: Vec<Json> = match rec.get("inputs") {
        j if !j.truthy() => vec![],
        Json::Arr(a) => a.clone(),
        _ => return false,
    };
    if ins.len() != t.inputs.len() {
        return false;
    }
    for (i, f) in t.inputs.iter().enumerate() {
        let now = match stat(f) {
            Some(s) => s,
            None => return false,
        };
        let x = &ins[i];
        if !x.truthy() || !x.get("file").str_is(f) || !x.get("ino").num_is(now.ino as f64) || !x.get("size").num_is(now.size as f64)
            || !x.get("mtime").num_is(now.mtime_ms)
        {
            return false;
        }
    }
    t.copies.iter().all(|(key, _, state)| match read_file(state) {
        Ok(b) => rec.get("copies").truthy() && rec.get("copies").get(key).str_is(&sha256_hex(&b)),
        Err(_) => false,
    })
}

/// current: the record while it describes the target and is enabled
pub fn inmem_current(name: &str) -> Option<Json> {
    inmem_read_record(name).filter(|r| r.get("enabled").is_true() && inmem_describes(name, r))
}

/// kind: "proven" or "unproven"
pub fn inmem_kind(name: &str) -> Option<&'static str> {
    inmem_current(name).map(|r| if r.get("proven").is_true() && !r.get("trial").is_true() { "proven" } else { "unproven" })
}

/// update: fields merged into the record, written whole
pub fn inmem_update(name: &str, fields: &[(&str, Json)]) -> Result<(), String> {
    let mut rec = inmem_read_record(name).ok_or_else(|| format!("no in-memory record for {}", name))?;
    for (k, v) in fields {
        rec.set(k, v.clone());
    }
    write_whole(&inmem_target(name).record, (rec.dump() + "\n").as_bytes(), 0o644, true).map_err(|e| e.message)
}

/// disable: enabled false and at, then fields; no record is nothing to do
pub fn inmem_disable(name: &str, fields: &[(&str, Json)]) -> Result<(), String> {
    if inmem_read_record(name).is_none() {
        return Ok(());
    }
    let mut all: Vec<(&str, Json)> = vec![("enabled", Json::Bool(false)), ("at", Json::Str(iso_now()))];
    for (k, v) in fields {
        if let Some(x) = all.iter_mut().find(|(key, _)| key == k) {
            x.1 = v.clone();
        } else {
            all.push((k, v.clone()));
        }
    }
    inmem_update(name, &all)
}

/// disarm: the next start runs stock; false when the env file stays
pub fn inmem_disarm(name: &str) -> bool {
    let t = inmem_target(name);
    let mut ok = true;
    for f in [&t.env, &t.run_plan] {
        if let Err(e) = fs::remove_file(f) {
            if e.raw_os_error() != Some(libc::ENOENT) {
                ok = false;
            }
        }
    }
    ok
}

/// armed: this boot's next start is armed with rec and this version's library
fn inmem_armed(name: &str, rec: &Json, lib: &str) -> bool {
    let t = inmem_target(name);
    let plan = match read_file(&t.run_plan) {
        Ok(p) => p,
        Err(_) => return false,
    };
    let envf = match read_file(&t.env) {
        Ok(e) if !e.is_empty() => utf8(&e),
        _ => return false,
    };
    let first = envf.split('\n').next().unwrap_or("");
    rec.get("planSha256").str_is(&sha256_hex(&plan))
        && first.split(|c: char| c == '=' || is_js_space(c)).any(|x| x == lib)
        && envf.split('\n').any(|l| l == format!("WOC_PATCH_ID={}", inmem_patch_id(rec)))
        && t.copies.iter().all(|(key, run, _)| match read_file(run) {
            Ok(b) => rec.get("copies").get(key).str_is(&sha256_hex(&b)),
            Err(_) => false,
        })
}

/// arm's result: armed, already armed, or why not
pub enum Arm {
    Armed,
    Already,
    Not(String),
}

/// unitProps: (LD_PRELOAD, User) the unit sets itself, None when systemctl
/// cannot be read
fn unit_props(systemctl: &str, unit: &str) -> Option<(String, Option<String>)> {
    let (code, out) = run_sync(systemctl, &["show", unit, "-p", "Environment", "-p", "User"], None, 10000, libc::SIGTERM, true)?;
    if code != Some(0) {
        return None;
    }
    let out = utf8(&out);
    let pre = regex::Regex::new(r"(?m)(?:^Environment=|\s)LD_PRELOAD=(\S+)").unwrap();
    let usr = regex::Regex::new(r"(?m)^User=(\S+)").unwrap();
    Some((pre.captures(&out).map(|c| c[1].to_string()).unwrap_or_default(), usr.captures(&out).map(|c| c[1].to_string())))
}

/// uidOf: the user's uid and gid in the passwd file, each as parseInt reads
/// it (None: NaN)
fn uid_of(passwd: &str, user: &str) -> Option<(Option<i64>, Option<i64>)> {
    for l in read_text(passwd).split('\n') {
        let f: Vec<&str> = l.split(':').collect();
        if f[0] == user && f.len() > 3 {
            return Some((parse_int_js(f[2]), parse_int_js(f[3])));
        }
    }
    None
}

/// an id fs.chownSync takes (Node 8: an unsigned 32-bit int), or its error
fn chown_id(v: Option<i64>, what: &str) -> Result<u32, String> {
    v.filter(|n| (0..=u32::MAX as i64).contains(n)).map(|n| n as u32).ok_or_else(|| format!("{} must be an unsigned int", what))
}

/// arm: the service's next starts this boot armed with the current record,
/// its plan, the result file and last the env file in the preload folder; a
/// failure disarms and is kept in the arm-error file. lib: the preload
/// library.
pub fn inmem_arm(name: &str, lib: &str, systemctl: &str, passwd: &str) -> Arm {
    let t = inmem_target(name);
    let unit = format!("{}.service", name);
    let rec = match inmem_current(name) {
        Some(r) => r,
        None => return Arm::Not(format!("no enabled in-memory patch for {} as it is", t.target)),
    };
    if inmem_armed(name, &rec, lib) {
        return Arm::Already;
    }
    let keep_result = matches!(read_file(&t.run_plan), Ok(p) if rec.get("planSha256").str_is(&sha256_hex(&p))) && read_file(&t.result).is_ok();
    let run_dir = env("WOC_PRELOAD_DIR", "/run/woc-preload");
    let r = (|| -> Result<(), String> {
        if !exists(lib) {
            return Err(format!("{} missing", lib));
        }
        let (pre, user) = unit_props(systemctl, &unit).ok_or_else(|| format!("cannot read {}'s environment", unit))?;
        if lib.chars().any(is_js_space) {
            return Err(format!("unusable preload path {}", lib));
        }
        let pre: Vec<&str> = pre.split(|c: char| c == ':' || is_js_space(c)).filter(|x| !x.is_empty() && *x != lib).collect();
        let pre = pre.join(" ");
        let (uid, gid) = user.and_then(|u| uid_of(passwd, &u)).ok_or_else(|| format!("no user for {}", unit))?;
        mkdir_one(&run_dir, 0o755).map_err(|e| e.message)?;
        let rd = fs::symlink_metadata(&run_dir).map_err(|e| sys_err(&e, "lstat", &run_dir, None).message)?;
        if !rd.is_dir() || std::os::unix::fs::MetadataExt::uid(&rd) != unsafe { libc::getuid() } {
            return Err(format!("{} is not our folder", run_dir));
        }
        chmod(&run_dir, 0o755).map_err(|e| sys_err(&e, "chmod", &run_dir, None).message)?;
        for (key, run, state) in &t.copies {
            let b = read_file(state).map_err(|e| sys_err(&e, "open", state, None).message)?;
            if !rec.get("copies").get(key).str_is(&sha256_hex(&b)) {
                return Err(format!("{} is not the copy the plan was made with", state));
            }
            if read_file(run).ok().as_deref() != Some(&b[..]) {
                write_whole(run, &b, 0o644, false).map_err(|e| e.message)?;
            }
        }
        if !keep_result {
            let plan = read_file(&t.plan).map_err(|e| sys_err(&e, "open", &t.plan, None).message)?;
            write_whole(&t.run_plan, &plan, 0o644, false).map_err(|e| e.message)?;
            let _ = fs::remove_file(&t.result);
            fs::OpenOptions::new().write(true).create_new(true).mode(0o644).open(&t.result).map_err(|e| sys_err(&e, "open", &t.result, None).message)?;
            chmod(&t.result, 0o644).map_err(|e| sys_err(&e, "chmod", &t.result, None).message)?;
            if unsafe { libc::getuid() } == 0 {
                let (uid, gid) = (chown_id(uid, "uid")?, chown_id(gid, "gid")?);
                std::os::unix::fs::chown(&t.result, Some(uid), Some(gid)).map_err(|e| sys_err(&e, "chown", &t.result, None).message)?;
            }
        }
        let text = format!("LD_PRELOAD={}{}\nWOC_PATCH_PLAN={}\nWOC_PATCH_RESULT={}\nWOC_PATCH_ID={}\n", if pre.is_empty() { String::new() } else { pre + " " }, lib,
            t.run_plan, t.result, inmem_patch_id(&rec));
        write_whole(&t.env, text.as_bytes(), 0o644, false).map_err(|e| e.message)?;
        let _ = fs::remove_file(join(&env("WOC_STATE_DIR", "/var/opt/waze-on-cluster"), &format!("inmem-{}.armerror", name)));
        Ok(())
    })();
    match r {
        Ok(()) => Arm::Armed,
        Err(why) => {
            inmem_disarm(name);
            let state = env("WOC_STATE_DIR", "/var/opt/waze-on-cluster");
            if mkdir_one(&state, 0o755).is_ok() {
                let _ = write_whole(&join(&state, &format!("inmem-{}.armerror", name)), format!("{}\n", why).as_bytes(), 0o644, true);
            }
            Arm::Not(why)
        }
    }
}

pub fn inmem_result(name: &str) -> Option<Json> {
    let r = Json::parse(&utf8(&read_file(&inmem_target(name).result).ok()?))?;
    if r.truthy() && r.get("v").num_is(1.0) { Some(r) } else { None }
}

pub fn inmem_patch_id(rec: &Json) -> String {
    let mut keys: Vec<&String> = Vec::new();
    let c = rec.get("copies");
    if let Json::Obj(o) = c {
        for (k, v) in o {
            if !v.is_undef() {
                keys.push(k);
            }
        }
    }
    keys.sort();
    let mut s = rec.get("planSha256").js_string();
    for k in keys {
        s.push_str(&format!(" {}={}", k, c.get(k).js_string()));
    }
    sha256_hex(s.as_bytes())
}

/// WOC_PATCH_ID the process was started with
pub fn inmem_running_id(pid: i64) -> Option<String> {
    let env = read_file(&format!("{}/{}/environ", proc_dir(), pid)).ok()?;
    let key = b"WOC_PATCH_ID=";
    let mut at = 0;
    while let Some(pos) = env[at..].windows(key.len()).position(|w| w == key) {
        let p = at + pos;
        if p == 0 || env[p - 1] == 0 {
            let v = p + key.len();
            if v + 64 <= env.len() && env[v..v + 64].iter().all(|c| matches!(c, b'0'..=b'9' | b'a'..=b'f')) && (v + 64 == env.len() || env[v + 64] == 0) {
                return Some(String::from_utf8_lossy(&env[v..v + 64]).into_owned());
            }
        }
        at = p + 1;
    }
    None
}

/// parseInt(s, 16)
fn parse_hex(s: &str) -> Option<u64> {
    let t = s.trim_start_matches(is_js_space);
    let t = t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")).unwrap_or(t);
    let h: String = t.chars().take_while(|c| c.is_ascii_hexdigit()).collect();
    if h.is_empty() {
        return None;
    }
    u64::from_str_radix(&h[..h.len().min(16)], 16).ok()
}

/// Buffer.from(s, 'hex')
fn from_hex(s: &str) -> Vec<u8> {
    let b = s.as_bytes();
    let mut out = Vec::new();
    let mut i = 0;
    while i + 1 < b.len() {
        if !b[i].is_ascii_hexdigit() || !b[i + 1].is_ascii_hexdigit() {
            break;
        }
        out.push(u8::from_str_radix(&s[i..i + 2], 16).unwrap());
        i += 2;
    }
    out
}

struct Edit {
    va: Option<u64>,
    stock: Vec<u8>,
    patched: Vec<u8>,
}

fn plan_edits(text: &str) -> Option<Vec<Edit>> {
    let mut lines: Vec<&str> = text.split('\n').collect();
    if lines.pop() != Some("") || lines.first() != Some(&"wocplan 1") {
        return None;
    }
    let (mut ended, mut id, mut edits) = (false, false, Vec::new());
    for l in &lines[1..] {
        let f: Vec<&str> = l.split(' ').collect();
        if ended {
            return None;
        }
        match (f[0], f.len()) {
            ("build-id", 2) => id = !f[1].is_empty(),
            ("edit", 5) => edits.push(Edit { va: parse_hex(f[2]), stock: from_hex(f[3]), patched: from_hex(f[4]) }),
            ("redirect", 3) if f[1].starts_with('/') && f[2].starts_with('/') => {}
            ("end", 2) => {
                if js_number_of(f[1]) != edits.len() as f64 {
                    return None;
                }
                ended = true;
            }
            _ => return None,
        }
    }
    if ended && id && !edits.is_empty() { Some(edits) } else { None }
}

/// memState: "patched", "stock", "mixed", or None when it cannot be read
pub fn inmem_mem_state(name: &str, pid: i64) -> Option<&'static str> {
    let t = inmem_target(name);
    let edits = plan_edits(&read_file(&t.plan).map(|b| utf8(&b)).unwrap_or_default())?;
    if pid <= 0 {
        return None;
    }
    let proc = format!("{}/{}", proc_dir(), pid);
    let exe = format!("{}/exe", proc);
    let exe_name = fs::read_link(&exe).ok().map(|p| basename(&p.to_string_lossy()).to_string()).unwrap_or_default();
    let mut files = vec![];
    if exe_name.starts_with(basename(&t.target)) {
        files.push(exe.clone());
    }
    for sfx in ["", ".woc-running", ".woc-running.1", ".woc-running.2"] {
        files.push(format!("{}{}", t.target, sfx));
    }
    let inodes: Vec<u64> = files.iter().filter_map(|f| stat(f)).map(|s| s.ino).collect();
    let maps = utf8(&read_file(&format!("{}/maps", proc)).ok()?);
    if maps.is_empty() {
        return None;
    }
    let mut base = None;
    for l in maps.split('\n') {
        let f = split_ws(l);
        if f.len() < 6 || parse_hex(&f[2]) != Some(0) {
            continue;
        }
        let ino = js_number_of(&f[4]);
        if ino.is_nan() || !inodes.contains(&(ino as u64)) {
            continue;
        }
        if let Some(b) = parse_hex(f[0].split('-').next().unwrap_or("")) {
            base = Some(b);
            break;
        }
    }
    let base = base?;
    let mem = fs::File::open(format!("{}/mem", proc)).ok()?;
    let (mut patched, mut stock, mut other, mut changed) = (0, 0, 0, 0);
    for e in &edits {
        let at = base.checked_add(e.va?)?;
        /* a short read leaves the rest zeros, as a short readSync does */
        let mut b = vec![0u8; e.stock.len()];
        read_full_at(&mem, &mut b, at).ok()?;
        if e.stock == e.patched {
            if b != e.stock {
                other += 1;
            }
            continue;
        }
        changed += 1;
        if b == e.patched {
            patched += 1;
        } else if b == e.stock {
            stock += 1;
        } else {
            other += 1;
        }
    }
    Some(if other > 0 { "mixed" } else if patched == changed { "patched" } else if stock == changed { "stock" } else { "mixed" })
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn process_exists_only_for_a_pid_a_process_can_have() {
        assert!(process_exists(std::process::id() as i64));
        for pid in [0, -1, -(1 << 40), i32::MAX as i64 + 1, 1 << 32, (1 << 32) + std::process::id() as i64, 1 << 40, i64::MAX, i64::MIN] {
            assert!(!process_exists(pid), "{}", pid);
        }
    }
}
