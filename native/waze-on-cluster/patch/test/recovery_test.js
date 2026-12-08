// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
'use strict';
/**
 * Host tests for boot recovery (patch/recovery.js: the boot step and the
 * watcher), its patch record (patch/patch_record.js), shutdown_mark.sh, the
 * state file's lock and the shared remount lock (patch/remount_lock.js).
 * Each world is a folder of real files: the targets, their backups and
 * records, carplay's patch in memory (its plan and record, inmem.js, and
 * this boot's arming), the state files, the shutdown marks
 * shutdown_mark.sh writes, and a mount that flips a fake /proc/mounts.
 * carplay's patch is counted and turned off as an in-memory arm; a patch
 * of ours found in carplay's file is put back at the boot step at once;
 * aapd's patch is on disk. Only systemd (the service's runs, the system's
 * state, a start) is faked, so the decisions run on what the unit would
 * have on disk. With CARPLAY_BIN and AAPD_BIN the patchers (an earlier
 * release's for carplay, earlier_patcher.js) write real patches of copies
 * and the real boot step restores them.
 *
 *   node patch/test/recovery_test.js
 */
const assert = require('assert');
const headUnit = require('./head_unit_env.js');
const fs = require('fs');
const path = require('path');
const tmp = require('./tmp.js');
const cp = require('child_process');
const os = require('os');
const crypto = require('crypto');

/* The mount, /proc/mounts, /proc and the remount lock every restore in this
 * process uses. */
const ROOT = tmp.dir();
const MOUNTS = path.join(ROOT, 'mounts');
const MOUNT_LOG = path.join(ROOT, 'mount.log');
const ROMOUNT = 'echo "$*" >> "' + MOUNT_LOG + '"\ncase "$*" in *remount,rw*) echo "/dev/root / ext4 rw 0 0" > "' + MOUNTS +
    '";; *remount,ro*) echo "/dev/root / ext4 ro 0 0" > "' + MOUNTS + '";; esac\n';
fs.writeFileSync(path.join(ROOT, 'mount'), '#!/bin/sh\n' + ROMOUNT, { mode: 0o755 });
fs.writeFileSync(MOUNTS, '/dev/root / ext4 ro 0 0\n');
fs.mkdirSync(path.join(ROOT, 'proc'));
/* carplay's patch in memory (inmem.js): one carplay path for every world
 * (each world starts it afresh), its plan and record, and this boot's
 * arming (gone at every head-unit start). */
const CARPLAY = path.join(ROOT, 'carplay');
const INMEM_DIR = path.join(ROOT, 'inmem'), RUN_DIR = path.join(ROOT, 'run');
fs.mkdirSync(INMEM_DIR);
fs.writeFileSync(path.join(ROOT, 'libwocpatch.so'), 'lib');
fs.writeFileSync(path.join(ROOT, 'passwd'), 'root:x:0:0::/:/bin/sh\ncia_13002:x:13002:13002::/:/bin/false\n');
Object.assign(process.env, {
    WOC_MOUNT: path.join(ROOT, 'mount'), WOC_PROC_MOUNTS: MOUNTS, WOC_PROC: path.join(ROOT, 'proc'),
    WOC_REMOUNT_LOCK: path.join(ROOT, 'remount.lock'),
    WOC_CARPLAY: CARPLAY, WOC_STATE_DIR: INMEM_DIR, WOC_PRELOAD_DIR: RUN_DIR,
    WOC_PRELOAD_LIB: path.join(ROOT, 'libwocpatch.so'), WOC_PASSWD: path.join(ROOT, 'passwd'),
    /* No btime unless a test writes one: the host's own /proc/stat is no boot of the worlds'. */
    WOC_PROC_STAT: path.join(ROOT, 'no-proc-stat'),
});

const recovery = require('../recovery.js');
const record = require('../patch_record.js');
const inmem = require('../inmem.js');
const earlier = require('./earlier_patcher.js');
const watcher = require('./watcher.js');
const IP = inmem.paths('carplay');
const { Recovery, THRESHOLD, RESTORE_BOUND_MS, BOOT_BOUND_MS } = recovery;

const PATCH = path.join(__dirname, '..');
const RECOVERY_PATH = path.join(PATCH, 'recovery.js');
const MARK_SH = path.join(PATCH, 'shutdown_mark.sh');
const CARPLAY_PATCH = path.join(PATCH, 'carplay_patch.js');
const AAPD_PATCH = path.join(PATCH, 'aapd_patch.js');
const CARPLAY_BIN = process.env.CARPLAY_BIN || '';
const AAPD_BIN = process.env.AAPD_BIN || '';
const AAPD_CONF = process.env.AAPD_CONF || '';
const sha = (buf) => crypto.createHash('sha256').update(buf).digest('hex');
const ro = () => /\bro\b/.test(fs.readFileSync(MOUNTS, 'utf8'));

const tests = [];
function test(name, fn) { tests.push({ name, fn }); }

/* The watcher's clock, and the wall clock moving with it from wallBase
 * (setWall sets it, as the head unit's time being set does). */
function clock(wallBase) {
    let t = 1000000, base = wallBase || Date.now();
    const fn = () => t;
    fn.advance = (ms) => { t += ms; };
    fn.wall = () => base + t - 1000000;
    fn.setWall = (ms) => { base = ms - t + 1000000; };
    return fn;
}

/* A synthetic binary (no ELF, so no build-id): its original, and a patch of
 * a few bytes, the size of one of ours. */
function synthetic(seed, size) {
    const original = crypto.createHash('sha512').update(seed).digest();
    const out = Buffer.alloc(size || 65536);
    for (let i = 0; i < out.length; i++) out[i] = original[i % original.length] ^ (i & 0xff);
    const patched = Buffer.from(out);
    [100, 2000, 30000].forEach((o) => { patched[o] ^= 0xff; });
    return { original: out, patched };
}
const CONF = { original: Buffer.from('{"SCREENS":{"KOMBI_DISPLAY":{"DENSITY":160}}}\n'), patched: Buffer.from('{"SCREENS":{"KOMBI_DISPLAY":{"DENSITY":180}}}\n') };

/* A backup as the patchers write it: the original and its record. */
function backup(file, buf) {
    fs.writeFileSync(file + '.woc-orig', buf, { mode: 0o600 });
    fs.writeFileSync(file + '.woc-orig.json', JSON.stringify({ target: file, sha256_original: sha(buf) }));
}

/* carplay's patch in memory as patchd leaves it, for carplay's file as it
 * is: a plan and its record (on: enabled, proven, trial; off: by whom). */
function writeInmem(fields) {
    const plan = 'wocplan test\n' + JSON.stringify(fields) + '\n', buf = fs.readFileSync(CARPLAY), st = fs.statSync(CARPLAY);
    fs.writeFileSync(IP.plan, plan);
    fs.writeFileSync(IP.record, JSON.stringify(Object.assign({ v: 1, target: CARPLAY, ino: st.ino, size: st.size, mtime: st.mtime.getTime(), sha256: sha(buf),
        planSha256: sha(Buffer.from(plan)), edits: ['variant'], args: ['--panel', 'high'], at: new Date().toISOString() }, fields)) + '\n');
}
function clearInmem() {
    fs.readdirSync(INMEM_DIR).forEach((f) => { try { fs.unlinkSync(path.join(INMEM_DIR, f)); } catch (e) {} });
    cp.execFileSync('rm', ['-rf', RUN_DIR]);
}
const armedNow = () => fs.existsSync(IP.env);

/* One head unit's files and its services' runs. */
function makeWorld(opts) {
    opts = opts || {};
    const dir = fs.mkdtempSync(path.join(ROOT, 'w-'));
    ['var', 'shm', 'sin', 'sin/recmgr', 'sin/crashhandler'].forEach((d) => fs.mkdirSync(path.join(dir, d)));
    ['', '.woc-orig', '.woc-orig.json', '.woc-patch.json', '.woc-running', '.woc-tmp'].forEach((x) => { try { fs.unlinkSync(CARPLAY + x); } catch (e) {} });
    clearInmem();
    const T = recovery.targets({ state: path.join(dir, 'var', 'boot-recovery.json'), sock: path.join(dir, 'shm', 'patch.sock'),
        carplay: CARPLAY, aapd: path.join(dir, 'aapd'), aapdConf: path.join(dir, 'aapd.conf'), sin: path.join(dir, 'sin') });
    const w = { dir, T, system: 'running', recmgr: !!opts.recmgr, lockHeld: false, now: clock(opts.wallBase), events: [], logs: [], relays: [], svc: {}, bin: {},
        bootAt: undefined, crashKey: 0 };
    let nextPid = 100;
    ['carplay', 'aapd'].forEach((name) => {
        const s = w.svc[name] = { run: '', pid: 0, state: 'inactive', result: 'success', alive: new Set() };
        s.starts = () => {
            const pid = nextPid++;
            Object.assign(s, { run: name + '-run-' + pid, pid, state: 'active', result: 'success', code: '', status: '' });
            s.alive.add(pid);
            w.events.push(name + '-start:' + w.holds(name));
        };
        s.crashes = () => {
            s.alive.delete(s.pid);
            Object.assign(s, { pid: 0, state: 'failed', result: 'core-dump', code: '3', status: '11' });
            w.events.push(name + '-crash');
        };
        s.ends = (code, status) => {
            s.alive.delete(s.pid);
            Object.assign(s, { pid: 0, state: 'inactive', result: 'success', code, status });
        };
        /* The head unit goes down: /run (this boot's arming) with it. */
        s.down = () => { s.alive.clear(); Object.assign(s, { run: '', pid: 0, state: 'inactive', result: 'success' }); if (name === 'carplay') cp.execFileSync('rm', ['-rf', RUN_DIR]); };
    });
    /* What the service runs at its next start: the patch (in its file, or
     * the original with this boot's start armed) or the original. */
    w.holds = (name) => {
        let cur = null;
        try { cur = fs.readFileSync(T[name].target); } catch (e) { return 'missing'; }
        if (name === 'carplay' && cur.equals(w.bin[name].original) && armedNow()) return 'patched';
        return cur.equals(w.bin[name].original) ? 'original' : cur.equals(w.bin[name].patched) ? 'patched' : 'other';
    };
    /* The service's patch as patchd leaves it: kind 'proven' | 'unproven' |
     * 'trial' (trial: the first patch of a proven build, unproven until it
     * runs healthy), 'original' (Remove patch used), 'none' (stock, nothing
     * of ours). carplay's is in memory (its file the original); 'file-'
     * before a kind, or 'unknown' (patched, no record), is a patch of
     * carplay's file as an earlier release left it. aapd's is on disk. */
    w.install = (name, kind) => {
        if (name === 'carplay' && /^(proven|unproven|trial|original)$/.test(kind)) {
            const b = w.bin[name] = synthetic(name + kind);
            fs.writeFileSync(CARPLAY, b.original);
            fs.chmodSync(CARPLAY, 0o755);
            writeInmem(kind === 'original' ? { enabled: false, by: 'user', proven: false, trial: false }
                : { enabled: true, proven: kind === 'proven', trial: kind === 'trial' });
            return;
        }
        if (/^file-/.test(kind)) kind = kind.slice(5);
        const t = T[name], b = w.bin[name] = synthetic(name + kind);
        /* The modes the firmware ships, whatever the umask the tests run under. */
        fs.writeFileSync(t.target, kind === 'original' || kind === 'none' ? b.original : b.patched);
        fs.chmodSync(t.target, 0o755);
        if (kind !== 'none') backup(t.target, b.original);
        if (name === 'aapd') {
            fs.writeFileSync(t.files[1], kind === 'original' || kind === 'none' ? CONF.original : CONF.patched);
            fs.chmodSync(t.files[1], 0o644);
            if (kind !== 'none') backup(t.files[1], CONF.original);
        }
        if (kind === 'proven' || kind === 'unproven' || kind === 'original') record.write(t.target, { patched: kind !== 'original', proven: kind === 'proven' });
        if (kind === 'trial') record.write(t.target, { patched: true, proven: false, trial: true });
    };
    w.recovery = (name, bootId, extra) => new Recovery(Object.assign({
        target: T[name],
        bootId,
        now: w.now,
        probe: (cb) => cb(Object.assign({}, w.svc[name])),
        systemState: (cb) => cb(w.system),
        start: (cb) => { w.svc[name].starts(); cb(null); },
        /* aapd's input relays (w.relays: each call, with the starts before it) */
        freeRelays: (cb) => { w.relays.push(name + ' after ' + starts(w, name) + ' starts'); cb(w.relaysErr || null, 'freed'); },
        alive: (pid) => w.svc[name].alive.has(pid),
        recmgrLoaded: () => w.recmgr,
        lock: { tryAcquire: () => !w.lockHeld, release: () => {} },
        arm: (n) => inmem.arm(n, { preload: '', user: 'cia_13002' }),
        /* Whether the service runs its target's own file (w.runs). */
        runsTarget: () => !!w.runs,
        /* the wall clock, this boot's start by it (null: unknown) and
         * recmgr's newest crash key (null: unreadable); bootAt unset:
         * /proc/stat's, as WOC_PROC_STAT points it */
        wall: w.now.wall,
        bootTime: () => (w.bootAt === undefined ? require('../boot_id.js').bootTime() : w.bootAt),
        crashKey: () => w.crashKey,
        after: (ms, fn) => { w.now.advance(ms); if (w.onAdvance) w.onAdvance(); setImmediate(fn); },
        log: (l) => w.logs.push(l),
    }, extra || {}));
    w.state = (name) => readJson(T[name].state);
    /* The patch's record, the fields the tests read: carplay's in memory
     * while one is there, else the file's (patch_record.js). */
    w.rec = (name) => {
        const m = name === 'carplay' ? inmem.readRecord('carplay') : null;
        if (m) return { patched: m.enabled === true, proven: m.proven, trial: m.trial, by: m.by, fails: m.fails, why: m.why };
        return record.current(T[name].target);
    };
    return w;
}

function readJson(p) {
    try { return JSON.parse(fs.readFileSync(p, 'utf8')); } catch (e) { return null; }
}

const startBoot = (rec) => new Promise((resolve) => rec.startBoot(resolve));
const tick = (rec) => new Promise((resolve) => rec.tick(resolve));
const shutdown = (rec) => new Promise((resolve) => rec.onShutdown(resolve));
const starts = (w, name) => w.events.filter((e) => e.startsWith(name + '-start')).length;

/* One boot as the units order it: each boot step (its restore links a
 * running binary only, and waits for the lock, as `recovery.js boot`
 * does; bootStep, as runBoot sets it), the services' start, then the
 * watcher's own start and a tick. */
async function bootUp(w, bootId, names) {
    names = names || ['carplay'];
    const steps = {}, watchers = {};
    for (const n of names) {
        steps[n] = await startBoot(w.recovery(n, bootId, { bootStep: true, restore: (fails, cb, why) => recovery.restoreTarget(w.T[n], true, fails, cb, 1000, why) }));
        w.events.push(n + '-boot-step:' + steps[n].action);
    }
    for (const n of names) w.svc[n].starts();
    for (const n of names) {
        watchers[n] = w.recovery(n, bootId);
        await startBoot(watchers[n]);
        await tick(watchers[n]);
    }
    return { steps, watchers, step: steps[names[0]], watcher: watchers[names[0]] };
}

/* shutdown_mark.sh as var-opt-ro.service runs it at an NSM shutdown of boot:
 * each service's state as systemctl shows it (running | failed | stopped |
 * null, unreadable), and, when crash, the restart recmgr asked for.
 * systemctl's answers go to RAM (WOC_RUN_DIR here), never the state folder
 * on flash. */
function nsmShutdown(w, boot, states, crash, up) {
    const started = '\\nExecMainStartTimestampMonotonic=1234567';
    const d = w.dir, show = { running: 'ActiveState=active\\nResult=success' + started, failed: 'ActiveState=failed\\nResult=core-dump\\nExecMainCode=3\\nExecMainStatus=11' + started,
        stopped: 'ActiveState=inactive\\nResult=success\\nExecMainStartTimestampMonotonic=0',
        killed: 'ActiveState=failed\\nResult=signal\\nExecMainCode=2\\nExecMainStatus=9' + started };
    fs.writeFileSync(path.join(d, 'boot_id'), boot + '\n');
    fs.writeFileSync(path.join(d, 'uptime'), (up || 20) + '.00 50.00\n');
    fs.writeFileSync(path.join(d, 'stat'), 'cpu 1 2 3\nbtime ' + Math.floor(Date.now() / 1000 - (up || 20)) + '\n');
    const unit = (u, s) => u + ') ' + (s ? 'printf "' + show[s] + '\\n"' : 'exit 1') + ' ;;';
    const run = path.join(d, 'run'), where = path.join(d, 'where');
    fs.mkdirSync(run, { recursive: true });
    try { fs.unlinkSync(where); } catch (e) {}
    fs.writeFileSync(path.join(d, 'systemctl'), '#!/bin/sh\no=$(readlink /proc/$$/fd/1 2>/dev/null) && echo "$o" >> ' + where + '\ncase "$2" in\n' + unit('carplay.service', states.carplay) + '\n' + unit('aapd.service', states.aapd) + '\nesac\n', { mode: 0o755 });
    const info = path.join(d, 'sin', 'recmgr', 'restartInfo.xml');
    if (crash) fs.writeFileSync(info, '<restartInfo/>\n'); else try { fs.unlinkSync(info); } catch (e) {}
    const r = cp.spawnSync('sh', [MARK_SH], { env: Object.assign({}, process.env, { WOC_STATE_DIR: path.join(d, 'var'), WOC_BOOT_ID: path.join(d, 'boot_id'),
        WOC_SYSTEMCTL: path.join(d, 'systemctl'), WOC_MARK_WAIT: '2', WOC_SIN_DIR: path.join(d, 'sin'), WOC_UPTIME: path.join(d, 'uptime'),
        WOC_PROC_STAT: path.join(d, 'stat'), WOC_RUN_DIR: run }), stdio: 'ignore' });
    assert.strictEqual(r.status, 0);
    if (fs.existsSync('/proc/self/fd/1')) {
        const outs = fs.readFileSync(where, 'utf8').trim().split('\n');
        assert(outs.length === 2 && outs.every((o) => o.indexOf(run + path.sep) === 0) && fs.readdirSync(run).length === 0, outs.join(' '));
    }
    /* recmgr deletes its restart record when it starts at the next boot. */
    try { fs.unlinkSync(info); } catch (e) {}
    Object.keys(w.svc).forEach((n) => w.svc[n].down());
}

/* The services as systemctl shows them now. */
function shown(w) {
    const one = (s) => s.state === 'failed' ? 'failed' : s.state === 'active' ? 'running' : 'stopped';
    return { carplay: one(w.svc.carplay), aapd: one(w.svc.aapd) };
}

/* How a boot ends. */
const END = {
    /* The patched service crashes at start; its OnFailure= and crashhandler
     * restart the head unit before its watcher looks. */
    crashAtStart: (w, boot, name) => { w.svc[name].crashes(); nsmShutdown(w, boot, shown(w), true); },
    /* Another process crashes; recmgr restarts the head unit. */
    otherCrash: (w, boot) => nsmShutdown(w, boot, shown(w), true),
    /* An engine stop or switch-off after the healthy window. */
    switchOff: (w, boot) => nsmShutdown(w, boot, shown(w), false, 300),
    /* An NSM shutdown within the healthy window with no restart record: a
     * switch-off, or a crash restart whose record was missed. */
    shortOff: (w, boot) => nsmShutdown(w, boot, shown(w), false, 20),
    /* Power lost, or a reset with nothing recorded. */
    powerCut: (w) => Object.keys(w.svc).forEach((n) => w.svc[n].down()),
};

/* A loop: each boot ends as end does; the boot index at which the original
 * is restored, or 0 within max boots. */
async function loop(w, name, kind, end, max, names) {
    w.install(name, kind);
    for (let i = 1; i <= max; i++) {
        const { steps } = await bootUp(w, 'boot-' + i, names || [name]);
        if (steps[name].action === 'restored') return i;
        end(w, 'boot-' + i, name);
    }
    return 0;
}

/* ---- thresholds ---- */

/* aapd's own crash restores at once, whatever the patch (crashThreshold). */
for (const name of ['carplay', 'aapd']) {
    for (const [kind, at] of name === 'aapd' ? [['unproven', 2], ['proven', 2], ['unknown', 2]] : [['unproven', 4], ['proven', 6]]) {
        test(`${name}, ${kind} patch crashing at start: restored before ${name} starts, at boot ${at}`, async () => {
            const w = makeWorld();
            assert.strictEqual(await loop(w, name, kind, END.crashAtStart, 8), at);
            assert.strictEqual(w.events.filter((e) => e === name + '-start:patched').length, at - 1, 'the patch ran ' + (at - 1) + ' times');
            assert.strictEqual(w.events[w.events.length - 1], name + '-start:original', 'the boot that restored starts the original');
            assert.strictEqual(w.holds(name), 'original', 'byte for byte');
            if (name === 'aapd') assert(fs.readFileSync(w.T.aapd.files[1]).equals(CONF.original), 'aapd.conf restored too');
            assert(ro(), '/ read-only again');
            const rec = w.rec(name);
            assert.deepStrictEqual([rec.patched, rec.by, rec.fails, rec.why], [false, 'recovery', name === 'aapd' ? 1 : THRESHOLD[kind], name === 'aapd' ? 'crash' : 'boot'],
                'the record names the restore and why');
            if (name === 'carplay') assert(!armedNow() && fs.readFileSync(w.T.carplay.target).equals(w.bin.carplay.original), 'carplay\'s file never written, nothing armed');
            assert.deepStrictEqual([w.state(name).fails, w.state(name).arm], [0, null]);
            assert.strictEqual((await bootUp(w, 'boot-after', [name])).steps[name].action, 'idle', 'nothing armed after');
        });
    }
}

test('a process runs a file by its exe, or by mapping it (a translator such as Rosetta); a link to it is held', () => {
    const dir = tmp.dir();
    try {
        const file = path.join(dir, 'carplay'), other = path.join(dir, 'translator'), link = path.join(dir, 'carplay.woc-running');
        fs.writeFileSync(file, 'binary');
        fs.writeFileSync(other, 'translator');
        fs.mkdirSync(path.join(dir, 'proc', '101'), { recursive: true });
        fs.symlinkSync(other, path.join(dir, 'proc', '101', 'exe'));
        process.env.WOC_PROC = path.join(dir, 'proc');
        delete require.cache[require.resolve('../remount_lock.js')];
        const lock = require('../remount_lock.js');
        const st = { dev: 0xfd01, ino: 4242 };
        fs.writeFileSync(path.join(dir, 'proc', '101', 'maps'), '7f0000000000-7f0000001000 r-xp 00000000 fd:01 4243      /other\n' +
            '7f0000001000-7f0000002000 r-xp 00000000 fd:02 4242      /elsewhere\n');
        assert.strictEqual(lock.runs(st), false, 'another inode, or the inode number on another device, mapped: not running it');
        fs.appendFileSync(path.join(dir, 'proc', '101', 'maps'), `555555554000-555555c31000 r-xp 00000000 fd:01 4242      ${file}\n`);
        assert.strictEqual(lock.runs(st), true, 'the inode mapped, its exe the translator: running it');
        assert.strictEqual(lock.inUse(file), false, 'neither exe nor maps name the file');
        fs.linkSync(file, link);
        fs.unlinkSync(path.join(dir, 'proc', '101', 'exe'));
        fs.symlinkSync(link, path.join(dir, 'proc', '101', 'exe'));
        assert.strictEqual(lock.inUse(file), true, 'its exe is the file: running it');
        fs.writeFileSync(file + '.new', 'patched');
        fs.renameSync(file + '.new', file);
        assert.strictEqual(lock.holds(link, file), true, 'the link to the running inode, replaced on disk, is held');
    } finally {
        delete process.env.WOC_PROC;
        delete require.cache[require.resolve('../remount_lock.js')];
        cp.execFileSync('rm', ['-rf', dir]);
    }
});

test('a failure another process causes counts: unproven restored at boot 4, proven at boot 6', async () => {
    for (const [kind, at] of [['unproven', 4], ['proven', 6]]) {
        const w = makeWorld();
        assert.strictEqual(await loop(w, 'carplay', kind, END.otherCrash, 8), at, kind);
        assert(!w.events.includes('carplay-crash'), 'carplay itself never crashed');
    }
});

