// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
//! `woc-recovery boot carplay|aapd` — boot recovery's boot step for one
//! service (waze-on-cluster-boot.service, waze-on-cluster-aa-boot.service,
//! PATCH.md "Boot recovery"), ordered before the service starts: it counts
//! the previous armed boot, records this one and arms its start when the
//! service's patch in memory is enabled, and at the threshold, or when this
//! boot's record cannot be saved, turns the patch off so the service starts
//! stock. It is recovery.js's runBoot and Recovery startBoot, rule for rule,
//! on the same files and locks as the watcher and patchd.
//!
//! What the step does in a boot that needs more than that runs as the vetted
//! JavaScript: before it reads or writes anything else, the step hands such a
//! boot whole to `node recovery.js boot <service>` (exec, in its place):
//! a head unit that refuses our parts; a file of the service that lacks the
//! access its user needs; a backup of ours beside the service's files (a
//! patch an earlier release wrote, or a put-back cut short); recmgr's or
//! crashhandler's restart records for the carplay step to keep; a plan still
//! to make or one for the file to adopt; a cluster coding not yet published,
//! other than high_4_1, or other than the plan was made for. WOC_NODE and
//! WOC_RECOVERY_JS name the two for tests; WOC_WALL_OFFSET_MS sets the wall
//! clock ahead of the system's (negative: behind).
//!
//! It always exits 0 and never waits on more than the wall clock (up to
//! STEP_MS), the state lock, recmgr's crash table (SQLITE_MS) and systemctl
//! (10 s): the service's start never waits on its failure.

use std::os::unix::process::CommandExt;
use std::sync::atomic::{AtomicBool, Ordering};

use crate::files::*;
use crate::json::Json;
use crate::sys::*;
use crate::watcher::{cfg, log, make_target, new_arm, note, num, threshold, Cfg, Rec, State, Target};

/* recovery.js's constants */
const CLOCK_FLOOR_MS: f64 = 1735689600000.0;
const CLOCK_POLL_MS: f64 = 200.0;
const FS_CLOCK_MS: f64 = 1000.0;
const SQLITE_MS: u64 = 2000;
const EXEC: u32 = 0o755;
const READ: u32 = 0o644;

static STOP: AtomicBool = AtomicBool::new(false);

/// the wall clock, WOC_WALL_OFFSET_MS ahead of the system's for tests
fn wall() -> f64 {
    wall_ms() + env_number("WOC_WALL_OFFSET_MS", 0.0)
}

extern "C" fn on_term(_: libc::c_int) {
    STOP.store(true, Ordering::SeqCst);
}

/// What the step reads beside the counter (recovery.js targets).
struct Boot {
    t: Target,
    other: Target,
    cfg: Cfg,
    rec: Rec,
    /// the service's files and the access its user needs (file_mode.js)
    files: Vec<(String, u32)>,
    restart: String,
    deploy_restart: String,
    restart_info: Vec<String>,
    lib: String,
}

fn make_boot(name: &str) -> Boot {
    let t = make_target(name);
    let other = make_target(if name == "aapd" { "carplay" } else { "aapd" });
    let dir = dirname(&t.state);
    let sin = env("WOC_SIN_DIR", "/var/opt/public/sin");
    let files = if name == "aapd" {
        vec![(t.target.clone(), EXEC), (env("WOC_AAPD_CONF", "/etc/aapd.conf"), READ)]
    } else {
        vec![(t.target.clone(), EXEC)]
    };
    let cfg = cfg();
    let lib = env("WOC_PRELOAD_LIB", &join(&dirname(&cfg.recovery_js), "libwocpatch.so"));
    Boot {
        rec: Rec::new(t.clone()),
        restart: join(&dir, "restart-requested"),
        deploy_restart: join(&join(&dirname(&dir), "mgu-deploy"), "restart-requested"),
        restart_info: vec![join(&sin, "recmgr/restartInfo.xml"), join(&sin, "crashhandler/restartInfo.xml")],
        files,
        t,
        other,
        cfg,
        lib,
    }
}

/* ---- what the JavaScript does (head_unit.js, file_mode.js, coding.js) ---- */

