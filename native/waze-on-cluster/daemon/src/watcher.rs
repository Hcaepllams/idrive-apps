// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
//! woc-recovery — boot recovery's watcher (waze-on-cluster-recovery.service,
//! PATCH.md "Boot recovery"): it follows carplay, and aapd where the unit has
//! it, for the rest of the boot, records each crash the moment it is seen and
//! a healthy start once the service has run HEALTHY_MS, records a patch on
//! trial proven after such a run, restores at the crash threshold where
//! recmgr loaded the service's entry and starts the service again. It is
//! recovery.js's watcher (its Recovery and watch), rule for rule, on the
//! same files and locks as the boot steps and patchd, which share them.
//!
//! Each service's boot decision, made as the watcher starts (Recovery
//! startBoot with its plan still to make before it and the cluster coding's
//! check after), and a restore of a patch written to a file run as the
//! vetted JavaScript, `node recovery.js watcher-start <service>...` and
//! `node recovery.js restore <service> <fails> <why>`; a patch in memory is
//! turned off here. WOC_NODE and WOC_RECOVERY_JS name the two for tests.
//!
//! It never stops, kills, restarts or reboots anything; the only start is
//! `systemctl start` of the service after a crash or a SIGKILL patchd did not
//! send. A stop waits for a restore in progress, so / is not left writable.

use std::fs;
use std::io::Write;
use std::os::unix::fs::OpenOptionsExt;

use crate::evloop::{ExecOpts, ExecResult, Lp};
use crate::files::*;
use crate::json::Json;
use crate::sys::*;

/* recovery.js's constants */
const THRESHOLD_PROVEN: f64 = 5.0;
const THRESHOLD_UNPROVEN: f64 = 3.0;
const CRASH_THRESHOLD_PROVEN: f64 = 2.0;
const CRASH_THRESHOLD_UNPROVEN: f64 = 1.0;
const LOOK_MS: f64 = 60000.0;
const PROBE_MS: f64 = 5000.0;
const ALIVE_PROBE_MS: f64 = 60000.0;
const PROVE_RETRY_MS: f64 = 60000.0;
const START_DELAYS_MS: [f64; 3] = [5000.0, 15000.0, 60000.0];
const AA_START_DELAYS_MS: [f64; 5] = [2000.0, 5000.0, 15000.0, 30000.0, 60000.0];
const AA_RELAYS_MS: f64 = 10000.0;
const LOG_MAX: usize = 16;
const LOG_LINE: usize = 240;

pub(crate) fn threshold(kind: &str) -> f64 {
    if kind == "unproven" { THRESHOLD_UNPROVEN } else { THRESHOLD_PROVEN }
}
fn crash_threshold(kind: &str) -> f64 {
    if kind == "unproven" { CRASH_THRESHOLD_UNPROVEN } else { CRASH_THRESHOLD_PROVEN }
}

pub(crate) fn log(line: &str) {
    let s = format!("[{}] recovery: {}\n", iso_now(), line);
    let mut o = std::io::stdout();
    let _ = o.write_all(s.as_bytes());
    let _ = o.flush();
}

pub(crate) fn num(v: f64) -> String {
    crate::json::js_number(v)
}

#[derive(Clone)]
pub struct Cfg {
    pub(crate) healthy_ms: f64,
    pub(crate) tick_ms: f64,
    pub(crate) step_ms: f64,
    pub(crate) lock_wait_ms: f64,
    pub(crate) systemctl: String,
    pub(crate) proc: String,
    pub(crate) node: String,
    pub(crate) recovery_js: String,
    pub(crate) aa_relays: String,
    pub(crate) passwd: String,
    pub(crate) group: String,
}

/* ---- what is watched (recovery.js targets) ---- */

#[derive(Clone)]
pub(crate) struct Target {
    pub(crate) name: String,
    pub(crate) unit: String,
    pub(crate) target: String,
    pub(crate) state: String,
    pub(crate) state_lock: String,
    pub(crate) mark: String,
    pub(crate) pending: String,
    pub(crate) killed: String,
    pub(crate) backups: Vec<String>,
    pub(crate) aapd: bool,
    /* aapd: restored at its first crash, started after every end, its
     * input relays freed before each start */
    pub(crate) own_crash_threshold: f64,
    pub(crate) restart_on_exit: bool,
    pub(crate) input_relays: bool,
}

impl Target {
    fn start_delays(&self) -> Option<&'static [f64]> {
        if self.aapd { Some(&AA_START_DELAYS_MS) } else { None }
    }
}

#[derive(Clone, Default, Debug)]
struct Info {
    run: String,
    state: String,
    result: String,
    code: String,
    status: String,
    pid: i64,
    started: bool,
}

pub(crate) fn make_target(name: &str) -> Target {
    let state = env("WOC_RECOVERY_STATE", &join(&env("WOC_STATE_DIR", "/var/opt/waze-on-cluster"), "boot-recovery.json"));
    let sock = env("WOC_PATCH_SOCK", "/dev/shm/waze-on-cluster/patch.sock");
    let (dir, shm) = (dirname(&state), dirname(&sock));
    if name == "aapd" {
        let target = env("WOC_AAPD", "/usr/bin/aapd");
        let conf = env("WOC_AAPD_CONF", "/etc/aapd.conf");
        Target {
            name: name.into(),
            unit: "aapd.service".into(),
            backups: vec![format!("{}.woc-orig", target), format!("{}.woc-orig", conf)],
            target,
            state: join(&dir, "aa-boot-recovery.json"),
            state_lock: join(&shm, "aa-boot-recovery.json.lock"),
            mark: join(&dir, "shutdown-aapd"),
            pending: join(&shm, "aa-pending"),
            killed: join(&shm, "aapd-killed"),
            aapd: true,
            own_crash_threshold: 1.0,
            restart_on_exit: true,
            input_relays: true,
        }
    } else {
        let target = env("WOC_CARPLAY", "/usr/bin/carplay");
        Target {
            name: name.into(),
            unit: "carplay.service".into(),
            backups: vec![format!("{}.woc-orig", target)],
            target,
            state_lock: join(&shm, &format!("{}.lock", basename(&state))),
            state,
            mark: join(&dir, "shutdown"),
            pending: join(&shm, "activation-pending"),
            killed: join(&shm, "carplay-killed"),
            aapd: false,
            own_crash_threshold: 0.0,
            restart_on_exit: false,
            input_relays: false,
        }
    }
}

/// a SIGKILL that is no crash: carplay's drop-in makes it a success; aapd's
/// run ends failed with Result=signal
fn killed_run(t: &Target, i: &Info) -> bool {
    let sig9 = i.code == "2" && i.status == "9";
    if t.aapd {
        (i.state == "failed" || i.state == "inactive") && i.result == "signal" && sig9
    } else {
        i.state == "inactive" && i.result == "success" && sig9
    }
}

/// diskPatchKind
fn disk_patch_kind(t: &Target) -> &'static str {
    if !t.backups.iter().any(|b| exists(b)) {
        return "none";
    }
    match patch_record(&t.target) {
        None => "unknown",
        Some(r) if !r.get("patched").truthy() => "original",
        Some(r) if r.get("proven").truthy() => "proven",
        Some(_) => "unproven",
    }
}

fn patch_kind(t: &Target) -> &'static str {
    inmem_kind(&t.name).unwrap_or_else(|| disk_patch_kind(t))
}