test('a crash of the patched service counts even when its watcher saw it and the system then stopped in order', async () => {
    const w = makeWorld();
    w.install('carplay', 'proven');
    for (const boot of ['A', 'B', 'C', 'D', 'E']) {
        const { watcher } = await bootUp(w, boot);
        w.svc.carplay.crashes();
        w.now.advance(5000);
        assert.strictEqual((await tick(watcher)).action, 'crash');
        w.system = 'stopping';
        await shutdown(watcher);
        w.system = 'running';
        w.svc.carplay.down();
    }
    assert.strictEqual((await bootUp(w, 'F')).step.action, 'restored');
});

/* ---- a first patch on trial ---- */

const whenRestored = (rec) => new Promise((resolve) => rec.whenRestored(resolve));
const mountLog = () => fs.existsSync(MOUNT_LOG) ? fs.readFileSync(MOUNT_LOG, 'utf8') : '';
const recordOf = (w) => { const r = w.rec('carplay'); return r && { patched: r.patched, proven: r.proven, trial: r.trial }; };

test('a first patch on trial crashing at start: restored before carplay starts, at boot 4, as an unproven one', async () => {
    const w = makeWorld();
    w.runs = true;
    assert.strictEqual(await loop(w, 'carplay', 'trial', END.crashAtStart, 8), 4);
    assert.strictEqual(w.holds('carplay'), 'original');
});

test('a first patch on trial that fails before its healthy minute stays on trial, and is restored after three failed starts', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'trial');
    const { watcher } = await bootUp(w, 'A');
    w.now.advance(59000);
    assert.strictEqual((await tick(watcher)).action, 'watch');
    assert.deepStrictEqual(recordOf(w), { patched: true, proven: false, trial: true }, 'still on trial');
    END.crashAtStart(w, 'A', 'carplay');
    for (const boot of ['B', 'C']) {
        assert.strictEqual((await bootUp(w, boot)).step.action, 'armed', boot);
        END.crashAtStart(w, boot, 'carplay');
    }
    assert.strictEqual((await bootUp(w, 'D')).step.action, 'restored');
    assert.strictEqual(w.holds('carplay'), 'original');
});

test('a first patch on trial that runs healthy a minute is recorded proven; then it takes five failed starts', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'trial');
    const tgt = w.T.carplay.target, st0 = fs.statSync(tgt), sha0 = sha(fs.readFileSync(tgt));
    const { step, watcher } = await bootUp(w, 'A');
    assert.deepStrictEqual([step.action, step.patch], ['armed', 'unproven']);
    fs.writeFileSync(MOUNT_LOG, '');
    w.now.advance(61000);
    assert.strictEqual((await tick(watcher)).action, 'confirmed');
    await whenRestored(watcher);
    assert.deepStrictEqual(recordOf(w), { patched: true, proven: true, trial: false }, 'recorded proven');
    const st1 = fs.statSync(tgt);
    assert.deepStrictEqual([st1.ino, st1.size, st1.mtime.getTime(), sha(fs.readFileSync(tgt))], [st0.ino, st0.size, st0.mtime.getTime(), sha0], 'carplay untouched');
    assert.strictEqual(mountLog(), '', 'its record is on /var/opt: nothing remounted');
    assert(ro(), '/ read-only');
    assert(w.logs.some((l) => /ran its patch healthy: the patch is recorded proven/.test(l)), w.logs.join('\n'));
    fs.writeFileSync(MOUNT_LOG, '');
    for (let i = 0; i < 30; i++) { w.now.advance(1000); await tick(watcher); }
    assert.strictEqual(mountLog(), '', 'settled: nothing more this run');
    END.switchOff(w, 'A');
    const b = await bootUp(w, 'B');
    assert.deepStrictEqual([b.step.action, b.step.patch, b.step.fails], ['armed', 'proven', 0], 'armed as a proven patch');
    END.crashAtStart(w, 'B', 'carplay');
    for (const boot of ['C', 'D', 'E', 'F']) {
        assert.strictEqual((await bootUp(w, boot)).step.action, 'armed', 'fewer than five failed starts do not restore it');
        END.crashAtStart(w, boot, 'carplay');
    }
    assert.strictEqual((await bootUp(w, 'G')).step.action, 'restored', 'five do');
});

test('a patch on trial is not recorded proven for a run of another file (a change waits for the next start)', async () => {
    const w = makeWorld();
    w.runs = false;
    w.install('carplay', 'trial');
    const { watcher } = await bootUp(w, 'A');
    fs.writeFileSync(MOUNT_LOG, '');
    w.now.advance(61000);
    assert.strictEqual((await tick(watcher)).action, 'watch', 'a run of another file confirms nothing');
    for (let i = 0; i < 5; i++) { w.now.advance(1000); await tick(watcher); }
    assert.deepStrictEqual(recordOf(w), { patched: true, proven: false, trial: true });
    assert.strictEqual(mountLog(), '', 'no remount');
    /* The next run (patchd restarted carplay onto the file on disk) is. */
    w.svc.carplay.ends('2', '9');
    fs.writeFileSync(w.T.carplay.killed, w.svc.carplay.run + '\n');
    w.now.advance(5000);
    await tick(watcher);
    w.svc.carplay.starts();
    w.runs = true;
    w.now.advance(5000);
    await tick(watcher);
    w.now.advance(61000);
    assert.strictEqual((await tick(watcher)).action, 'confirmed', 'the run of the patch confirms the boot');
    await whenRestored(watcher);
    assert.deepStrictEqual(recordOf(w), { patched: true, proven: true, trial: false }, 'the new run\'s healthy minute records it');
    assert(ro());
});

test('a patch on trial whose record cannot be written now (patchd holds the remount lock) is tried again a minute later', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'trial');
    const { watcher } = await bootUp(w, 'A');
    fs.writeFileSync(process.env.WOC_REMOUNT_LOCK, 'patchd\n');
    try {
        fs.writeFileSync(MOUNT_LOG, '');
        w.now.advance(61000);
        assert.strictEqual((await tick(watcher)).action, 'confirmed');
        await whenRestored(watcher);
        assert.deepStrictEqual(recordOf(w), { patched: true, proven: false, trial: true });
        assert(w.logs.some((l) => /recording it proven failed: remount lock held; deferring; trying again in 60 s/.test(l)), w.logs.join('\n'));
        for (let i = 0; i < 50; i++) { w.now.advance(1000); await tick(watcher); }
        assert.strictEqual(mountLog(), '', 'not tried again within the minute, nothing remounted');
    } finally { fs.unlinkSync(process.env.WOC_REMOUNT_LOCK); }
    for (let i = 0; i < 11; i++) { w.now.advance(1000); await tick(watcher); await whenRestored(watcher); }
    assert.deepStrictEqual(recordOf(w), { patched: true, proven: true, trial: false });
    assert(ro() && !fs.existsSync(process.env.WOC_REMOUNT_LOCK), '/ read-only, the lock released');
});

test('a patch on trial that crashed in this boot is not recorded proven by a later healthy run, also when its restore failed', async () => {
    const w = makeWorld({ recmgr: true });
    w.runs = true;
    w.install('carplay', 'trial');
    const watcher = w.recovery('carplay', 'A', { disarm: (fails, cb) => cb(new Error('could not remove the env file')) });
    await startBoot(watcher);
    w.svc.carplay.starts();
    await tick(watcher);
    w.svc.carplay.crashes();
    w.now.advance(1000);
    const crash = await tick(watcher);
    assert.deepStrictEqual([crash.action, crash.restore], ['crash', 'restore-failed'], 'restored at 1, and the restore failed');
    w.svc.carplay.starts();
    for (let i = 0; i < 3; i++) { w.now.advance(5000); await tick(watcher); }
    fs.writeFileSync(MOUNT_LOG, '');
    w.now.advance(61000);
    await tick(watcher);
    await whenRestored(watcher);
    for (let i = 0; i < 5; i++) { w.now.advance(1000); await tick(watcher); }
    assert.deepStrictEqual(recordOf(w), { patched: true, proven: false, trial: true }, 'still on trial');
    assert.strictEqual(mountLog(), '', 'nothing remounted for it');
    assert(w.logs.some((l) => /this boot is not clean \(failed starts and crashes 3\): the patch stays on trial/.test(l)), w.logs.join('\n'));
});

test('a patch on trial with failed starts counted before this boot (its restore failed) is not recorded proven', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'trial');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: THRESHOLD.unproven, unknown: 0, arm: null }));
    const watcher = w.recovery('carplay', 'B', { disarm: (fails, cb) => cb(new Error('could not remove the env file')) });
    assert.strictEqual((await startBoot(watcher)).action, 'restore-failed');
    w.svc.carplay.starts();
    await tick(watcher);
    w.now.advance(61000);
    await tick(watcher);
    await whenRestored(watcher);
    assert.deepStrictEqual(recordOf(w), { patched: true, proven: false, trial: true });
    assert(w.logs.some((l) => /not clean \(failed starts and crashes 3\)/.test(l)), w.logs.join('\n'));
});

test('a stop while a patch on trial is recorded proven waits for the write', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'trial');
    let finish = null;
    const watcher = w.recovery('carplay', 'A', { prove: (cb) => { finish = cb; } });
    await startBoot(watcher);
    w.svc.carplay.starts();
    await tick(watcher);
    w.now.advance(61000);
    await tick(watcher);
    assert(finish, 'the write started');
    let stopped = false;
    watcher.whenRestored(() => { stopped = true; });
    assert.strictEqual((await tick(watcher)).action, 'skip', 'nothing else meanwhile');
    assert.strictEqual(stopped, false, 'the stop waits');
    finish(null, true);
    assert.strictEqual(stopped, true, 'then goes');
});

test('a patch recorded proven (by the watcher) or unproven, and one turned off, are left as they are at the healthy minute', async () => {
    for (const kind of ['proven', 'unproven', 'original']) {
        const w = makeWorld();
        w.runs = true;
        w.install('carplay', kind);
        const before = fs.readFileSync(IP.record, 'utf8');
        const { watcher } = await bootUp(w, 'A');
        fs.writeFileSync(MOUNT_LOG, '');
        w.now.advance(61000);
        await tick(watcher);
        await whenRestored(watcher);
        assert.strictEqual(fs.readFileSync(IP.record, 'utf8'), before, kind + ': the record as it was');
        assert.strictEqual(mountLog(), '', kind + ': no remount');
    }
});

/* ---- no false restores ---- */

test('a switch-off after the healthy window, every boot, never restores, even unproven', async () => {
    const w = makeWorld();
    assert.strictEqual(await loop(w, 'carplay', 'unproven', END.switchOff, 6), 0);
    assert.strictEqual(w.state('carplay').fails, 0);
});

test('a shutdown within the healthy window with no restart record is a boot with no record: a loop whose records are missed is still caught', async () => {
    for (const [kind, at] of [['unproven', 7], ['proven', 11]]) {
        const w = makeWorld();
        assert.strictEqual(await loop(w, 'carplay', kind, END.shortOff, 12), at, kind);
        const x = makeWorld();
        x.install('carplay', kind);
        await bootUp(x, 'A');
        END.shortOff(x, 'A');
        assert.strictEqual((await bootUp(x, 'B')).step.action, 'armed', kind + ': one restores nothing');
        assert.deepStrictEqual([x.state('carplay').fails, x.state('carplay').unknown], [0, 1]);
    }
});

test('a state written before the counting rules (no unknown) starts its counts again', async () => {
    const w = makeWorld();
    w.install('carplay', 'unproven');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: 1, arm: null, starts: null, ended: null }));
    const r = await startBoot(w.recovery('carplay', 'A'));
    assert.deepStrictEqual([r.action, r.fails], ['armed', 0]);
    assert.strictEqual(w.holds('carplay'), 'patched');
});

test('proven: five failed boots with no healthy boot between restore; a healthy boot between does not', async () => {
    for (const healthyBetween of [false, true]) {
        const w = makeWorld();
        w.runs = true;
        w.install('carplay', 'proven');
        for (let i = 0; i < THRESHOLD.proven + (healthyBetween ? 1 : 0); i++) {
            const b = await bootUp(w, 'boot-' + i);
            assert.strictEqual(b.step.action, 'armed', 'boot ' + i);
            if (healthyBetween && i === 1) { w.now.advance(61000); await tick(b.watcher); END.switchOff(w, 'boot-' + i); }
            else END.otherCrash(w, 'boot-' + i);
        }
        assert.strictEqual((await bootUp(w, 'last')).step.action, healthyBetween ? 'armed' : 'restored', 'healthy between: ' + healthyBetween);
    }
});

test('a boot the patched service never ran in counts nothing, whatever ended it', async () => {
    const w = makeWorld();
    w.install('carplay', 'unproven');
    await startBoot(w.recovery('carplay', 'A'));   /* armed; the restart came before carplay started */
    nsmShutdown(w, 'A', { carplay: 'stopped', aapd: 'stopped' }, true);
    const r = await startBoot(w.recovery('carplay', 'B'));
    assert.deepStrictEqual([r.action, r.fails], ['armed', 0]);
    w.svc.carplay.starts();
    const watcher = w.recovery('carplay', 'B');
    await tick(watcher);   /* seen running, then stopped cleanly */
    w.svc.carplay.ends('1', '0');
    nsmShutdown(w, 'B', { carplay: 'stopped', aapd: 'stopped' }, true);
    assert.deepStrictEqual([(await startBoot(w.recovery('carplay', 'C'))).action, w.state('carplay').fails], ['armed', 1], 'once it ran, the restart counts');
});

test('a restart the user asked for is not a failure: patchd\'s record, or the watcher stopped while the system stops', async () => {
    const w = makeWorld();
    w.install('carplay', 'unproven');
    await bootUp(w, 'A');
    fs.writeFileSync(w.T.carplay.restart, 'A\n');   /* patchd's reboot command; the watcher never got a SIGTERM */
    END.powerCut(w);
    const { watcher } = await bootUp(w, 'B');
    assert.strictEqual(w.state('carplay').fails, 0, 'patchd recorded the restart');
    w.system = 'stopping';
    await shutdown(watcher);
    w.system = 'running';
    END.powerCut(w);
    assert.strictEqual((await bootUp(w, 'C')).step.action, 'armed', 'the watcher saw the orderly stop');
    assert.strictEqual(w.state('carplay').fails, 0);
});

test('the Store\'s restarts (the deploy tool\'s restart-requested) never count, also within the healthy minute', async () => {
    for (const end of ['shortOff', 'powerCut']) {
        const w = makeWorld();
        w.install('carplay', 'unproven');
        const asked = path.join(w.dir, 'mgu-deploy', 'restart-requested');
        fs.mkdirSync(path.dirname(asked));
        assert.strictEqual(w.T.carplay.deployRestart, asked);
        for (const b of ['A', 'B', 'C', 'D']) {
            const { step } = await bootUp(w, b);
            assert.strictEqual(step.action, 'armed', end + ' ' + b);
            fs.writeFileSync(asked, b + '\n');   /* the updater, before it asks NSM for the restart */
            END[end](w, b);
        }
        await bootUp(w, 'E');
        assert.deepStrictEqual([w.state('carplay').fails, w.state('carplay').unknown], [0, 0], end + ': restarts asked for: nothing counted');
        assert(/restart asked for/.test(w.state('carplay').log.slice(-1)[0]), w.state('carplay').log.slice(-1)[0]);
    }
});

test('a boot that ends with no record is unknown: one restores nothing, two in a row count one failure', async () => {
    for (const [kind, at] of [['unproven', 7], ['proven', 11]]) {
        const w = makeWorld();
        assert.strictEqual(await loop(w, 'carplay', kind, END.powerCut, 12), at, kind + ': a loop that leaves no record is still caught');
        const x = makeWorld();
        x.install('carplay', kind);
        await bootUp(x, 'A');
        END.powerCut(x);
        assert.strictEqual((await bootUp(x, 'B')).step.action, 'armed', kind + ': one power cut restores nothing');
        assert.deepStrictEqual([x.state('carplay').fails, x.state('carplay').unknown], [0, 1]);
        END.switchOff(x, 'B');
        await bootUp(x, 'C');
        END.powerCut(x);
        assert.strictEqual((await bootUp(x, 'D')).step.action, 'armed', kind + ': an orderly boot between breaks the row');
        assert.deepStrictEqual([x.state('carplay').fails, x.state('carplay').unknown], [0, 1]);
    }
});

test('a single unrelated crash restart within the window never removes a proven patch', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'proven');
    for (const boot of ['A', 'B', 'C', 'D']) {
        const { step, watcher } = await bootUp(w, boot);
        assert.strictEqual(step.action, 'armed', boot);
        if (boot === 'A' || boot === 'C') { END.otherCrash(w, boot); continue; }   /* a BMW process's crash, once */
        w.now.advance(61000);
        assert.strictEqual((await tick(watcher)).action, 'confirmed');
        END.switchOff(w, boot);
    }
    assert.strictEqual(inmem.kind('carplay'), 'proven', 'still on, proven');
    await bootUp(w, 'E');
    assert.deepStrictEqual([w.holds('carplay'), w.state('carplay').fails], ['patched', 0], 'D ran healthy');
});

test('with no shutdown mark, a restart record written after this boot started, or ahead of the clock, is no evidence', async () => {
    for (const where of ['this boot', 'future']) {
        const w = makeWorld();
        w.install('carplay', 'unproven');
        const info = path.join(w.dir, 'sin', 'recmgr', 'restartInfo.xml'), stat = path.join(w.dir, 'stat');
        await bootUp(w, 'A');
        END.powerCut(w);
        fs.writeFileSync(info, '<x/>');
        if (where === 'future') { const t = Date.now() / 1000 + 600; fs.utimesSync(info, t, t); }
        fs.writeFileSync(stat, 'btime ' + Math.floor(Date.now() / 1000 - (where === 'future' ? 30 : 0) - 1) + '\n');
        const was = process.env.WOC_PROC_STAT;
        process.env.WOC_PROC_STAT = stat;
        try {
            if (where === 'this boot') { const t = Date.now() / 1000 + 0.5; fs.utimesSync(info, t, t); fs.writeFileSync(stat, 'btime ' + Math.floor(Date.now() / 1000 - 2) + '\n'); }
            const { step } = await bootUp(w, 'B');
            assert.deepStrictEqual([step.action, w.state('carplay').unknown], ['armed', 1], where);
        } finally { process.env.WOC_PROC_STAT = was; }
    }
});

test('with no shutdown mark, a restart record recmgr or crashhandler wrote after the boot was armed is the evidence', async () => {
    for (const who of ['recmgr', 'crashhandler']) {
        for (const fresh of [true, false]) {
            const w = makeWorld();
            w.install('carplay', 'unproven');
            const info = path.join(w.dir, 'sin', who, 'restartInfo.xml');
            if (!fresh) { fs.writeFileSync(info, '<x/>'); const t = Date.now() / 1000 - 3600; fs.utimesSync(info, t, t); }
            await bootUp(w, 'A');
            if (fresh) fs.writeFileSync(info, '<x/>');   /* the crash; var-opt-ro never ran */
            END.powerCut(w);
            /* the next boot starts after the record */
            fs.writeFileSync(path.join(ROOT, 'no-proc-stat'), 'cpu 1 2 3\nbtime ' + Math.ceil(Date.now() / 1000) + '\n');
            let step;
            try { step = (await bootUp(w, 'B')).step; } finally { fs.unlinkSync(path.join(ROOT, 'no-proc-stat')); }
            assert.deepStrictEqual([step.action, w.state('carplay').fails], ['armed', fresh ? 1 : 0], who + (fresh ? ': written in that boot' : ': older than the boot'));
        }
    }
});

test('a healthy boot clears the counter, also one that ended with no record; a crash restart after a healthy minute of the patch in memory, or its own crash, still counts', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'proven');
    await bootUp(w, 'A');
    END.otherCrash(w, 'A');
    const { watcher } = await bootUp(w, 'B');
    assert.strictEqual(w.state('carplay').fails, 1);
    w.now.advance(30000);
    assert.strictEqual((await tick(watcher)).action, 'watch');
    w.now.advance(31000);
    assert.strictEqual((await tick(watcher)).action, 'confirmed');
    END.switchOff(w, 'B');
    const c = await bootUp(w, 'C');
    assert.strictEqual(w.state('carplay').fails, 0, 'a healthy boot: cleared');
    w.now.advance(61000);
    assert.strictEqual((await tick(c.watcher)).action, 'confirmed');
    w.svc.carplay.crashes();
    await tick(c.watcher);
    END.powerCut(w);
    await bootUp(w, 'D');
    assert.strictEqual(w.state('carplay').fails, 1, 'its own crash counts');

    const x = makeWorld();
    x.runs = true;
    x.install('carplay', 'proven');
    const xa = await bootUp(x, 'A');
    x.now.advance(61000);
    assert.strictEqual((await tick(xa.watcher)).action, 'confirmed');
    END.otherCrash(x, 'A');
    await bootUp(x, 'B');
    assert.strictEqual(x.state('carplay').fails, 1, 'healthy, then a crash restart: counted (a reset that beat the shutdown mark)');

    const y = makeWorld();
    y.runs = true;
    y.install('carplay', 'proven');
    for (const [boot, next] of [['A', 'B'], ['B', 'C']]) {
        const yb = await bootUp(y, boot);
        y.now.advance(61000);
        assert.strictEqual((await tick(yb.watcher)).action, 'confirmed', boot);
        END.powerCut(y);
        await bootUp(y, next);
        assert.deepStrictEqual([y.state('carplay').fails, y.state('carplay').unknown], [0, 0], boot + ': healthy, then no record at all: nothing counted');
    }
});

/* One boot of the patch in memory: armed, carplay up for runMs without a
 * break (the watcher ticking at the healthy minute, then every minute),
 * then ended as end does. The boot step's action. */
async function runFor(w, boot, runMs, end) {
    const { step, watcher } = await bootUp(w, boot);
    if (step.action !== 'armed') return step.action;
    w.now.advance(61000);
    await tick(watcher);
    for (let t = 61000; t < runMs; t += 60000) { w.now.advance(Math.min(60000, runMs - t)); await tick(watcher); }
    end(w, boot, 'carplay');
    return step.action;
}

/* The head unit off for ms; the next boot starts then, by the wall clock. */
function offFor(w, ms) {
    w.now.advance(ms);
    w.bootAt = w.now.wall();
}

/* Boots of runMs each, ended as end does, each followed by offMs off: the
 * boot at which the patch was turned off, or 0 within max. */
async function trips(w, kind, runMs, end, offMs, max) {
    w.install('carplay', kind);
    for (let i = 1; i <= max; i++) {
        if (await runFor(w, 'boot-' + i, runMs, end) === 'restored') return i;
        offFor(w, offMs);
    }
    return 0;
}

test('trips that run healthy and end with no record never turn the patch off, whatever the time off or the clock', async () => {
    for (const kind of ['proven', 'unproven']) {
        for (const [what, offMs, wallBase] of [['3 hours off', 3 * 3600000], ['30 s off', 30000], ['a clock before 2025', 30000, Date.UTC(2023, 7, 18)]]) {
            const w = makeWorld({ wallBase });
            w.runs = true;
            assert.strictEqual(await trips(w, kind, 2 * 60000, END.powerCut, offMs, 8), 0, kind + ', ' + what + ': 2-minute trips');
            assert.strictEqual((await bootUp(w, 'last')).step.action, 'armed', kind + ', ' + what + ': still on');
            assert.deepStrictEqual([w.state('carplay').fails, w.state('carplay').unknown], [0, 0], kind + ', ' + what + ': nothing counted');
            assert(/\(ran healthy; ended with no record\)$/.test(w.state('carplay').log.slice(-1)[0]), w.state('carplay').log.slice(-1)[0]);
        }
        /* a start never seen healthy (unlocked and locked within a minute),
         * then a trip: the trip clears the brief start's count */
        const b = makeWorld();
        b.runs = true;
        b.install('carplay', kind);
        await runFor(b, 'A', 3 * 60000, END.powerCut);
        const ba = await bootUp(b, 'B');
        b.now.advance(30000);
        await tick(ba.watcher);
        END.powerCut(b);
        await runFor(b, 'C', 3 * 60000, END.powerCut);
        assert.deepStrictEqual([b.state('carplay').fails, b.state('carplay').unknown], [0, 1], kind + ': the brief start: a start with no record');
        await bootUp(b, 'D');
        assert.deepStrictEqual([b.state('carplay').fails, b.state('carplay').unknown], [0, 0], kind + ': then a healthy trip: cleared');
    }
});