/// head_unit.js refused: whether our parts stay inert on this head unit
fn refused() -> bool {
    let cmd = match read_file(&env("WOC_CMDLINE", "/proc/cmdline")) {
        Ok(b) => utf8(&b),
        Err(_) => return true,
    };
    let re = regex::Regex::new(r"(?:^|\s)hwvariant=(\S*)").unwrap();
    let v: Vec<String> = re
        .captures_iter(&cmd)
        .map(|c| {
            let x = &c[1];
            let x = x.strip_prefix('"').unwrap_or(x);
            let x = x.strip_suffix('"').unwrap_or(x);
            x.to_uppercase()
        })
        .collect();
    if !v.iter().any(|x| !x.is_empty()) || v.iter().any(|x| *x != v[0]) {
        return true;
    }
    let lib = env("WOC_VSOMEIP3", "");
    !(if lib.is_empty() { exists("/usr/lib/libvsomeip3.so.3") || exists("/lib/libvsomeip3.so.3") } else { exists(&lib) })
}

/// file_mode.js lacks: the file lacks a bit its service's user needs
fn lacks(f: &str, floor: u32) -> bool {
    use std::os::unix::fs::MetadataExt;
    let need = floor & 0o055;
    std::fs::metadata(f).map(|m| m.mode() & need != need).unwrap_or(false)
}

/// coding.js readCoding, as far as the step acts on it: the one name the
/// provider's folder holds, None when it is unreadable, empty or holds more
fn coding() -> Option<String> {
    let names = readdir_sorted(&env("WOC_KOMBI", "/run/variant/kombi")).ok()?;
    if names.len() == 1 && names[0].bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_') && !names[0].is_empty() {
        Some(names[0].clone())
    } else {
        None
    }
}

/// Whether the boot needs what only the JavaScript does (see the top).
fn needs_js(b: &Boot) -> bool {
    if refused() || b.files.iter().any(|(f, floor)| lacks(f, *floor)) || b.t.backups.iter().any(|f| exists(f)) {
        return true;
    }
    if b.t.name == "carplay" && b.restart_info.iter().any(|f| exists(f)) {
        return true;
    }
    let rec = match inmem_read_record(&b.t.name) {
        Some(r) => r,
        None => return false,
    };
    if !rec.get("enabled").is_true() {
        return false;
    }
    if rec.get("needsPlan").truthy() || (rec.get("planSha256").truthy() && !inmem_describes(&b.t.name, &rec)) {
        return true;
    }
    coding().as_deref() != Some("high_4_1") || rec.get("coding").num().map(|n| n != 7.0).unwrap_or(false)
}

fn hand_over(b: &Boot) -> ! {
    let e = std::process::Command::new(&b.cfg.node).arg(&b.cfg.recovery_js).arg("boot").arg(&b.t.name).exec();
    log(&format!("{} boot check: cannot run {}: {}; {} starts as it is", b.t.name, b.cfg.node, e, b.t.name));
    std::process::exit(0)
}

/* ---- how the armed boot ended (recovery.js endOf, tally) ---- */

struct Mark {
    state: String,
    crash: bool,
    ran: bool,
    up: Option<f64>,
    text: String,
}

/// markOf: t's shutdown mark of boot id
fn mark_of(t: &Target, id: &Json) -> Option<Mark> {
    let text = read_text(&t.mark);
    let re = regex::Regex::new(r"^(\S+) (running|failed|stopped)( crash)?( ran)?(?: up ([0-9]+))?\s*$").unwrap();
    let c = re.captures(&text)?;
    if !id.str_is(&c[1]) {
        return None;
    }
    Some(Mark {
        state: c[2].to_string(),
        crash: c.get(3).is_some(),
        ran: c.get(4).is_some(),
        up: c.get(5).map(|m| m.as_str().parse::<f64>().unwrap_or(f64::NAN)),
        text: slice_units(trim(&text), 160),
    })
}

fn restart_mtimes(b: &Boot) -> Vec<f64> {
    b.restart_info.iter().filter_map(|f| stat(f)).map(|s| s.mtime_ms).collect()
}

fn restart_times(b: &Boot, seen: &[f64]) -> Vec<f64> {
    let mut v = restart_mtimes(b);
    v.extend_from_slice(seen);
    v
}

fn restart_recorded(b: &Boot, arm: &Json, now: f64, started: Option<f64>, seen: &[f64]) -> bool {
    if !arm.get("at").truthy() {
        return false;
    }
    let at0 = arm.get("at").to_number();
    restart_times(b, seen).iter().any(|&at| at >= at0 - FS_CLOCK_MS && at <= now + FS_CLOCK_MS && started.map(|s| at <= s + FS_CLOCK_MS).unwrap_or(true))
}