/// whether there is a shutdown mark of boot id, as markOf reads it
fn mark_of(t: &Target, id: &str) -> bool {
    let text = read_text(&t.mark);
    let sp = match text.find(' ') {
        Some(p) if p > 0 => p,
        _ => return false,
    };
    let first = &text[..sp];
    if first.chars().any(is_js_space) {
        return false;
    }
    let rest = &text[sp + 1..];
    let mut i = match ["running", "failed", "stopped"].iter().find(|w| rest.starts_with(*w)) {
        Some(w) => w.len(),
        None => return false,
    };
    for opt in [" crash", " ran"] {
        if rest[i..].starts_with(opt) {
            i += opt.len();
        }
    }
    if rest[i..].starts_with(" up ") && rest[i + 4..].starts_with(|c: char| c.is_ascii_digit()) {
        i += 4;
        while rest[i..].starts_with(|c: char| c.is_ascii_digit()) {
            i += 1;
        }
    }
    rest[i..].chars().all(is_js_space) && first == id
}

/* ---- systemd (recovery.js probeTarget, realSystemState, startTarget) ---- */

fn show_prop(text: &str, k: &str) -> String {
    let pre = format!("{}=", k);
    text.split('\n').find_map(|l| l.strip_prefix(pre.as_str())).map(|v| trim(v).to_string()).unwrap_or_default()
}

fn parse_show(text: &str) -> Info {
    let start = show_prop(text, "ExecMainStartTimestampMonotonic");
    let mut run = show_prop(text, "InvocationID");
    if run.is_empty() && !start.is_empty() && start != "0" {
        run = format!("t{}", start);
    }
    Info {
        run,
        pid: parse_int_js(&show_prop(text, "MainPID")).unwrap_or(0),
        state: show_prop(text, "ActiveState"),
        result: show_prop(text, "Result"),
        code: show_prop(text, "ExecMainCode"),
        status: show_prop(text, "ExecMainStatus"),
        started: !start.is_empty() && start != "0",
    }
}

const SHOW_PROPS: [&str; 14] = ["-p", "InvocationID", "-p", "ExecMainStartTimestampMonotonic", "-p", "MainPID", "-p", "ActiveState", "-p", "Result", "-p",
    "ExecMainCode", "-p", "ExecMainStatus"];

fn exec_file(lp: &mut Lp<W>, file: &str, args: Vec<String>, timeout: f64, cb: impl FnOnce(&mut W, &mut Lp<W>, ExecResult) + 'static) {
    let o = ExecOpts { timeout_ms: timeout, ..Default::default() };
    lp.exec(file, &args, o, cb);
}

fn probe_targets(w: &W, lp: &mut Lp<W>, units: Vec<String>, cb: impl FnOnce(&mut W, &mut Lp<W>, Vec<Info>) + 'static) {
    let n = units.len();
    let mut args = vec!["show".to_string()];
    args.extend(units);
    args.extend(SHOW_PROPS.iter().map(|s| s.to_string()));
    exec_file(lp, &w.cfg.systemctl.clone(), args, w.cfg.step_ms, move |w, lp, r| {
        let text = utf8(&r.out);
        if n == 1 {
            return cb(w, lp, vec![parse_show(&text)]);
        }
        /* blocks separated by a blank line, in the units' order */
        let all = trim(&text).to_string();
        let mut blocks: Vec<String> = Vec::new();
        let mut cur = String::new();
        let mut blank = false;
        for l in all.split('\n') {
            if l.is_empty() {
                blank = true;
                continue;
            }
            if blank {
                blocks.push(std::mem::take(&mut cur));
                blank = false;
            }
            if !cur.is_empty() {
                cur.push('\n');
            }
            cur.push_str(l);
        }
        blocks.push(cur);
        cb(w, lp, (0..n).map(|k| parse_show(blocks.get(k).map(|s| s.as_str()).unwrap_or(""))).collect());
    });
}

fn system_state(w: &W, lp: &mut Lp<W>, cb: impl FnOnce(&mut W, &mut Lp<W>, String) + 'static) {
    let args: Vec<String> = ["show", "shutdown.target", "var-opt-ro.service", "-p", "ActiveState", "-p", "Job"].iter().map(|s| s.to_string()).collect();
    exec_file(lp, &w.cfg.systemctl.clone(), args, w.cfg.step_ms, move |w, lp, r| {
        let stopping = utf8(&r.out).split('\n').any(|l| {
            (l.len() > 4 && l.starts_with("Job=") && l[4..].starts_with(|c: char| c.is_ascii_digit())) || l == "ActiveState=active" || l == "ActiveState=activating"
        });
        if stopping {
            return cb(w, lp, "stopping".into());
        }
        let sc = w.cfg.systemctl.clone();
        exec_file(lp, &sc, vec!["is-system-running".into()], w.cfg.step_ms, move |w, lp, r2| cb(w, lp, trim(&utf8(&r2.out)).to_string()));
    });
}

/* ---- aapd's input relays (recovery.js freeInputRelays, serviceIds) ---- */

struct Ids {
    user: String,
    group: String,
    uid: u32,
    gid: u32,
}

fn service_ids(show: &str, passwd: &str, group: &str) -> Result<Ids, String> {
    let entry = |text: &str, name: &str| -> Vec<String> {
        text.split('\n').find(|l| l.split(':').next() == Some(name)).map(|l| l.split(':').map(|s| s.to_string()).collect()).unwrap_or_default()
    };
    let user = show_prop(show, "User");
    let gname = show_prop(show, "Group");
    if user.is_empty() {
        return Err("no User=".into());
    }
    let pw = entry(passwd, &user);
    let (uid, mut gid) = match (pw.get(2).and_then(|s| digits_to_i64(s)), pw.get(3).and_then(|s| digits_to_i64(s))) {
        (Some(u), Some(g)) if pw.len() >= 4 && u <= u32::MAX as i64 && g <= u32::MAX as i64 => (u as u32, g as u32),
        _ => return Err(format!("no user {}", user)),
    };
    if !gname.is_empty() {
        let gr = entry(group, &gname);
        match gr.get(2).and_then(|s| digits_to_i64(s)) {
            Some(g) if g <= u32::MAX as i64 => gid = g as u32,
            _ => return Err(format!("no group {}", gname)),
        }
    }
    Ok(Ids { group: if gname.is_empty() { gid.to_string() } else { gname }, user, uid, gid })
}