test('a run not of the patch is never confirmed: its starts that end with no record count', async () => {
    const n = makeWorld();
    n.runs = false;
    n.install('carplay', 'proven');
    for (const b of ['A', 'B']) await runFor(n, b, 2 * 60000, END.powerCut);
    await bootUp(n, 'C');
    assert.deepStrictEqual([n.state('carplay').fails, n.state('carplay').unknown, n.state('carplay').prev.confirmed], [1, 0, false],
        'a run of another file: not confirmed, counted');
});

test('a healthy run never clears the count after the service\'s own crash, a restart record, one the clock cannot place, or a crash in recmgr\'s table', async () => {
    /* its own crash after its healthy minute */
    const a = makeWorld();
    a.runs = true;
    a.install('carplay', 'proven');
    for (const b of ['A', 'B']) await runFor(a, b, 2 * 60000, END.powerCut);
    const ab = await bootUp(a, 'C');
    a.now.advance(61000);
    await tick(ab.watcher);
    a.svc.carplay.crashes();
    await tick(ab.watcher);
    END.powerCut(a);
    await bootUp(a, 'D');
    assert.strictEqual(a.state('carplay').fails, 1, 'its own crash');
    /* a restart record of recmgr or crashhandler, no mark: placed in that
     * boot by a set clock it counts as a crash restart; with the clock not
     * yet set, or kept from before the record, as a start with no record */
    for (const [who, clock, want] of [['recmgr', 'set', [1, 0]], ['crashhandler', 'set', [1, 0]], ['crashhandler', 'unset', [0, 1]], ['recmgr', 'kept', [0, 1]]]) {
        const r = makeWorld({ wallBase: Date.now() - 24 * 3600000 });
        r.runs = true;
        r.install('carplay', 'proven');
        await runFor(r, 'A', 2 * 60000, END.powerCut);
        const rb = await bootUp(r, 'B');
        assert.deepStrictEqual([r.state('carplay').fails, r.state('carplay').unknown], [0, 0], who + ' ' + clock + ': A ran healthy');
        r.now.advance(61000);
        assert.strictEqual((await tick(rb.watcher)).action, 'confirmed');
        r.now.advance(30000);
        const info = path.join(r.dir, 'sin', who, 'restartInfo.xml');
        fs.writeFileSync(info, '<x/>');
        fs.utimesSync(info, r.now.wall() / 1000, r.now.wall() / 1000);   /* the crash, in boot B */
        END.powerCut(r);
        if (clock === 'set') { r.now.advance(30000); r.bootAt = r.now.wall(); }
        if (clock === 'unset') { r.now.setWall(Date.UTC(2023, 7, 18)); r.bootAt = r.now.wall() - 3000; }
        if (clock === 'kept') { r.now.setWall(r.now.wall() - 60000); r.bootAt = r.now.wall() - 3000; }
        await startBoot(r.recovery('carplay', 'C', { bootStep: true }));
        assert.deepStrictEqual([r.state('carplay').fails, r.state('carplay').unknown], want, who + ', clock ' + clock);
        if (clock !== 'set') assert(/a restart record the clock cannot place/.test(r.state('carplay').log.slice(-1)[0]), r.state('carplay').log.slice(-1)[0]);
    }
    /* recmgr's crash table grew in that boot */
    const t = makeWorld();
    t.runs = true;
    t.crashKey = 3;
    t.install('carplay', 'proven');
    for (const b of ['A', 'B', 'C']) await runFor(t, b, 2 * 60000, END.powerCut);
    assert.strictEqual(t.state('carplay').unknown, 0, 'unchanged table: nothing counted');
    t.crashKey = 4;
    await bootUp(t, 'D');
    assert.strictEqual(t.state('carplay').unknown, 1, 'a crash in the table: a start with no record');
    assert(/a crash in recmgr's table/.test(t.state('carplay').log.slice(-1)[0]), t.state('carplay').log.slice(-1)[0]);
});

/* Run fn with aapd also configured as an in-memory patch (as on the head
 * unit), restoring inmem.TARGETS.aapd afterwards so disk-patch tests stay
 * untouched. */
async function withInmemAapd(w, kind, fn) {
    const prev = { target: inmem.TARGETS.aapd.target, inputs: inmem.TARGETS.aapd.inputs, copies: inmem.TARGETS.aapd.copies };
    try {
        const tgt = w.T.aapd.target, conf = w.T.aapd.files[1], runConf = path.join(w.dir, 'run-aapd.conf');
        const b = w.bin.aapd = synthetic('aapd-inmem-' + kind);
        fs.writeFileSync(tgt, b.original, { mode: 0o755 });
        fs.chmodSync(tgt, 0o755);
        fs.writeFileSync(conf, CONF.original, { mode: 0o644 });
        fs.chmodSync(conf, 0o644);
        inmem.TARGETS.aapd.target = tgt;
        inmem.TARGETS.aapd.inputs = [conf];
        inmem.TARGETS.aapd.copies = [{ key: 'conf', run: runConf }];
        const ap = inmem.paths('aapd'), plan = 'wocplan aapd-test\n' + kind + '\n';
        const st = fs.statSync(tgt), cst = fs.statSync(conf);
        fs.writeFileSync(ap.plan, plan);
        fs.writeFileSync(ap.copies[0].state, CONF.patched);
        fs.writeFileSync(ap.record, JSON.stringify({
            v: 3, target: tgt, ino: st.ino, size: st.size, mtime: st.mtime.getTime(), sha256: sha(b.original),
            planSha256: sha(Buffer.from(plan)), edits: ['gate'], args: ['--dpi', '180'],
            inputs: [{ file: conf, ino: cst.ino, size: cst.size, mtime: cst.mtime.getTime(), sha256: sha(CONF.original) }],
            copies: { conf: sha(CONF.patched) },
            enabled: kind !== 'original', by: kind === 'original' ? 'user' : undefined,
            proven: kind === 'proven', trial: kind === 'trial', at: new Date().toISOString(),
        }) + '\n');
        await fn();
    } finally {
        Object.assign(inmem.TARGETS.aapd, prev);
    }
}

/* Simulate a cold boot on the firmware's unset build clock (2023-08-18):
 * the boot step begins 3 s into boot; if stepAfterMs is a number, timemanager
 * steps the wall clock to realStartWall + uptime at stepAfterMs after the
 * step begins, and kernel /proc/stat btime (w.bootAt) moves with the clock to
 * realStartWall. Optional deleteRestartAtMs deletes recmgr's restartInfo.xml
 * during the wait (as recmgr does when it starts in parallel). */
async function coldBoot(w, name, bootId, realStartWall, stepAfterMs, opts) {
    opts = opts || {};
    const FAKE_BOOT = Date.UTC(2023, 7, 18, 7, 36, 45);
    const stepStartMono = w.now();
    const uptimeAtStep = 3000;
    w.now.setWall(FAKE_BOOT + uptimeAtStep);
    w.bootAt = FAKE_BOOT;
    let stepped = false, deleted = false;
    w.onAdvance = () => {
        const elapsed = w.now() - stepStartMono;
        if (opts.deleteRestartAtMs != null && !deleted && elapsed >= opts.deleteRestartAtMs) {
            deleted = true;
            try { fs.unlinkSync(path.join(w.dir, 'sin', 'recmgr', 'restartInfo.xml')); } catch (e) {}
        }
        if (stepAfterMs != null && !stepped && elapsed >= stepAfterMs) {
            stepped = true;
            w.now.setWall(realStartWall + uptimeAtStep + elapsed);
            w.bootAt = realStartWall;
        }
    };
    const r = await bootUp(w, bootId, [name]);
    w.onAdvance = null;
    return r;
}

test('cold boot where the clock is set 1 s after the boot step: the arm takes the set clock, healthy trips keep the patch on (carplay and aapd)', async () => {
    for (const name of ['carplay', 'aapd']) {
        for (const kind of ['proven', 'unproven']) {
            const w = makeWorld({ wallBase: Date.UTC(2026, 10, 29, 10, 0, 0) });
            w.runs = true;
            const run = async () => {
                let realT = Date.UTC(2026, 10, 29, 10, 0, 0);
                for (let i = 1; i <= 6; i++) {
                    const { step, watcher } = await coldBoot(w, name, 'cold-' + i, realT, 1000);
                    assert.strictEqual(step.action, 'armed', name + ' ' + kind + ' boot ' + i + ': armed');
                    assert(w.state(name).arm.at >= recovery.CLOCK_FLOOR_MS, name + ' ' + kind + ' boot ' + i + ': arm.at on real clock');
                    /* Healthy drive of 2 min, then power cut with no shutdown mark, then parked 3 h. */
                    w.now.advance(61000);
                    await tick(watcher);
                    w.now.advance(61000);
                    await tick(watcher);
                    END.powerCut(w);
                    realT = w.now.wall() + 3 * 3600000;
                }
                assert.deepStrictEqual([w.state(name).fails, w.state(name).unknown], [0, 0], name + ' ' + kind + ': nothing counted');
                assert(w.logs.some((l) => new RegExp(name + ': wall clock set after 1000 ms').test(l)), name + ' ' + kind + ': wait logged');
                assert(/\(ran healthy; ended with no record\)$/.test(w.state(name).log.slice(-1)[0]), name + ' ' + kind + ': logged');
            };
            if (name === 'carplay') { w.install('carplay', kind); await run(); }
            else await withInmemAapd(w, kind, run);
        }
    }
});

test('cold boot where the clock never sets within the wait: the step goes on, and healthy trips keep the patch on (carplay and aapd)', async () => {
    for (const name of ['carplay', 'aapd']) {
        for (const kind of ['proven', 'unproven']) {
            const w = makeWorld({ wallBase: Date.UTC(2023, 7, 18, 7, 36, 48) });
            w.runs = true;
            const run = async () => {
                for (let i = 1; i <= 6; i++) {
                    const { step, watcher } = await coldBoot(w, name, 'unset-' + i, Date.UTC(2026, 10, 29, 10, 0, 0) + i * 3 * 3600000, null);
                    assert.strictEqual(step.action, 'armed', name + ' ' + kind + ' boot ' + i);
                    w.now.advance(61000);
                    await tick(watcher);
                    END.powerCut(w);
                }
                assert.deepStrictEqual([w.state(name).fails, w.state(name).unknown], [0, 0], name + ' ' + kind + ': nothing counted');
                assert(w.logs.some((l) => new RegExp(name + ': wall clock still unset after ' + recovery.CLOCK_WAIT_MS + ' ms; continuing').test(l)), name + ' ' + kind + ': timeout logged');
            };
            if (name === 'carplay') { w.install('carplay', kind); await run(); }
            else await withInmemAapd(w, kind, run);
        }
    }
});

test('a loop resetting 5 s into each start before the clock is set still turns the patch off on the same boot (carplay and aapd)', async () => {
    for (const name of ['carplay', 'aapd']) {
        for (const [kind, expectAt] of [['proven', 11], ['unproven', 7]]) {
            /* Resets 5 s into each start before the clock ever sets. */
            const w = makeWorld({ wallBase: Date.UTC(2023, 7, 18, 7, 36, 48) });
            w.runs = true;
            const runUnset = async () => {
                let restoredAt = 0;
                for (let i = 1; i <= 12; i++) {
                    const { step } = await coldBoot(w, name, 'loop-unset-' + i, Date.UTC(2026, 10, 29, 10, 0, 0) + i * 20000, null);
                    if (step.action === 'restored') { restoredAt = i; break; }
                    w.now.advance(5000);
                    END.powerCut(w);
                }
                assert.strictEqual(restoredAt, expectAt, name + ' ' + kind + ' (unset clock): turned off on boot ' + expectAt);
            };
            if (name === 'carplay') { w.install('carplay', kind); await runUnset(); }
            else await withInmemAapd(w, kind, runUnset);
        }
    }
});

test('restart record on a cold boot whose clock sets during the wait is counted every boot, even when recmgr deletes it during the wait (carplay and aapd)', async () => {
    for (const name of ['carplay', 'aapd']) {
        for (const deleteDuringWait of [false, true]) {
            for (const [kind, expectAt] of [['proven', 6], ['unproven', 4]]) {
                const w = makeWorld({ wallBase: Date.UTC(2026, 10, 29, 10, 0, 0) });
                w.runs = true;
                const run = async () => {
                    let realT = Date.UTC(2026, 10, 29, 10, 0, 0), restoredAt = 0;
                    for (let i = 1; i <= 7; i++) {
                        const { step, watcher } = await coldBoot(w, name, 'rec-' + i, realT, 1000,
                            deleteDuringWait ? { deleteRestartAtMs: 200 } : {});
                        if (step.action === 'restored') { restoredAt = i; break; }
                        /* Even if the service ran healthy and was parked 3 hours, a restart record still counts. */
                        w.now.advance(61000);
                        await tick(watcher);
                        const info = path.join(w.dir, 'sin', 'recmgr', 'restartInfo.xml');
                        fs.writeFileSync(info, '<restartInfo/>\n');
                        fs.utimesSync(info, w.now.wall() / 1000, w.now.wall() / 1000);
                        END.powerCut(w);
                        realT = w.now.wall() + 3 * 3600000;
                    }
                    assert.strictEqual(restoredAt, expectAt, name + ' ' + kind + ' (deleteDuringWait=' + deleteDuringWait + '): turned off on boot ' + expectAt);
                };
                if (name === 'carplay') { w.install('carplay', kind); await run(); }
                else await withInmemAapd(w, kind, run);
            }
        }
    }
});

/* The real boot step looks at the restart records before it waits for the
 * coding or a plan (runBoot), and startBoot counts with that look: recmgr
 * deleting its restartInfo.xml meanwhile changes nothing. */
test('restart records seen at the boot step\'s start count even when recmgr deletes them before startBoot (carplay)', async () => {
    for (const deleted of [false, true]) {
        const w = makeWorld({ wallBase: Date.UTC(2026, 10, 29, 10, 0, 0) });
        w.runs = true;
        w.install('carplay', 'proven');
        let restoredAt = 0;
        for (let i = 1; i <= 8; i++) {
            const step = w.recovery('carplay', 'seen-' + i, { bootStep: true, restore: (fails, cb, why) => recovery.restoreTarget(w.T.carplay, true, fails, cb, 1000, why) });
            step._bootMtimes = w.T.carplay.restartInfo.map((f) => { try { return fs.statSync(f).mtime.getTime(); } catch (e) { return null; } })
                .filter((x) => x !== null);
            if (deleted) w.T.carplay.restartInfo.forEach((f) => { try { fs.unlinkSync(f); } catch (e) {} });
            const r = await startBoot(step);
            if (r.action === 'restored') { restoredAt = i; break; }
            w.svc.carplay.starts();
            const watcher = w.recovery('carplay', 'seen-' + i);
            await startBoot(watcher);
            w.now.advance(61000);
            await tick(watcher);
            const info = path.join(w.dir, 'sin', 'recmgr', 'restartInfo.xml');
            fs.writeFileSync(info, '<restartInfo/>\n');
            fs.utimesSync(info, w.now.wall() / 1000, w.now.wall() / 1000);
            END.powerCut(w);
            w.now.advance(30000);
            w.bootAt = w.now.wall();
        }
        assert(restoredAt > 0, 'deleted=' + deleted + ': restart records counted, turned off on boot ' + restoredAt);
        if (deleted) assert.strictEqual(restoredAt, restoredAtKept, 'the same boot as with the records kept');
        else restoredAtKept = restoredAt;
    }
});
let restoredAtKept = 0;

test('issue #290 replay: healthy drives that end with no shutdown mark, the head unit back up within a minute by its clock, keep the patch on', async () => {
    /* The starts of the 2026-11-30 logs: each ran healthy, none left a
     * shutdown mark or a restart record, and each next start read a clock
     * kept from the last shutdown, under a minute after its last healthy
     * look. */
    for (const kind of ['proven', 'unproven']) {
        const w = makeWorld({ wallBase: Date.UTC(2026, 10, 30, 11, 16, 0) });
        w.runs = true;
        w.install('carplay', kind);
        for (const [boot, runMin] of [['1b8f182f', 3], ['4c6220ae', 25], ['254e0194', 480], ['4da2c875', 70], ['4eec48db', 20]]) {
            const { step, watcher } = await bootUp(w, boot);
            assert.strictEqual(step.action, 'armed', kind + ' ' + boot);
            for (let m = 0; m < runMin; m++) { w.now.advance(60000); await tick(watcher); }
            END.powerCut(w);
            w.now.advance(30000);
            w.bootAt = w.now.wall();
        }
        assert.strictEqual((await bootUp(w, '86b2f3f7')).step.action, 'armed', kind + ': still on');
        assert.deepStrictEqual([w.state('carplay').fails, w.state('carplay').unknown], [0, 0], kind + ': nothing counted');
    }
});

test('an unpatched or refused boot step does not wait for the wall clock', async () => {
    for (const kind of ['none', 'original']) {
        const w = makeWorld({ wallBase: Date.UTC(2023, 7, 18, 7, 36, 48) });
        w.install('carplay', kind);
        const t0 = w.now();
        const step = await startBoot(w.recovery('carplay', 'idle-' + kind, { bootStep: true }));
        assert.strictEqual(step.action, 'idle', kind);
        assert.strictEqual(w.now() - t0, 0, kind + ': zero clock wait');
        assert(!w.logs.some((l) => /wall clock/.test(l)), kind + ': no clock wait log');
    }
    const r = makeWorld({ wallBase: Date.UTC(2023, 7, 18, 7, 36, 48) });
    r.install('carplay', 'proven');
    headUnit.set(headUnit.NONE);
    try {
        const t0 = r.now();
        const step = await startBoot(r.recovery('carplay', 'refused', { bootStep: true }));
        assert.strictEqual(step.action, 'restored', 'refused head unit restored immediately');
        assert.strictEqual(r.now() - t0, 0, 'refused head unit: zero clock wait');
    } finally { headUnit.set(headUnit.HIGH); }
});

test('after the healthy minute the watcher reads the state once a minute and writes nothing', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'proven');
    const { watcher } = await bootUp(w, 'A');
    let loads = 0, saves = 0;
    const load = watcher._load, save = watcher._save;
    watcher._load = function () { loads++; return load.call(this); };
    watcher._save = function () { saves++; return save.apply(this, arguments); };
    w.now.advance(61000);
    assert.strictEqual((await tick(watcher)).action, 'confirmed');
    assert.strictEqual(saves, 1, 'the healthy minute saved once');
    loads = saves = 0;
    for (let i = 0; i < 50; i++) { w.now.advance(1000); await tick(watcher); }
    assert.deepStrictEqual([loads, saves], [0, 0], 'nothing read or written within a minute');
    for (let i = 0; i < 15; i++) { w.now.advance(1000); await tick(watcher); }
    assert.deepStrictEqual([loads, saves], [1, 0], 'read again after a minute, nothing written');
});