fn restart_undated(b: &Boot, arm: &Json, seen: &[f64]) -> bool {
    if !arm.get("at").truthy() {
        return false;
    }
    let at0 = arm.get("at").to_number();
    restart_times(b, seen).iter().any(|&at| at >= at0 - FS_CLOCK_MS)
}

/// otherCrashed: t's other service was armed in boot and crashed in it
fn other_crashed(b: &Boot, boot: &Json) -> bool {
    let st = match read_file(&b.other.state).ok().and_then(|x| Json::parse(&utf8(&x))) {
        Some(s) => s,
        None => return false,
    };
    let arms: Vec<&Json> = [st.get("arm"), st.get("prev")].into_iter().filter(|a| a.truthy() && a.get("boot") == boot).collect();
    if arms.is_empty() {
        return false;
    }
    arms.iter().any(|a| a.get("crashes").to_number() > 0.0) || mark_of(&b.other, boot).map(|m| m.state == "failed").unwrap_or(false)
}

/// recmgrCrashKey: recmgr's newest crash key, None when it cannot be read
fn crash_key() -> Option<f64> {
    let db = format!("{}/recmgr/recmgr_stats.db", env("WOC_SIN_DIR", "/var/opt/public/sin"));
    if !std::fs::metadata(&db).map(|m| m.is_file()).unwrap_or(false) {
        return None;
    }
    let uri = format!("file:{}?mode=ro", db);
    let (code, out) = run_sync(&env("WOC_SQLITE", "sqlite3"), &[&uri, "SELECT COALESCE(MAX(CrashKey), 0) FROM Crash;"], Some("/"), SQLITE_MS, libc::SIGKILL, false)?;
    if code != Some(0) {
        return None;
    }
    parse_int_js(trim(&utf8(&out))).map(|n| n as f64)
}

struct End {
    state: Option<String>,
    crash: bool,
    orderly: bool,
    never_ran: bool,
    explained: bool,
    mark: Option<String>,
    asked: bool,
    failure: bool,
    undated: bool,
    untold: bool,
}

fn end_of(b: &Boot, arm: &Json, now: f64, started: Option<f64>, seen: &[f64]) -> End {
    let boot = arm.get("boot");
    let m = mark_of(&b.t, boot);
    let long = m.as_ref().map(|m| m.up.map(|u| u * 1000.0 >= b.cfg.healthy_ms).unwrap_or(false)).unwrap_or(false);
    let asked = boot.str_is(trim(&read_text(&b.restart))) || boot.str_is(trim(&read_text(&b.deploy_restart)));
    let crash = match &m {
        Some(m) => m.crash,
        None => restart_recorded(b, arm, now, started, seen),
    };
    let (mut failure, mut untold, mut undated) = (false, false, false);
    if m.is_none() && !crash && arm.get("confirmed").truthy() {
        undated = restart_undated(b, arm, seen);
        let key = if arm.get("crashKey").num().is_some() { crash_key() } else { None };
        untold = key.is_none();
        failure = key.map(|k| k > arm.get("crashKey").to_number()).unwrap_or(false);
    }
    End {
        state: m.as_ref().map(|m| m.state.clone()),
        crash,
        orderly: arm.get("clean").truthy() || asked || m.as_ref().map(|m| !m.crash && long).unwrap_or(false),
        never_ran: m.as_ref().map(|m| m.state == "stopped" && !m.ran).unwrap_or(false) && !arm.get("ran").truthy() && !arm.get("crashes").truthy(),
        explained: other_crashed(b, boot),
        mark: m.map(|m| m.text),
        asked,
        failure,
        undated,
        untold,
    }
}

struct Tally {
    fails: f64,
    unknown: f64,
    own: bool,
    why: String,
}

fn tally(fails: f64, unknown: f64, arm: &Json, end: &End) -> Tally {
    let crashes = if arm.get("crashes").truthy() { arm.get("crashes").to_number() } else if end.state.as_deref() == Some("failed") { 1.0 } else { 0.0 };
    let t = |fails: f64, unknown: f64, why: &str| Tally { fails, unknown, own: false, why: why.into() };
    if crashes != 0.0 && !crashes.is_nan() {
        return Tally { fails: fails + crashes, unknown: 0.0, own: true, why: format!("saw {} crash{} of the service", num(crashes), if crashes == 1.0 { "" } else { "es" }) };
    }
    if arm.get("confirmed").truthy() && !(arm.get("inmem").truthy() && (end.crash || end.failure || end.undated)) {
        return t(0.0, 0.0, if end.mark.is_none() && !end.crash && !end.undated && !end.orderly { "ran healthy; ended with no record" } else { "ran healthy" });
    }
    if end.never_ran {
        return t(fails, unknown, "ended before the service ran");
    }
    if end.explained {
        return t(fails, 0.0, "ended for the other service's crash");
    }
    if end.crash {
        return t(fails + 1.0, 0.0, "ended in a restart for a crash");
    }
    if end.orderly {
        return t(fails, 0.0, "ended in order");
    }
    if unknown + 1.0 >= 2.0 {
        return t(fails + 1.0, 0.0, "is the second in a row to end with no record");
    }
    t(fails, unknown + 1.0, "ended with no record")
}