fn free_input_relays(w: &W, lp: &mut Lp<W>, unit: String, cb: impl FnOnce(&mut W, &mut Lp<W>, Result<String, String>) + 'static) {
    let args: Vec<String> = vec!["show".into(), unit.clone(), "-p".into(), "User".into(), "-p".into(), "Group".into()];
    let sc = w.cfg.systemctl.clone();
    exec_file(lp, &sc, args.clone(), w.cfg.step_ms, move |w, lp, r| {
        let id = match service_ids(&utf8(&r.out), &read_text(&w.cfg.passwd), &read_text(&w.cfg.group)) {
            Ok(id) => id,
            Err(e) => {
                let m = if r.failed() { r.message(&w.cfg.systemctl, &args) } else { String::new() };
                let first = m.split('\n').next().unwrap_or("").to_string();
                return cb(w, lp, Err(format!("{}: {}{}", unit, e, if m.is_empty() { String::new() } else { format!(" ({})", first) })));
            }
        };
        let helper = w.cfg.aa_relays.clone();
        if !exists(&helper) {
            return cb(w, lp, Err(format!("{} is missing", helper)));
        }
        let as_ = format!(" (as {}:{})", id.user, id.group);
        let o = ExecOpts { timeout_ms: AA_RELAYS_MS, kill_signal: libc::SIGKILL, as_user: Some((id.uid, id.gid)), ..Default::default() };
        lp.exec(&helper, &[], o, move |w, lp, r2| {
            let out = utf8(&r2.out);
            let said: Vec<&str> = out
                .split('\n')
                .filter(|l| {
                    let b = l.as_bytes();
                    l.starts_with("relay") && b.len() > 5 && (b[5] == b' ' || b[5] == b':' || (b[5] == b's' && b.len() > 6 && (b[6] == b' ' || b[6] == b':')))
                })
                .collect();
            let said = if said.is_empty() { "nothing".to_string() } else { said.join("; ") };
            if !r2.failed() {
                return cb(w, lp, Ok(format!("{}{}", said, as_)));
            }
            let why = if r2.killed {
                format!("no answer within {} s", (AA_RELAYS_MS / 1000.0) as i64)
            } else if let Some(e) = &r2.spawn_err {
                e.message.clone()
            } else if let Some(c) = r2.code {
                format!("status {}", c)
            } else if let Some(s) = r2.signal {
                format!("ended by {}", signal_name(s))
            } else {
                "failed".into()
            };
            cb(w, lp, Err(format!("{}: {}{}", why, said, as_)));
        });
    });
}

fn signal_name(s: i32) -> &'static str {
    match s {
        libc::SIGTERM => "SIGTERM",
        libc::SIGKILL => "SIGKILL",
        libc::SIGINT => "SIGINT",
        libc::SIGHUP => "SIGHUP",
        libc::SIGABRT => "SIGABRT",
        libc::SIGSEGV => "SIGSEGV",
        libc::SIGPIPE => "SIGPIPE",
        libc::SIGQUIT => "SIGQUIT",
        _ => "SIGNAL",
    }
}

/* ---- the counter's file (Recovery _load, _save, the state lock) ---- */

pub(crate) struct State {
    pub(crate) fails: f64,
    pub(crate) unknown: f64,
    pub(crate) arm: Json,
    pub(crate) prev: Json,
    pub(crate) starts: Json,
    pub(crate) ended: Json,
    pub(crate) log: Vec<String>,
    pub(crate) read: bool,
}

/// Number(j) || 0
fn num_or0(j: &Json) -> f64 {
    let n = j.to_number();
    if n.is_nan() { 0.0 } else { n }
}

/// normArm: the arm as every release since 0.7.6 writes it
pub(crate) fn norm_arm(a: &Json) -> Json {
    if !a.object_like() {
        return Json::Null;
    }
    let mut r = Json::obj();
    r.set("boot", a.get("boot").clone());
    r.set("at", if a.get("at").truthy() { a.get("at").clone() } else { Json::Num(0.0) });
    r.set("patch", if a.get("patch").truthy() { a.get("patch").clone() } else { Json::str("unknown") });
    r.set("crashes", Json::Num(num_or0(a.get("crashes"))));
    r.set("ran", Json::Bool(a.get("ran").truthy()));
    r.set("confirmed", Json::Bool(a.get("confirmed").truthy() || a.get("state").str_is("confirmed")));
    r.set("crashKey", if a.get("crashKey").num().is_some() { a.get("crashKey").clone() } else { Json::Null });
    r.set("clean", Json::Bool(a.get("clean").truthy() || a.get("state").str_is("clean")));
    r.set("own", Json::Bool(a.get("own").truthy()));
    r.set("inmem", Json::Bool(a.get("inmem").truthy()));
    r
}

pub(crate) fn new_arm(id: &str, patch: &str, at: f64) -> Json {
    let mut a = Json::obj();
    a.set("boot", Json::str(id));
    a.set("at", Json::Num(at));
    a.set("patch", Json::str(patch));
    a.set("crashes", Json::Num(0.0));
    a.set("ran", Json::Bool(false));
    a.set("confirmed", Json::Bool(false));
    a.set("clean", Json::Bool(false));
    a
}

fn log_of(st: &Json) -> Vec<String> {
    let mut out: Vec<String> = match st.get("log") {
        Json::Arr(a) => a.iter().filter_map(|l| l.as_str().map(|s| s.to_string())).collect(),
        _ => vec![],
    };
    if out.len() > LOG_MAX {
        out.drain(..out.len() - LOG_MAX);
    }
    out
}

pub(crate) fn note(st: &mut State, boot: &str, what: &str) {
    let up = parse_int_js(&read_text("/proc/uptime"));
    let id = if boot.is_empty() { "?" } else { boot };
    let line = format!("{} boot {}{}: {}", iso_now(), slice_units(id, 8), up.filter(|u| *u >= 0).map(|u| format!(" up {} s", u)).unwrap_or_default(), what);
    st.log.push(slice_units(&line, LOG_LINE));
    if st.log.len() > LOG_MAX {
        let n = st.log.len() - LOG_MAX;
        st.log.drain(..n);
    }
}

type Then = Box<dyn FnOnce(&mut W, &mut Lp<W>)>;

pub struct Rec {
    t: Target,
    pub(crate) boot_id: String,
    watching: bool,
    restoring: bool,
    busy: bool,
    state_locked: bool,
    save_error: String,
    restored: Vec<Then>,
    pid: i64,
    down_probes: i32,
    crashes: f64,
    starts: i64,
    run: String,
    ended: String,
    last_probe: f64,
    looked_at: f64,
    prove_at: f64,
    active_since: Option<f64>,
    settled: Option<String>,
    trial_run: Option<String>,
    start_at: Option<f64>,
    relays_for: Option<f64>,
    pending_run: Option<String>,
}

impl Rec {
    pub(crate) fn new(t: Target) -> Rec {
        Rec {
            t,
            boot_id: boot_id(),
            watching: false,
            restoring: false,
            busy: false,
            state_locked: false,
            save_error: String::new(),
            restored: Vec::new(),
            pid: 0,
            down_probes: 0,
            crashes: 0.0,
            starts: 0,
            run: String::new(),
            ended: String::new(),
            last_probe: f64::NEG_INFINITY,
            looked_at: f64::NEG_INFINITY,
            prove_at: f64::NEG_INFINITY,
            active_since: None,
            settled: None,
            trial_run: None,
            start_at: None,
            relays_for: None,
            pending_run: None,
        }
    }