test('a save of the state that fails says so in one line, quiet says nothing; the count is saved without the log', async () => {
    const w = makeWorld();
    w.install('carplay', 'proven');
    const rec = w.recovery('carplay', 'A');
    await startBoot(rec);
    const write = fs.writeFileSync;
    let failAll = true;
    fs.writeFileSync = function (f, data) {
        if (typeof f === 'number' && (failAll || /"log":\["/.test(String(data)))) { const e = new Error('ENOSPC: no space left on device'); e.code = 'ENOSPC'; throw e; }
        return write.apply(fs, arguments);
    };
    try {
        const st = rec._load();
        st.log = ['a line'];
        let n = w.logs.length;
        assert.strictEqual(rec._save(st, true), false);
        assert.strictEqual(w.logs.length, n, 'quiet: no line');
        assert.strictEqual(rec._save(st), false);
        assert.deepStrictEqual(w.logs.slice(n), ['could not persist state: ENOSPC: no space left on device'], 'one line');
        failAll = false;
        n = w.logs.length;
        st.log = ['a line'];
        assert.strictEqual(rec._save(st, true), true);
        assert.deepStrictEqual([w.logs.length, st.log], [n, []], 'quiet: saved without the log, no line');
        st.log = ['a line'];
        assert.strictEqual(rec._save(st), true);
        assert.deepStrictEqual(w.logs.slice(n), ['state saved without its log (ENOSPC: no space left on device)']);
    } finally { fs.writeFileSync = write; }
});

test('a run not seen as the patch\'s at one look is looked at again a minute later; a trial is recorded proven then', async () => {
    const w = makeWorld();
    w.runs = false;
    w.install('carplay', 'proven');
    const { watcher } = await bootUp(w, 'A');
    w.now.advance(61000);
    await tick(watcher);
    assert.strictEqual(w.state('carplay').arm.confirmed, false, 'not the patch\'s: not confirmed');
    w.runs = true;
    for (let i = 0; i < 61; i++) { w.now.advance(1000); await tick(watcher); }
    assert.strictEqual(w.state('carplay').arm.confirmed, true, 'the same run, now read as the patch\'s: confirmed');
    const t = makeWorld();
    t.runs = false;
    t.install('carplay', 'trial');
    const tw = (await bootUp(t, 'A')).watcher;
    t.now.advance(61000);
    await tick(tw);
    t.runs = true;
    for (let i = 0; i < 61; i++) { t.now.advance(1000); await tick(tw); }
    await whenRestored(tw);
    assert.deepStrictEqual(recordOf(t), { patched: true, proven: true, trial: false }, 'a trial read as the patch\'s at a later look: recorded proven');
});

test('recmgr\'s crash table read at the count only for a healthy start that ended with no record; unreadable then, or at the arm, tells nothing', async () => {
    /* a shutdown mark: read only at the arm */
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'proven');
    let reads = 0;
    const key = () => { reads++; return w.crashKey; };
    await runFor(w, 'A', 2 * 60000, END.switchOff);
    reads = 0;
    await startBoot(w.recovery('carplay', 'B', { bootStep: true, crashKey: key }));
    assert.strictEqual(reads, 1, 'a shutdown mark: only the arm reads it');
    /* unreadable at the count, or at the arm: no crash told, the healthy start clears */
    for (const at of ['count', 'arm']) {
        const u = makeWorld();
        u.runs = true;
        u.install('carplay', 'proven');
        if (at === 'arm') u.crashKey = null;
        await runFor(u, 'A', 2 * 60000, END.powerCut);
        u.crashKey = at === 'arm' ? 0 : null;
        await bootUp(u, 'B');
        assert.deepStrictEqual([u.state('carplay').fails, u.state('carplay').unknown], [0, 0], 'unreadable at the ' + at + ': nothing counted');
        assert(/recmgr's table unreadable/.test(u.state('carplay').log.slice(-1)[0]), u.state('carplay').log.slice(-1)[0]);
    }
});

test('recmgrCrashKey reads recmgr\'s newest crash key with sqlite3, read-only; a missing or unreadable table is null', () => {
    const has = cp.spawnSync('sqlite3', ['-version'], { stdio: 'ignore' });
    if (has.error || has.status !== 0) { process.stdout.write('     (skipped: no sqlite3)\n'); return; }
    const d = fs.mkdtempSync(path.join(ROOT, 'db-')), db = path.join(d, 'recmgr_stats.db');
    cp.execFileSync('sqlite3', [db, 'CREATE TABLE Crash(CrashKey INTEGER PRIMARY KEY AUTOINCREMENT, Timestamp DATETIME, AppID INTEGER, UserID VARCHAR (7), CrashID VARCHAR (256), LC INTEGER);']);
    assert.strictEqual(recovery.recmgrCrashKey(db), 0, 'an empty table');
    cp.execFileSync('sqlite3', [db, "INSERT INTO Crash(AppID, UserID, CrashID, LC) VALUES (1, 'guest', 'a', 0), (2, 'guest', 'b', 0), (1, 'guest', 'c', 0);"]);
    const before = fs.statSync(db).mtimeMs;
    assert.strictEqual(recovery.recmgrCrashKey(db), 3, 'three rows');
    assert.strictEqual(fs.statSync(db).mtimeMs, before, 'read-only');
    assert.strictEqual(recovery.recmgrCrashKey(path.join(d, 'none.db')), null, 'no file');
    fs.writeFileSync(path.join(d, 'junk.db'), 'not a database');
    assert.strictEqual(recovery.recmgrCrashKey(path.join(d, 'junk.db')), null, 'not a database');
    fs.mkdirSync(path.join(d, 'dir.db'));
    assert.strictEqual(recovery.recmgrCrashKey(path.join(d, 'dir.db')), null, 'a folder');
});

test('the state keeps a log of how each start was counted and of the restore, the newest 16 entries; a log that cannot be saved is dropped, never the count', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'proven');
    await runFor(w, 'boot-1', 2 * 60000, END.switchOff);
    await runFor(w, 'boot-2', 2 * 60000, END.powerCut);
    await runFor(w, 'boot-3', 2 * 60000, END.otherCrash);
    let log = w.state('carplay').log;
    assert.strictEqual(log.length, 2, JSON.stringify(log));
    assert(/boot boot-1 mark "running ran up 300"; healthy: failed 0 -> 0, no record 0 -> 0 \(ran healthy\)$/.test(log[0]), log[0]);
    assert(/boot boot-2 no shutdown mark; healthy: failed 0 -> 0, no record 0 -> 0 \(ran healthy; ended with no record\)$/.test(log[1]), log[1]);
    for (const boot of ['crash-4', 'crash-5', 'crash-6', 'crash-7']) {
        await bootUp(w, boot);
        END.otherCrash(w, boot);
    }
    assert.strictEqual((await bootUp(w, 'crash-8')).step.action, 'restored');
    log = w.state('carplay').log;
    assert(/boot boot-3 mark "running crash ran up 20"; healthy: failed 0 -> 1, no record 0 -> 0 \(ended in a restart for a crash\)$/.test(log[2]), log[2]);
    assert(/^\S+Z boot crash-8 .*: carplay: boot crash-7 mark "running crash ran up 20"; ran: failed 4 -> 5/.test(log[6]), log[6]);
    assert(/carplay: patch turned off after 5 failed starts or crashes$/.test(log[7]), log[7]);
    const st = JSON.parse(fs.readFileSync(w.T.carplay.state, 'utf8'));
    st.log = Array.from({ length: 40 }, (x, i) => 'old ' + i);
    fs.writeFileSync(w.T.carplay.state, JSON.stringify(st));
    w.install('carplay', 'proven');
    await runFor(w, 'boot-6', 61000, END.switchOff);
    await bootUp(w, 'boot-7');
    log = w.state('carplay').log;
    assert.strictEqual(log.length, 16, 'the newest 16');
    assert(/boot boot-6 /.test(log[15]) && log[0] === 'old 25', log[0] + ' ... ' + log[15]);
    /* a write with the log fails (a full file system): saved without it */
    const write = fs.writeFileSync;
    fs.writeFileSync = function (f, data) {
        if (typeof f === 'number' && /"log":\["/.test(String(data))) { const e = new Error('ENOSPC: no space left on device'); e.code = 'ENOSPC'; throw e; }
        return write.apply(fs, arguments);
    };
    try { END.powerCut(w); await bootUp(w, 'boot-8'); } finally { fs.writeFileSync = write; }
    const saved = w.state('carplay');
    assert.deepStrictEqual([saved.log, saved.arm.boot, saved.unknown], [[], 'boot-8', 1], 'the count and the arm saved, the log dropped');
});

test('the newest release reads and writes a state this version left, log and all, and counts its starts', async () => {
    const tags = require('./release_tags.js');
    if (tags.list() === null) { process.stdout.write('     (skipped: not in a git checkout)\n'); return; }
    tags.fetch('waze-on-cluster@*');
    const list = tags.list();
    /* the newest release that keeps no log */
    const rels = list.filter((t) => /^waze-on-cluster@\d+\.\d+\.\d+$/.test(t)).sort((a, b) => {
        const x = a.split('@')[1].split('.').map(Number), y = b.split('@')[1].split('.').map(Number);
        return x[0] - y[0] || x[1] - y[1] || x[2] - y[2];
    }).reverse();
    let d = null, newest = null;
    for (const tag of rels) {
        const dir = fs.mkdtempSync(path.join(ROOT, 'rel-'));
        cp.execSync('git archive "' + tag + '" native/waze-on-cluster/patch | tar -x -C "' + dir + '" --strip-components=3', { cwd: path.join(PATCH, '..', '..', '..') });
        if (!/LOG_MAX/.test(fs.readFileSync(path.join(dir, 'recovery.js'), 'utf8'))) { d = dir; newest = tag; break; }
    }
    assert(d, 'a release without the log');
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'proven');
    for (const b of ['A', 'B']) await runFor(w, b, 4 * 60000, END.powerCut);
    const before = JSON.parse(fs.readFileSync(w.T.carplay.state, 'utf8'));
    assert(before.log.length && before.arm.confirmed, 'this version left a log and a healthy arm');
    const script = 'var r = require(' + JSON.stringify(path.join(d, 'recovery.js')) + ');' +
        'var t = r.targets({ state: ' + JSON.stringify(w.T.carplay.state) + ', sock: ' + JSON.stringify(path.join(w.dir, 'shm', 'patch.sock')) +
        ', carplay: "/nonexistent", aapd: "/nonexistent", aapdConf: "/nonexistent" }).carplay;' +
        'var x = new r.Recovery({ target: t, bootId: "old-boot" }), st = x._load();' +
        'var e = { state: null, crash: false, orderly: true, neverRan: false, explained: false };' +
        'var n = r.tally(st, st.arm, e); st.fails = n.fails; st.unknown = n.unknown; st.prev = st.arm; st.arm = null;' +
        'process.stdout.write(JSON.stringify({ saved: x._save(st), n: n }));';
    const text = cp.execFileSync(process.execPath, ['-e', script], { encoding: 'utf8' }), out = JSON.parse(text.slice(text.lastIndexOf('{"saved"')));
    const after = JSON.parse(fs.readFileSync(w.T.carplay.state, 'utf8'));
    assert(out.saved && out.n.fails === 0 && out.n.unknown === 0, newest + ': counted the start: ' + JSON.stringify(out));
    assert(!('log' in after) && after.fails === 0 && after.unknown === 0, newest + ': its save keeps only what it knows: ' + JSON.stringify(after));
});

test('a plan still to make is made again only for the build it was for: after a car software update the service runs as it ships', async () => {
    if (!fs.existsSync(CARPLAY_BIN)) { console.log('     (skipped: CARPLAY_BIN not set)'); return; }
    makeWorld();
    const bin = fs.readFileSync(CARPLAY_BIN);
    fs.writeFileSync(CARPLAY, bin, { mode: 0o755 });
    inmem.planFailed('carplay', ['--panel', 'high'], 'the coding was not published yet');
    const id = require('../carplay_locate.js').buildId(bin);
    assert.strictEqual(inmem.readRecord('carplay').build, id, 'the record keeps the build-id');
    /* another build: the build-id note's last byte changed */
    const other = Buffer.from(bin), at = other.indexOf(Buffer.from(id, 'hex'));
    assert(at > 0, 'the build-id is in the file');
    other[at + 19] ^= 0xff;
    fs.writeFileSync(CARPLAY, other, { mode: 0o755 });
    const planned = await new Promise((resolve) => recovery.retryPlan('carplay', resolve, 0, 1000));
    assert.deepStrictEqual([planned, inmem.readRecord('carplay')], [false, null], 'another build: not planned, the record dropped');
    /* an earlier release's record, with no build-id: it cannot tell, so it is dropped too */
    fs.writeFileSync(CARPLAY, bin, { mode: 0o755 });
    inmem.planFailed('carplay', ['--panel', 'high'], 'the coding was not published yet');
    inmem.update('carplay', { build: undefined });
    const planned2 = await new Promise((resolve) => recovery.retryPlan('carplay', resolve, 0, 1000));
    assert.deepStrictEqual([planned2, inmem.readRecord('carplay')], [false, null], 'no build-id: not planned, the record dropped');
    clearInmem();
});

test('a plan still to make waits for a readable coding at the boot step, and the watcher plans it whatever the coding reads', async () => {
    if (!fs.existsSync(CARPLAY_BIN)) { console.log('     (skipped: CARPLAY_BIN not set)'); return; }
    makeWorld();
    fs.writeFileSync(CARPLAY, fs.readFileSync(CARPLAY_BIN), { mode: 0o755 });
    const args = ['--panel', 'high'];
    try {
        headUnit.coding(null);
        inmem.planFailed('carplay', args, 'the coding was not published yet');
        let planned = await new Promise((resolve) => recovery.retryPlan('carplay', resolve, 0, 60000));
        assert.deepStrictEqual([planned, inmem.readRecord('carplay').needsPlan], [false, true], 'boot step, no coding: not planned, still to plan');
        headUnit.coding(7, 0);
        planned = await new Promise((resolve) => recovery.retryPlan('carplay', resolve, 0, 60000));
        assert.deepStrictEqual([planned, inmem.readRecord('carplay').needsPlan], [false, true], 'boot step, a coding not yet valid: not planned, still to plan');
        headUnit.coding(7);
        planned = await new Promise((resolve) => recovery.retryPlan('carplay', resolve, 0, 60000));
        const m = inmem.readRecord('carplay');
        assert(planned && !m.needsPlan && m.enabled === true && m.coding === 7, 'boot step, coding 7: planned for it ' + JSON.stringify(m));
        clearInmem();
        headUnit.coding(null);
        inmem.planFailed('carplay', args, 'the coding was not published yet');
        planned = await new Promise((resolve) => recovery.retryPlan('carplay', resolve, 0, 60000, true));
        assert(planned && !inmem.readRecord('carplay').needsPlan && inmem.readRecord('carplay').coding === 'unreadable', 'the watcher, no coding: planned, as 7');
    } finally { headUnit.coding(7); clearInmem(); }
});

const moved = (name) => new Promise((resolve) => recovery.codingMoved(name, resolve));

test('the boot step waits for a coding published late, and a passing rewrite of the folder turns nothing off: a plan made for high_4_1 is planned again once the folder names another cluster', async () => {
    if (!fs.existsSync(CARPLAY_BIN)) { console.log('     (skipped: CARPLAY_BIN not set)'); return; }
    makeWorld();
    fs.writeFileSync(CARPLAY, fs.readFileSync(CARPLAY_BIN), { mode: 0o755 });
    try {
        headUnit.coding(7);
        const rec = await new Promise((resolve) => inmem.makePlan('carplay', ['--panel', 'high'], 60000, (e, r) => resolve(e ? e.message : r)));
        assert.strictEqual(rec.coding, 7, 'made for 7');
        headUnit.kombiDir(headUnit.KOMBI, null);
        let t0 = Date.now();
        await new Promise((resolve) => recovery.codingRead(400, resolve));
        assert(Date.now() - t0 >= 350, 'no folder: waited its bound');
        assert.strictEqual(await moved('carplay'), false, 'no folder: the plan kept');
        setTimeout(() => headUnit.kombiDir(headUnit.KOMBI, 1), 300);
        t0 = Date.now();
        await new Promise((resolve) => recovery.codingRead(5000, resolve));
        assert(Date.now() - t0 < 2000, 'published late: read as soon as it is there, ' + (Date.now() - t0) + ' ms');
        assert.strictEqual(await moved('carplay'), true, 'published late as high_35up: planned again');
        t0 = Date.now();
        await new Promise((resolve) => recovery.codingRead(5000, resolve));
        assert(Date.now() - t0 < 50, 'readable: no wait');
        /* The provider rewriting the folder: two names for a moment, then
         * high_4_1 again. The plan is kept; a rewrite to another cluster
         * turns it off. */
        clearInmem();
        headUnit.coding(7);
        await new Promise((resolve) => inmem.makePlan('carplay', ['--panel', 'high'], 60000, () => resolve()));
        fs.writeFileSync(path.join(headUnit.KOMBI, 'high_4_1.tmp'), '');
        setTimeout(() => fs.unlinkSync(path.join(headUnit.KOMBI, 'high_4_1.tmp')), 20);
        assert.strictEqual(await moved('carplay'), false, 'a passing second name: the plan kept');
        const kept = inmem.readRecord('carplay');
        assert(kept && kept.enabled === true && !kept.needsPlan, 'still enabled: ' + JSON.stringify(kept));
        fs.writeFileSync(path.join(headUnit.KOMBI, 'high_4_1.tmp'), '');
        setTimeout(() => headUnit.kombiDir(headUnit.KOMBI, 1), 20);
        assert.strictEqual(await moved('carplay'), true, 'rewritten to high_35up: planned again');
    } finally { headUnit.coding(7); clearInmem(); }
});

test('a plan records the coding it was made for; one made for another coding than the car reads is planned again for it, which refuses a coding the patch is not made for', async () => {
    if (!fs.existsSync(CARPLAY_BIN)) { console.log('     (skipped: CARPLAY_BIN not set)'); return; }
    makeWorld();
    fs.writeFileSync(CARPLAY, fs.readFileSync(CARPLAY_BIN), { mode: 0o755 });
    const args = ['--panel', 'high'];
    const planned = (c) => { headUnit.coding(c); return new Promise((resolve) => inmem.makePlan('carplay', args, 60000, (e, rec) => resolve(e ? e.message : rec))); };
    try {
        let rec = await planned(7);
        assert.deepStrictEqual([rec.coding, rec.v], [7, 1], 'made for 7');
        assert.strictEqual(await moved('carplay'), false, 'the car reads 7: kept');
        headUnit.coding(null);
        assert.strictEqual(await moved('carplay'), false, 'the coding unreadable: kept');
        headUnit.coding(1);
        assert.strictEqual(await moved('carplay'), true, 'the car reads high_35up: planned again');
        let m = inmem.readRecord('carplay');
        assert.deepStrictEqual([m.enabled, m.needsPlan, m.args, inmem.armed('carplay')], [true, true, args, false], 'a plan still to make, nothing armed');
        const again = await new Promise((resolve) => recovery.retryPlan('carplay', resolve, 0, 60000));
        assert.deepStrictEqual([again, inmem.readRecord('carplay')], [false, null], 'high_35up: the plan refused, the record gone');
        clearInmem();
        rec = await planned(null);
        assert.deepStrictEqual([rec.coding, rec.v], ['unreadable', 2], 'made while the coding could not be read: a record releases before this one do not read');
        headUnit.coding(7);
        assert.strictEqual(await moved('carplay'), false, 'then it reads 7: kept');
        headUnit.coding(9);
        assert.strictEqual(await moved('carplay'), true, 'then it reads 9: planned again');
        clearInmem();
        rec = await planned(7);
        inmem.update('carplay', { coding: undefined });
        assert.strictEqual(inmem.readRecord('carplay').coding, undefined, 'a record of a release that did not keep the coding');
        headUnit.coding(10);
        assert.strictEqual(await moved('carplay'), true, 'taken as made for 7: the car reads 10, planned again');
        clearInmem();
    } finally { headUnit.coding(7); clearInmem(); }
});

test('the original (Disable used) or no backup of ours: nothing armed, counted or restored', async () => {
    for (const kind of ['original', 'none']) {
        const w = makeWorld();
        assert.strictEqual(await loop(w, 'carplay', kind, END.crashAtStart, 4), 0, kind);
        assert.strictEqual(w.state('carplay'), null, kind + ': no state written');
        assert.strictEqual(w.holds('carplay'), 'original');
    }
});

test('a missing or corrupt state file restores nothing on its own; the boot is armed afresh', async () => {
    for (const content of [null, '', '{"fails": ', 'null\n', '[1,2]']) {
        const w = makeWorld();
        w.install('carplay', 'unproven');
        if (content !== null) fs.writeFileSync(w.T.carplay.state, content);
        END.otherCrash(w, 'A');   /* a crash restart of a boot with no record of ours */
        const r = await startBoot(w.recovery('carplay', 'B'));
        assert.deepStrictEqual([r.action, r.fails], ['armed', 0], JSON.stringify(content));
        assert.strictEqual(w.holds('carplay'), 'patched');
    }
});

test('a patch of ours found in carplay\'s file is put back at the boot step at once, whatever the count or its record, nothing armed over it, our backup dropped, and recorded as a plan to make', async () => {
    for (const [kind, rec] of [['file-proven', null], ['file-unproven', null], ['file-trial', null], ['unknown', null],
        ['unknown', '{oops'], ['unknown', '{"patched":true,"proven":false}\n']]) {
        const what = kind + (rec ? ' ' + JSON.stringify(rec) : '');
        const w = makeWorld();
        w.install('carplay', kind);
        if (rec) fs.writeFileSync(record.recordPath(w.T.carplay.target), rec);
        fs.writeFileSync(MOUNT_LOG, '');
        const { step } = await bootUp(w, 'A');
        assert.strictEqual(step.action, 'restored', what);
        assert.deepStrictEqual(w.events.slice(-1), ['carplay-start:original'], what + ': put back before carplay starts');
        assert(fs.readFileSync(w.T.carplay.target).equals(w.bin.carplay.original) && !armedNow(), what + ': the original, nothing armed');
        assert(!fs.existsSync(w.T.carplay.target + '.woc-orig') && !fs.existsSync(w.T.carplay.target + '.woc-orig.json') &&
            !fs.existsSync(record.recordPath(w.T.carplay.target)), what + ': no backup or record of ours left beside it');
        const m = inmem.readRecord('carplay');
        assert.deepStrictEqual([m.enabled, m.needsPlan, m.args], [true, true, ['--panel', 'high']],
            what + ': a plan to make, for the watcher');
        assert(ro(), what + ': / read-only again');
    }
});

test('the watcher\'s and patchd\'s decisions leave a patch of ours in carplay\'s file alone; only the boot step puts it back', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    const before = fs.readFileSync(CARPLAY);
    for (const who of ['watcher', 'patchd']) {
        const r = await startBoot(w.recovery('carplay', 'A', { restore: (f, cb, why) => recovery.restoreTarget(w.T.carplay, true, f, cb, 1000, why) }));
        assert.notStrictEqual(r.action, 'restored', who);
        assert(fs.readFileSync(CARPLAY).equals(before) && fs.existsSync(CARPLAY + '.woc-orig'), who + ': the file and our backup as they were');
        assert.strictEqual(inmem.readRecord('carplay'), null, who + ': nothing recorded to plan');
    }
    const step = await startBoot(w.recovery('carplay', 'A', { bootStep: true, restore: (f, cb, why) => recovery.restoreTarget(w.T.carplay, true, f, cb, 1000, why) }));
    assert.strictEqual(step.action, 'restored', 'the boot step');
});

test('the boot step over a patch of ours in carplay\'s file beside an enabled patch in memory: put back, the plan kept and taking the original back; one the user turned off stays off', async () => {
    for (const off of [false, true]) {
        const w = makeWorld();
        w.install('carplay', off ? 'original' : 'proven');
        const b = w.bin.carplay;
        backup(CARPLAY, b.original);
        fs.writeFileSync(CARPLAY + '.new', b.patched, { mode: 0o755 });
        fs.renameSync(CARPLAY + '.new', CARPLAY);
        record.write(CARPLAY, { patched: true, proven: true });
        const step = await startBoot(w.recovery('carplay', 'A', { bootStep: true, restore: (f, cb, why) => recovery.restoreTarget(w.T.carplay, true, f, cb, 1000, why) }));
        assert.strictEqual(step.action, 'restored', 'off ' + off);
        assert(fs.readFileSync(CARPLAY).equals(b.original) && !armedNow(), 'off ' + off + ': the original, nothing armed over the patch');
        const m = inmem.readRecord('carplay');
        if (off) assert.deepStrictEqual([m.enabled, m.by, m.needsPlan], [false, 'user', undefined], 'Remove patch kept');
        else {
            assert.deepStrictEqual([m.enabled, m.needsPlan], [true, undefined], 'the enabled plan kept');
            assert.strictEqual(inmem.adopt('carplay'), true, 'it takes the original back by its SHA-256');
        }
    }
});

test('an unknown binary that is the original already: nothing written but the record', async () => {
    const w = makeWorld();
    w.install('carplay', 'unknown');
    fs.writeFileSync(w.T.carplay.target, w.bin.carplay.original);
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: THRESHOLD.unknown, unknown: 0, arm: null }));
    const r = await startBoot(w.recovery('carplay', 'A'));
    assert.strictEqual(r.action, 'idle');
    assert.deepStrictEqual([record.current(w.T.carplay.target).patched, record.current(w.T.carplay.target).by], [false, undefined], 'recorded, no restore reported');
    assert.strictEqual((await startBoot(w.recovery('carplay', 'B'))).action, 'idle', 'and not armed again');
});

test('the boot step over an unknown carplay that is the original already: our backup and record beside it go, the file untouched', async () => {
    const w = makeWorld();
    w.install('carplay', 'unknown');
    fs.writeFileSync(w.T.carplay.target, w.bin.carplay.original);
    fs.writeFileSync(w.T.carplay.target + '.woc-orig.tmp', 'cut short');
    const before = fs.statSync(w.T.carplay.target);
    await startBoot(w.recovery('carplay', 'A', { bootStep: true, restore: (f, cb, why) => recovery.restoreTarget(w.T.carplay, true, f, cb, 1000, why) }));
    assert(['', '.json', '.tmp'].every((x) => !fs.existsSync(w.T.carplay.target + '.woc-orig' + x)) && !fs.existsSync(record.recordPath(w.T.carplay.target)),
        'no backup or record of ours left');
    assert(fs.readFileSync(w.T.carplay.target).equals(w.bin.carplay.original) && fs.statSync(w.T.carplay.target).mtime.getTime() === before.mtime.getTime(), 'carplay not written');
    assert(ro(), '/ read-only again');
});

/* ---- both services ---- */

test('both patched: a failure no record explains counts for both; a crash of one counts for it alone', async () => {
    const w = makeWorld();
    w.install('carplay', 'unproven');
    w.install('aapd', 'proven');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: THRESHOLD.unproven - 1, unknown: 0, arm: null }));
    await bootUp(w, 'A', ['carplay', 'aapd']);
    END.otherCrash(w, 'A');
    const b = await bootUp(w, 'B', ['carplay', 'aapd']);
    assert.deepStrictEqual([b.steps.carplay.action, b.steps.aapd.action], ['restored', 'armed'], 'each at its own threshold');
    assert.strictEqual(w.state('aapd').fails, 1);
    w.events.length = 0;

    const x = makeWorld();
    x.install('carplay', 'proven');
    x.install('aapd', 'proven');
    await bootUp(x, 'A', ['carplay', 'aapd']);
    END.crashAtStart(x, 'A', 'aapd');
    const c = await bootUp(x, 'B', ['carplay', 'aapd']);
    assert.deepStrictEqual([c.steps.carplay.action, c.steps.aapd.action], ['armed', 'restored'], 'aapd\'s own crash restores it at once');
    assert.strictEqual(x.state('carplay').fails, 0, 'aapd\'s crash ended the boot, not carplay\'s');
});

test('a crash of the other service explains nothing once that service is not patched', async () => {
    const w = makeWorld();
    w.install('carplay', 'proven');
    w.install('aapd', 'original');
    for (const boot of ['A', 'B', 'C', 'D', 'E']) {
        await bootUp(w, boot, ['carplay', 'aapd']);
        END.crashAtStart(w, boot, 'aapd');
    }
    assert.strictEqual((await bootUp(w, 'F', ['carplay', 'aapd'])).steps.carplay.action, 'restored');
});

/* ---- the restore ---- */

test('a backup that does not match its record: refused, the service starts as it is, the next boot tries again', async () => {
    for (const damage of ['bytes', 'record']) {
        const w = makeWorld();
        w.install('carplay', 'file-unproven');
        if (damage === 'bytes') fs.appendFileSync(w.T.carplay.target + '.woc-orig', 'x');
        else fs.writeFileSync(w.T.carplay.target + '.woc-orig.json', '{}');
        fs.writeFileSync(MOUNT_LOG, '');
        const { step } = await bootUp(w, 'A');
        assert.strictEqual(step.action, 'restore-failed', damage);
        assert(/refusing the backup/.test(step.error), step.error);
        assert(w.logs.some((l) => /restore failed: refusing the backup/.test(l)), damage + ': logged');
        assert.deepStrictEqual(w.events.slice(-1), ['carplay-start:patched'], damage + ': carplay starts');
        assert.strictEqual(fs.readFileSync(MOUNT_LOG, 'utf8'), '', damage + ': / never remounted');
        END.crashAtStart(w, 'A', 'carplay');
        assert.strictEqual((await bootUp(w, 'B')).step.action, 'restore-failed', damage + ': tried again');
    }
});