/// endText: how the armed boot ended, for the log
fn end_text(arm: &Json, end: &End) -> String {
    let crashes = arm.get("crashes").to_number();
    let mark = match &end.mark {
        Some(m) => {
            let re = regex::Regex::new(r"^\S+ ").unwrap();
            format!("mark \"{}\"", re.replace(m, ""))
        }
        None => format!("no shutdown mark{}", if end.crash { ", a restart record" } else { "" }),
    };
    format!(
        "boot {} {}{}{}{}{}; {}{}",
        slice_units(&arm.get("boot").js_string(), 8),
        mark,
        if end.asked { ", restart asked for" } else { "" },
        if end.failure { ", a crash in recmgr's table" } else { "" },
        if end.untold { ", recmgr's table unreadable" } else { "" },
        if end.undated { ", a restart record the clock cannot place" } else { "" },
        if arm.get("crashes").truthy() {
            format!("{} crash{}", num(crashes), if crashes == 1.0 { "" } else { "es" })
        } else if arm.get("confirmed").truthy() {
            "healthy".into()
        } else if arm.get("ran").truthy() {
            "ran".into()
        } else {
            "never seen running".into()
        },
        if arm.get("clean").truthy() { ", stopped in order" } else { "" }
    )
}

/* ---- the decision (Recovery startBoot, _decide, _restoreWith) ---- */

struct Outcome {
    action: &'static str,
    patch: Option<&'static str>,
    fails: f64,
}

fn idle() -> Outcome {
    Outcome { action: "idle", patch: None, fails: 0.0 }
}

/// _waitClock: up to STEP_MS for the wall clock to be set, where there is a
/// patch to arm; false when a stop came meanwhile
fn wait_clock(b: &Boot) -> bool {
    if STOP.load(Ordering::SeqCst) {
        return false;
    }
    if wall() >= CLOCK_FLOOR_MS || inmem_kind(&b.t.name).is_none() {
        return true;
    }
    let t0 = mono_ms();
    let deadline = t0 + b.cfg.step_ms;
    loop {
        if STOP.load(Ordering::SeqCst) {
            return false;
        }
        if wall() >= CLOCK_FLOOR_MS {
            log(&format!("{}: wall clock set after {} ms", b.t.name, (mono_ms() - t0 + 0.5).floor()));
            return true;
        }
        let left = deadline - mono_ms();
        if left <= 0.0 {
            log(&format!("{}: wall clock still unset after {} ms; continuing", b.t.name, (mono_ms() - t0 + 0.5).floor()));
            return true;
        }
        std::thread::sleep(std::time::Duration::from_micros((CLOCK_POLL_MS.min(left) * 1000.0) as u64));
    }
}

