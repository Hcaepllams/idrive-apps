// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
//! The single-threaded event loop the daemons run on, as Node's: timers
//! (setTimeout), child processes (child_process.execFile and spawn, with
//! their output read as it comes), SIGTERM and SIGINT. Every callback gets
//! the daemon's state and the loop; after each, the daemon's end of turn
//! runs (what setImmediate does for the JavaScript's locks).

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::io::{self, Read};
use std::os::unix::io::{AsRawFd, FromRawFd, RawFd};
use std::os::unix::process::{CommandExt, ExitStatusExt};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};

use crate::sys::{code_name, mono_ms, plain_err, Err};

/// What a child left: execFile's (err, stdout, stderr).
#[derive(Clone, Debug, Default)]
pub struct ExecResult {
    pub out: Vec<u8>,
    pub err_out: Vec<u8>,
    /// exit status, None when a signal ended it or it never ran
    pub code: Option<i32>,
    pub signal: Option<i32>,
    /// the timeout killed it
    pub killed: bool,
    pub spawn_err: Option<Err>,
}

impl ExecResult {
    pub fn failed(&self) -> bool {
        self.spawn_err.is_some() || self.killed || self.signal.is_some() || self.code != Some(0)
    }
    /// Node's err.message for a failed execFile
    pub fn message(&self, file: &str, args: &[String]) -> String {
        if let Some(e) = &self.spawn_err {
            return e.message.clone();
        }
        let mut cmd = file.to_string();
        for a in args {
            cmd.push(' ');
            cmd.push_str(a);
        }
        format!("Command failed: {}\n{}", cmd, String::from_utf8_lossy(&self.err_out))
    }
}

pub type TimerFn<S> = Box<dyn FnOnce(&mut S, &mut Lp<S>)>;
pub type ExecFn<S> = Box<dyn FnOnce(&mut S, &mut Lp<S>, ExecResult)>;
pub type LineFn<S> = Box<dyn FnMut(&mut S, &mut Lp<S>, &[u8])>;

pub struct ExecOpts<S> {
    pub timeout_ms: f64,
    pub kill_signal: i32,
    /// run as this uid and gid, with no supplementary groups
    pub as_user: Option<(u32, u32)>,
    /// stdout and stderr go to ours instead of being read
    pub inherit: bool,
    /// a pipe at fd 3, each of its lines to this
    pub on_fd3: Option<LineFn<S>>,
    /// stdout's lines as they come instead of kept (a line growing past
    /// out_line_max bytes is dropped)
    pub on_out_line: Option<LineFn<S>>,
    pub out_line_max: usize,
    /// stderr as it comes instead of kept
    pub on_err: Option<LineFn<S>>,
    /// the child is sent SIGTERM when this process ends (Linux)
    pub die_with_parent: bool,
}

impl<S> Default for ExecOpts<S> {
    fn default() -> Self {
        ExecOpts { timeout_ms: 0.0, kill_signal: 0, as_user: None, inherit: false, on_fd3: None, on_out_line: None, out_line_max: 0, on_err: None, die_with_parent: false }
    }
}

struct Stream {
    fd: RawFd,
    buf: Vec<u8>,
    which: u8,
}

struct Kid<S> {
    child: Child,
    streams: Vec<Stream>,
    out: Vec<u8>,
    err_out: Vec<u8>,
    exited: Option<std::process::ExitStatus>,
    killed: bool,
    timer: Option<u64>,
    on_fd3: Option<LineFn<S>>,
    on_out_line: Option<LineFn<S>>,
    out_line_max: usize,
    on_err: Option<LineFn<S>>,
    done: Option<ExecFn<S>>,
}

pub struct Lp<S> {
    timers: BTreeMap<(u64, u64), TimerFn<S>>,
    timer_due: HashMap<u64, u64>,
    kids: HashMap<u32, Kid<S>>,
    next: u64,
    on_stop: Option<fn(&mut S, &mut Lp<S>)>,
    turn_end: Option<fn(&mut S)>,
    exit_code: Option<i32>,
    deferred: VecDeque<(ExecFn<S>, ExecResult)>,
}