test('another build than the backup\'s (a firmware update): not restored, nothing armed, the counter cleared', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: 1, unknown: 0, arm: null }));
    fs.writeFileSync(w.T.carplay.target, Buffer.concat([w.bin.carplay.patched, Buffer.alloc(16)]));
    const { step } = await bootUp(w, 'A');
    assert.notStrictEqual(step.action, 'armed', JSON.stringify(step));
    assert.strictEqual(w.holds('carplay'), 'other', 'the newer build stays');
    assert(!armedNow(), 'nothing armed');
    assert.strictEqual(w.state('carplay').fails, 0);
});

test('aapd.conf another file than its backup is left while aapd is restored', async () => {
    const w = makeWorld();
    w.install('aapd', 'unproven');
    fs.writeFileSync(w.T.aapd.files[1], '{"OTHER":1}\n');
    await bootUp(w, 'A', ['aapd']);
    END.crashAtStart(w, 'A', 'aapd');
    assert.strictEqual((await bootUp(w, 'B', ['aapd'])).step.action, 'restored');
    assert.strictEqual(w.holds('aapd'), 'original');
    assert.strictEqual(fs.readFileSync(w.T.aapd.files[1], 'utf8'), '{"OTHER":1}\n');
});

test('the restore sets carplay to 0755, leaves no temporary file, clears the pending marker and leaves / read-only', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    fs.chmodSync(w.T.carplay.target, 0o751);
    fs.writeFileSync(w.T.carplay.pending, '{"action":"apply"}\n');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: 1, unknown: 0, arm: null }));
    let outcome = null;
    await new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (err, o) => { assert.ifError(err); outcome = o; res(); }));
    assert.strictEqual(outcome, 'restored');
    assert.strictEqual(fs.statSync(w.T.carplay.target).mode & 0o777, 0o755);
    assert(!fs.existsSync(w.T.carplay.target + '.woc-tmp') && !fs.existsSync(w.T.carplay.pending) && !fs.existsSync(w.T.carplay.running));
    assert(ro());
});

test('recovery under umask 077 sets 0755 even with a restrictive temporary file and keeps ownership', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    const file = w.T.carplay.target, owner = fs.statSync(file);
    fs.chmodSync(file, 0o700);
    fs.writeFileSync(file + '.woc-tmp', 'interrupted restore', { mode: 0o600 });
    const mask = process.umask(0o077);
    try {
        await new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (err, outcome) => {
            assert.ifError(err); assert.strictEqual(outcome, 'restored'); res();
        }));
    } finally { process.umask(mask); }
    const after = fs.statSync(file);
    assert.strictEqual(after.mode & 0o7777, 0o755);
    assert.strictEqual(after.uid, owner.uid);
    assert.strictEqual(after.gid, owner.gid);
    assert.strictEqual(w.holds('carplay'), 'original');
    assert(ro());
});

/* Permissions-only damage: an original carplay, aapd or aapd.conf that lacks
 * the access its service's user needs, as a write under umask 077 leaves it. */
async function underUmask077(fn) {
    const mask = process.umask(0o077);
    try { return await fn(); } finally { process.umask(mask); }
}

test('the boot step gives a verified original at 0700 its mode back at once, whatever the count; nothing else changes', async () => {
    for (const fails of [0, 1]) {
        const w = makeWorld();
        w.install('carplay', 'file-original');
        const file = w.T.carplay.target;
        fs.chmodSync(file, 0o700);
        fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails, unknown: 0, arm: null }));
        const before = fs.statSync(file), rec = record.current(file);
        const r = await underUmask077(() => startBoot(w.recovery('carplay', 'A', { repairModes: (cb) => recovery.repairModes(w.T.carplay, 1000, cb) })));
        assert.strictEqual(r.action, 'idle');
        assert.strictEqual(r.repaired, 1);
        const after = fs.statSync(file);
        assert.strictEqual(after.mode & 0o7777, 0o755);
        assert.strictEqual(after.uid, before.uid);
        assert.strictEqual(after.gid, before.gid);
        assert.strictEqual(after.ino, before.ino);
        assert.strictEqual(w.holds('carplay'), 'original');
        assert.deepStrictEqual(record.current(file), rec);
        assert(ro());
        const again = await startBoot(w.recovery('carplay', 'B'));
        assert.strictEqual(again.action, 'idle');
        assert.strictEqual(again.repaired, undefined);
    }
});

test('the watcher\'s start repairs it too; the original\'s recorded mode and owner are the ones set', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-original');
    const file = w.T.carplay.target, st = fs.statSync(file);
    fs.writeFileSync(file + '.woc-orig.json', JSON.stringify({ target: file, sha256_original: sha(w.bin.carplay.original), mode: 0o775, uid: st.uid, gid: st.gid }));
    fs.chmodSync(file, 0o700);
    const r = await underUmask077(() => startBoot(w.recovery('carplay', 'A')));
    assert.strictEqual(r.repaired, 1);
    assert.strictEqual(fs.statSync(file).mode & 0o7777, 0o775);
});

test('aapd at 0700 and aapd.conf at 0600, each its verified original: 0755 and 0644 at the boot step', async () => {
    const w = makeWorld();
    w.install('aapd', 'original');
    fs.chmodSync(w.T.aapd.files[0], 0o700);
    fs.chmodSync(w.T.aapd.files[1], 0o600);
    const r = await underUmask077(() => startBoot(w.recovery('aapd', 'A')));
    assert.strictEqual(r.repaired, 2);
    assert.strictEqual(fs.statSync(w.T.aapd.files[0]).mode & 0o7777, 0o755);
    assert.strictEqual(fs.statSync(w.T.aapd.files[1]).mode & 0o7777, 0o644);
    assert(ro());
});

test('with no backup of ours, the proven build\'s shipped carplay at 0700 is repaired; any other file is not', async () => {
    for (const stock of [true, false]) {
        const w = makeWorld();
        w.install('carplay', 'none');
        w.T.carplay.stock = (i, cur) => stock && cur.equals(w.bin.carplay.original);
        fs.chmodSync(w.T.carplay.target, 0o700);
        const r = await startBoot(w.recovery('carplay', 'A'));
        assert.strictEqual(r.action, 'idle');
        assert.strictEqual(r.repaired, stock ? 1 : undefined);
        assert.strictEqual(fs.statSync(w.T.carplay.target).mode & 0o7777, stock ? 0o755 : 0o700);
        assert(ro());
    }
});

test('our patch at 0700 is not repaired in place: it counts, and the restore at the threshold writes the original at 0755', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-proven');
    fs.chmodSync(w.T.carplay.target, 0o700);
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: THRESHOLD.proven, unknown: 0, arm: null }));
    const r = await underUmask077(() => startBoot(w.recovery('carplay', 'A', { restore: (fails, cb) => recovery.restoreTarget(w.T.carplay, true, fails, cb, 1000) })));
    assert.strictEqual(r.repaired, undefined);
    assert.strictEqual(r.action, 'restored');
    assert.strictEqual(w.holds('carplay'), 'original');
    assert.strictEqual(fs.statSync(w.T.carplay.target).mode & 0o7777, 0o755);
    assert(ro());
});

test('the aapd restore under umask 077 writes aapd 0755 and aapd.conf 0644 over a stale temporary file', async () => {
    const w = makeWorld();
    w.install('aapd', 'unproven');
    fs.chmodSync(w.T.aapd.files[0], 0o700);
    fs.chmodSync(w.T.aapd.files[1], 0o600);
    fs.writeFileSync(w.T.aapd.files[0] + '.woc-tmp', 'cut short', { mode: 0o600 });
    await underUmask077(() => new Promise((res) => recovery.restoreTarget(w.T.aapd, true, 1, (err, o) => { assert.ifError(err); assert.strictEqual(o, 'restored'); res(); })));
    assert.strictEqual(w.holds('aapd'), 'original');
    assert(fs.readFileSync(w.T.aapd.files[1]).equals(CONF.original));
    assert.strictEqual(fs.statSync(w.T.aapd.files[0]).mode & 0o7777, 0o755);
    assert.strictEqual(fs.statSync(w.T.aapd.files[1]).mode & 0o7777, 0o644);
    assert(!fs.existsSync(w.T.aapd.files[0] + '.woc-tmp'));
    assert(ro());
});

test('the real boot step under umask 077 repairs an original carplay at 0700 before carplay starts', () => {
    const w = makeWorld();
    w.install('carplay', 'file-original');
    fs.chmodSync(w.T.carplay.target, 0o700);
    const mask = process.umask(0o077);
    let r;
    try { r = runBootStep(w, 'carplay', 'A'); } finally { process.umask(mask); }
    assert.strictEqual(r.status, 0, r.stdout + r.stderr);
    assert(/carplay boot check: idle, mode and owner set on 1 file/.test(r.stdout), r.stdout);
    assert.strictEqual(fs.statSync(w.T.carplay.target).mode & 0o7777, 0o755);
    assert(ro());
});

test('originals the service users can run and read (0555, 0444) are left alone: nothing remounted', async () => {
    for (const name of ['carplay', 'aapd']) {
        const w = makeWorld();
        w.install(name, 'original');
        fs.chmodSync(w.T[name].files[0], 0o555);
        if (name === 'aapd') fs.chmodSync(w.T.aapd.files[1], 0o444);
        const before = fs.existsSync(MOUNT_LOG) ? fs.readFileSync(MOUNT_LOG, 'utf8') : '';
        const r = await startBoot(w.recovery(name, 'A'));
        assert.strictEqual(r.repaired, undefined, name);
        assert.strictEqual(fs.statSync(w.T[name].files[0]).mode & 0o7777, 0o555);
        if (name === 'aapd') assert.strictEqual(fs.statSync(w.T.aapd.files[1]).mode & 0o7777, 0o444);
        assert.strictEqual(fs.existsSync(MOUNT_LOG) ? fs.readFileSync(MOUNT_LOG, 'utf8') : '', before, name + ': no remount');
    }
});

test('a stop during the boot step\'s mode repair waits for it: / read-only and the lock released before it exits', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-original');
    fs.chmodSync(w.T.carplay.target, 0o700);
    const mounts = path.join(w.dir, 'mounts'), lockFile = path.join(w.dir, 'remount.lock'), mount = path.join(w.dir, 'mount');
    fs.writeFileSync(mounts, '/dev/root / ext4 ro 0 0\n');
    /* remount,rw takes / read-write and returns after 1.5 s */
    fs.writeFileSync(mount, '#!' + process.execPath + '\nvar fs = require("fs"), rw = process.argv.indexOf("remount,rw") > 0;\n' +
        'fs.writeFileSync(' + JSON.stringify(mounts) + ', "/dev/root / ext4 " + (rw ? "rw" : "ro") + " 0 0\\n");\n' +
        'if (rw) setTimeout(function () {}, 1500);\n');
    fs.chmodSync(mount, 0o755);
    cp.execFileSync(mount, ['first']);   /* macOS checks a new executable at its first start */
    fs.writeFileSync(mounts, '/dev/root / ext4 ro 0 0\n');
    fs.writeFileSync(path.join(w.dir, 'boot_id'), 'A\n');
    const child = cp.spawn(process.execPath, [RECOVERY_PATH, 'boot', 'carplay'], {
        env: Object.assign({}, process.env, { WOC_CARPLAY: w.T.carplay.target, WOC_AAPD: w.T.aapd.target, WOC_AAPD_CONF: w.T.aapd.files[1],
            WOC_RECOVERY_STATE: w.T.carplay.state, WOC_PATCH_SOCK: path.join(w.dir, 'shm', 'patch.sock'), WOC_BOOT_ID: path.join(w.dir, 'boot_id'),
            WOC_MOUNT: mount, WOC_PROC_MOUNTS: mounts, WOC_REMOUNT_LOCK: lockFile }),
        stdio: ['ignore', 'pipe', 'pipe'],
    });
    let out = '';
    child.stdout.on('data', (d) => { out += d; });
    const exited = new Promise((r) => child.on('exit', (code) => r(code)));
    for (let t = Date.now(); !/\brw\b/.test(fs.readFileSync(mounts, 'utf8')) && Date.now() - t < 5000;) await new Promise((r) => setTimeout(r, 10));
    assert(/\brw\b/.test(fs.readFileSync(mounts, 'utf8')), 'the repair took / read-write: ' + out);
    child.kill('SIGTERM');
    const code = await exited;
    assert.strictEqual(code, 0, out);
    assert(/\bro\b/.test(fs.readFileSync(mounts, 'utf8')), '/ read-only again: ' + out);
    assert(!fs.existsSync(lockFile), 'the remount lock released');
    assert.strictEqual(fs.statSync(w.T.carplay.target).mode & 0o7777, 0o755);
    assert(!/boot check: (idle|armed)/.test(out), 'nothing decided after the stop: ' + out);
});

test('permissions-only recovery leaves unknown originals and firmware replacements untouched', async () => {
    for (const other of [false, true]) {
        const w = makeWorld();
        w.install('carplay', 'file-original');
        const file = w.T.carplay.target;
        if (other) fs.writeFileSync(file, require('./synthetic_carplay.js').build().buf);
        fs.chmodSync(file, 0o700);
        const before = fs.readFileSync(file);
        let outcome;
        await new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 2, (err, o) => {
            assert.ifError(err); outcome = o; res();
        }));
        assert.strictEqual(outcome, other ? 'other' : 'original');
        assert(fs.readFileSync(file).equals(before));
        assert.strictEqual(fs.statSync(file).mode & 0o7777, 0o700);
        assert(ro());
    }
});

test('the restore defers to patchd\'s remount lock, and the boot step waits for it a bounded time', async () => {
    const lock = require('../remount_lock.js');
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    assert(lock.tryAcquire());
    try {
        let err = null;
        await new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (e) => { err = e; res(); }));
        assert(err && /deferring/.test(err.message), String(err));
        const t0 = Date.now();
        await new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (e) => { err = e; res(); }, 300));
        assert(err && /held for 300 ms/.test(err.message) && Date.now() - t0 < 2000, String(err));
        assert.strictEqual(w.holds('carplay'), 'patched');
    } finally { lock.release(); }
    setTimeout(() => lock.release(), 200);
    assert(lock.tryAcquire());
    let outcome = null;
    await new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (e, o) => { assert.ifError(e); outcome = o; res(); }, 3000));
    assert.strictEqual(outcome, 'restored', 'taken once patchd let go');
});

/* A process runs file: a fake /proc/<pid>/exe holding its inode. */
function runs(pid, file) { fs.mkdirSync(path.join(ROOT, 'proc', pid)); fs.linkSync(file, path.join(ROOT, 'proc', pid, 'exe')); }
function noProcs() { fs.readdirSync(path.join(ROOT, 'proc')).forEach((p) => cp.execFileSync('rm', ['-rf', path.join(ROOT, 'proc', p)])); }

test('the patched binary a process runs stays linked so / can go read-only; the watcher links it always', async () => {
    for (const [onlyIfRunning, running] of [[true, true], [false, false], [true, false]]) {
        const w = makeWorld();
        w.install('carplay', 'file-unproven');
        const ino = fs.statSync(w.T.carplay.target).ino;
        if (running) runs('1', w.T.carplay.target);
        try {
            await new Promise((res) => recovery.restoreTarget(w.T.carplay, onlyIfRunning, 1, (e) => { assert.ifError(e); res(); }));
            const linked = fs.existsSync(w.T.carplay.running) ? fs.statSync(w.T.carplay.running).ino : null;
            assert.strictEqual(linked, running || !onlyIfRunning ? ino : null, JSON.stringify([onlyIfRunning, running]));
            assert.strictEqual(w.holds('carplay'), 'original');
        } finally { noProcs(); }
    }
});

test('with processes running both the target and its link, the restore waits for the next boot', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    fs.writeFileSync(w.T.carplay.running, 'an older binary\n');
    runs('1', w.T.carplay.running);
    runs('2', w.T.carplay.target);
    try {
        let err = null;
        await new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (e) => { err = e; res(); }));
        assert(err && /deferring/.test(err.message));
        assert.strictEqual(w.holds('carplay'), 'patched');
    } finally { noProcs(); }
});

test('a remount that leaves / writable is reported', async () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    const mount = path.join(ROOT, 'mount'), body = fs.readFileSync(mount, 'utf8');
    fs.writeFileSync(mount, '#!/bin/sh\ncase "$*" in *remount,rw*) echo "/dev/root / ext4 rw 0 0" > "' + MOUNTS + '";; esac\n');
    try {
        let err = null;
        await new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (e) => { err = e; res(); }));
        assert(err && /read-write after remount/.test(err.message), String(err));
    } finally { fs.writeFileSync(mount, body); fs.writeFileSync(MOUNTS, '/dev/root / ext4 ro 0 0\n'); }
});

test('the boot step restores a patch at once when it cannot save the boot\'s record; the original it leaves alone', async () => {
    for (const kind of ['unproven', 'original']) {
        const w = makeWorld();
        w.install('carplay', kind);
        fs.mkdirSync(w.T.carplay.state + '.tmp.' + process.pid);   /* the temporary file's name is taken */
        const r = await startBoot(w.recovery('carplay', 'A', { restore: (f, cb) => recovery.restoreTarget(w.T.carplay, true, f, cb, 1000) }));
        assert.strictEqual(r.action, kind === 'original' ? 'idle' : 'restored', kind);
        assert.strictEqual(w.holds('carplay'), 'original', kind);
    }
});

/* ---- the watcher ---- */

test('recmgr loaded carplay: an in-boot crash loop is restored and carplay started again, with no reboot', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'proven');
    const { watcher } = await bootUp(w, 'A');
    w.events.length = 0;
    w.svc.carplay.crashes();
    w.now.advance(5000);
    assert.strictEqual((await tick(watcher)).fails, 1);
    assert.strictEqual((await tick(watcher)).action, 'watch', 'the start waits its delay');
    w.now.advance(5000);
    assert.strictEqual((await tick(watcher)).action, 'started');
    await tick(watcher);
    w.svc.carplay.crashes();
    w.now.advance(5000);
    assert.strictEqual((await tick(watcher)).restore, 'restored');
    w.now.advance(15000);
    assert.strictEqual((await tick(watcher)).action, 'started');
    assert.deepStrictEqual(w.events, ['carplay-crash', 'carplay-start:patched', 'carplay-crash', 'carplay-start:original']);
    const st = w.state('carplay');
    assert.deepStrictEqual([st.fails, st.arm, st.starts], [0, null, { boot: 'A', n: 2 }]);
    assert(fs.readFileSync(w.T.carplay.target).equals(w.bin.carplay.original) && !armedNow(), 'carplay\'s file never written, the next start not armed');
});

test('an unproven patch is restored at its first in-boot crash', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'unproven');
    const { watcher } = await bootUp(w, 'A');
    w.svc.carplay.crashes();
    w.now.advance(5000);
    assert.deepStrictEqual(await tick(watcher), { action: 'crash', fails: 1, restore: 'restored' });
});

test('a proven patch with failed starts counted before is kept at its first in-boot crash', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'proven');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: 2, unknown: 0, arm: null }));
    const { watcher } = await bootUp(w, 'A');
    w.svc.carplay.crashes();
    w.now.advance(5000);
    assert.deepStrictEqual(await tick(watcher), { action: 'crash', fails: 3 });
    assert.strictEqual(inmem.kind('carplay'), 'proven', 'still on');
});

test('an in-boot restore that fails is tried again by the next boot step', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'unproven');
    await startBoot(w.recovery('carplay', 'A', { bootStep: true }));
    w.svc.carplay.starts();
    const watcher = w.recovery('carplay', 'A', { disarm: (fails, cb) => cb(new Error('could not remove the env file')) });
    await startBoot(watcher);
    await tick(watcher);
    w.svc.carplay.crashes();
    w.now.advance(5000);
    assert.deepStrictEqual(await tick(watcher), { action: 'crash', fails: 1, restore: 'restore-failed' });
    END.powerCut(w);
    assert.strictEqual((await startBoot(w.recovery('carplay', 'B', { bootStep: true }))).action, 'restored');
});

test('a run that crashed before the watcher\'s first probe is a crash, counted once, also across a watcher restart', async () => {
    const w = makeWorld({ recmgr: false });
    w.install('carplay', 'proven');
    await startBoot(w.recovery('carplay', 'A'));
    w.svc.carplay.starts();
    w.svc.carplay.crashes();
    const watcher = w.recovery('carplay', 'A');
    await startBoot(watcher);
    assert.strictEqual((await tick(watcher)).action, 'crash');
    w.now.advance(5000);
    assert.strictEqual((await tick(watcher)).action, 'watch');
    const again = w.recovery('carplay', 'A');
    await startBoot(again);
    assert.strictEqual((await tick(again)).action, 'watch');
    assert.strictEqual(w.state('carplay').arm.crashes, 1);
    assert.strictEqual(starts(w, 'carplay'), 1, 'without recmgr\'s entry nothing is started');
});

test('after patchd\'s activation kill, a crash of the run it started is a crash', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'proven');
    const { watcher } = await bootUp(w, 'A');
    fs.writeFileSync(w.T.carplay.killed, w.svc.carplay.run + '\n');
    w.svc.carplay.alive.clear();
    Object.assign(w.svc.carplay, { pid: 0, state: 'failed', result: 'signal' });
    assert.strictEqual((await tick(watcher)).action, 'watch', 'patchd\'s kill is not a crash');
    w.svc.carplay.starts();
    w.svc.carplay.crashes();
    w.now.advance(5000);
    assert.strictEqual((await tick(watcher)).action, 'crash');
});

/* ---- aapd's input relays (PATCH.md "Input after a restart") ---- */

/* aapd's end as systemd shows it: a SIGKILL patchd did not send, a crash,
 * a clean exit of a run that started. */
function aapdEnds(w, how) {
    const s = w.svc.aapd;
    if (how === 'crash') { s.crashes(); return; }
    s.ends(how === 'kill' ? '2' : '1', how === 'kill' ? '9' : '0');
    if (how === 'kill') Object.assign(s, { state: 'failed', result: 'signal' });
    else s.started = true;
}

async function aapdUp(w) {
    w.install('carplay', 'none');
    w.install('aapd', 'none');
    const { watchers } = await bootUp(w, 'A', ['carplay', 'aapd']);
    return watchers;
}

test('aapd: its input relays are freed before the start after a SIGKILL, a crash or a clean exit', async () => {
    for (const how of ['kill', 'crash', 'exit']) {
        const w = makeWorld({ recmgr: true });
        const aa = (await aapdUp(w)).aapd;
        aapdEnds(w, how);
        w.now.advance(5000);
        assert.strictEqual((await tick(aa)).action, { kill: 'killed', crash: 'crash', exit: 'exited' }[how], how);
        assert.deepStrictEqual(w.relays, [], how + ': nothing before the start is due');
        w.now.advance(2000);
        assert.strictEqual((await tick(aa)).action, 'started', how);
        assert.deepStrictEqual(w.relays, ['aapd after 1 starts'], how + ': freed once, before the start');
        assert.strictEqual(starts(w, 'aapd'), 2, how);
        assert(w.logs.indexOf('aapd\'s input relays: freed') >= 0 &&
            w.logs.indexOf('aapd\'s input relays: freed') < w.logs.findIndex((l) => /^starting aapd \(start/.test(l)), how + ': logged before the start: ' + w.logs.join(' | '));
    }
});

test('aapd: when freeing its input relays fails, times out or the helper is missing, the start goes ahead and the outcome is logged', async () => {
    for (const why of ['status 5: relay bfc59d48: refused', 'no answer within 10 s: nothing', '/x/woc-aa-relays is missing']) {
        const w = makeWorld({ recmgr: true });
        const aa = (await aapdUp(w)).aapd;
        w.relaysErr = new Error(why);
        aapdEnds(w, 'kill');
        w.now.advance(5000);
        await tick(aa);
        w.now.advance(2000);
        assert.strictEqual((await tick(aa)).action, 'started', why);
        assert.strictEqual(starts(w, 'aapd'), 2, why);
        assert(w.logs.indexOf('aapd\'s input relays: not freed: ' + why) >= 0, why + ': ' + w.logs.join(' | '));
    }
});

test('aapd: its input relays are left alone while aapd runs, and freed once for a start that waits for patchd', async () => {
    const w = makeWorld({ recmgr: true });
    const aa = (await aapdUp(w)).aapd;
    aapdEnds(w, 'kill');
    w.now.advance(5000);
    await tick(aa);
    w.svc.aapd.starts();   /* by hand, before the start is due */
    w.now.advance(2000);
    assert.strictEqual((await tick(aa)).action, 'start-skipped');
    assert.deepStrictEqual(w.relays, [], 'aapd active: not freed');

    aapdEnds(w, 'kill');
    w.now.advance(5000);
    await tick(aa);
    Object.assign(w.svc.aapd, { state: 'deactivating' });   /* its processes not gone yet */
    w.now.advance(2000);
    assert.strictEqual((await tick(aa)).action, 'started', 'deactivating: started as before');
    assert.deepStrictEqual(w.relays, [], 'deactivating: not freed');

    aapdEnds(w, 'kill');
    w.svc.aapd.run = 'aapd-run-again';
    w.now.advance(5000);
    await tick(aa);
    w.now.advance(60000);
    w.lockHeld = true;
    assert.strictEqual((await tick(aa)).action, 'watch', 'waits for patchd');
    assert.strictEqual((await tick(aa)).action, 'watch', 'waits for patchd');
    w.lockHeld = false;
    assert.strictEqual((await tick(aa)).action, 'started');
    assert.deepStrictEqual(w.relays, ['aapd after 3 starts'], 'freed once for that start');
});

test('carplay: no input relays are freed before its start', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'original');
    const { watcher } = await bootUp(w, 'A');
    w.svc.carplay.crashes();
    w.now.advance(5000);
    await tick(watcher);
    w.now.advance(5000);
    assert.strictEqual((await tick(watcher)).action, 'started');
    assert.deepStrictEqual(w.relays, []);
});