fn decide(b: &mut Boot, seen: &[f64]) -> Outcome {
    let name = b.t.name.clone();
    let boot_id = b.rec.boot_id.clone();
    let mut st: State = b.rec.load(&b.cfg);
    let mut tallied = false;
    if st.arm.truthy() && !b.rec.armed(&st) {
        let (was, was_unknown) = (st.fails, st.unknown);
        let arm = st.arm.clone();
        let end = end_of(b, &arm, wall(), boot_time(), seen);
        let r = tally(st.fails, st.unknown, &arm, &end);
        note(&mut st, &boot_id, &format!("{}: {}: failed {} -> {}, no record {} -> {} ({})", name, end_text(&arm, &end), num(was), num(r.fails), num(was_unknown), num(r.unknown), r.why));
        st.fails = r.fails;
        st.unknown = r.unknown;
        st.prev = arm;
        st.prev.set("own", Json::Bool(r.own));
        st.arm = Json::Null;
        tallied = true;
        log(&format!("{}: failed patched boots and crashes {} (was {}): the last patched boot {}{}", name, num(st.fails), num(was), r.why,
            if st.unknown != 0.0 { "; 1 boot with no record" } else { "" }));
    }
    let kind = inmem_kind(&name);
    let kind = match kind {
        Some(k) => k,
        None => {
            inmem_disarm(&name);
            if tallied || st.fails != 0.0 || st.unknown != 0.0 || st.arm.truthy() {
                st.fails = 0.0;
                st.unknown = 0.0;
                st.arm = Json::Null;
                b.rec.save(&b.cfg, &mut st);
            }
            return idle();
        }
    };
    let mut dirty = tallied;
    if !st.arm.truthy() {
        st.arm = new_arm(&boot_id, kind, wall());
        st.arm.set("inmem", Json::Bool(true));
        st.arm.set("crashKey", crash_key().map(Json::Num).unwrap_or(Json::Null));
        dirty = true;
    } else if !st.arm.get("inmem").truthy() {
        st.arm.set("inmem", Json::Bool(true));
        dirty = true;
    }
    let saved = if dirty { b.rec.save(&b.cfg, &mut st) } else { st.read };
    let own = st.prev.truthy() && st.prev.get("own").truthy() && st.fails > 0.0;
    let crash_threshold = b.t.own_crash_threshold;
    let limit = if own && crash_threshold > 0.0 { threshold(kind).min(crash_threshold) } else { threshold(kind) };
    if saved && st.fails < limit {
        match inmem_arm(&name, &b.lib, &b.cfg.systemctl, &b.cfg.passwd) {
            Arm::Not(why) => log(&format!("{}: not armed ({}); it starts stock", name, why)),
            Arm::Armed => log(&format!("{}: armed: the next start applies the patch in memory", name)),
            Arm::Already => {}
        }
        return Outcome { action: "armed", patch: Some(kind), fails: st.fails };
    }
    let why = if own && crash_threshold > 0.0 { "crash" } else { "boot" };
    restore_with(b, st.fails, saved, why)
}

/// _restoreWith of a patch in memory (disarmTarget): this boot's start runs
/// stock, then the record is turned off, so no later start is armed
fn restore_with(b: &mut Boot, fails: f64, saved: bool, why: &str) -> Outcome {
    let n = b.t.name.clone();
    log(&if saved {
        format!("restoring the original {} after {} failed patched boots or crashes", n, num(fails))
    } else {
        format!("restoring the original {}: the boot-recovery state cannot be saved", n)
    });
    let res = if !inmem_disarm(&n) {
        Err(format!("could not remove {}", inmem_target(&n).env))
    } else {
        inmem_disable(&n, &[("by", Json::str("recovery")), ("fails", Json::Num(fails)), ("why", Json::str(why))])
            .map_err(|e| format!("the next start is stock; turning the patch off failed: {}", e))
    };
    match res {
        Err(e) => {
            log(&format!("boot recovery restore failed: {}; {} starts as it is", e, n));
            Outcome { action: "restore-failed", patch: None, fails }
        }
        Ok(()) => {
            log(&format!("turned the in-memory patch of {} off: its next start runs it as it ships; its Patch button applies it again", n));
            b.rec.clear(&b.cfg, &format!("{}: patch turned off after {} failed starts or crashes{}", n, num(fails), if why == "crash" { " (its own crash)" } else { "" }));
            Outcome { action: "restored", patch: None, fails }
        }
    }
}

fn exit_boot(b: &mut Boot) -> ! {
    b.rec.state_unlock();
    std::process::exit(0)
}

pub fn main(name: Option<String>) -> ! {
    let name = name.filter(|n| !n.is_empty()).unwrap_or_else(|| "carplay".into());
    if name != "carplay" && name != "aapd" {
        log(&format!("unknown service {}", name));
        std::process::exit(0);
    }
    let mut b = make_boot(&name);
    if needs_js(&b) {
        hand_over(&b);
    }
    /* a stop from here on ends the step before it decides, or once it has */
    unsafe { libc::signal(libc::SIGTERM, on_term as *const () as libc::sighandler_t) };
    let t0 = mono_ms();
    /* the restart records as the step found them before it waited:
     * recmgr and crashhandler delete theirs when they start, in parallel */
    let seen = restart_mtimes(&b);
    if !wait_clock(&b) {
        exit_boot(&mut b);
    }
    let r = decide(&mut b, &seen);
    log(&format!("{} boot check: {}{} in {} ms", name, r.action, r.patch.map(|p| format!(" ({} patch, {} failed)", p, num(r.fails))).unwrap_or_default(),
        (mono_ms() - t0 + 0.5).floor()));
    exit_boot(&mut b)
}