/* the self-pipe the signal handler writes to, and whether a stop came */
static SIG_READ: AtomicI32 = AtomicI32::new(-1);
static SIG_WRITE: AtomicI32 = AtomicI32::new(-1);
static STOP_SEEN: AtomicBool = AtomicBool::new(false);

extern "C" fn on_signal(sig: libc::c_int) {
    unsafe {
        let saved = *libc_errno();
        if sig == libc::SIGTERM || sig == libc::SIGINT {
            STOP_SEEN.store(true, Ordering::SeqCst);
        }
        let c = sig as u8;
        libc::write(SIG_WRITE.load(Ordering::SeqCst), &c as *const u8 as *const libc::c_void, 1);
        *libc_errno() = saved;
    }
}

#[cfg(target_os = "linux")]
unsafe fn libc_errno() -> *mut libc::c_int {
    libc::__errno_location()
}
#[cfg(target_os = "macos")]
unsafe fn libc_errno() -> *mut libc::c_int {
    libc::__error()
}

fn nonblock_cloexec(fd: RawFd) {
    unsafe {
        libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC);
        libc::fcntl(fd, libc::F_SETFL, libc::fcntl(fd, libc::F_GETFL) | libc::O_NONBLOCK);
    }
}

fn now_us() -> u64 {
    (mono_ms() * 1000.0) as u64
}

impl<S> Lp<S> {
    pub fn new() -> Lp<S> {
        unsafe {
            let mut p = [0 as RawFd; 2];
            if libc::pipe(p.as_mut_ptr()) == 0 {
                nonblock_cloexec(p[0]);
                nonblock_cloexec(p[1]);
                SIG_READ.store(p[0], Ordering::SeqCst);
                SIG_WRITE.store(p[1], Ordering::SeqCst);
            }
            let mut sa: libc::sigaction = std::mem::zeroed();
            sa.sa_sigaction = on_signal as usize;
            sa.sa_flags = libc::SA_RESTART;
            libc::sigemptyset(&mut sa.sa_mask);
            for s in [libc::SIGCHLD, libc::SIGTERM, libc::SIGINT] {
                libc::sigaction(s, &sa, std::ptr::null_mut());
            }
            libc::signal(libc::SIGPIPE, libc::SIG_IGN);
        }
        Lp { timers: BTreeMap::new(), timer_due: HashMap::new(), kids: HashMap::new(), next: 1, on_stop: None, turn_end: None, exit_code: None, deferred: VecDeque::new() }
    }

    /// setTimeout (a delay outside 1 ms .. 2^31 - 1 ms, NaN too, is 1 ms, as
    /// Node's); its id
    pub fn after(&mut self, ms: f64, f: impl FnOnce(&mut S, &mut Lp<S>) + 'static) -> u64 {
        let id = self.next;
        self.next += 1;
        let ms = if (1.0..=2147483647.0).contains(&ms) { ms } else { 1.0 };
        let due = now_us() + (ms * 1000.0) as u64;
        self.timers.insert((due, id), Box::new(f));
        self.timer_due.insert(id, due);
        id
    }

    /// clearTimeout
    pub fn cancel(&mut self, id: u64) {
        if let Some(due) = self.timer_due.remove(&id) {
            self.timers.remove(&(due, id));
        }
    }

    pub fn on_stop(&mut self, f: fn(&mut S, &mut Lp<S>)) {
        self.on_stop = Some(f);
    }
    pub fn on_turn_end(&mut self, f: fn(&mut S)) {
        self.turn_end = Some(f);
    }
    /// process.exit, once this callback returns
    pub fn exit(&mut self, code: i32) {
        self.exit_code = Some(code);
    }

    /// whether pid is a child of ours that has not ended
    pub fn running(&self, pid: u32) -> bool {
        self.kids.get(&pid).map(|k| k.exited.is_none()).unwrap_or(false)
    }