test('freeInputRelays: woc-aa-relays as aapd.service\'s User= and Group=, bounded; every failure an error', async () => {
    const w = makeWorld();
    const t = w.T.aapd, helper = path.join(w.dir, 'woc-aa-relays'), passwd = path.join(w.dir, 'passwd'), group = path.join(w.dir, 'group');
    fs.writeFileSync(passwd, 'root:x:0:0:root:/root:/bin/sh\ncia_13006:x:13006:13006::/:/sbin/nologin\ncia_13005:x:13005:13005::/:/sbin/nologin\n');
    fs.writeFileSync(group, 'root:x:0:\ncia_13006:x:13006:\ncia_projection:x:13007:cia_13005,cia_13006\n');
    fs.writeFileSync(helper, '');
    const OUT = 'relay bfc59d48-ef3d-4a2f-bb02-6c84fd2bca29: destroyed\n2026-12-03 21:07:16.589744 [info] vsomeip\nrelay 23c567a0-3d4d-4751-9823-2062a8f211db: none\n';
    function free(show, helperEnd, extra) {
        const calls = [];
        return new Promise((resolve) => recovery.freeInputRelays(t, (err, said) => resolve({ err, said, calls }), Object.assign({
            helper, passwd, group, systemctl: 'systemctl',
            exec: (file, args, opts, cb) => {
                calls.push({ file, args, opts });
                if (file === 'systemctl') cb(null, show, '');
                else helperEnd(cb);
            },
        }, extra || {})));
    }
    const SHOW = 'User=cia_13006\nGroup=cia_13006\n';

    let r = await free(SHOW, (cb) => cb(null, OUT, ''));
    assert.strictEqual(r.err, null);
    assert.strictEqual(r.said, 'relay bfc59d48-ef3d-4a2f-bb02-6c84fd2bca29: destroyed; relay 23c567a0-3d4d-4751-9823-2062a8f211db: none (as cia_13006:cia_13006)');
    assert.deepStrictEqual(r.calls[0].args, ['show', 'aapd.service', '-p', 'User', '-p', 'Group']);
    assert.deepStrictEqual([r.calls[1].file, r.calls[1].args], [helper, []]);
    assert.deepStrictEqual([r.calls[1].opts.uid, r.calls[1].opts.gid, r.calls[1].opts.timeout, r.calls[1].opts.killSignal],
        [13006, 13006, recovery.AA_RELAYS_MS, 'SIGKILL'], 'aapd\'s uid and gid, bounded');

    r = await free('User=cia_13006\nGroup=cia_projection\n', (cb) => cb(null, OUT, ''));
    assert.deepStrictEqual([r.calls[1].opts.uid, r.calls[1].opts.gid], [13006, 13007], 'Group= names the gid');
    r = await free('User=cia_13005\nGroup=\n', (cb) => cb(null, OUT, ''));
    assert.deepStrictEqual([r.calls[1].opts.uid, r.calls[1].opts.gid], [13005, 13005], 'no Group=: the user\'s own group');

    r = await free(SHOW, (cb) => { const e = new Error('Command failed'); e.killed = true; e.signal = 'SIGKILL'; cb(e, 'relay x: no reply\n', ''); });
    assert(r.err && /^no answer within 10 s: relay x: no reply \(as cia_13006:cia_13006\)$/.test(r.err.message), 'timed out: ' + (r.err && r.err.message));
    r = await free(SHOW, (cb) => { const e = new Error('Command failed'); e.code = 3; cb(e, 'relays: InputRelayManager fcae.0080 not available within 3000 ms\n', ''); });
    assert(r.err && /^status 3: relays: InputRelayManager fcae\.0080 not available/.test(r.err.message), 'failed: ' + (r.err && r.err.message));
    r = await free(SHOW, (cb) => { const e = new Error('Command failed'); e.code = null; e.signal = 'SIGSEGV'; cb(e, 'relay bfc59d48-ef3d-4a2f-bb02-6c84fd2bca29: destroyed\n', ''); });
    assert(r.err && /^ended by SIGSEGV: relay bfc59d48-[0-9a-f-]+: destroyed \(as cia_13006:cia_13006\)$/.test(r.err.message), 'a signal: ' + (r.err && r.err.message));
    r = await free(SHOW, (cb) => { throw new Error('spawn EPERM'); });
    assert(r.err && /spawn EPERM/.test(r.err.message), 'a spawn that throws: ' + (r.err && r.err.message));

    for (const [show, want] of [['User=\nGroup=\n', /no User=/], ['User=nobody9\n', /no user nobody9/], ['User=cia_13006\nGroup=nogroup9\n', /no group nogroup9/], ['', /no User=/]]) {
        r = await free(show, () => assert.fail('the helper runs'));
        assert(r.err && want.test(r.err.message) && r.calls.length === 1, JSON.stringify(show) + ': ' + (r.err && r.err.message));
    }
    r = await free(SHOW, () => assert.fail('the helper runs'), { helper: path.join(w.dir, 'missing') });
    assert(r.err && /missing is missing$/.test(r.err.message) && r.calls.length === 1, 'missing: ' + (r.err && r.err.message));

    /* Spawned for real, as this test's own uid and gid. */
    const me = os.userInfo();
    fs.writeFileSync(passwd, me.username + ':x:' + me.uid + ':' + me.gid + '::/:/bin/sh\n');
    fs.writeFileSync(helper, '#!/bin/sh\necho "relay a: destroyed"\necho noise\necho "relay as $(id -u):$(id -g)"\n');
    const sc = path.join(w.dir, 'show-user');
    fs.writeFileSync(sc, '#!/bin/sh\necho "User=' + me.username + '"\n');
    fs.chmodSync(helper, 0o755);
    fs.chmodSync(sc, 0o755);
    r = await new Promise((resolve) => recovery.freeInputRelays(t, (err, said) => resolve({ err, said }), { helper, passwd, group, systemctl: sc }));
    assert.strictEqual(r.err, null, r.err && r.err.message);
    assert.strictEqual(r.said, 'relay a: destroyed; relay as ' + me.uid + ':' + me.gid + ' (as ' + me.username + ':' + me.gid + ')');
    fs.writeFileSync(helper, '#!/bin/sh\necho "relay a: refused"\nexit 5\n');
    r = await new Promise((resolve) => recovery.freeInputRelays(t, (err, said) => resolve({ err, said }), { helper, passwd, group, systemctl: sc }));
    assert(r.err && r.err.message === 'status 5: relay a: refused (as ' + me.username + ':' + me.gid + ')', r.err && r.err.message);
});

test('a SIGKILL that was not patchd\'s: no crash, started again where recmgr loaded the entry', async () => {
    for (const recmgr of [true, false]) {
        const w = makeWorld({ recmgr });
        w.install('carplay', 'proven');
        const { watcher } = await bootUp(w, 'A');
        w.svc.carplay.ends('2', '9');
        w.now.advance(5000);
        assert.strictEqual((await tick(watcher)).action, 'killed');
        w.now.advance(5000);
        assert.strictEqual((await tick(watcher)).action, recmgr ? 'started' : 'watch');
        assert.strictEqual(w.state('carplay').arm.crashes, 0);
    }
});

test('no crash: patchd\'s kill, a death while the system stops, a SIGTERM, a clean exit or stop', async () => {
    for (const how of ['patchd', 'stopping', 'sigterm', 'exit', 'stopped']) {
        const w = makeWorld({ recmgr: true });
        w.install('carplay', 'proven');
        const { watcher } = await bootUp(w, 'A');
        if (how === 'patchd') fs.writeFileSync(w.T.carplay.killed, w.svc.carplay.run + '\n');
        if (how === 'stopping') { w.system = 'stopping'; w.svc.carplay.crashes(); }
        else if (how === 'sigterm') w.svc.carplay.ends('2', '15');
        else if (how === 'exit') w.svc.carplay.ends('1', '0');
        else if (how === 'stopped') w.svc.carplay.ends('', '');
        else w.svc.carplay.ends('2', '9');
        w.now.advance(5000);
        assert.strictEqual((await tick(watcher)).action, 'watch', how);
        w.system = 'running';
        for (let i = 0; i < 3; i++) { w.now.advance(60000); await tick(watcher); }
        assert.strictEqual(starts(w, 'carplay'), 1, how);
        assert.strictEqual(w.state('carplay').arm.crashes, 0, how);
    }
});

test('recmgr loaded carplay: starts are bounded per boot, and none while patchd holds the lock or the system stops', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'original');
    const { watcher } = await bootUp(w, 'A');
    w.svc.carplay.crashes();
    w.now.advance(5000);
    await tick(watcher);
    w.now.advance(5000);
    w.lockHeld = true;
    assert.strictEqual((await tick(watcher)).action, 'watch', 'waits for patchd');
    w.lockHeld = false;
    w.system = 'stopping';
    assert.strictEqual((await tick(watcher)).action, 'start-skipped');
    w.system = 'running';
    w.svc.carplay.starts();   /* by hand */
    for (let i = 0; i < 5; i++) {
        w.svc.carplay.crashes();
        w.now.advance(5000);
        await tick(watcher);
        w.now.advance(60000);
        await tick(watcher);
        w.now.advance(5000);
        await tick(watcher);
    }
    assert.strictEqual(starts(w, 'carplay'), 2 + 3, 'three starts of its own');
});

test('an unwritable state file restores a patch at its first crash, and does not lift the start limit', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'proven');
    const { watcher } = await bootUp(w, 'A');
    fs.mkdirSync(w.T.carplay.state + '.tmp.' + process.pid);
    w.svc.carplay.crashes();
    w.now.advance(5000);
    const r = await tick(watcher);
    assert.deepStrictEqual([r.fails, r.restore], [1, 'restored'], 'below the threshold, since the count is not kept');
    for (let i = 0; i < 5; i++) {
        w.now.advance(60000);
        await tick(watcher);
        w.svc.carplay.crashes();
        w.now.advance(5000);
        await tick(watcher);
    }
    assert.strictEqual(starts(w, 'carplay'), 1 + 3);
});

test('a crash the watcher sees once var-opt-ro made /var/opt read-only restores nothing; the next boot counts it', async () => {
    for (const armed of [true, false]) {
        const w = makeWorld({ recmgr: true });
        w.install('carplay', 'proven');
        const { watcher } = armed ? await bootUp(w, 'A') : { watcher: w.recovery('carplay', 'A') };
        if (!armed) { w.svc.carplay.starts(); await tick(watcher); }
        const open = fs.openSync;
        fs.openSync = function (p, flags) {
            if (String(p).indexOf(w.T.carplay.state) === 0 && flags === 'w') { const e = new Error('EROFS: read-only file system, open \'' + p + '\''); e.code = 'EROFS'; throw e; }
            return open.apply(fs, arguments);
        };
        try {
            w.svc.carplay.crashes();
            w.now.advance(5000);
            assert.strictEqual((await tick(watcher)).restore, undefined, 'armed ' + armed);
        } finally { fs.openSync = open; }
        assert.deepStrictEqual([w.rec('carplay').patched, w.rec('carplay').by], [true, undefined], 'armed ' + armed + ': the patch stays on');
        nsmShutdown(w, 'A', shown(w), true);
        await bootUp(w, 'B');
        assert.strictEqual(w.state('carplay').fails, armed ? 1 : 0, 'armed ' + armed + ': counted from the shutdown mark when this boot was armed');
    }
});

test('a dying PID systemd has not reaped yet is no crash', async () => {
    const w = makeWorld();
    w.install('carplay', 'proven');
    await startBoot(w.recovery('carplay', 'A'));
    w.svc.carplay.starts();
    const watcher = w.recovery('carplay', 'A');
    await tick(watcher);
    w.svc.carplay.alive.clear();   /* gone from /proc, systemd still says active */
    assert.strictEqual((await tick(watcher)).action, 'watch');
    assert.strictEqual(w.state('carplay').arm.crashes, 0);
});

test('systemctl is asked every 60 s while the service\'s main PID is in /proc, every 5 s while it is down', async () => {
    const w = makeWorld();
    w.install('carplay', 'proven');
    let probes = 0;
    const watcher = w.recovery('carplay', 'A', { probe: (cb) => { probes++; cb(Object.assign({}, w.svc.carplay)); } });
    await startBoot(watcher);
    w.svc.carplay.starts();
    for (let i = 0; i < 120; i++) { await tick(watcher); w.now.advance(1000); }
    assert.strictEqual(probes, 2, 'carplay up');
    w.svc.carplay.crashes();
    probes = 0;
    assert.strictEqual((await tick(watcher)).action, 'crash', 'its PID gone: a crash seen at the next tick');
    assert.strictEqual(probes, 1);
    w.svc.carplay.ends('', '');
    probes = 0;
    for (let i = 0; i < 10; i++) { w.now.advance(1000); await tick(watcher); }
    assert.strictEqual(probes, 2, 'carplay down');
    w.svc.carplay.starts();
    probes = 0;
    for (let i = 0; i < 5; i++) { w.now.advance(1000); await tick(watcher); }
    assert.strictEqual(probes, 1, 'a new run found within 5 s');
});

test('the state is read for a run\'s healthy minute until it is settled, then not again in that run', async () => {
    const w = makeWorld();
    w.runs = true;
    w.install('carplay', 'proven');
    let loads = 0, failSave = true;
    const watcher = w.recovery('carplay', 'A');
    const load = watcher._load, save = watcher._save;
    watcher._load = function () { loads++; return load.call(this); };
    watcher._save = function (st) { return failSave && st.arm && st.arm.confirmed ? false : save.call(this, st); };
    await startBoot(watcher);
    w.svc.carplay.starts();
    await tick(watcher);
    w.now.advance(61000);
    assert.strictEqual((await tick(watcher)).action, 'confirmed', 'the confirmation could not be saved');
    w.now.advance(1000);
    assert.strictEqual((await tick(watcher)).action, 'confirmed', 'so the next tick confirms again');
    failSave = false;
    w.now.advance(1000);
    assert.strictEqual((await tick(watcher)).action, 'confirmed');
    assert.strictEqual(w.state('carplay').arm.confirmed, true);
    loads = 0;
    for (let i = 0; i < 30; i++) { w.now.advance(1000); await tick(watcher); }
    assert.strictEqual(loads, 0, 'saved: no more reads this run');
    w.svc.carplay.crashes();
    await tick(watcher);
    w.svc.carplay.starts();
    w.now.advance(5000);
    await tick(watcher);
    w.now.advance(61000);
    loads = 0;
    await tick(watcher);
    assert(loads > 0, 'the next run reads it again at its healthy minute');

    const none = makeWorld();
    none.install('carplay', 'none');
    const idle = none.recovery('carplay', 'A');
    let idleLoads = 0;
    const idleLoad = idle._load;
    idle._load = function () { idleLoads++; return idleLoad.call(this); };
    await startBoot(idle);
    none.svc.carplay.starts();
    await tick(idle);
    none.now.advance(61000);
    idleLoads = 0;
    for (let i = 0; i < 30; i++) { await tick(idle); none.now.advance(1000); }
    assert.strictEqual(idleLoads, 1, 'nothing armed: read once');
});

test('a stop during a restore waits for it', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'proven');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: THRESHOLD.proven - 1, unknown: 0, arm: null }));
    let finishRestore = null;
    const watcher = w.recovery('carplay', 'A', { disarm: (f, cb) => { finishRestore = cb; } });
    await startBoot(watcher);
    w.svc.carplay.starts();
    await tick(watcher);
    w.svc.carplay.crashes();
    w.now.advance(5000);
    watcher.tick();
    assert.strictEqual(watcher.restoring, true);
    let stopped = false;
    watcher.whenRestored(() => { stopped = true; });
    assert.strictEqual(stopped, false);
    finishRestore(null, 'restored');
    assert.strictEqual(stopped, true);
});

test('a save that fails leaves the previous state whole; a folder that cannot be synced is a saved state', () => {
    const w = makeWorld();
    const before = JSON.stringify({ fails: 1, unknown: 0, arm: { boot: 'A', patch: 'proven', crashes: 1, confirmed: false, clean: false } }) + '\n';
    fs.writeFileSync(w.T.carplay.state, before);
    fs.mkdirSync(w.T.carplay.state + '.tmp.' + process.pid);
    assert.strictEqual(w.recovery('carplay', 'B')._save({ fails: 0, arm: null }), false);
    assert.strictEqual(fs.readFileSync(w.T.carplay.state, 'utf8'), before);
    fs.rmdirSync(w.T.carplay.state + '.tmp.' + process.pid);
    fs.chmodSync(path.dirname(w.T.carplay.state), 0o300);
    try { assert.strictEqual(w.recovery('carplay', 'B')._save({ fails: 2, arm: null }), true); } finally { fs.chmodSync(path.dirname(w.T.carplay.state), 0o700); }
    assert.strictEqual(w.state('carplay').fails, 2);
});

test('the clock is monotonic: the default timer reads process.hrtime', () => {
    const w = makeWorld();
    const rec = new Recovery({ target: w.T.carplay, bootId: 'A' });
    const real = process.hrtime();
    assert(Math.abs(rec._now() - (real[0] * 1000 + real[1] / 1e6)) < 1000);
});

test('a start after an end goes by recmgr\'s entry as loaded or as the list stood in an earlier boot', () => {
    const w = makeWorld();
    assert.strictEqual(new Recovery({ target: w.T.carplay, bootId: 'A' })._recmgrLoaded, require('../recmgr_list.js').recmgrLoadedOrSeen);
});

test('the system counts as stopping while shutdown.target is queued or active, also before the boot finished', () => {
    const w = makeWorld();
    const sc = path.join(w.dir, 'sc');
    /* show prints shutdown.target's block, and var-opt-ro.service's when asked for it */
    const state = (target, running, varOptRo) => {
        fs.writeFileSync(sc, '#!/bin/sh\ncase "$1" in show) printf "' + target + '\\n"; case "$*" in *var-opt-ro.service*) printf "\\n' + (varOptRo || 'ActiveState=inactive\\nJob=') +
            '\\n" ;; esac ;; is-system-running) echo ' + running + ' ;; esac\n', { mode: 0o755 });
        return cp.execFileSync(process.execPath, ['-e', 'require(process.argv[1]).realSystemState(function (s) { process.stdout.write(s); })', RECOVERY_PATH],
            { env: Object.assign({}, process.env, { WOC_SYSTEMCTL: sc }), encoding: 'utf8' });
    };
    assert.strictEqual(state('ActiveState=inactive\\nJob=', 'starting'), 'starting');
    assert.strictEqual(state('ActiveState=inactive\\nJob=', 'running'), 'running');
    assert.strictEqual(state('ActiveState=inactive\\nJob=1234', 'starting'), 'stopping', 'a reboot asked for before the boot finished');
    assert.strictEqual(state('ActiveState=active\\nJob=', 'stopping'), 'stopping');
    assert.strictEqual(state('ActiveState=inactive\\nJob=', 'running', 'ActiveState=activating\\nJob=88'), 'stopping', 'an NSM shutdown: var-opt-ro.service starting');
    assert.strictEqual(state('ActiveState=inactive\\nJob=', 'running', 'ActiveState=inactive\\nJob=91'), 'stopping', 'an NSM shutdown: var-opt-ro.service queued');
});

test('a crash the watcher sees once this boot\'s shutdown mark is written (an NSM shutdown under way) never counts', async () => {
    const w = makeWorld({ recmgr: true });
    w.install('carplay', 'proven');
    const { watcher } = await bootUp(w, 'A');
    fs.writeFileSync(w.T.carplay.mark, 'A running up 30\n');   /* shutdown_mark.sh ran */
    w.svc.carplay.crashes();
    w.now.advance(5000);
    assert.strictEqual((await tick(watcher)).action, 'watch');
    assert.strictEqual(w.state('carplay').arm.crashes, 0);
    await bootUp(w, 'B');
    assert.strictEqual(w.state('carplay').fails, 0, 'a switch-off');
});

/* ---- shutdown_mark.sh ---- */

function runMark(show, opts) {
    opts = opts || {};
    const dir = fs.mkdtempSync(path.join(ROOT, 'mark-'));
    fs.writeFileSync(path.join(dir, 'boot_id'), 'boot-X\n');
    fs.writeFileSync(path.join(dir, 'uptime'), (opts.uptime || '125.50') + ' 300.00\n');
    fs.writeFileSync(path.join(dir, 'stat'), 'cpu 1 2 3\nbtime ' + Math.floor(Date.now() / 1000 - parseFloat(opts.uptime || '125.50')) + '\n');
    const sc = path.join(dir, 'systemctl');
    fs.writeFileSync(sc, '#!/bin/sh\n' + (show === null ? 'exit 1\n' : show === 'hang' ? 'exec sleep 30\n' : 'printf "%s\\n" "' + show.join('" "') + '"\n'), { mode: 0o755 });
    const state = path.join(dir, 'state');
    if (!opts.noDir) fs.mkdirSync(state);
    const sin = path.join(dir, 'sin');
    fs.mkdirSync(path.join(sin, 'recmgr'), { recursive: true });
    fs.mkdirSync(path.join(sin, 'crashhandler'), { recursive: true });
    (opts.info || []).forEach((i) => {
        const f = path.join(sin, i.who, 'restartInfo.xml');
        fs.writeFileSync(f, '<x/>');
        if (i.ageS) { const t = Date.now() / 1000 - i.ageS; fs.utimesSync(f, t, t); }
    });
    const t0 = Date.now();
    const r = cp.spawnSync('sh', [MARK_SH], { env: Object.assign({}, process.env, { WOC_STATE_DIR: state, WOC_BOOT_ID: path.join(dir, 'boot_id'), WOC_RUN_DIR: dir,
        WOC_SYSTEMCTL: sc, WOC_MARK_WAIT: '1', WOC_SIN_DIR: sin, WOC_UPTIME: path.join(dir, 'uptime'), WOC_PROC_STAT: path.join(dir, 'stat') }), stdio: 'ignore' });
    const read = (f) => { try { return fs.readFileSync(path.join(state, f), 'utf8'); } catch (e) { return null; } };
    if (opts.ms) opts.ms.v = Date.now() - t0;
    return { status: r.status, mark: read('shutdown'), aa: read('shutdown-aapd') };
}

test('shutdown_mark.sh records running, failed or stopped, and nothing it cannot read', () => {
    const up = ['ActiveState=active', 'Result=success'];
    assert.deepStrictEqual(runMark(up), { status: 0, mark: 'boot-X running up 125\n', aa: 'boot-X running up 125\n' });
    assert.strictEqual(runMark(['ActiveState=failed', 'Result=core-dump']).mark, 'boot-X failed up 125\n');
    assert.strictEqual(runMark(['ActiveState=deactivating', 'Result=watchdog']).mark, 'boot-X failed up 125\n');
    assert.strictEqual(runMark(['ActiveState=inactive', 'Result=success']).mark, 'boot-X stopped up 125\n');
    assert.strictEqual(runMark(['ActiveState=inactive', 'Result=success', 'ExecMainStartTimestampMonotonic=99']).mark, 'boot-X stopped ran up 125\n', 'started, then stopped');
    assert.strictEqual(runMark(['ActiveState=inactive', 'Result=success', 'ExecMainStartTimestampMonotonic=0']).mark, 'boot-X stopped up 125\n', 'never started');
    assert.deepStrictEqual(runMark(null), { status: 0, mark: null, aa: null });
    assert.deepStrictEqual(runMark(up, { noDir: true }), { status: 0, mark: null, aa: null });
    const ms = {};
    assert.strictEqual(runMark('hang', { ms }).mark, null, 'a hung systemctl writes nothing');
    assert(ms.v < 5000, 'and holds the remount up WAIT seconds at most: ' + ms.v);
});