    /// the state lock: one read-modify-write per turn of the loop; a lock
    /// whose holder is gone is taken over, one held past LOCK_WAIT_MS too
    fn state_lock(&mut self, lock_wait_ms: f64) {
        if self.state_locked {
            return;
        }
        let lock = self.t.state_lock.clone();
        let me = std::process::id().to_string();
        let mut deadline = mono_ms() + lock_wait_ms;
        let mut blank_seen: Option<(u64, f64)> = None;
        loop {
            match fs::OpenOptions::new().write(true).create_new(true).mode(0o644).open(&lock) {
                Ok(mut f) => {
                    if f.write_all(me.as_bytes()).is_err() {
                        drop(f);
                        let _ = fs::remove_file(&lock);
                        return;
                    }
                    break;
                }
                Err(e) if e.raw_os_error() == Some(libc::ENOENT) => {
                    let dir = dirname(&lock);
                    match mkdir_one(&dir, 0o755) {
                        Ok(()) => {
                            let _ = chmod(&dir, 0o755);
                        }
                        Err(_) => return,
                    }
                    continue;
                }
                Err(e) if e.raw_os_error() == Some(libc::EEXIST) => {}
                Err(_) => return,
            }
            let holder = parse_int_js(&read_text(&lock)).filter(|h| *h > 0);
            let st0 = match stat(&lock) {
                Some(s) => s,
                None => continue,
            };
            let now = mono_ms();
            let blank = holder.is_none();
            if blank {
                if blank_seen.map(|b| b.0) != Some(st0.ino) {
                    blank_seen = Some((st0.ino, now));
                }
            } else {
                blank_seen = None;
            }
            let blank_stale = blank && (now - blank_seen.map(|b| b.1).unwrap_or(now) > 1000.0 || wall_ms() - st0.mtime_ms > 1000.0);
            let alive = holder.map(process_exists).unwrap_or(false);
            let stale = holder == Some(std::process::id() as i64) || blank_stale || (!blank && !alive);
            let late = now >= deadline;
            if stale || late {
                if late && !stale {
                    log(&format!("{} held by {} for {} ms: taken over", basename(&lock), holder.unwrap_or(0), lock_wait_ms as i64));
                }
                match fs::metadata(&lock).map(|m| stat_of(&m)) {
                    Ok(st1) => {
                        let cur = parse_int_js(&read_text(&lock)).filter(|h| *h > 0);
                        if st1.ino == st0.ino && st1.mtime_ms == st0.mtime_ms && (if blank { cur.is_none() } else { cur == holder }) {
                            if let Err(e) = fs::remove_file(&lock) {
                                if e.raw_os_error() != Some(libc::ENOENT) {
                                    return;
                                }
                            }
                        }
                    }
                    Err(e) => {
                        if e.raw_os_error() != Some(libc::ENOENT) {
                            return;
                        }
                    }
                }
                if late {
                    deadline = mono_ms() + lock_wait_ms;
                }
                blank_seen = None;
                continue;
            }
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        self.state_locked = true;
    }

    pub(crate) fn state_unlock(&mut self) {
        if !self.state_locked {
            return;
        }
        self.state_locked = false;
        if read_text(&self.t.state_lock) == std::process::id().to_string() {
            let _ = fs::remove_file(&self.t.state_lock);
        }
    }

    pub(crate) fn load(&mut self, cfg: &Cfg) -> State {
        self.state_lock(cfg.lock_wait_ms);
        let empty = |read| State { fails: 0.0, unknown: 0.0, arm: Json::Null, prev: Json::Null, starts: Json::Null, ended: Json::Null, log: vec![], read };
        let text = match read_file(&self.t.state) {
            Ok(b) => utf8(&b),
            Err(e) => return empty(e.raw_os_error() == Some(libc::ENOENT)),
        };
        let j = match Json::parse(&text) {
            Some(j) if j.object_like() => j,
            _ => return empty(false),
        };
        let legacy = !j.has("unknown");
        State {
            fails: if legacy { 0.0 } else { num_or0(j.get("fails")) },
            unknown: if legacy { 0.0 } else { num_or0(j.get("unknown")) },
            arm: norm_arm(j.get("arm")),
            prev: norm_arm(j.get("prev")),
            starts: if j.get("starts").truthy() { j.get("starts").clone() } else { Json::Null },
            ended: if j.get("ended").truthy() { j.get("ended").clone() } else { Json::Null },
            log: log_of(&j),
            read: true,
        }
    }

    /// atomically, fsynced; false when it cannot be written
    pub(crate) fn save(&mut self, cfg: &Cfg, st: &mut State) -> bool {
        self.state_lock(cfg.lock_wait_ms);
        let path = self.t.state.clone();
        let dir = dirname(&path);
        let tmp = format!("{}.tmp.{}", path, std::process::id());
        let mut logv = st.log.clone();
        if logv.len() > LOG_MAX {
            logv.drain(..logv.len() - LOG_MAX);
        }
        let write = |entries: &[String]| -> Result<(), Err> {
            mkdir_one(&dir, 0o755)?;
            let mut o = Json::obj();
            o.set("fails", Json::Num(st.fails));
            o.set("unknown", Json::Num(st.unknown));
            for (k, v) in [("arm", &st.arm), ("prev", &st.prev), ("starts", &st.starts), ("ended", &st.ended)] {
                o.set(k, if v.truthy() { v.clone() } else { Json::Null });
            }
            o.set("log", Json::Arr(entries.iter().map(|s| Json::str(s)).collect()));
            let data = o.dump() + "\n";
            let mut f = fs::OpenOptions::new().write(true).create(true).truncate(true).mode(0o644).open(&tmp).map_err(|e| sys_err(&e, "open", &tmp, None))?;
            f.write_all(data.as_bytes()).map_err(|e| sys_err(&e, "write", &tmp, None))?;
            f.sync_all().map_err(|e| sys_err(&e, "fsync", &tmp, None))?;
            drop(f);
            fs::rename(&tmp, &path).map_err(|e| sys_err(&e, "rename", &tmp, Some(&path)))
        };
        if let Err(e) = write(&logv) {
            let fin = if logv.is_empty() {
                Some(e.clone())
            } else {
                let _ = fs::remove_file(&tmp);
                write(&[]).err()
            };
            if let Some(fin) = fin {
                let _ = fs::remove_file(&tmp);
                log(&format!("could not persist state: {}", fin.message));
                self.save_error = fin.code;
                return false;
            }
            st.log.clear();
            log(&format!("state saved without its log ({})", e.message));
        }
        if let Err(e) = fsync_path(&dir) {
            log(&format!("could not sync {}: {}", dir, sys_err(&e, "open", &dir, None).message));
        }
        true
    }

    pub(crate) fn armed(&self, st: &State) -> bool {
        st.arm.truthy() && st.arm.get("boot").str_is(&self.boot_id)
    }
    fn this_boot(&self, rec: &Json) -> bool {
        rec.truthy() && rec.get("boot").str_is(&self.boot_id)
    }

    pub(crate) fn clear(&mut self, cfg: &Cfg, what: &str) {
        let mut st = self.load(cfg);
        if !what.is_empty() {
            note(&mut st, &self.boot_id.clone(), what);
        }
        st.fails = 0.0;
        st.unknown = 0.0;
        st.arm = Json::Null;
        self.crashes = 0.0;
        self.save(cfg, &mut st);
    }

    fn probe_interval(&self) -> f64 {
        if self.pid != 0 {
            return ALIVE_PROBE_MS;
        }
        ALIVE_PROBE_MS.min(PROBE_MS * 2f64.powi((self.down_probes - 3).max(0)))
    }
    fn alive_now(&self, cfg: &Cfg) -> bool {
        exists(&join(&cfg.proc, &self.pid.to_string()))
    }
    fn needs_probe(&self, cfg: &Cfg, now: f64) -> bool {
        if self.busy || self.restoring {
            return false;
        }
        if matches!(self.start_at, Some(s) if now >= s) {
            return false;
        }
        let fresh = now - self.last_probe < self.probe_interval();
        !(fresh && (self.pid == 0 || self.alive_now(cfg)))
    }

    fn handled(&mut self, cfg: &Cfg, run: &str) -> bool {
        let e = self.load(cfg).ended;
        run == self.ended || (self.this_boot(&e) && e.get("run").str_is(run))
    }
    fn mark_handled(&mut self, cfg: &Cfg, run: &str) {
        self.ended = run.to_string();
        let mut st = self.load(cfg);
        let mut e = Json::obj();
        e.set("boot", Json::str(&self.boot_id));
        e.set("run", Json::str(run));
        st.ended = e;
        self.save(cfg, &mut st);
    }
    fn ran(&mut self, cfg: &Cfg) {
        let mut st = self.load(cfg);
        if self.armed(&st) && !st.arm.get("ran").truthy() {
            st.arm.set("ran", Json::Bool(true));
            self.save(cfg, &mut st);
        }
    }

    /// the run of the target's own file the record describes
    fn runs_target(&self) -> bool {
        let rec = match inmem_current(&self.t.name) {
            None => return in_use(&self.t.target),
            Some(r) => r,
        };
        let r = match inmem_result(&self.t.name) {
            Some(r) => r,
            None => return false,
        };
        if !r.get("applied").is_true() || !r.get("pid").num_is(self.pid as f64) {
            return false;
        }
        if inmem_mem_state(&self.t.name, self.pid) != Some("patched") {
            return false;
        }
        inmem_target(&self.t.name).copies.is_empty() || inmem_running_id(self.pid) == Some(inmem_patch_id(&rec))
    }

    /// proveInmem: the record says proven, under the remount lock; / is not remounted
    fn prove(&self) -> Result<bool, String> {
        if !remount_try_acquire() {
            return Err("remount lock held; deferring".into());
        }
        let mut res = Ok(false);
        if let Some(rec) = inmem_current(&self.t.name) {
            if rec.get("trial").is_true() && self.runs_target() {
                res = inmem_update(&self.t.name, &[("proven", Json::Bool(true)), ("trial", Json::Bool(false)), ("provenAt", Json::Str(iso_now()))])
                    .map(|_| true)
                    .map_err(|e| format!("writing: {}", e));
            }
        }
        remount_release();
        res
    }

    fn starts_this_boot(&mut self, cfg: &Cfg) -> i64 {
        let s = self.load(cfg).starts;
        (if self.this_boot(&s) { num_or0(s.get("n")) as i64 } else { 0 }).max(self.starts)
    }

    fn schedule_start(&mut self, cfg: &Cfg) {
        let n = self.starts_this_boot(cfg);
        let d = self.t.start_delays();
        if d.is_none() && n as usize >= START_DELAYS_MS.len() {
            log(&format!("{} stays down: started {} times this boot already", self.t.name, n));
            return;
        }
        let delay = match d {
            Some(d) => d[(n as usize).min(d.len() - 1)],
            None => START_DELAYS_MS[n as usize],
        };
        if d.is_some() {
            log(&format!("starting {} in {} s", self.t.name, num(delay / 1000.0)));
        }
        self.start_at = Some(mono_ms() + delay);
    }
}

/* ---- the watcher's runs of each service (Recovery tick and what follows) ---- */

pub struct W {
    cfg: Cfg,
    recs: Vec<Rec>,
    starts: Vec<(bool, bool)>, /* (booting, started) */
    starter: Option<u32>,
    starter_exited: bool,
    stopping: bool,
    finished: bool,
    timer: Option<u64>,
}

fn when_restored(w: &mut W, lp: &mut Lp<W>, i: usize, cb: Then) {
    if w.recs[i].restoring {
        w.recs[i].restored.push(cb);
    } else {
        cb(w, lp);
    }
}

fn flush_restored(w: &mut W, lp: &mut Lp<W>, i: usize) {
    let waiting = std::mem::take(&mut w.recs[i].restored);
    for f in waiting {
        f(w, lp);
    }
}

fn tick(w: &mut W, lp: &mut Lp<W>, i: usize) {
    let r = &w.recs[i];
    if r.busy || r.restoring {
        return;
    }
    let now = mono_ms();
    if matches!(r.start_at, Some(s) if now >= s) {
        return start_due(w, lp, i);
    }
    let fresh = now - r.last_probe < r.probe_interval();
    if fresh && (r.pid == 0 || r.alive_now(&w.cfg)) {
        healthy(w, lp, i, now);
        return;
    }
    w.recs[i].busy = true;
    let unit = w.recs[i].t.unit.clone();
    probe_targets(w, lp, vec![unit], move |w, lp, infos| on_probe(w, lp, i, infos[0].clone(), now));
}

fn on_probe(w: &mut W, lp: &mut Lp<W>, i: usize, info: Info, now: f64) {
    let cfg = w.cfg.clone();
    let r = &mut w.recs[i];
    r.last_probe = now;
    /* patchd writes its pending marker only while a run is up, which keeps
     * the file it replaced: the run of the first probe that sees the marker */
    if r.t.restart_on_exit {
        if !exists(&r.t.pending) {
            r.pending_run = None;
        } else if r.pending_run.is_none() {
            r.pending_run = Some(if info.run.is_empty() { "-".into() } else { info.run.clone() });
        }
    }
    if info.state == "active" {
        if info.run != r.run {
            r.run = info.run.clone();
            r.active_since = Some(now);
            r.looked_at = f64::NEG_INFINITY;
            r.ran(&cfg);
        }
        r.pid = info.pid;
        r.down_probes = 0;
    } else {
        r.run.clear();
        r.pid = 0;
        r.active_since = None;
        r.down_probes += 1;
    }
    let killed = killed_run(&r.t, &info);
    let ended = !killed && (info.state == "failed" || (info.state == "inactive" && !info.result.is_empty() && info.result != "success"));
    let exited = !killed && !ended && r.t.restart_on_exit && info.state == "inactive" && info.result == "success" && info.started;
    if !(ended || killed || exited) || info.run.is_empty() || r.handled(&cfg, &info.run) {
        w.recs[i].busy = false;
        healthy(w, lp, i, now);
        return;
    }
    r.mark_handled(&cfg, &info.run);
    if info.run == trim(&read_text(&r.t.killed)) {
        r.busy = false;
        return;
    }
    system_state(w, lp, move |w, lp, sys| {
        /* an end while the head unit shuts down, its mark already written, is no crash */
        let boot = w.recs[i].boot_id.clone();
        if sys == "stopping" || mark_of(&w.recs[i].t, &boot) {
            w.recs[i].busy = false;
            return;
        }
        if killed {
            on_kill_or_exit(w, i, &info, "was killed");
        } else if exited {
            on_kill_or_exit(w, i, &info, "exited");
        } else {
            on_crash(w, lp, i, info);
        }
    });
}

/// a SIGKILL that was not patchd's, or a clean exit of a service that must
/// not stay down (aapd): started again where recmgr loaded its entry
fn on_kill_or_exit(w: &mut W, i: usize, info: &Info, what: &str) {
    let cfg = w.cfg.clone();
    let r = &mut w.recs[i];
    log(&format!("{} (run {}) {}", r.t.name, info.run, what));
    if recmgr_loaded_or_seen(&r.t.name) {
        r.schedule_start(&cfg);
    }
    r.busy = false;
}

/// a run's healthy minute confirms this boot's arm once and records a patch
/// on trial that the run runs proven
fn healthy(w: &mut W, lp: &mut Lp<W>, i: usize, now: f64) {
    let cfg = w.cfg.clone();
    let r = &mut w.recs[i];
    match r.active_since {
        Some(s) if now - s >= cfg.healthy_ms => {}
        _ => return,
    }
    if r.settled.as_deref() == Some(r.run.as_str()) && now - r.looked_at < LOOK_MS {
        return;
    }
    let mut st = r.load(&cfg);
    let mut settled = st.read;
    /* aapd: a healthy run makes its next start after an end quick again */
    if r.t.start_delays().is_some() && r.starts_this_boot(&cfg) > 0 {
        r.starts = 0;
        let mut s = Json::obj();
        s.set("boot", Json::str(&r.boot_id));
        s.set("n", Json::Num(0.0));
        st.starts = s;
        settled = r.save(&cfg, &mut st) && settled;
    }
    let is_armed = r.armed(&st);
    let of_patch = is_armed && (!st.arm.get("inmem").truthy() || r.runs_target());
    if of_patch && !st.arm.get("confirmed").truthy() {
        st.arm.set("confirmed", Json::Bool(true));
        log(&format!("{} healthy", r.t.name));
        settled = r.save(&cfg, &mut st) && settled;
    }
    if now - r.looked_at >= LOOK_MS {
        r.looked_at = now;
    }
    let not_settled = r.settled.as_deref() != Some(r.run.as_str());
    let trial_diff = r.trial_run.as_deref() != Some(r.run.as_str());
    if (not_settled || (of_patch && trial_diff)) && trial(w, lp, i, now, &st) {
        settled = false;
    }
    let r = &mut w.recs[i];
    if settled {
        r.settled = Some(r.run.clone());
        if of_patch {
            r.trial_run = Some(r.run.clone());
        }
    }
}

/// a patch on trial that this healthy run runs is recorded proven, in a clean boot only
fn trial(w: &mut W, lp: &mut Lp<W>, i: usize, now: f64, st: &State) -> bool {
    let r = &mut w.recs[i];
    match inmem_current(&r.t.name) {
        Some(im) if im.get("trial").truthy() => {}
        _ => return false,
    }
    let crashes = num_or0(st.arm.get("crashes"));
    if !r.armed(st) || st.fails != 0.0 || crashes != 0.0 || r.crashes != 0.0 {
        log(&format!(
            "{} ran its patch healthy, but this boot is not clean ({}): the patch stays on trial",
            r.t.name,
            if !r.armed(st) { "not armed".to_string() } else { format!("failed starts and crashes {}", num(st.fails + crashes.max(r.crashes))) }
        ));
        return false;
    }
    if now < r.prove_at {
        return true;
    }
    if !r.runs_target() {
        return false;
    }
    r.restoring = true;
    let res = r.prove();
    r.restoring = false;
    match res {
        Err(e) => {
            r.prove_at = mono_ms() + PROVE_RETRY_MS;
            log(&format!("{} ran its patch healthy; recording it proven failed: {}; trying again in {} s", r.t.name, e, (PROVE_RETRY_MS / 1000.0) as i64));
        }
        Ok(true) => log(&format!("{} ran its patch healthy: the patch is recorded proven", r.t.name)),
        Ok(false) => {}
    }
    flush_restored(w, lp, i);
    true
}

/// a crash: recorded at once, restored at the threshold where recmgr loaded
/// the entry, then the service started again
fn on_crash(w: &mut W, lp: &mut Lp<W>, i: usize, info: Info) {
    let cfg = w.cfg.clone();
    let r = &mut w.recs[i];
    let loaded = recmgr_loaded_or_seen(&r.t.name);
    let next = |r: &mut Rec| {
        if loaded {
            r.schedule_start(&cfg);
        }
        r.busy = false;
    };
    log(&format!("{} (run {}) ended: {}", r.t.name, info.run, info.result));
    if r.pending_run.as_deref() == Some(info.run.as_str()) {
        log(&format!("{} ran the file a change replaced: not counted; the start runs {} as it is now", r.t.name, r.t.target));
        return next(r);
    }
    r.crashes += 1.0;
    let mut st = r.load(&cfg);
    let mut saved = true;
    if r.armed(&st) {
        let c = (num_or0(st.arm.get("crashes")) + 1.0).max(r.crashes);
        st.arm.set("crashes", Json::Num(c));
        let what = format!("{} ended: {}{}", r.t.name, info.result, if info.code.is_empty() { String::new() } else { format!(" (code {}, status {})", info.code, info.status) });
        note(&mut st, &r.boot_id.clone(), &what);
        saved = r.save(&cfg, &mut st);
    }
    let going_down = |r: &mut Rec, saved: bool| {
        if saved || r.save_error != "EROFS" {
            return false;
        }
        log("/var/opt is read-only: the head unit is going down; the boot step counts this at the next start");
        r.busy = false;
        true
    };
    if going_down(r, saved) {
        return;
    }
    if saved && !loaded {
        log(&format!("recmgr did not load a {} entry this boot: the boot step decides at the next start", r.t.name));
        r.busy = false;
        return;
    }
    let kind = patch_kind(&r.t);
    if kind == "none" || kind == "original" {
        r.clear(&cfg, "");
        return next(r);
    }
    if !r.armed(&st) {
        st.arm = new_arm(&r.boot_id, kind, wall_ms());
        st.arm.set("crashes", Json::Num(r.crashes));
        saved = r.save(&cfg, &mut st);
    }
    if going_down(r, saved) {
        return;
    }
    let now = num_or0(st.arm.get("crashes")).max(r.crashes);
    let total = st.fails + now;
    let limit = threshold(kind).min(if r.t.own_crash_threshold > 0.0 { r.t.own_crash_threshold } else { f64::INFINITY });
    log(&format!("{} crashes while patched: {}", r.t.name, num(total)));
    if saved && total < limit && now < crash_threshold(kind) {
        return next(r);
    }
    /* restored for this start's crashes before the count's threshold: the
     * count is raised to it, so a restore that fails is tried again by the
     * next boot step */
    if saved && total < limit {
        st.fails = limit - now;
        saved = r.save(&cfg, &mut st);
    }
    let why = if r.t.own_crash_threshold > 0.0 { "crash" } else { "boot" };
    restore_with(w, lp, i, total, saved, why, Box::new(move |w, _lp| {
        let cfg = w.cfg.clone();
        let r = &mut w.recs[i];
        if loaded {
            r.schedule_start(&cfg);
        }
        r.busy = false;
    }));
}

/// the restore at the threshold, or because the count could not be saved
fn restore_with(w: &mut W, lp: &mut Lp<W>, i: usize, fails: f64, saved: bool, why: &'static str, cb: Then) {
    let r = &mut w.recs[i];
    let n = r.t.name.clone();
    let t0 = mono_ms();
    log(&if saved {
        format!("restoring the original {} after {} failed patched boots or crashes", n, num(fails))
    } else {
        format!("restoring the original {}: the boot-recovery state cannot be saved", n)
    });
    r.restoring = true;
    let in_mem = inmem_kind(&n).is_some();
    let name = n.clone();
    let after = move |w: &mut W, lp: &mut Lp<W>, res: Result<String, String>| {
        let cfg = w.cfg.clone();
        let r = &mut w.recs[i];
        r.restoring = false;
        match res {
            Err(e) => log(&format!("boot recovery restore failed: {}; {} starts as it is", e, n)),
            Ok(outcome) => {
                log(&if in_mem && outcome == "restored" {
                    format!("turned the in-memory patch of {} off: its next start runs it as it ships; its Patch button applies it again", n)
                } else if outcome == "restored" {
                    format!(
                        "restored the original {} in {} ms; its patch is off until its Patch button applies it{}",
                        n,
                        (mono_ms() - t0).round() as i64,
                        if r.t.own_crash_threshold > 0.0 { " or an update brings a newer patch" } else { "" }
                    )
                } else if outcome == "other" {
                    format!("{} is another build than our backup (a firmware update): not ours to restore", n)
                } else {
                    format!("{} is the original already", n)
                });
                let what = if outcome != "restored" {
                    String::new()
                } else {
                    format!("{}: patch {} after {} failed starts or crashes{}", n, if in_mem { "turned off" } else { "restored" }, num(fails),
                        if why == "crash" { " (its own crash)" } else { "" })
                };
                r.clear(&cfg, &what);
            }
        }
        cb(w, lp);
        flush_restored(w, lp, i);
    };
    let n = name;
    if in_mem {
        /* disarmTarget: the next start of this boot runs stock, then the record is turned off */
        if !inmem_disarm(&n) {
            return after(w, lp, Err(format!("could not remove {}", inmem_target(&n).env)));
        }
        let res = inmem_disable(&n, &[("by", Json::str("recovery")), ("fails", Json::Num(fails)), ("why", Json::str(why))]);
        return after(w, lp, match res {
            Ok(()) => Ok("restored".into()),
            Err(e) => Err(format!("the next start is stock; turning the patch off failed: {}", e)),
        });
    }
    /* a patch written to the files: the JavaScript restore (restoreTarget) */
    let said = std::rc::Rc::new(std::cell::RefCell::new(Json::Undef));
    let s2 = said.clone();
    let o = ExecOpts {
        inherit: true,
        on_fd3: Some(Box::new(move |_w: &mut W, _lp: &mut Lp<W>, l: &[u8]| {
            if let Some(j) = Json::parse(&utf8(l)) {
                if j.is_obj() {
                    *s2.borrow_mut() = j;
                }
            }
        })),
        ..Default::default()
    };
    let (node, js) = (w.cfg.node.clone(), w.cfg.recovery_js.clone());
    lp.exec(&node, &[js, "restore".into(), n.clone(), num(fails), why.into()], o, move |w, lp, r| {
        let j = said.borrow().clone();
        if j.is_obj() {
            let err = j.get("err").as_str().map(|s| s.to_string());
            return after(w, lp, match err {
                Some(e) => Err(e),
                None => Ok(j.get("outcome").as_str().unwrap_or("").to_string()),
            });
        }
        let why = if let Some(e) = &r.spawn_err {
            e.message.clone()
        } else if let Some(s) = r.signal {
            signal_name(s).to_string()
        } else {
            format!("status {}", r.code.unwrap_or(-1))
        };
        after(w, lp, Err(format!("the restore did not finish ({})", why)));
    });
}

/* ---- starts after an end ---- */

/// the scheduled start: only while the service is down, the system is not
/// stopping, and patchd is not writing (it holds the remount lock)
fn start_due(w: &mut W, lp: &mut Lp<W>, i: usize) {
    w.recs[i].busy = true;
    let unit = w.recs[i].t.unit.clone();
    probe_targets(w, lp, vec![unit], move |w, lp, infos| {
        let info = infos[0].clone();
        if info.state == "active" || info.state == "activating" {
            w.recs[i].start_at = None;
            w.recs[i].busy = false;
            return;
        }
        system_state(w, lp, move |w, lp, sys| {
            if sys == "stopping" {
                w.recs[i].start_at = None;
                w.recs[i].busy = false;
                return;
            }
            before_start(w, lp, i, &info, Box::new(move |w, lp| start_now(w, lp, i)));
        });
    });
}

/// aapd: the HMI keeps the input relays of an aapd that ended, so they are
/// freed first, once per scheduled start and only while no aapd runs
fn before_start(w: &mut W, lp: &mut Lp<W>, i: usize, info: &Info, cb: Then) {
    let r = &mut w.recs[i];
    if !r.t.input_relays || (info.state != "inactive" && info.state != "failed") || (r.relays_for.is_some() && r.relays_for == r.start_at) {
        return cb(w, lp);
    }
    r.relays_for = r.start_at;
    let unit = r.t.unit.clone();
    free_input_relays(w, lp, unit, move |w, lp, res| {
        let n = w.recs[i].t.name.clone();
        log(&format!("{}'s input relays: {}", n, match res {
            Ok(s) => s,
            Err(e) => format!("not freed: {}", e),
        }));
        cb(w, lp);
    });
}

fn start_now(w: &mut W, lp: &mut Lp<W>, i: usize) {
    let cfg = w.cfg.clone();
    let r = &mut w.recs[i];
    if !remount_try_acquire() {
        r.busy = false;
        return;
    }
    let n = r.starts_this_boot(&cfg) + 1;
    r.starts = n;
    let mut st = r.load(&cfg);
    let mut s = Json::obj();
    s.set("boot", Json::str(&r.boot_id));
    s.set("n", Json::Num(n as f64));
    st.starts = s;
    r.save(&cfg, &mut st);
    r.start_at = None;
    log(&format!("starting {} (start {}{})", r.t.name, n, if r.t.start_delays().is_some() { " since its last healthy run" } else { " this boot" }));
    let args = vec!["start".to_string(), r.t.unit.clone()];
    let sc = cfg.systemctl.clone();
    exec_file(lp, &sc, args.clone(), 30000.0, move |w, _lp, res| {
        remount_release();
        let cfg = w.cfg.clone();
        let r = &mut w.recs[i];
        if res.failed() {
            log(&format!("starting {} failed: {}", r.t.name, res.message(&cfg.systemctl, &args)));
            if r.t.start_delays().is_some() {
                r.schedule_start(&cfg);
            }
        }
        r.down_probes = 0;
        r.last_probe = f64::NEG_INFINITY;
        r.busy = false;
    });
}

/// SIGTERM while the system stops (an orderly reboot) exempts a boot with no crash
fn on_shutdown(w: &mut W, lp: &mut Lp<W>, i: usize, cb: Then) {
    let cfg = w.cfg.clone();
    let r = &mut w.recs[i];
    let st = r.load(&cfg);
    if !r.armed(&st) || num_or0(st.arm.get("crashes")) != 0.0 || r.crashes != 0.0 || st.arm.get("clean").truthy() {
        return cb(w, lp);
    }
    system_state(w, lp, move |w, lp, sys| {
        let cfg = w.cfg.clone();
        let r = &mut w.recs[i];
        if sys == "stopping" {
            let mut now = r.load(&cfg);
            if r.armed(&now) {
                now.arm.set("clean", Json::Bool(true));
                r.save(&cfg, &mut now);
            }
        }
        log(&format!("{}: stopped while the system is {}{}", r.t.name, if sys.is_empty() { "unknown" } else { &sys },
            if sys == "stopping" { ": this start ended in order" } else { "" }));
        cb(w, lp);
    });
}

/* ---- the watcher (recovery.js runWatcher, watch) ---- */

/// every decision made or ended: a stop goes ahead only then, so a restore
/// one of them runs is never cut short
fn all_settled(w: &W) -> bool {
    w.starter_exited || w.starts.iter().all(|s| s.1)
}

/// the service's boot decision made: it is followed from now on
fn mark_started(w: &mut W, i: usize) {
    w.starts[i].1 = true;
    w.recs[i].watching = true;
}

fn start_index(w: &W, j: &Json) -> Option<usize> {
    w.recs.iter().position(|r| j.get("service").str_is(&r.t.name))
}

fn start_services(w: &mut W, lp: &mut Lp<W>) {
    let mut args = vec![w.cfg.recovery_js.clone(), "watcher-start".to_string()];
    args.extend(w.recs.iter().map(|r| r.t.name.clone()));
    let o = ExecOpts {
        inherit: true,
        /* it ends with the watcher, a decision under way first (its SIGTERM) */
        die_with_parent: true,
        on_fd3: Some(Box::new(|w: &mut W, lp: &mut Lp<W>, l: &[u8]| {
            let j = match Json::parse(&utf8(l)) {
                Some(j) if j.is_obj() => j,
                _ => return,
            };
            let i = match start_index(w, &j) {
                Some(i) => i,
                None => return,
            };
            if j.get("booting").is_true() {
                w.starts[i].0 = true;
            }
            if j.get("started").is_true() && !w.starts[i].1 {
                mark_started(w, i);
                if w.stopping && all_settled(w) {
                    finish(w, lp);
                }
            }
            if j.get("reset").is_true() {
                /* resetCount's part kept in memory: the file's is the decision's */
                w.recs[i].crashes = 0.0;
            }
        })),
        ..Default::default()
    };
    let node = w.cfg.node.clone();
    w.starter = lp.exec(&node, &args, o, |w, lp, r| {
        w.starter_exited = true;
        for i in 0..w.recs.len() {
            if w.starts[i].1 {
                continue;
            }
            if !w.stopping {
                let why = if let Some(e) = &r.spawn_err {
                    e.message.clone()
                } else if let Some(s) = r.signal {
                    signal_name(s).into()
                } else {
                    format!("status {}", r.code.unwrap_or(-1))
                };
                log(&format!("{}: its boot decision ended before it was made ({}); watching it", w.recs[i].t.name, why));
            }
            if !w.stopping || w.starts[i].0 {
                mark_started(w, i);
            }
        }
        if w.stopping {
            finish(w, lp);
        }
    });
    if w.starter.is_none() {
        w.starter_exited = true;
    }
}

fn exit_all(w: &mut W, lp: &mut Lp<W>) {
    for r in &mut w.recs {
        r.state_unlock();
    }
    if let Some(p) = w.starter {
        if lp.running(p) {
            unsafe { libc::kill(p as libc::pid_t, libc::SIGTERM) };
        }
    }
    lp.exit(0);
}

fn finish(w: &mut W, lp: &mut Lp<W>) {
    if w.finished {
        return;
    }
    w.finished = true;
    if let Some(t) = w.timer.take() {
        lp.cancel(t);
    }
    let on: Vec<usize> = (0..w.recs.len()).filter(|&i| w.recs[i].watching).collect();
    if on.is_empty() {
        return exit_all(w, lp);
    }
    let left = std::rc::Rc::new(std::cell::Cell::new(on.len()));
    for i in on {
        let left = left.clone();
        when_restored(w, lp, i, Box::new(move |w, lp| {
            on_shutdown(w, lp, i, Box::new(move |w, lp| {
                left.set(left.get() - 1);
                if left.get() == 0 {
                    exit_all(w, lp);
                }
            }));
        }));
    }
}

fn stop(w: &mut W, lp: &mut Lp<W>) {
    if w.stopping {
        return;
    }
    w.stopping = true;
    /* a decision not begun is not made; one under way finishes first */
    if let Some(p) = w.starter {
        if lp.running(p) {
            unsafe { libc::kill(p as libc::pid_t, libc::SIGTERM) };
        }
    }
    if all_settled(w) {
        finish(w, lp);
    }
}

/// polled even with no patch to watch: the service stays up; when more than
/// one watched unit is due for a probe on the same tick, one systemctl show
/// queries all of them together
fn poll(w: &mut W, lp: &mut Lp<W>) {
    let now = mono_ms();
    let due: Vec<usize> = (0..w.recs.len()).filter(|&i| w.recs[i].watching && w.recs[i].needs_probe(&w.cfg, now)).collect();
    if due.len() > 1 {
        let units: Vec<String> = due.iter().map(|&i| w.recs[i].t.unit.clone()).collect();
        for &i in &due {
            w.recs[i].busy = true;
        }
        let d2 = due.clone();
        probe_targets(w, lp, units, move |w, lp, infos| {
            for (k, &i) in d2.iter().enumerate() {
                on_probe(w, lp, i, infos[k].clone(), now);
            }
        });
        for i in 0..w.recs.len() {
            if w.recs[i].watching && !due.contains(&i) {
                tick(w, lp, i);
            }
        }
    } else {
        for i in 0..w.recs.len() {
            if w.recs[i].watching {
                tick(w, lp, i);
            }
        }
    }
}

fn schedule_poll(w: &mut W, lp: &mut Lp<W>) {
    let ms = w.cfg.tick_ms;
    w.timer = Some(lp.after(ms, |w, lp| {
        schedule_poll(w, lp);
        poll(w, lp);
    }));
}

pub(crate) fn self_dir() -> String {
    std::env::current_exe().ok().and_then(|p| p.canonicalize().ok()).map(|p| dirname(&p.to_string_lossy())).unwrap_or_else(|| ".".into())
}

pub(crate) fn cfg() -> Cfg {
    let here = self_dir();
    Cfg {
        healthy_ms: env_int("WOC_RECOVERY_HEALTHY_MS", 60000) as f64,
        tick_ms: env_int("WOC_RECOVERY_TICK_MS", 1000) as f64,
        step_ms: env_int("WOC_RECOVERY_STEP_MS", 10000) as f64,
        lock_wait_ms: env_int("WOC_RECOVERY_LOCK_WAIT_MS", 2000) as f64,
        systemctl: env("WOC_SYSTEMCTL", "systemctl"),
        proc: proc_dir(),
        node: env("WOC_NODE", "/usr/bin/node"),
        recovery_js: env("WOC_RECOVERY_JS", &join(&here, "recovery.js")),
        aa_relays: env("WOC_AA_RELAYS", &join(&here, "woc-aa-relays")),
        passwd: env("WOC_PASSWD", "/etc/passwd"),
        group: env("WOC_GROUP", "/etc/group"),
    }
}

pub fn main() -> ! {
    let cfg = cfg();
    let mut targets = vec![make_target("carplay")];
    let aa = make_target("aapd");
    if exists(&aa.target) {
        targets.push(aa);
    }
    let n = targets.len();
    let mut w = W { cfg, recs: targets.into_iter().map(Rec::new).collect(), starts: vec![(false, false); n], starter: None, starter_exited: false, stopping: false, finished: false, timer: None };
    let mut lp: Lp<W> = Lp::new();
    lp.on_turn_end(|w| {
        for r in &mut w.recs {
            r.state_unlock();
        }
    });
    lp.on_stop(stop);
    start_services(&mut w, &mut lp);
    schedule_poll(&mut w, &mut lp);
    lp.run(&mut w)
}