    /// child_process.execFile (or spawn, with streamed output): done once it
    /// has ended and its output is read. Its pid, or None when it did not
    /// start (done then gets spawn_err).
    pub fn exec(&mut self, file: &str, args: &[String], mut o: ExecOpts<S>, done: impl FnOnce(&mut S, &mut Lp<S>, ExecResult) + 'static) -> Option<u32> {
        let mut cmd = Command::new(file);
        cmd.args(args).stdin(Stdio::null());
        if o.inherit {
            cmd.stdout(Stdio::inherit()).stderr(Stdio::inherit());
        } else {
            cmd.stdout(Stdio::piped()).stderr(Stdio::piped());
        }
        if let Some((uid, gid)) = o.as_user {
            cmd.uid(uid).gid(gid);
        }
        let mut fd3: Option<(RawFd, RawFd)> = None;
        if o.on_fd3.is_some() {
            let mut p = [0 as RawFd; 2];
            if unsafe { libc::pipe(p.as_mut_ptr()) } == 0 {
                unsafe {
                    libc::fcntl(p[0], libc::F_SETFD, libc::FD_CLOEXEC);
                    libc::fcntl(p[1], libc::F_SETFD, libc::FD_CLOEXEC);
                }
                fd3 = Some((p[0], p[1]));
            } else {
                let n = std::io::Error::last_os_error().raw_os_error().unwrap_or(libc::EIO);
                let mut err = plain_err(&format!("spawn {} {}", file, code_name(n)));
                err.code = code_name(n).into();
                self.deferred.push_back((Box::new(done), ExecResult { spawn_err: Some(err), ..Default::default() }));
                return None;
            }
        }
        let w = fd3.map(|p| p.1).unwrap_or(-1);
        let die = o.die_with_parent;
        let parent = unsafe { libc::getpid() };
        unsafe {
            cmd.pre_exec(move || {
                /* libuv's: default signal actions and an empty mask */
                for s in 1..32 {
                    if s != libc::SIGKILL && s != libc::SIGSTOP {
                        libc::signal(s, libc::SIG_DFL);
                    }
                }
                let mut none: libc::sigset_t = std::mem::zeroed();
                libc::sigemptyset(&mut none);
                libc::sigprocmask(libc::SIG_SETMASK, &none, std::ptr::null_mut());
                #[cfg(target_os = "linux")]
                if die && (libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGTERM) != 0 || libc::getppid() != parent) {
                    return Err(io::Error::from_raw_os_error(libc::ESRCH));
                }
                #[cfg(not(target_os = "linux"))]
                let _ = (die, parent);
                if w >= 0 {
                    /* above 9 first, so it never lands on another target */
                    let hi = libc::fcntl(w, libc::F_DUPFD_CLOEXEC, 10);
                    if hi < 0 || libc::dup2(hi, 3) < 0 {
                        return Err(io::Error::last_os_error());
                    }
                }
                Ok(())
            });
        }
        let spawned = cmd.spawn();
        if let Some((_, wfd)) = fd3 {
            unsafe { libc::close(wfd) };
        }
        let mut child = match spawned {
            Ok(c) => c,
            Err(e) => {
                if let Some((r, _)) = fd3 {
                    unsafe { libc::close(r) };
                }
                let n = e.raw_os_error().unwrap_or(libc::EIO);
                let mut err = plain_err(&format!("spawn {} {}", file, code_name(n)));
                err.code = code_name(n).into();
                let res = ExecResult { spawn_err: Some(err), ..Default::default() };
                self.deferred.push_back((Box::new(done), res));
                return None;
            }
        };
        let pid = child.id();
        let mut streams = Vec::new();
        if let Some(out) = child.stdout.take() {
            let fd = out.as_raw_fd();
            std::mem::forget(out);
            nonblock_cloexec(fd);
            streams.push(Stream { fd, buf: Vec::new(), which: 1 });
        }
        if let Some(err) = child.stderr.take() {
            let fd = err.as_raw_fd();
            std::mem::forget(err);
            nonblock_cloexec(fd);
            streams.push(Stream { fd, buf: Vec::new(), which: 2 });
        }
        if let Some((r, _)) = fd3 {
            nonblock_cloexec(r);
            streams.push(Stream { fd: r, buf: Vec::new(), which: 3 });
        }
        let timer = if o.timeout_ms > 0.0 {
            let sig = if o.kill_signal == 0 { libc::SIGTERM } else { o.kill_signal };
            Some(self.after(o.timeout_ms, move |_s, lp| {
                if let Some(k) = lp.kids.get_mut(&pid) {
                    if k.exited.is_none() {
                        k.killed = true;
                        unsafe { libc::kill(pid as libc::pid_t, sig) };
                    }
                }
            }))
        } else {
            None
        };
        self.kids.insert(pid, Kid {
            child,
            streams,
            out: Vec::new(),
            err_out: Vec::new(),
            exited: None,
            killed: false,
            timer,
            on_fd3: o.on_fd3.take(),
            on_out_line: o.on_out_line.take(),
            out_line_max: o.out_line_max,
            on_err: o.on_err.take(),
            done: Some(Box::new(done)),
        });
        Some(pid)
    }

    fn turn(&mut self, s: &mut S) {
        if let Some(f) = self.turn_end {
            f(s);
        }
        if let Some(c) = self.exit_code {
            use std::io::Write;
            let _ = std::io::stdout().flush();
            let _ = std::io::stderr().flush();
            std::process::exit(c);
        }
    }

    /// reads what a stream holds; false at its end
    fn drain(&mut self, s: &mut S, pid: u32, idx: usize) -> bool {
        let mut chunk = [0u8; 16384];
        loop {
            let (fd, which) = match self.kids.get(&pid) {
                Some(k) if idx < k.streams.len() && k.streams[idx].fd >= 0 => (k.streams[idx].fd, k.streams[idx].which),
                _ => return false,
            };
            let mut f = unsafe { std::fs::File::from_raw_fd(fd) };
            let r = f.read(&mut chunk);
            std::mem::forget(f);
            match r {
                Ok(0) => {
                    if let Some(k) = self.kids.get_mut(&pid) {
                        unsafe { libc::close(fd) };
                        k.streams[idx].fd = -1;
                    }
                    return false;
                }
                Ok(n) => self.feed(s, pid, idx, which, &chunk[..n]),
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => return true,
                Err(_) => {
                    if let Some(k) = self.kids.get_mut(&pid) {
                        unsafe { libc::close(fd) };
                        k.streams[idx].fd = -1;
                    }
                    return false;
                }
            }
        }
    }

    fn feed(&mut self, s: &mut S, pid: u32, idx: usize, which: u8, data: &[u8]) {
        let k = match self.kids.get_mut(&pid) {
            Some(k) => k,
            None => return,
        };
        if which == 2 {
            if let Some(mut f) = k.on_err.take() {
                f(s, self, data);
                self.turn(s);
                if let Some(k) = self.kids.get_mut(&pid) {
                    k.on_err = Some(f);
                }
            } else {
                k.err_out.extend_from_slice(data);
            }
            return;
        }
        let lines = (which == 3 && k.on_fd3.is_some()) || (which == 1 && k.on_out_line.is_some());
        if !lines {
            k.out.extend_from_slice(data);
            return;
        }
        k.streams[idx].buf.extend_from_slice(data);
        let mut cb = if which == 3 { k.on_fd3.take() } else { k.on_out_line.take() };
        let max = k.out_line_max;
        loop {
            let line = {
                let k = match self.kids.get_mut(&pid) {
                    Some(k) => k,
                    None => break,
                };
                let b = &mut k.streams[idx].buf;
                match b.iter().position(|&c| c == b'\n') {
                    Some(nl) => {
                        let l: Vec<u8> = b.drain(..=nl).collect();
                        l[..l.len() - 1].to_vec()
                    }
                    None => {
                        if which == 1 && max > 0 && b.len() > max {
                            b.clear();
                        }
                        break;
                    }
                }
            };
            if let Some(f) = cb.as_mut() {
                f(s, self, &line);
                self.turn(s);
            }
        }
        if let Some(k) = self.kids.get_mut(&pid) {
            if which == 3 {
                k.on_fd3 = cb;
            } else {
                k.on_out_line = cb;
            }
        }
    }

    fn reap(&mut self, s: &mut S) {
        let pids: Vec<u32> = self.kids.keys().copied().collect();
        for pid in pids {
            let st = match self.kids.get_mut(&pid) {
                Some(k) if k.exited.is_none() => match k.child.try_wait() {
                    Ok(Some(st)) => st,
                    _ => continue,
                },
                _ => continue,
            };
            if let Some(k) = self.kids.get_mut(&pid) {
                k.exited = Some(st);
            }
            self.finish(s, pid);
        }
    }

    fn finish(&mut self, s: &mut S, pid: u32) {
        /* what it wrote before it ended; a descendant that keeps the pipe
         * open is not waited for */
        let n = self.kids.get(&pid).map(|k| k.streams.len()).unwrap_or(0);
        for idx in 0..n {
            self.drain(s, pid, idx);
        }
        let mut k = match self.kids.remove(&pid) {
            Some(k) => k,
            None => return,
        };
        for st in &k.streams {
            if st.fd >= 0 {
                unsafe { libc::close(st.fd) };
            }
        }
        if let Some(t) = k.timer {
            self.cancel(t);
        }
        let st = k.exited.unwrap();
        let res = ExecResult {
            out: std::mem::take(&mut k.out),
            err_out: std::mem::take(&mut k.err_out),
            code: st.code(),
            signal: st.signal(),
            killed: k.killed,
            spawn_err: None,
        };
        if let Some(done) = k.done.take() {
            done(s, self, res);
        }
        self.turn(s);
    }

    pub fn run(&mut self, s: &mut S) -> ! {
        loop {
            while let Some((f, r)) = self.deferred.pop_front() {
                f(s, self, r);
                self.turn(s);
            }
            let now = now_us();
            loop {
                let key = match self.timers.keys().next() {
                    Some(k) if k.0 <= now => *k,
                    _ => break,
                };
                let f = self.timers.remove(&key).unwrap();
                self.timer_due.remove(&key.1);
                f(s, self);
                self.turn(s);
                while let Some((f, r)) = self.deferred.pop_front() {
                    f(s, self, r);
                    self.turn(s);
                }
            }
            let mut fds = vec![libc::pollfd { fd: SIG_READ.load(Ordering::SeqCst), events: libc::POLLIN, revents: 0 }];
            let mut who = vec![(0u32, 0usize)];
            for (pid, k) in &self.kids {
                for (i, st) in k.streams.iter().enumerate() {
                    if st.fd >= 0 {
                        fds.push(libc::pollfd { fd: st.fd, events: libc::POLLIN, revents: 0 });
                        who.push((*pid, i));
                    }
                }
            }
            let timeout = if !self.deferred.is_empty() {
                0
            } else {
                match self.timers.keys().next() {
                    Some(k) => {
                        let now = now_us();
                        if k.0 <= now { 0 } else { (k.0 - now).div_ceil(1000).min(i32::MAX as u64) as i32 }
                    }
                    None => -1,
                }
            };
            let r = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, timeout) };
            if r < 0 && io::Error::last_os_error().kind() != io::ErrorKind::Interrupted {
                eprintln!("poll: {}", io::Error::last_os_error());
                std::process::exit(1);
            }
            let mut stop = false;
            if r > 0 {
                for (i, p) in fds.iter().enumerate() {
                    if p.revents == 0 {
                        continue;
                    }
                    if i == 0 {
                        let mut b = [0u8; 64];
                        let fd = SIG_READ.load(Ordering::SeqCst);
                        unsafe { while libc::read(fd, b.as_mut_ptr() as *mut libc::c_void, 64) > 0 {} }
                        if STOP_SEEN.swap(false, Ordering::SeqCst) {
                            stop = true;
                        }
                        continue;
                    }
                    let (pid, idx) = who[i];
                    self.drain(s, pid, idx);
                }
            }
            self.reap(s);
            if stop {
                if let Some(f) = self.on_stop {
                    f(s, self);
                    self.turn(s);
                }
            }
        }
    }
}

impl<S> Default for Lp<S> {
    fn default() -> Self {
        Lp::new()
    }
}