test('shutdown_mark.sh adds crash for a restart recmgr or crashhandler asked for this boot, not for an older record', () => {
    const up = ['ActiveState=active', 'Result=success'];
    for (const who of ['recmgr', 'crashhandler']) {
        assert.deepStrictEqual(runMark(up, { info: [{ who }] }), { status: 0, mark: 'boot-X running crash up 125\n', aa: 'boot-X running crash up 125\n' }, who);
        assert.strictEqual(runMark(up, { info: [{ who, ageS: 200 }], uptime: '125.50' }).mark, 'boot-X running up 125\n', who + ': from before this boot');
        assert.strictEqual(runMark(up, { info: [{ who, ageS: 100 }], uptime: '125.50' }).mark, 'boot-X running crash up 125\n', who + ': from this boot');
        assert.strictEqual(runMark(up, { info: [{ who, ageS: -60 }], uptime: '125.50' }).mark, 'boot-X running up 125\n', who + ': from the future');
    }
    assert.strictEqual(runMark(['ActiveState=failed', 'Result=core-dump'], { info: [{ who: 'crashhandler' }] }).mark, 'boot-X failed crash up 125\n');
});

/* ---- the boot step as the unit runs it ---- */

function runBootStep(w, name, bootId, env) {
    fs.writeFileSync(path.join(w.dir, 'boot_id'), bootId + '\n');
    const t0 = Date.now();
    const r = cp.spawnSync(process.execPath, [RECOVERY_PATH, 'boot', name], {
        env: Object.assign({}, process.env, { WOC_CARPLAY: w.T.carplay.target, WOC_AAPD: w.T.aapd.target, WOC_AAPD_CONF: w.T.aapd.files[1],
            WOC_RECOVERY_STATE: w.T.carplay.state, WOC_PATCH_SOCK: path.join(w.dir, 'shm', 'patch.sock'), WOC_BOOT_ID: path.join(w.dir, 'boot_id') }, env || {}),
        encoding: 'utf8', timeout: 60000,
    });
    r.ms = Date.now() - t0;
    r.own = Number((/ in (\d+) ms,/.exec(r.stdout) || [])[1]);
    return r;
}

for (const already of [false, true]) test('the real boot step over ' + (already ? 'our backup and a stale record beside carplay that is the original already' : 'a patch of ours in carplay\'s file') +
    ' beside an enabled plan: put back and armed for that start', () => {
    const w = makeWorld();
    w.install('carplay', 'proven');
    const b = w.bin.carplay;
    backup(CARPLAY, b.original);
    fs.writeFileSync(CARPLAY + '.new', b.patched, { mode: 0o755 });
    fs.renameSync(CARPLAY + '.new', CARPLAY);
    record.write(CARPLAY, { patched: true, proven: true });
    if (already) { fs.writeFileSync(CARPLAY + '.new', b.original, { mode: 0o755 }); fs.renameSync(CARPLAY + '.new', CARPLAY); }
    inmem.disarm('carplay');
    const sc = path.join(w.dir, 'systemctl');
    fs.writeFileSync(sc, '#!/bin/sh\ncase "$*" in *Environment*) echo Environment=LD_PRELOAD=/usr/lib/libschedconfig.so.1;; esac\ncase "$*" in *User*) echo User=cia_13002;; esac\n', { mode: 0o755 });
    const r = runBootStep(w, 'carplay', 'A', { WOC_SYSTEMCTL: sc });
    assert.strictEqual(r.status, 0, r.stdout + r.stderr);
    assert(/carplay boot check: armed/.test(r.stdout), r.stdout);
    assert(fs.readFileSync(CARPLAY).equals(b.original) && armedNow(), 'the original, the next start armed: ' + r.stdout);
    assert(/^LD_PRELOAD=\/usr\/lib\/libschedconfig\.so\.1 /.test(fs.readFileSync(IP.env, 'utf8')), 'libschedconfig first');
    if (!already) assert(!fs.existsSync(CARPLAY + '.woc-orig') && !fs.existsSync(record.recordPath(CARPLAY)), 'no backup or record of ours left');
});

/* The real boot step and a cluster coding not published yet: with an
 * enabled plan it waits for the folder (up to BOOT_CODING_WAIT_MS) before
 * it compares the coding, so a folder that appears naming another cluster
 * turns the plan off for this start; without one it does not wait; with a
 * folder that never appears it waits its bound and arms the plan. */
function bootStepAsync(w, name, bootId, during) {
    fs.writeFileSync(path.join(w.dir, 'boot_id'), bootId + '\n');
    const t0 = Date.now();
    const child = cp.spawn(process.execPath, [RECOVERY_PATH, 'boot', name], {
        env: Object.assign({}, process.env, { WOC_CARPLAY: w.T.carplay.target, WOC_AAPD: w.T.aapd.target, WOC_AAPD_CONF: w.T.aapd.files[1],
            WOC_RECOVERY_STATE: w.T.carplay.state, WOC_PATCH_SOCK: path.join(w.dir, 'shm', 'patch.sock'), WOC_BOOT_ID: path.join(w.dir, 'boot_id') }),
        stdio: ['ignore', 'pipe', 'pipe'],
    });
    let out = '';
    child.stdout.on('data', (d) => { out += d; });
    child.stderr.on('data', (d) => { out += d; });
    if (during) during();
    return new Promise((resolve) => child.on('exit', (code) => resolve({ code, out, ms: Date.now() - t0 })));
}
test('the real boot step waits for a cluster coding not published yet only with an enabled plan, and compares it once it is there', async () => {
    try {
        let w = makeWorld();
        w.install('carplay', 'unproven');
        headUnit.kombiDir(headUnit.KOMBI, null);
        let r = await bootStepAsync(w, 'carplay', 'A', () => setTimeout(() => headUnit.kombiDir(headUnit.KOMBI, 1), 600));
        assert.strictEqual(r.code, 0, r.out);
        assert(r.ms >= 600, 'waited for the folder: ' + r.ms + ' ms');
        assert(/carplay: the patch was planned for high_4_1 and the car reads high_35up: planned again for it/.test(r.out), r.out);
        assert(!armedNow() && !(inmem.readRecord('carplay') && inmem.readRecord('carplay').enabled === true && !inmem.readRecord('carplay').needsPlan),
            'nothing armed for this start: ' + JSON.stringify(inmem.readRecord('carplay')));
        clearInmem();

        w = makeWorld();
        w.install('carplay', 'original');
        headUnit.kombiDir(headUnit.KOMBI, null);
        r = await bootStepAsync(w, 'carplay', 'A');
        assert.strictEqual(r.code, 0, r.out);
        assert(/carplay boot check: idle/.test(r.out) && r.ms < 3000, 'no enabled plan: no wait, ' + r.ms + ' ms: ' + r.out);
        clearInmem();

        w = makeWorld();
        w.install('carplay', 'unproven');
        headUnit.kombiDir(headUnit.KOMBI, null);
        r = await bootStepAsync(w, 'carplay', 'A');
        assert.strictEqual(r.code, 0, r.out);
        assert(r.ms >= 4500 && /carplay boot check: armed/.test(r.out) && !/planned again/.test(r.out), 'never published: its bound, then armed: ' + r.ms + ' ms: ' + r.out);
    } finally { headUnit.coding(7); clearInmem(); }
});

/* Reading the binary fails here (mode 000), so a decision made without it
 * is the proof that the step does not read it. The time bound catches a
 * wait: nothing in this world changes while the step runs and nothing else
 * holds the state lock, so each wait the step can make (the cluster coding,
 * BOOT_CODING_WAIT_MS, and its settle, a second as on the car; the coding a
 * plan waits for, polled every second; the wall clock, CLOCK_WAIT_MS) ends
 * at once or lasts a second or more. systemctl, which arming asks for
 * carplay's unit, answers from a script and recmgr's records are the
 * world's, so the time is the step's own: tens of milliseconds, more on a
 * busy test runner. */
test('the boot step decides from stat and small files: an unreadable binary is armed or left alone, in milliseconds', () => {
    for (const kind of ['unproven', 'original', 'none']) {
        const w = makeWorld();
        w.install('carplay', kind);
        const sc = path.join(w.dir, 'systemctl');
        fs.writeFileSync(sc, '#!/bin/sh\ncase "$*" in *Environment*) echo Environment=LD_PRELOAD=/usr/lib/libschedconfig.so.1;; esac\ncase "$*" in *User*) echo User=cia_13002;; esac\n', { mode: 0o755 });
        fs.chmodSync(w.T.carplay.target, 0o000);   /* reading it would fail */
        try {
            const r = runBootStep(w, 'carplay', 'A', { WOC_SYSTEMCTL: sc, WOC_CODING_SETTLE_MS: '1000', WOC_SIN_DIR: path.join(w.dir, 'sin') });
            assert.strictEqual(r.status, 0, r.stdout + r.stderr);
            assert(new RegExp('carplay boot check: ' + (kind === 'unproven' ? 'armed \\(unproven patch, 0 failed\\)' : 'idle')).test(r.stdout), kind + ': ' + r.stdout);
            assert.strictEqual(armedNow(), kind === 'unproven', kind + ': the next start armed: ' + r.stdout);
            assert(r.own < 1000, kind + ': its own work took ' + r.own + ' ms');
            console.log(`     (${kind}: boot step ${r.ms} ms in all, ${r.own} ms its own work)`);
        } finally { fs.chmodSync(w.T.carplay.target, 0o755); }
    }
});

test('the boot step exits 0 whatever fails, so the service\'s start goes ahead', () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: 5, unknown: 0, arm: { boot: 'old', crashes: 1 } }));
    const noMount = path.join(w.dir, 'no-mount');
    for (const env of [{ WOC_RECOVERY_STATE: path.join(w.T.carplay.target, 'nested.json'), WOC_MOUNT: noMount }, { WOC_MOUNT: noMount }]) {
        const r = runBootStep(w, 'carplay', 'B', env);
        assert.strictEqual(r.status, 0, JSON.stringify(env) + ': ' + r.stdout + r.stderr);
        assert(/boot check: restore-failed/.test(r.stdout), r.stdout);
        assert(r.ms < 10000);
    }
    assert.strictEqual(runBootStep(w, 'nothing', 'B').status, 0, 'an unknown service');
});

test('the carplay boot step keeps recmgr\'s and crashhandler\'s restart records by boot, the last 5 boots by count, scrubbed and cut; none, nothing', () => {
    const w = makeWorld();
    w.install('carplay', 'original');
    const sin = path.join(w.dir, 'sin'), keep = path.join(w.dir, 'var', 'restart-records');
    const env = { WOC_SIN_DIR: sin, WOC_RESTART_RECORDS: keep };
    const listed = () => fs.readdirSync(keep).sort();
    /* as root the step makes the folder group systemd-journal; here, the
     * test's own uid and group stand in */
    const groups = path.join(w.dir, 'group');
    fs.writeFileSync(groups, 'systemd-journal:x:' + process.getgid() + ':\n');
    const opts = { uid: process.getuid(), groupFile: groups };
    const keepNow = (id) => recovery.keepRestartRecords(w.T.carplay, keep, id, opts);
    /* no record: nothing written, not even the folder, by the boot step itself */
    let r = runBootStep(w, 'carplay', 'boot-0', env);
    assert.strictEqual(r.status, 0, r.stdout + r.stderr);
    assert(!fs.existsSync(keep), 'no folder without a record');
    assert.strictEqual(keepNow('boot-0'), 0);
    assert(!fs.existsSync(keep));
    /* both records: one with a VIN, one over the cap with a VIN across it */
    const VIN = 'WBA8E9C50GK123456';
    fs.writeFileSync(path.join(sin, 'recmgr', 'restartInfo.xml'), '<restartInfo vin="' + VIN + '">recmgr</restartInfo>\n');
    const at = recovery.RECORD_MAX - 70;
    fs.writeFileSync(path.join(sin, 'crashhandler', 'restartInfo.xml'), 'z'.repeat(at) + ' ' + VIN + ' ' + 'z'.repeat(5000));
    fs.mkdirSync(keep);
    fs.writeFileSync(path.join(keep, '9-boot-x-recmgr.xml.tmp'), 'left by a cut-off write');
    assert.strictEqual(keepNow('boot-1'), 2);
    assert.deepStrictEqual(listed(), ['1-boot-1-crashhandler.xml', '1-boot-1-recmgr.xml'], 'a stray temporary file removed');
    assert.strictEqual(fs.readFileSync(path.join(keep, '1-boot-1-recmgr.xml'), 'utf8'), '<restartInfo vin="<VIN>">recmgr</restartInfo>\n');
    const big = fs.readFileSync(path.join(keep, '1-boot-1-crashhandler.xml'), 'utf8');
    assert(Buffer.byteLength(big) <= recovery.RECORD_MAX && big.indexOf('WBA8E9') < 0 && /\.\.\. \(cut at \d+ bytes\)\n$/.test(big), big.slice(-100));
    assert.strictEqual(fs.statSync(keep).mode & 0o7777, 0o2770, 'the folder as the kept journal\'s');
    listed().forEach((n) => assert.strictEqual(fs.statSync(path.join(keep, n)).mode & 0o777, 0o640, n));
    /* a second run in the same boot adds nothing */
    assert.strictEqual(keepNow('boot-1'), 0);
    /* six more boots with a record, the files kept so far dated a year ahead
     * (the clock unset at the boot step): those of the newest 5 boots stay */
    fs.unlinkSync(path.join(sin, 'crashhandler', 'restartInfo.xml'));
    for (let i = 2; i <= 7; i++) {
        const ahead = Date.now() / 1000 + 365 * 86400;
        listed().forEach((n) => fs.utimesSync(path.join(keep, n), ahead, ahead));
        keepNow('boot-' + i);
    }
    assert.deepStrictEqual(listed(), ['3-boot-3-recmgr.xml', '4-boot-4-recmgr.xml', '5-boot-5-recmgr.xml', '6-boot-6-recmgr.xml', '7-boot-7-recmgr.xml']);
    /* the boot step: only the carplay one keeps them, and a failure (here the
     * group, or a folder it cannot make) is a line in its log, the boot check as ever */
    assert(!/restart record/.test(runBootStep(w, 'aapd', 'boot-8', env).stdout));
    fs.writeFileSync(path.join(w.dir, 'not-a-folder'), '');
    r = runBootStep(w, 'carplay', 'boot-8', Object.assign({}, env, { WOC_RESTART_RECORDS: path.join(w.dir, 'not-a-folder', 'x') }));
    assert.strictEqual(r.status, 0);
    assert(/restart records not kept: /.test(r.stdout) && /carplay boot check: idle/.test(r.stdout), r.stdout);
});

test('a boot step out of time puts / back read-only and releases the lock before it exits', () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: 1, unknown: 0, arm: null }));
    const mounts = path.join(w.dir, 'mounts'), lockFile = path.join(w.dir, 'remount.lock');
    fs.writeFileSync(mounts, '/dev/root / ext4 ro 0 0\n');
    /* remount,rw takes / read-write, then hangs past its kill (SIGTERM ignored) */
    fs.writeFileSync(path.join(w.dir, 'mount'), '#!' + process.execPath + '\nvar fs = require("fs"), rw = process.argv.indexOf("remount,rw") > 0;\n' +
        'fs.writeFileSync(' + JSON.stringify(mounts) + ', "/dev/root / ext4 " + (rw ? "rw" : "ro") + " 0 0\\n");\n' +
        'if (rw) { process.on("SIGTERM", function () {}); setTimeout(function () {}, 30000); }\n', { mode: 0o755 });
    /* run once first: macOS checks a new executable at its first start, which can outlast a 400 ms step */
    cp.execFileSync(path.join(w.dir, 'mount'), ['first']);
    const t0 = Date.now();
    const r = runBootStep(w, 'carplay', 'B', { WOC_RECOVERY_STEP_MS: '400', WOC_MOUNT: path.join(w.dir, 'mount'), WOC_PROC_MOUNTS: mounts, WOC_REMOUNT_LOCK: lockFile });
    const bound = 400 + 400 + 400 * 3 + 500 + 200 + 400 + 500;
    assert(/out of time/.test(r.stdout), r.stdout + r.stderr);
    assert(Date.now() - t0 < bound + 3000, 'exited by its bound: ' + (Date.now() - t0));
    assert(/\bro\b/.test(fs.readFileSync(mounts, 'utf8')), '/ read-only again');
    assert(!fs.existsSync(lockFile), 'the remount lock released');
});

test('a backup without its record: restored when it is the proven build\'s shipped file, refused otherwise', () => {
    const w = makeWorld();
    w.install('carplay', 'file-unproven');
    fs.unlinkSync(w.T.carplay.target + '.woc-orig.json');
    let err = null;
    const synthetic = new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (e) => { err = e; res(); })).then(() => {
        assert(err && /no record/.test(err.message), 'a build of no table: ' + err);
    });
    if (!fs.existsSync(CARPLAY_BIN) || !fs.existsSync(AAPD_BIN) || !fs.existsSync(AAPD_CONF)) { console.log('     (the proven builds skipped: CARPLAY_BIN, AAPD_BIN, AAPD_CONF not set)'); return synthetic; }
    const x = makeWorld(), tgt = x.T.carplay.target;
    fs.copyFileSync(CARPLAY_BIN, tgt);
    cp.execFileSync(process.execPath, [earlier.scriptFor(['apply'], CARPLAY_PATCH), 'apply', '--panel', 'high', '--yes', '--target', tgt], { stdio: 'ignore' });
    fs.unlinkSync(tgt + '.woc-orig.json');
    aapdPatcher(x)(['apply', '--dpi', '170', '--yes']);
    fs.unlinkSync(x.T.aapd.target + '.woc-orig.json');
    fs.unlinkSync(x.T.aapd.files[1] + '.woc-orig.json');
    const outcome = (t) => new Promise((res) => recovery.restoreTarget(t, true, 1, (e, o) => res(e ? e.message : o)));
    return synthetic.then(() => outcome(x.T.carplay)).then((o) => {
        assert.strictEqual(o, 'restored', 'carplay 22.28.3');
        assert(fs.readFileSync(tgt).equals(fs.readFileSync(CARPLAY_BIN)));
        return outcome(x.T.aapd);
    }).then((o) => {
        assert.strictEqual(o, 'restored', 'aapd 22.39.3');
        assert(fs.readFileSync(x.T.aapd.target).equals(fs.readFileSync(AAPD_BIN)) && fs.readFileSync(x.T.aapd.files[1]).equals(fs.readFileSync(AAPD_CONF)));
    });
});

test('a carplay backup whose record names another build-id is refused (the patcher\'s own check)', () => {
    if (!fs.existsSync(CARPLAY_BIN)) { console.log('     (skipped: CARPLAY_BIN not set)'); return; }
    const w = makeWorld(), tgt = w.T.carplay.target;
    fs.copyFileSync(CARPLAY_BIN, tgt);
    cp.execFileSync(process.execPath, [earlier.script(), 'apply', '--panel', 'high', '--yes', '--target', tgt], { stdio: 'ignore' });
    const meta = JSON.parse(fs.readFileSync(tgt + '.woc-orig.json', 'utf8'));
    meta.buildId = '00' + meta.buildId.slice(2);
    fs.writeFileSync(tgt + '.woc-orig.json', JSON.stringify(meta));
    let err = null;
    return new Promise((res) => recovery.restoreTarget(w.T.carplay, true, 1, (e) => { err = e; res(); })).then(() => {
        assert(err && /build-id/.test(err.message), String(err));
    });
});

test('the units: before their service, never blocking it, timeouts covering the bound, whitelisted', () => {
    for (const [file, svc] of [['waze-on-cluster-boot.service', 'carplay'], ['waze-on-cluster-aa-boot.service', 'aapd']]) {
        const unit = fs.readFileSync(path.join(PATCH, '..', 'systemd', file), 'utf8');
        const val = (k) => (new RegExp('^' + k + '=(.*)$', 'm').exec(unit) || [])[1];
        assert.strictEqual(val('Before'), svc + '.service');
        assert(!/^(Requires|BindsTo|Requisite|RequiredBy)=/m.test(unit), svc + ' does not depend on it');
        assert.strictEqual(val('Type'), 'oneshot');
        assert.strictEqual(val('ExecStart'), '-/bin/sh -c \'d=/var/opt/waze-on-cluster/current; [ "$$("$$d/woc-recovery" --check boot 2>/dev/null)" = boot ] && exec "$$d/woc-recovery" boot ' + svc +
            '; exec /usr/bin/node "$$d/recovery.js" boot ' + svc + '\'');
        assert(parseInt(val('TimeoutStartSec'), 10) * 1000 > recovery.BOOT_EXIT_MS + 5000, 'the step exits by its bound, inside the start timeout');
        assert(parseInt(val('TimeoutStopSec'), 10) * 1000 > recovery.BOOT_EXIT_MS, 'a stop mid-restore lets it finish');
    }
    const watcher = fs.readFileSync(path.join(PATCH, '..', 'systemd', 'waze-on-cluster-recovery.service'), 'utf8');
    assert(parseInt(/^TimeoutStopSec=(\d+)/m.exec(watcher)[1], 10) * 1000 > RESTORE_BOUND_MS);
    const c = JSON.parse(fs.readFileSync(path.join(PATCH, '..', 'component.json'), 'utf8'));
    ['waze-on-cluster-boot', 'waze-on-cluster-aa-boot', 'waze-on-cluster-recovery'].forEach((n) => assert(c.recmgr.includes(n), n));
    assert(!c.restart.some((u) => /boot/.test(u)), 'they run at boot, not at install');
    assert(c.dropins.some((d) => d.unit === 'var-opt-ro.service') && c.dropins.some((d) => d.unit === 'carplay.service') && c.dropins.some((d) => d.unit === 'aapd.service'));
    ['shutdown_mark.sh', 'recmgr_list.js', 'patch_record.js', 'remount_lock.js'].forEach((f) => assert(c.files.some((x) => x.path === f), f));
});

/* ---- the patchers' record, and the real binaries ---- */

/* A copy of a carplay build with another build-id: outside the proven list. */
function unprovenCarplay(buf) {
    const out = Buffer.from(buf), id = require('../carplay_locate.js').buildId(buf), at = out.indexOf(Buffer.from(id, 'hex'));
    assert(at > 0, 'the build-id note');
    out[at] ^= 0xff;
    return out;
}

test('an earlier release\'s patch of carplay (its record on trial) is put back at the boot step at once, never proven; this version\'s revert records a healthy run, and the record goes with the backup', async () => {
    if (!fs.existsSync(CARPLAY_BIN)) { console.log('     (skipped: CARPLAY_BIN not set)'); return; }
    const w = makeWorld();
    const tgt = w.T.carplay.target, patcher = (args) => cp.execFileSync(process.execPath, [earlier.scriptFor(args, CARPLAY_PATCH)].concat(args, ['--target', tgt]), { encoding: 'utf8' });
    fs.copyFileSync(CARPLAY_BIN, tgt);
    patcher(['apply', '--panel', 'high', '--yes']);
    assert.deepStrictEqual([record.current(tgt).patched, record.current(tgt).proven, record.current(tgt).trial], [true, false, true], 'the earlier release\'s first patch is on trial');
    w.runs = true;
    w.bin.carplay = { original: fs.readFileSync(CARPLAY_BIN), patched: fs.readFileSync(tgt) };
    const { step, watcher } = await bootUp(w, 'A', ['carplay']);
    assert.strictEqual(step.action, 'restored', 'put back before carplay starts');
    assert(fs.readFileSync(tgt).equals(fs.readFileSync(CARPLAY_BIN)) && !armedNow(), 'the shipped file, nothing armed');
    w.now.advance(61000);
    await tick(watcher);
    await whenRestored(watcher);
    assert(!fs.existsSync(record.recordPath(tgt)) && !fs.existsSync(tgt + '.woc-orig'), 'never recorded proven: no record or backup of ours left');
    patcher(['apply', '--panel', 'high', '--yes']);
    record.write(tgt, { patched: true, proven: true });
    patcher(['revert', '--yes']);
    assert.deepStrictEqual([record.current(tgt).patched, record.current(tgt).by, record.current(tgt).healthy], [false, undefined, true], 'a revert of a patch that ran healthy records it');
    patcher(['apply', '--panel', 'high', '--yes']);
    patcher(['revert', '--yes', '--drop-backup']);
    assert(!fs.existsSync(record.recordPath(tgt)), 'dropped with the backup');
});

/* The aapd patcher on copies of aapd and aapd.conf in w, with a coding of
 * KI_KOMBI_VARIANT 7 and room on the disk. */
function aapdPatcher(w) {
    const coding = path.join(w.dir, 'coding'), c = Buffer.alloc(0x1030);
    c[0x28] = 0x09;
    c[0x2c + 0x75a] = 7 << 1;
    fs.writeFileSync(coding, c);
    fs.writeFileSync(path.join(w.dir, 'df'), '#!/bin/sh\necho "F 1 2 99999999 1% /"\n', { mode: 0o755 });
    fs.copyFileSync(AAPD_BIN, w.T.aapd.target);
    fs.copyFileSync(AAPD_CONF, w.T.aapd.files[1]);
    /* an apply is an earlier release's (this version writes no patch) */
    return (args) => cp.execFileSync(process.execPath, [earlier.aaScriptFor(args, AAPD_PATCH)].concat(args, ['--target', w.T.aapd.target, '--conf', w.T.aapd.files[1], '--coding', coding]),
        { encoding: 'utf8', env: Object.assign({}, process.env, { WOC_DF: path.join(w.dir, 'df') }) });
}

test('an earlier release\'s aapd patch is recorded (its proven build), and this version\'s revert records the put-back', () => {
    if (!fs.existsSync(AAPD_BIN) || !fs.existsSync(AAPD_CONF)) { console.log('     (skipped: AAPD_BIN, AAPD_CONF not set)'); return; }
    const w = makeWorld();
    const patcher = aapdPatcher(w);
    patcher(['apply', '--yes']);
    assert.deepStrictEqual([record.current(w.T.aapd.target).patched, record.current(w.T.aapd.target).proven], [true, true]);
    patcher(['revert', '--yes']);
    assert.strictEqual(record.current(w.T.aapd.target).patched, false);
});

test('the real boot step puts back an earlier release\'s patch of a carplay copy and of an aapd copy at once, in about a second, byte for byte, no backup left, / read-only', () => {
    if (!fs.existsSync(CARPLAY_BIN) || !fs.existsSync(AAPD_BIN) || !fs.existsSync(AAPD_CONF)) { console.log('     (skipped: CARPLAY_BIN, AAPD_BIN, AAPD_CONF not set)'); return; }
    const w = makeWorld();
    const cpt = w.T.carplay.target;
    fs.writeFileSync(cpt, unprovenCarplay(fs.readFileSync(CARPLAY_BIN)));
    fs.chmodSync(cpt, 0o755);
    const unpatched = fs.readFileSync(cpt);
    cp.execFileSync(process.execPath, [earlier.script(), 'apply', '--panel', 'high', '--unproven', '--yes', '--target', cpt], { stdio: 'ignore' });
    aapdPatcher(w)(['apply', '--dpi', '170', '--yes']);
    assert(!fs.readFileSync(w.T.aapd.target).equals(fs.readFileSync(AAPD_BIN)) && !fs.readFileSync(w.T.aapd.files[1]).equals(fs.readFileSync(AAPD_CONF)), 'both patched');

    /* carplay's: an earlier release's patch of the file, put back at once. */
    /* then planned in memory for this start (its arm needs systemd here) */
    const r = runBootStep(w, 'carplay', 'A');
    assert(/restored the original carplay in/.test(r.stdout) && /carplay boot check: (restored|armed)/.test(r.stdout), r.stdout + r.stderr);
    assert(fs.readFileSync(cpt).equals(unpatched), 'the original, byte for byte');
    assert(ro());
    console.log(`     (carplay restore: boot step ${r.ms} ms in all, ${r.own} ms after node started)`);
    assert(r.own < 2000, r.stdout);

    /* aapd's: likewise, whatever the count; neither backup stays. */
    const a = runBootStep(w, 'aapd', 'B');
    assert(/restored the original aapd in/.test(a.stdout) && /aapd boot check: (restored|armed)/.test(a.stdout), a.stdout + a.stderr);
    assert(fs.readFileSync(w.T.aapd.target).equals(fs.readFileSync(AAPD_BIN)) && fs.readFileSync(w.T.aapd.files[1]).equals(fs.readFileSync(AAPD_CONF)));
    assert(!fs.existsSync(w.T.aapd.target + '.woc-orig') && !fs.existsSync(w.T.aapd.files[1] + '.woc-orig'), 'no backup of ours left');
    assert(ro());
    console.log(`     (aapd restore: boot step ${a.ms} ms in all, ${a.own} ms after node started)`);
    assert(a.own < 2000, a.stdout);
});

for (const confLeft of [true, false]) test('the boot step over patchd\'s put-back of an earlier aapd patch cut short (aapd as it ships, ' +
    (confLeft ? 'aapd.conf still patched' : 'aapd.conf as it ships too') + ', our backups beside them, a record still to plan): put back, no backup left, the patch kept on', () => {
    if (!fs.existsSync(AAPD_BIN) || !fs.existsSync(AAPD_CONF)) { console.log('     (skipped: AAPD_BIN, AAPD_CONF not set)'); return; }
    const w = makeWorld();
    aapdPatcher(w)(['apply', '--dpi', '170', '--yes']);
    const target = w.T.aapd.target, conf = w.T.aapd.files[1];
    assert(fs.existsSync(target + '.woc-orig') && fs.existsSync(conf + '.woc-orig'), 'both backups');
    /* patchd's order: the record to plan first, then the files back */
    const args = ['--conf', conf, '--dpi', '170', '--card', 'shown', '--unproven'];
    inmem.planFailed('aapd', args, 'not planned yet: putting aapd back was cut short');
    /* the build-id patchd records, of the aapd it puts back (this process's
     * inmem.js names another aapd path) */
    inmem.update('aapd', { build: inmem.buildOf(target) });
    fs.writeFileSync(target + '.new', fs.readFileSync(AAPD_BIN), { mode: 0o755 });
    fs.renameSync(target + '.new', target);
    if (!confLeft) { fs.writeFileSync(conf + '.new', fs.readFileSync(AAPD_CONF), { mode: 0o644 }); fs.renameSync(conf + '.new', conf); }
    record.write(target, { patched: false });
    const r = runBootStep(w, 'aapd', 'C');
    assert.strictEqual(r.status, 0, r.stdout + r.stderr);
    assert(!/turned the in-memory patch of aapd off/.test(r.stdout), r.stdout);
    assert(fs.readFileSync(target).equals(fs.readFileSync(AAPD_BIN)) && fs.readFileSync(conf).equals(fs.readFileSync(AAPD_CONF)), 'both as they ship: ' + r.stdout);
    assert(!fs.existsSync(target + '.woc-orig') && !fs.existsSync(conf + '.woc-orig') && !fs.existsSync(record.recordPath(target)), 'no backup or record of ours left: ' + r.stdout);
    assert.deepStrictEqual([inmem.readRecord('aapd').enabled, inmem.readRecord('aapd').args], [true, args], 'the patch stays on, planned as patchd recorded it');
    assert(ro());
});

test('the boot step restores what an older release patched where the locator now refuses a site', () => {
    if (!fs.existsSync(CARPLAY_BIN) || sha(fs.readFileSync(CARPLAY_BIN)) !== 'ddb33e33161387c6479c391684b3d019b0de54ecfcee8d6877eca94aa62f3e50') {
        console.log('     (skipped: carplay 22.28.3 not found)'); return;
    }
    require('./carplay_mutations.js')(fs.readFileSync(CARPLAY_BIN)).oldRelease().forEach((f) => {
        const w = makeWorld();
        fs.writeFileSync(w.T.carplay.target, f.patched);
        fs.chmodSync(w.T.carplay.target, 0o755);
        backup(w.T.carplay.target, f.original);
        fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: 1, unknown: 0, arm: { boot: 'A', patch: 'unknown', crashes: 1 } }));
        const r = runBootStep(w, 'carplay', 'B');
        assert(/carplay boot check: restored/.test(r.stdout), f.name + ': ' + r.stdout + r.stderr);
        assert(fs.readFileSync(w.T.carplay.target).equals(f.original), f.name + ': the original');
        assert(ro(), f.name);
    });
});

test('a service systemd started in that boot ran, even when it died before the watcher looked: a crash restart counts', async () => {
    const w = makeWorld();
    w.install('aapd', 'proven');
    await startBoot(w.recovery('aapd', 'A'));   /* armed; aapd starts, is SIGKILLed, recmgr restarts the unit */
    nsmShutdown(w, 'A', { carplay: 'running', aapd: 'killed' }, true);
    assert(/^A stopped crash ran up \d+\n$/.test(fs.readFileSync(w.T.aapd.mark, 'utf8')), fs.readFileSync(w.T.aapd.mark, 'utf8'));
    await startBoot(w.recovery('aapd', 'B'));
    assert.strictEqual(w.state('aapd').fails, 1);
});

/* ---- a head unit that refuses our parts ---- */

test('a refused head unit: a patch of ours is restored before its service starts, whatever the count, no patcher run', async () => {
    for (const [name, kind] of [['carplay', 'unproven'], ['carplay', 'proven'], ['carplay', 'file-proven'], ['carplay', 'unknown'], ['aapd', 'proven']]) {
        const w = makeWorld();
        w.install(name, kind);
        fs.writeFileSync(w.T[name].state, JSON.stringify({ fails: 0, unknown: 0, arm: { boot: 'A', at: Date.now(), patch: kind.replace(/^file-/, ''), crashes: 0, ran: true, confirmed: true, clean: false } }));
        headUnit.set(headUnit.NONE);
        try {
            const { steps } = await bootUp(w, 'B', [name]);
            assert.strictEqual(steps[name].action, 'restored', name + ' ' + kind);
        } finally { headUnit.set(headUnit.HIGH); }
        assert(w.logs.some((l) => l === headUnit.REFUSED + '; restoring the original ' + name), w.logs.join('\n'));
        assert.deepStrictEqual(w.events.slice(-1), [name + '-start:original'], 'restored before it starts');
        assert.deepStrictEqual([w.state(name).fails, w.state(name).arm], [0, null], 'nothing armed');
        assert.strictEqual(w.rec(name).by, 'refused', 'not a restore after errors');
    }
});

test('head-unit software without vsomeip 3: a patch of ours is restored before its service starts, as on any refused head unit', async () => {
    const NO3 = 'head unit: software without vsomeip 3 is not supported (no libvsomeip3.so.3)';
    for (const [name, kind] of [['carplay', 'unproven'], ['aapd', 'proven']]) {
        const w = makeWorld();
        w.install(name, kind);
        fs.writeFileSync(w.T[name].state, JSON.stringify({ fails: 0, unknown: 0, arm: { boot: 'A', at: Date.now(), patch: kind, crashes: 0, ran: true, confirmed: true, clean: false } }));
        headUnit.vsomeip3(false);
        try {
            const { steps } = await bootUp(w, 'B', [name]);
            assert.strictEqual(steps[name].action, 'restored', name + ' ' + kind);
        } finally { headUnit.vsomeip3(true); }
        assert(w.logs.some((l) => l === NO3 + '; restoring the original ' + name), w.logs.join('\n'));
        assert.deepStrictEqual(w.events.slice(-1), [name + '-start:original'], 'restored before it starts');
        assert.strictEqual(w.rec(name).by, 'refused', 'not a restore after errors');
    }
});

test('a refused head unit: the original, no backup or an untrusted backup leave the binary and / alone; a deferred restore keeps the count', async () => {
    for (const how of ['original', 'none', 'untrusted']) {
        const w = makeWorld();
        w.install('carplay', how === 'untrusted' ? 'file-unproven' : how);
        if (how === 'untrusted') fs.writeFileSync(w.T.carplay.target + '.woc-orig.json', JSON.stringify({ sha256_original: '0'.repeat(64) }));
        const before = fs.readFileSync(w.T.carplay.target);
        fs.writeFileSync(MOUNT_LOG, '');
        headUnit.set(headUnit.NONE);
        let r;
        try { r = await startBoot(w.recovery('carplay', 'B', { restore: (f, cb) => recovery.restoreTarget(w.T.carplay, true, f, cb, 1000) })); } finally { headUnit.set(headUnit.HIGH); }
        assert.strictEqual(r.action, how === 'untrusted' ? 'restore-failed' : 'idle', how);
        assert(fs.readFileSync(w.T.carplay.target).equals(before), how + ': the binary as it was');
        assert.strictEqual(fs.readFileSync(MOUNT_LOG, 'utf8'), '', how + ': no remount');
    }
    const lock = require('../remount_lock.js');
    const w = makeWorld();
    w.install('carplay', 'file-proven');
    fs.writeFileSync(w.T.carplay.state, JSON.stringify({ fails: 1, unknown: 0, arm: null }));
    assert(lock.tryAcquire());
    headUnit.set(headUnit.NONE);
    try {
        const r = await startBoot(w.recovery('carplay', 'B', { restore: (f, cb) => recovery.restoreTarget(w.T.carplay, true, f, cb) }));
        assert.deepStrictEqual([r.action, w.state('carplay').fails], ['restore-failed', 1]);
    } finally { headUnit.set(headUnit.HIGH); lock.release(); }
});

test('a refused head unit: aapd original but aapd.conf still patched is restored too', async () => {
    const w = makeWorld();
    w.install('aapd', 'original');
    fs.writeFileSync(w.T.aapd.files[1], CONF.patched);
    headUnit.set(headUnit.NONE);
    let r;
    try { r = await startBoot(w.recovery('aapd', 'B', { restore: (f, cb) => recovery.restoreTarget(w.T.aapd, true, f, cb, 1000) })); } finally { headUnit.set(headUnit.HIGH); }
    assert.strictEqual(r.action, 'restored');
    assert(fs.readFileSync(w.T.aapd.files[1]).equals(CONF.original));
    assert(ro());
});

test('the boot step turns carplay\'s patch off on a unit whose variant it cannot read and arms it on HIGH, HIGH F and MID', () => {
    for (const [unit, restored] of [[headUnit.NONE, true], [headUnit.HIGH, false], [headUnit.HIGHF, false], [headUnit.MID, false]]) {
        const w = makeWorld();
        w.install('carplay', 'unproven');
        headUnit.set(unit);
        let r;
        try { r = runBootStep(w, 'carplay', 'B'); } finally { headUnit.set(headUnit.HIGH); }
        assert.strictEqual(r.status, 0, r.stdout + r.stderr);
        if (restored) {
            assert(r.stdout.indexOf(headUnit.REFUSED + '; restoring the original carplay') >= 0 && /boot check: restored/.test(r.stdout), r.stdout);
            assert.deepStrictEqual([w.holds('carplay'), w.rec('carplay').patched, w.rec('carplay').by], ['original', false, 'refused']);
            assert(ro());
        } else {
            assert(/boot check: armed/.test(r.stdout), r.stdout);
            assert.strictEqual(w.rec('carplay').patched, true);
        }
    }
});

/* ---- the remount lock and the watcher service ---- */

test('remount lock: mutual exclusion, live PID protection, PID reuse detection, and dead PID stale break', () => {
    const lockPath = path.join(ROOT, 'stale.lock');
    const env = {
        WOC_REMOUNT_LOCK: process.env.WOC_REMOUNT_LOCK,
        WOC_REMOUNT_LOCK_STALE_MS: process.env.WOC_REMOUNT_LOCK_STALE_MS,
        WOC_PROC: process.env.WOC_PROC,
    };
    process.env.WOC_REMOUNT_LOCK = lockPath;
    process.env.WOC_REMOUNT_LOCK_STALE_MS = '50';
    process.env.WOC_PROC = '/proc';
    const key = require.resolve('../remount_lock.js'), cached = require.cache[key];
    delete require.cache[key];
    try {
        const lock = require('../remount_lock.js');
        assert.strictEqual(lock.tryAcquire(), true, 'first acquire');
        assert.strictEqual(lock.tryAcquire(), false, 'held: second acquire fails');
        /* A live holder PID is never broken on a wall-clock jump (old mtime). */
        const old = Date.now() / 1000 - 3600;
        fs.utimesSync(lockPath, old, old);
        assert.strictEqual(lock.tryAcquire(), false, 'live PID lock not broken on clock jump');
        lock.release();
        assert.strictEqual(lock.tryAcquire(), true, 'reacquire after release');
        /* A reused live PID with a mismatched start time is immediately stale. */
        if (fs.existsSync('/proc/' + process.pid + '/stat')) {
            fs.writeFileSync(lockPath, process.pid + ' 1 2026-01-01T00:00:00.000Z\n');
            assert.strictEqual(lock.tryAcquire(), true, 'reused PID lock broken immediately');
            lock.release();
        }
        fs.writeFileSync(lockPath, '999999 someone\n');
        lock.release();
        assert(fs.existsSync(lockPath), 'another holder\'s lock is not released');
        /* A dead PID is immediately stale regardless of mtime. */
        assert.strictEqual(lock.tryAcquire(), true, 'dead PID lock broken immediately');
        lock.release();
    } finally {
        require.cache[key] = cached;
        Object.keys(env).forEach((k) => { if (env[k] === undefined) delete process.env[k]; else process.env[k] = env[k]; });
    }
});

test('boot step unlocks state lock cleanly before exiting and does not load aapd_patch.js', () => {
    const w = makeWorld();
    w.install('carplay', 'unproven');
    const r = runBootStep(w, 'carplay', 'A');
    assert.strictEqual(r.status, 0, r.stdout + r.stderr);
    assert(!fs.existsSync(w.T.carplay.state + '.lock'), 'no leaked state.lock after boot step');
    /* Verify requiring recovery.js + coding path does not eagerly load aapd_patch.js. */
    const check = cp.spawnSync(process.execPath, ['-e',
        'var r = require(' + JSON.stringify(RECOVERY_PATH) + '); ' +
        'var loaded = Object.keys(require.cache).some(function (k) { return /aapd_patch\\.js$/.test(k); }); ' +
        'if (loaded) process.exit(1);'
    ], { encoding: 'utf8' });
    assert.strictEqual(check.status, 0, 'recovery.js did not eagerly load aapd_patch.js: ' + check.stderr);
    /* Verify inmem.parsePlan does not load carplay_patch.js. */
    const checkCp = cp.spawnSync(process.execPath, ['-e',
        'var im = require(' + JSON.stringify(path.join(PATCH, 'inmem.js')) + '); ' +
        'im.parsePlan("wocplan 1\\nbuild-id aa\\nedit v 10 00 01\\nend 1\\n"); ' +
        'if (Object.keys(require.cache).some(function (k) { return /carplay_patch\\.js$/.test(k); })) process.exit(1);'
    ], { encoding: 'utf8' });
    assert.strictEqual(checkCp.status, 0, 'inmem.parsePlan did not load carplay_patch.js: ' + checkCp.stderr);
});

test('watcher _decide skips redundant state write when boot step already armed this boot', async () => {
    const w = makeWorld();
    w.install('carplay', 'proven');
    await bootUp(w, 'A');
    const watcher = w.recovery('carplay', 'A');
    let saves = 0;
    const origSave = watcher._save;
    watcher._save = function () { saves++; return origSave.apply(this, arguments); };
    const r = await startBoot(watcher);
    assert.strictEqual(r.action, 'armed');
    assert.strictEqual(saves, 0, 'no redundant state write when already armed for this boot');
});

test('probe interval backs off up to 60 s while a service stays down and resets on active', async () => {
    const w = makeWorld();
    w.install('aapd', 'none');
    let probes = 0;
    const watcher = w.recovery('aapd', 'A', { probe: (cb) => { probes++; cb(Object.assign({}, w.svc.aapd)); } });
    await startBoot(watcher);
    /* First 3 down probes stay at 5 s, then back off 10 s -> 20 s -> 40 s -> 60 s. */
    for (let i = 0; i < 300; i++) { await tick(watcher); w.now.advance(1000); }
    assert(probes >= 6 && probes <= 12, 'backed off from 60 probes to ' + probes);
    w.svc.aapd.starts();
    for (let i = 0; i < 65; i++) { await tick(watcher); w.now.advance(1000); }
    assert.strictEqual(watcher._downProbes, 0, 'active run resets down probe backoff');
});

test('probeTargets queries multiple units in one systemctl show invocation', async () => {
    const w = makeWorld();
    const calls = path.join(w.dir, 'batch-calls'), sc = path.join(w.dir, 'batch-sc');
    fs.writeFileSync(sc, '#!/bin/sh\necho "$*" >> "' + calls + '"\n' +
        'printf "InvocationID=run-cp\\nMainPID=101\\nActiveState=active\\nResult=success\\n\\n' +
        'InvocationID=run-aa\\nMainPID=202\\nActiveState=inactive\\nResult=success\\n"\n', { mode: 0o755 });
    const out = cp.execFileSync(process.execPath, ['-e',
        'var r = require(process.argv[1]); ' +
        'r.probeTargets([r.TARGETS.carplay, r.TARGETS.aapd], function (infos) { console.log(JSON.stringify(infos)); });',
        RECOVERY_PATH
    ], { env: Object.assign({}, process.env, { WOC_SYSTEMCTL: sc }), encoding: 'utf8' });
    const infos = JSON.parse(out.trim());
    assert.strictEqual(fs.readFileSync(calls, 'utf8').trim().split('\n').length, 1, 'one systemctl invocation');
    assert.strictEqual(infos[0].pid, 101);
    assert.strictEqual(infos[1].pid, 202);
    assert.strictEqual(infos[1].state, 'inactive');
});

test('the watcher service stays up without a patch to watch, and stops on SIGTERM', async () => {
    const w = makeWorld();
    w.install('carplay', 'none');
    fs.writeFileSync(path.join(w.dir, 'boot_id'), 'boot-idle\n');
    const calls = path.join(w.dir, 'calls'), sc = path.join(w.dir, 'sc');
    fs.writeFileSync(sc, '#!/bin/sh\necho "$*" >> "' + calls + '"\n', { mode: 0o755 });
    const wc = watcher.command(Object.assign({}, process.env, { WOC_CARPLAY: w.T.carplay.target, WOC_AAPD: w.T.aapd.target, WOC_RECOVERY_STATE: w.T.carplay.state,
        WOC_BOOT_ID: path.join(w.dir, 'boot_id'), WOC_SYSTEMCTL: sc, WOC_RECOVERY_TICK_MS: '50' }));
    const child = cp.spawn(wc.file, wc.args, { env: wc.env, stdio: 'ignore' });
    try {
        let exit = null;
        const exited = new Promise((r) => child.on('exit', (code, signal) => { exit = { code, signal }; r(); }));
        const probed = () => fs.existsSync(calls) && /^show carplay\.service/m.test(fs.readFileSync(calls, 'utf8'));
        for (let t = Date.now(); !probed() && exit === null && Date.now() - t < 3000;) await new Promise((r) => setTimeout(r, 20));
        assert(probed(), 'the first tick ran: ' + JSON.stringify(exit));
        await new Promise((r) => setTimeout(r, 300));
        assert.strictEqual(exit, null, 'still running after its ticks');
        child.kill('SIGTERM');
        await Promise.race([exited, new Promise((r) => setTimeout(r, 2000))]);
        assert(exit && exit.code === 0, 'a SIGTERM ends it cleanly: ' + JSON.stringify(exit));
    } finally { if (child.exitCode === null && child.signalCode === null) child.kill('SIGKILL'); }
});

/* TEST_ONLY=<part of a name> runs only the tests it names. */
const run = tests.filter((t) => !process.env.TEST_ONLY || t.name.indexOf(process.env.TEST_ONLY) >= 0);

async function main() {
    let failed = 0;
    try {
        for (const t of run) {
            try { await t.fn(); console.log(`ok   ${t.name}`); }
            catch (err) { failed++; console.log(`FAIL ${t.name}\n     ${err && err.stack}`); }
        }
    } finally { cp.execFileSync('rm', ['-rf', ROOT]); }
    console.log(`${run.length - failed}/${run.length} passed`);
    process.exit(failed ? 1 : 0);
}

main();
