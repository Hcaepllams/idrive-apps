// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
'use strict';
/**
 * Boot recovery's watcher as waze-on-cluster-recovery.service runs it, a
 * process on a head unit's files: each case runs on recovery.js's own
 * watcher and on the native one (woc-recovery, when WOC_WATCHER names its
 * build: make test builds it), each in a world of its own set up the same
 * way, and both must end with the same state files, patch records, starts
 * and log. recovery.js's watcher is the rule (recovery_test.js tests it
 * case by case); this holds the native one to it.
 *
 * Only systemd is faked: a systemctl that shows each unit as the case
 * writes it and records every call, and a /proc holding the services'
 * processes (their exe, maps, memory and environment).
 *
 *   node patch/test/recovery_watcher_test.js
 */
const assert = require('assert');
require('./head_unit_env.js');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const cp = require('child_process');
const tmp = require('./tmp.js');
const watcher = require('./watcher.js');

const sha = (b) => crypto.createHash('sha256').update(b).digest('hex');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function until(fn, ms, what) {
    for (const t = Date.now(); Date.now() - t < ms;) { if (fn()) return; await sleep(25); }
    assert(fn(), 'timed out waiting for ' + what);
}
const readJson = (f) => { try { return JSON.parse(fs.readFileSync(f, 'utf8')); } catch (e) { return null; } };

const BOOT = 'boot-1';
/* carplay's patch in memory: a plan of one edit at 0x10, and where the
 * service's process maps carplay */
const PLAN = 'wocplan 1\nbuild-id 00112233\nedit variant 10 0011 2233\nend 1\n';
const BASE = 0x400000;

function synthetic(seed) {
    const h = crypto.createHash('sha512').update(seed).digest(), out = Buffer.alloc(65536);
    for (let i = 0; i < out.length; i++) out[i] = h[i % h.length] ^ (i & 0xff);
    const patched = Buffer.from(out);
    [100, 2000, 30000].forEach((o) => { patched[o] ^= 0xff; });
    return { original: out, patched };
}

const SYSTEMCTL = `#!/bin/sh
D="$(dirname "$0")"
echo "$*" >> "$D/calls"
case "$1" in
show)
  shift
  if [ "$1" = shutdown.target ]; then
    if [ -e "$D/stopping" ]; then printf 'ActiveState=active\\nJob=\\n\\nActiveState=inactive\\nJob=\\n'; else printf 'ActiveState=inactive\\nJob=\\n\\nActiveState=inactive\\nJob=\\n'; fi
    exit 0
  fi
  first=1
  for u in "$@"; do
    case "$u" in -p) break;; esac
    [ $first = 1 ] || echo
    first=0
    cat "$D/units/$u" 2>/dev/null
  done ;;
is-system-running) if [ -e "$D/stopping" ]; then echo stopping; else echo running; fi ;;
start) echo "$2" >> "$D/started"; if [ -e "$D/start-fails" ]; then echo "Job for $2 failed." >&2; exit 1; fi; [ -x "$D/on-start" ] && "$D/on-start" "$2" ;;
esac
exit 0
`;

/* One head unit for implementation impl. opts: aapd (the unit has it),
 * recmgr (recmgr loaded both entries this boot; default true), sameLog
 * (false: the logs may differ), healthy (the healthy minute in ms, for the
 * cases that wait for it; else 60 s, past every case's crash however
 * loaded the machine is). */
function world(impl, opts) {
    opts = Object.assign({ recmgr: true }, opts);
    const dir = tmp.dir(), p = (...x) => path.join(dir, ...x);
    ['var', 'shm', 'run', 'proc', 'units', 'bin', 'sin'].forEach((d) => fs.mkdirSync(p(d)));
    const uid = process.getuid(), gid = process.getgid();
    fs.writeFileSync(p('passwd'), `root:x:0:0::/:/bin/sh\nme:x:${uid}:${gid}::/:/bin/sh\n`);
    fs.writeFileSync(p('group'), `root:x:0:\nmine:x:${gid}:\n`);
    fs.writeFileSync(p('boot_id'), BOOT + '\n');
    fs.writeFileSync(p('libwocpatch.so'), 'lib');
    fs.writeFileSync(p('systemctl'), SYSTEMCTL, { mode: 0o755 });
    fs.writeFileSync(p('relays'), '#!/bin/sh\necho "relays: freed 2 ($(id -u))"\n', { mode: 0o755 });
    fs.writeFileSync(p('mounts'), '/dev/root / ext4 ro 0 0\n');
    fs.writeFileSync(p('mount'), '#!/bin/sh\necho "$*" >> "' + p('mount.log') + '"\ncase "$*" in *remount,rw*) echo "/dev/root / ext4 rw 0 0" > "' + p('mounts') +
        '";; *remount,ro*) echo "/dev/root / ext4 ro 0 0" > "' + p('mounts') + '";; esac\n', { mode: 0o755 });
    const list = '[Whitelist]\ncarplay\naapd\n[WhitelistExitSuccess]\ncarplay\naapd\n';
    /* recmgr's list as it stood at boot: the deploy tool's copy of this boot
     * (true), its record of the list in an earlier boot ('seen'), or the
     * list older than the boot ('btime') */
    if (opts.recmgr) fs.writeFileSync(p('recmgr.conf'), list);
    if (opts.recmgr === true) fs.writeFileSync(p('recmgr-at-boot.json'), JSON.stringify({ boot: BOOT, text: list }));
    if (opts.recmgr === 'seen') fs.writeFileSync(p('recmgr-seen.json'), JSON.stringify({ boot: 'boot-0', sha256: sha(Buffer.from(list)) }));
    if (opts.recmgr === 'btime') {
        fs.utimesSync(p('recmgr.conf'), new Date(Date.now() - 3600e3), new Date(Date.now() - 3600e3));
        fs.writeFileSync(p('proc-stat'), 'cpu 1 2 3\nbtime ' + Math.floor(Date.now() / 1000 - 60) + '\nprocesses 9\n');
    }
    const w = { dir, p, impl, bin: {}, carplay: p('bin', 'carplay'), aapd: p('bin', 'aapd'), aapdConf: p('bin', 'aapd.conf'), proc: null, patchId: {} };
    w.bin.carplay = synthetic('carplay');
    fs.writeFileSync(w.carplay, w.bin.carplay.original, { mode: 0o755 });
    fs.chmodSync(w.carplay, 0o755);
    if (opts.aapd) {
        fs.writeFileSync(w.aapd, synthetic('aapd').original, { mode: 0o755 });
        fs.writeFileSync(w.aapdConf, '{}\n');
    }
    w.env = Object.assign({}, process.env, {
        WOC_CARPLAY: w.carplay, WOC_AAPD: w.aapd, WOC_AAPD_CONF: w.aapdConf, WOC_AAPD_RUN_CONF: p('run', 'aapd.conf'),
        WOC_STATE_DIR: p('var'), WOC_PATCH_SOCK: p('shm', 'patch.sock'), WOC_PRELOAD_DIR: p('run'), WOC_PRELOAD_LIB: p('libwocpatch.so'),
        WOC_PROC: p('proc'), WOC_BOOT_ID: p('boot_id'), WOC_PROC_STAT: p('proc-stat'), WOC_SYSTEMCTL: p('systemctl'),
        WOC_PASSWD: p('passwd'), WOC_GROUP: p('group'), WOC_RECMGR_CONF: p('recmgr.conf'), WOC_RECMGR_AT_BOOT: p('recmgr-at-boot.json'),
        WOC_RECMGR_SEEN: p('recmgr-seen.json'), WOC_REMOUNT_LOCK: p('shm', 'remount.lock'), WOC_MOUNT: p('mount'), WOC_PROC_MOUNTS: p('mounts'),
        WOC_SIN_DIR: p('sin'), WOC_AA_RELAYS: p('relays'), WOC_RECOVERY_TICK_MS: '50', WOC_RECOVERY_HEALTHY_MS: String(opts.healthy || 60000), WOC_SQLITE: p('no-sqlite'),
    });
    delete w.env.WOC_RECOVERY_STATE;
    w.state = (name) => readJson(p('var', name === 'aapd' ? 'aa-boot-recovery.json' : 'boot-recovery.json'));
    w.record = (name) => readJson(p('var', 'inmem-' + (name || 'carplay') + '.json'));
    w.calls = () => { try { return fs.readFileSync(p('calls'), 'utf8').split('\n').filter(Boolean); } catch (e) { return []; } };
    w.started = () => { try { return fs.readFileSync(p('started'), 'utf8').split('\n').filter(Boolean); } catch (e) { return []; } };
    w.armed = (name) => fs.existsSync(p('run', (name || 'carplay') + '.env'));

    /* The unit as systemctl shows it. */
    w.unit = (name, props) => fs.writeFileSync(p('units', name + '.service'), Object.keys(props).map((k) => k + '=' + props[k]).join('\n') + '\n');
    /* A run of the service, its process in /proc running its file. */
    w.runs = (name, run, pid) => {
        const target = name === 'aapd' ? w.aapd : w.carplay, d = p('proc', String(pid)), st = fs.statSync(target);
        fs.mkdirSync(d);
        fs.symlinkSync(target, path.join(d, 'exe'));
        fs.writeFileSync(path.join(d, 'maps'), `${BASE.toString(16)}-${(BASE + 0x10000).toString(16)} r-xp 00000000 08:01 ${st.ino} ${target}\n`);
        const mem = fs.openSync(path.join(d, 'mem'), 'w');
        fs.writeSync(mem, Buffer.from('2233', 'hex'), 0, 2, BASE + 0x10);
        fs.closeSync(mem);
        fs.writeFileSync(path.join(d, 'environ'), 'PATH=/bin\0' + (w.patchId[name] ? 'WOC_PATCH_ID=' + w.patchId[name] + '\0' : ''));
        w.unit(name, { InvocationID: run, ExecMainStartTimestampMonotonic: '1000', MainPID: pid, ActiveState: 'active', Result: 'success', ExecMainCode: '0',
            ExecMainStatus: '0', User: 'me', Group: 'mine' });
        fs.writeFileSync(p('run', name + '.result'), JSON.stringify({ v: 1, pid, applied: true, edits: ['variant'] }) + '\n');
    };
    /* The run ends: its process gone, the unit as systemd leaves it. */
    w.ends = (name, run, pid, how) => {
        cp.execFileSync('rm', ['-rf', p('proc', String(pid))]);
        const end = { crash: ['failed', 'core-dump', '3', '11'], kill: name === 'aapd' ? ['failed', 'signal', '2', '9'] : ['inactive', 'success', '2', '9'],
            exit: ['inactive', 'success', '1', '0'] }[how];
        w.unit(name, { InvocationID: run, ExecMainStartTimestampMonotonic: '1000', MainPID: 0, ActiveState: end[0], Result: end[1], ExecMainCode: end[2],
            ExecMainStatus: end[3], User: 'me', Group: 'mine' });
    };
    /* carplay's patch in memory as patchd leaves it, and this boot armed
     * with it as the boot step leaves it (fields: proven, trial). */
    w.inmem = (fields, fails) => {
        const st = fs.statSync(w.carplay), planSha = sha(Buffer.from(PLAN));
        fs.writeFileSync(p('var', 'inmem-carplay.plan'), PLAN);
        fs.writeFileSync(p('var', 'inmem-carplay.json'), JSON.stringify(Object.assign({ v: 1, enabled: true, target: w.carplay, ino: st.ino, size: st.size,
            mtime: st.mtime.getTime(), sha256: sha(w.bin.carplay.original), build: '00112233', planSha256: planSha, edits: ['variant'], args: ['--panel', 'high'],
            inputs: [], copies: {}, future: { kept: [1, 'two'] } }, fields, { at: '2026-01-01T00:00:00.000Z' })) + '\n');
        fs.writeFileSync(p('run', 'carplay.plan'), PLAN);
        fs.writeFileSync(p('run', 'carplay.env'), `LD_PRELOAD=${p('libwocpatch.so')}\nWOC_PATCH_PLAN=${p('run', 'carplay.plan')}\nWOC_PATCH_RESULT=${p('run', 'carplay.result')}\n` +
            `WOC_PATCH_ID=${sha(Buffer.from(planSha))}\n`);
        w.armState('carplay', fields.proven && !fields.trial ? 'proven' : 'unproven', true, fails);
    };
    /* aapd's patch in memory as patchd leaves it, with the copy of
     * aapd.conf it reads (an input and a copy, the run started with their
     * WOC_PATCH_ID), and this boot armed with it. */
    w.aaInmem = (fields, fails, starts) => {
        const st = fs.statSync(w.aapd), cst = fs.statSync(w.aapdConf), planSha = sha(Buffer.from(PLAN)), copy = Buffer.from('{"redirected":1}\n');
        fs.writeFileSync(p('var', 'inmem-aapd.plan'), PLAN);
        fs.writeFileSync(p('var', 'inmem-aapd.conf'), copy);
        const rec = Object.assign({ v: 3, enabled: true, target: w.aapd, ino: st.ino, size: st.size, mtime: st.mtime.getTime(), sha256: 'aa', build: '00112233',
            planSha256: planSha, edits: ['gate'], writes: { dpi: 180 }, args: ['--conf', w.aapdConf],
            inputs: [{ file: w.aapdConf, ino: cst.ino, size: cst.size, mtime: cst.mtime.getTime(), sha256: sha(fs.readFileSync(w.aapdConf)) }],
            copies: { conf: sha(copy) }, future: 'kept', rev: 3, coding: 7 }, fields, { at: '2026-01-01T00:00:00.000Z' });
        fs.writeFileSync(p('var', 'inmem-aapd.json'), JSON.stringify(rec) + '\n');
        w.patchId.aapd = sha(Buffer.from(planSha + ' conf=' + sha(copy)));
        fs.writeFileSync(p('run', 'aapd.plan'), PLAN);
        fs.writeFileSync(p('run', 'aapd.conf'), copy);
        fs.writeFileSync(p('run', 'aapd.env'), `LD_PRELOAD=${p('libwocpatch.so')}\nWOC_PATCH_PLAN=${p('run', 'aapd.plan')}\nWOC_PATCH_RESULT=${p('run', 'aapd.result')}\n` +
            `WOC_PATCH_ID=${w.patchId.aapd}\n`);
        w.armState('aapd', fields.proven && !fields.trial ? 'proven' : 'unproven', true, fails, starts);
    };
    /* A patch of carplay's file as an earlier release wrote it: the
     * original in our backup with its record, and the patch record. */
    w.filePatch = (fails) => {
        const b = w.bin.carplay;
        fs.writeFileSync(w.carplay, b.patched);
        fs.chmodSync(w.carplay, 0o755);
        fs.writeFileSync(w.carplay + '.woc-orig', b.original, { mode: 0o600 });
        fs.writeFileSync(w.carplay + '.woc-orig.json', JSON.stringify({ target: w.carplay, sha256_original: sha(b.original) }));
        const st = fs.statSync(w.carplay);
        fs.writeFileSync(w.carplay + '.woc-patch.json', JSON.stringify({ patched: true, proven: false, ino: st.ino, size: st.size, mtime: st.mtime.getTime() }) + '\n');
        w.armState('carplay', 'unproven', false, fails);
    };
    /* the counter as the boot step leaves it for this boot */
    w.armState = (name, patch, inMem, fails, starts) => {
        const arm = { boot: BOOT, at: Date.now(), patch, crashes: 0, ran: false, confirmed: false, clean: false, crashKey: 0 };
        if (inMem) arm.inmem = true;
        fs.writeFileSync(p('var', name === 'aapd' ? 'aa-boot-recovery.json' : 'boot-recovery.json'),
            JSON.stringify({ fails: fails || 0, unknown: 0, arm, prev: null, starts: starts ? { boot: BOOT, n: starts } : null, ended: null, log: [] }) + '\n');
    };
    /* the shutdown mark of this boot, as shutdown_mark.sh writes it */
    w.mark = (name, text) => fs.writeFileSync(p('var', name === 'aapd' ? 'shutdown-aapd' : 'shutdown'), BOOT + ' ' + text + '\n');
    /* `systemctl start` runs the unit again as run, pid */
    w.onStart = (name, run, pid) => {
        fs.writeFileSync(p('on-start'), `#!/bin/sh\n[ "$1" = "${name}.service" ] || exit 0\nnode -e ${JSON.stringify(`
            var fs = require('fs'), d = ${JSON.stringify(dir)};
            fs.writeFileSync(d + '/units/${name}.service', 'InvocationID=${run}\\nExecMainStartTimestampMonotonic=2000\\nMainPID=${pid}\\nActiveState=active\\nResult=success\\nExecMainCode=0\\nExecMainStatus=0\\nUser=me\\nGroup=mine\\n');
            fs.mkdirSync(d + '/proc/${pid}');`)}\n`, { mode: 0o755 });
    };

    w.out = '';
    w.start = () => {
        const c = impl.command(w.env);
        w.child = cp.spawn(c.file, c.args, { env: c.env, stdio: ['ignore', 'pipe', 'pipe'] });
        w.child.stdout.on('data', (d) => { w.out += d; });
        w.child.stderr.on('data', (d) => { w.out += d; });
        w.exit = new Promise((r) => w.child.on('exit', (code, signal) => r({ code, signal })));
    };
    w.stop = async () => {
        w.child.kill('SIGTERM');
        const r = await Promise.race([w.exit, sleep(10000).then(() => null)]);
        if (!r) w.child.kill('SIGKILL');
        return r;
    };
    /* the watcher's first look at carplay */
    w.probed = (unit) => until(() => w.calls().some((c) => c.indexOf('show') === 0 && c.indexOf(unit || 'carplay.service') > 0 && /InvocationID/.test(c)), 8000, 'a probe');
    return w;
}

/* What two worlds must agree on: the files as written, with this world's
 * folder, the times and the uptime taken out. */
function outcome(w) {
    const norm = (v) => JSON.parse(JSON.stringify(v === undefined ? null : v).split(w.dir).join('<W>')
        .replace(/\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z/g, '<time>').replace(/ up \d+ s/g, ''));
    const st = (n) => {
        const s = norm(w.state(n));
        if (s && s.arm && typeof s.arm.at === 'number') s.arm.at = 'at';
        if (s && s.prev && typeof s.prev.at === 'number') s.prev.at = 'at';
        return s;
    };
    const lines = w.out.split('\n').filter((l) => / recovery: /.test(l)).map((l) => l.replace(/^\[[^\]]*\] /, '').split(w.dir).join('<W>')
        .replace(/ in \d+ ms/g, ' in <n> ms').replace(/\.tmp\.\d+/g, '.tmp.<pid>').replace(/ held by \d+ /g, ' held by <pid> '));
    const rec = norm(w.record());
    if (rec) { delete rec.ino; delete rec.mtime; }
    /* each file as written, byte for byte but for the world's times, inodes and pids: the keys in the same order */
    const raw = {};
    ['boot-recovery.json', 'aa-boot-recovery.json', 'inmem-carplay.json', 'inmem-aapd.json'].forEach((n) => {
        let t = null;
        try { t = fs.readFileSync(p2(w, 'var', n), 'utf8'); } catch (e) { return; }
        raw[n] = t.split(w.dir).join('<W>').replace(/\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z/g, '<time>').replace(/ up \d+ s/g, '')
            .replace(/"(at|ino|mtime)":\d+/g, '"$1":<n>');
    });
    return { raw, carplay: st('carplay'), aapd: st('aapd'), record: rec, armed: w.armed(), aaArmed: w.armed('aapd'), started: w.started(),
        carplayFile: sha(fs.readFileSync(w.carplay)) === sha(w.bin.carplay.original) ? 'original' : 'other', log: lines };
}

function p2(w, ...x) { return path.join(w.dir, ...x); }

const cases = [];
function test(name, fn, opts) { cases.push({ name, fn, opts }); }

test('a healthy run of a patch on trial confirms the start and records the patch proven', async (w) => {
    w.inmem({ proven: false, trial: true });
    w.runs('carplay', 'run-1', 4001);
    w.start();
    await until(() => { const s = w.state('carplay'), r = w.record(); return s && s.arm && s.arm.confirmed && r && r.proven === true; }, 10000, 'proven');
    await sleep(300);
    const r = await w.stop();
    assert.deepStrictEqual(r, { code: 0, signal: null });
    const rec = w.record(), st = w.state('carplay');
    assert(rec.proven === true && rec.trial === false && /T/.test(rec.provenAt) && rec.enabled === true, JSON.stringify(rec));
    assert(st.arm.ran === true && st.arm.confirmed === true && st.fails === 0, JSON.stringify(st));
    assert(w.armed(), 'still armed');
}, { healthy: 400 });

test('a crash of a patch not proven where recmgr loaded carplay: turned off at once, carplay started again', async (w) => {
    w.inmem({ proven: false, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.onStart('carplay', 'run-2', 4002);
    w.start();
    await w.probed();
    await sleep(200);
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => w.started().length > 0, 9000, 'the start');
    await sleep(300);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    const rec = w.record(), st = w.state('carplay');
    assert(rec.enabled === false && rec.by === 'recovery' && rec.fails === 1 && rec.why === 'boot', JSON.stringify(rec));
    assert(!w.armed(), 'the next start runs stock');
    assert(st.fails === 0 && st.arm === null && st.ended.run === 'run-1' && st.starts.n === 1, JSON.stringify(st));
    assert.deepStrictEqual(w.started(), ['carplay.service']);
});

test('a crash where recmgr did not load carplay: counted for the boot step, nothing restored or started', async (w) => {
    w.inmem({ proven: true, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.start();
    await w.probed();
    await sleep(200);
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => { const s = w.state('carplay'); return s && s.arm && s.arm.crashes === 1; }, 5000, 'the crash counted');
    await sleep(600);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(w.armed() && w.record().enabled === true, 'the patch stays');
    assert.deepStrictEqual(w.started(), []);
}, { recmgr: false });

test('a proven patch: the first crash starts carplay again, the second in the same start turns it off', async (w) => {
    w.inmem({ proven: true, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.onStart('carplay', 'run-2', 4002);
    w.start();
    await w.probed();
    await sleep(200);
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => w.started().length === 1, 9000, 'the first start');
    await until(() => w.calls().filter((c) => /^show carplay\.service .*InvocationID/.test(c)).length >= 3, 5000, 'the new run probed');
    await sleep(200);
    w.ends('carplay', 'run-2', 4002, 'crash');
    await until(() => { const r = w.record(); return r && r.enabled === false; }, 5000, 'turned off');
    await sleep(300);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    const rec = w.record();
    assert(rec.by === 'recovery' && rec.fails === 2 && rec.why === 'boot', JSON.stringify(rec));
});

test('a patch in carplay\'s file crashing: the JavaScript restore writes the original back, / read-only again', async (w) => {
    w.filePatch();
    w.runs('carplay', 'run-1', 4001);
    w.onStart('carplay', 'run-2', 4002);
    w.start();
    await w.probed();
    await sleep(200);
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => fs.readFileSync(w.carplay).equals(w.bin.carplay.original), 8000, 'the original written');
    await until(() => w.started().length > 0, 9000, 'the start');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    const rec = readJson(w.carplay + '.woc-patch.json');
    assert(rec && rec.patched === false && rec.by === 'recovery' && rec.fails === 1 && rec.why === 'boot', JSON.stringify(rec));
    assert(/remount,rw/.test(fs.readFileSync(w.p('mount.log'), 'utf8')) && /ro 0 0/.test(fs.readFileSync(w.p('mounts'), 'utf8')), '/ read-only again');
});

test('aapd exits: started again 2 s later, its input relays freed first as its own user', async (w) => {
    w.runs('carplay', 'run-c', 4001);
    w.runs('aapd', 'run-a1', 5001);
    w.onStart('aapd', 'run-a2', 5002);
    w.start();
    await w.probed('aapd.service');
    await sleep(200);
    w.ends('aapd', 'run-a1', 5001, 'exit');
    await until(() => w.started().indexOf('aapd.service') >= 0, 8000, 'the start');
    await sleep(300);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(/aapd's input relays: relays: freed 2 \(\d+\) \(as me:mine\)/.test(w.out), w.out);
    assert(/starting aapd in 2 s/.test(w.out), w.out);
    assert.strictEqual(w.state('aapd').starts.n, 1);
}, { aapd: true });

test('aapd killed by another than patchd: started again; carplay killed by patchd: left to patchd', async (w) => {
    w.runs('carplay', 'run-c', 4001);
    w.runs('aapd', 'run-a1', 5001);
    w.onStart('aapd', 'run-a2', 5002);
    fs.writeFileSync(w.p('shm', 'carplay-killed'), 'run-c\n');
    w.start();
    await w.probed('aapd.service');
    await sleep(200);
    w.ends('aapd', 'run-a1', 5001, 'kill');
    w.ends('carplay', 'run-c', 4001, 'kill');
    await until(() => w.started().indexOf('aapd.service') >= 0, 8000, 'the start');
    await sleep(600);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(/aapd \(run run-a1\) was killed/.test(w.out) && !/carplay \(run run-c\) was killed/.test(w.out), w.out);
    assert.deepStrictEqual(w.started(), ['aapd.service']);
    assert.strictEqual(w.state('carplay').ended.run, 'run-c');
}, { aapd: true });

test('aapd crashes in the run a pending change replaced: not counted, started again', async (w) => {
    w.runs('carplay', 'run-c', 4001);
    w.runs('aapd', 'run-a1', 5001);
    w.onStart('aapd', 'run-a2', 5002);
    fs.writeFileSync(w.p('shm', 'aa-pending'), 'apply\n');
    w.start();
    await until(() => w.calls().filter((c) => /aapd\.service/.test(c) && /InvocationID/.test(c)).length >= 1, 8000, 'aapd probed');
    await sleep(200);
    w.ends('aapd', 'run-a1', 5001, 'crash');
    await until(() => w.started().indexOf('aapd.service') >= 0, 8000, 'the start');
    await sleep(300);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(/aapd ran the file a change replaced: not counted/.test(w.out), w.out);
}, { aapd: true });

test('stopped while the system stops: the armed start ended in order', async (w) => {
    w.inmem({ proven: true, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.start();
    await until(() => /carplay healthy/.test(w.out), 8000, 'the healthy minute');
    fs.writeFileSync(w.p('stopping'), '');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    const st = w.state('carplay');
    assert(st.arm.clean === true, JSON.stringify(st));
    assert(/carplay: stopped while the system is stopping: this start ended in order/.test(w.out), w.out);
}, { healthy: 400 });

test('the state file cannot be written: a crash turns the patch off at once', async (w) => {
    w.inmem({ proven: true, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.onStart('carplay', 'run-2', 4002);
    w.start();
    await w.probed();
    await sleep(200);
    /* a folder where the state's temporary file goes (made once a save in flight has renamed its own) */
    await until(() => { try { fs.mkdirSync(w.p('var', 'boot-recovery.json.tmp.' + w.child.pid)); return true; } catch (e) { return false; } }, 5000, 'the folder');
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => { const r = w.record(); return r && r.enabled === false; }, 8000, 'turned off');
    await sleep(300);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(/restoring the original carplay: the boot-recovery state cannot be saved/.test(w.out), w.out);
});

test('a stop as it starts: it ends cleanly, the boot decision made or not begun', async (w) => {
    w.inmem({ proven: true, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.start();
    await until(() => w.calls().length > 0, 8000, 'the watcher started');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(w.armed() && w.record().enabled === true, 'nothing turned off');
}, { sameLog: false });

test('a stop during a restore of carplay\'s file waits for it: / read-only again, the original whole', async (w) => {
    w.filePatch();
    w.runs('carplay', 'run-1', 4001);
    /* each remount takes a second */
    fs.writeFileSync(w.p('mount'), '#!/bin/sh\nsleep 1\necho "$*" >> "' + w.p('mount.log') + '"\ncase "$*" in *remount,rw*) echo "/dev/root / ext4 rw 0 0" > "' +
        w.p('mounts') + '";; *remount,ro*) echo "/dev/root / ext4 ro 0 0" > "' + w.p('mounts') + '";; esac\n', { mode: 0o755 });
    w.start();
    await w.probed();
    await sleep(200);
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => /restoring the original carplay/.test(w.out), 8000, 'the restore under way');
    const r = await w.stop();
    assert.deepStrictEqual(r, { code: 0, signal: null });
    assert(fs.readFileSync(w.carplay).equals(w.bin.carplay.original), 'the original whole');
    assert(/ro 0 0/.test(fs.readFileSync(w.p('mounts'), 'utf8')), '/ read-only again');
    assert(/restored the original carplay/.test(w.out), w.out);
});


test('aapd\'s patch in memory on trial: a healthy run records it proven and makes its next start quick again; its first crash turns it off', async (w) => {
    w.runs('carplay', 'run-c', 4001);
    w.aaInmem({ proven: false, trial: true }, 0, 2);
    w.runs('aapd', 'run-a1', 5001);
    w.onStart('aapd', 'run-a2', 5002);
    w.start();
    await until(() => { const r = w.record('aapd'), s = w.state('aapd'); return r && r.proven === true && s && s.starts && s.starts.n === 0; }, 10000, 'proven, starts again quick');
    w.ends('aapd', 'run-a1', 5001, 'crash');
    await until(() => w.started().indexOf('aapd.service') >= 0, 8000, 'the start');
    await sleep(300);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    const rec = w.record('aapd');
    assert(rec.enabled === false && rec.by === 'recovery' && rec.fails === 1 && rec.why === 'crash' && rec.future === 'kept', JSON.stringify(rec));
    assert(!w.armed('aapd'), 'the next start runs stock');
    assert(/aapd crashes while patched: 1/.test(w.out) && /starting aapd in 2 s/.test(w.out), w.out);
}, { aapd: true, healthy: 400 });

test('recmgr\'s list as it stood in an earlier boot (recmgr-seen.json): a crash turns the patch off and carplay is started again', async (w) => {
    w.inmem({ proven: false, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.onStart('carplay', 'run-2', 4002);
    w.start();
    await w.probed();
    await sleep(200);
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => w.started().length > 0, 9000, 'the start');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(w.record().enabled === false && w.record().future.kept[1] === 'two', JSON.stringify(w.record()));
}, { recmgr: 'seen' });

test('recmgr\'s list older than the boot (btime): a crash turns the patch off and carplay is started again', async (w) => {
    w.inmem({ proven: false, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.onStart('carplay', 'run-2', 4002);
    w.start();
    await w.probed();
    await sleep(200);
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => w.started().length > 0, 9000, 'the start');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(w.record().enabled === false);
}, { recmgr: 'btime' });

test('the state lock held by a live process is taken over after 2 s, by a dead one at once; the crash is counted either way', async (w) => {
    w.inmem({ proven: true, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.start();
    await w.probed();
    await sleep(200);
    const holder = cp.spawn('sleep', ['30']);
    fs.writeFileSync(w.p('shm', 'boot-recovery.json.lock'), String(holder.pid));
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => { const s = w.state('carplay'); return s && s.arm && s.arm.crashes === 1; }, 8000, 'the crash counted');
    holder.kill();
    assert(/boot-recovery\.json\.lock held by \d+ for 2000 ms: taken over/.test(w.out), w.out);
    fs.writeFileSync(w.p('shm', 'aa-boot-recovery.json.lock'), '999999');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
}, { recmgr: false });

test('the remount lock held by a live process defers recording the trial proven; a dead holder\'s lock is taken over', async (w) => {
    w.inmem({ proven: false, trial: true });
    w.runs('carplay', 'run-1', 4001);
    const holder = cp.spawn('sleep', ['30']);
    fs.writeFileSync(w.p('shm', 'remount.lock'), holder.pid + ' ' + new Date().toISOString() + '\n');
    w.start();
    await until(() => /recording it proven failed: remount lock held; deferring/.test(w.out), 8000, 'the deferral');
    holder.kill();
    assert.strictEqual(w.record().trial, true, 'still on trial');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    /* a dead holder: its lock goes, the trial is recorded proven at the next run's healthy minute */
    fs.writeFileSync(w.p('shm', 'remount.lock'), '999999 2026-01-01T00:00:00.000Z\n');
    w.start();
    await until(() => w.record().proven === true, 8000, 'proven');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(!fs.existsSync(w.p('shm', 'remount.lock')), 'released');
}, { sameLog: false, healthy: 400 });

test('a crash after this boot\'s shutdown mark is written (an NSM shutdown under way) is no crash', async (w) => {
    w.inmem({ proven: false, trial: false });
    w.runs('carplay', 'run-1', 4001);
    w.start();
    await w.probed();
    await sleep(200);
    w.mark('carplay', 'running');
    w.ends('carplay', 'run-1', 4001, 'crash');
    await until(() => { const s = w.state('carplay'); return s && s.ended && s.ended.run === 'run-1'; }, 8000, 'the end handled');
    await sleep(300);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(w.state('carplay').arm.crashes === 0 && w.record().enabled === true && !/ended: core-dump/.test(w.out), w.out);
});

test('a trial that runs healthy in a boot that is not clean stays on trial', async (w) => {
    w.inmem({ proven: false, trial: true }, 1);
    w.runs('carplay', 'run-1', 4001);
    w.start();
    await until(() => /the patch stays on trial/.test(w.out), 8000, 'the trial kept');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(w.record().trial === true && w.record().proven === false);
    assert(/this boot is not clean \(failed starts and crashes 1\)/.test(w.out), w.out);
}, { healthy: 400 });

test('carplay started 3 times this boot already: after another crash it stays down', async (w) => {
    w.inmem({ proven: true, trial: false });
    w.armState('carplay', 'proven', true, 0, 3);
    w.runs('carplay', 'run-4', 4001);
    w.start();
    await w.probed();
    await sleep(200);
    w.ends('carplay', 'run-4', 4001, 'crash');
    await until(() => /carplay stays down: started 3 times this boot already/.test(w.out), 8000, 'stays down');
    await sleep(500);
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert.deepStrictEqual(w.started(), []);
});


test('aapd\'s start fails: tried again with the next delay', async (w) => {
    w.runs('carplay', 'run-c', 4001);
    w.runs('aapd', 'run-a1', 5001);
    fs.writeFileSync(w.p('start-fails'), '');
    w.start();
    await w.probed('aapd.service');
    await sleep(200);
    w.ends('aapd', 'run-a1', 5001, 'exit');
    await until(() => /starting aapd in 5 s/.test(w.out), 10000, 'the next try scheduled');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
    assert(/starting aapd failed: Command failed: \S+ start aapd\.service\nJob for aapd\.service failed\./.test(w.out), w.out);
    assert.strictEqual(w.state('aapd').starts.n, 1);
}, { aapd: true });

test('a start due while patchd holds the remount lock waits for it', async (w) => {
    w.runs('carplay', 'run-c', 4001);
    w.runs('aapd', 'run-a1', 5001);
    w.onStart('aapd', 'run-a2', 5002);
    const holder = cp.spawn('sleep', ['30']);
    w.start();
    await w.probed('aapd.service');
    await sleep(200);
    fs.writeFileSync(w.p('shm', 'remount.lock'), holder.pid + ' ' + new Date().toISOString() + '\n');
    w.ends('aapd', 'run-a1', 5001, 'exit');
    await until(() => /starting aapd in 2 s/.test(w.out), 8000, 'the start scheduled');
    await sleep(3500);
    assert.deepStrictEqual(w.started(), [], 'no start while the lock is held');
    holder.kill();
    await until(() => w.started().indexOf('aapd.service') >= 0, 8000, 'the start once the lock is free');
    await until(() => !fs.existsSync(w.p('shm', 'remount.lock')), 8000, 'the lock released once the start returned');
    assert.deepStrictEqual(await w.stop(), { code: 0, signal: null });
}, { aapd: true });

/* The native watcher only: killed outright, its boot decision's Node
 * process gets SIGTERM (it ends once no decision is under way), so a
 * restarted watcher never runs beside a leftover one (Linux). */
async function starterDiesWithWatcher() {
    if (!process.env.WOC_WATCHER || process.platform !== 'linux') return 'skipped (Linux, the native watcher)';
    const impl = watcher.implementations().find((x) => x.name === 'native');
    const w = world(impl, {});
    const fake = w.p('fake-recovery.js'), pidFile = w.p('starter.pid'), term = w.p('starter.term');
    fs.writeFileSync(fake, 'var fs = require("fs"); fs.writeFileSync(' + JSON.stringify(pidFile) + ', String(process.pid));\n' +
        'process.on("SIGTERM", function () { fs.writeFileSync(' + JSON.stringify(term) + ', "term"); process.exit(0); });\nsetTimeout(function () {}, 30000);\n');
    w.env.WOC_RECOVERY_JS = fake;
    const c = impl.command(w.env);
    c.env.WOC_RECOVERY_JS = fake;
    const child = cp.spawn(c.file, c.args, { env: c.env, stdio: 'ignore' });
    await until(() => fs.existsSync(pidFile), 5000, 'the starter');
    child.kill('SIGKILL');
    await until(() => fs.existsSync(term), 5000, 'the starter told to end');
    return 'ok';
}

async function main() {
    const impls = watcher.implementations();
    if (impls.length < 2) console.log('note: WOC_WATCHER unset: recovery.js\'s watcher only');
    const only = process.env.TEST_ONLY;
    let failed = 0, ran = 0;
    for (const c of cases.filter((x) => !only || x.name.indexOf(only) >= 0)) {
        ran++;
        try {
            const results = [];
            for (const impl of impls) {
                const w = world(impl, c.opts);
                try { await c.fn(w); } catch (e) { throw new Error(impl.name + ": " + (e && e.message) + "\n--- its log:\n" + w.out); } finally {
                    if (w.child && w.child.exitCode === null && w.child.signalCode === null) w.child.kill('SIGKILL');
                }
                const o = outcome(w);
                /* where the stop lands depends on how fast each starts: what it wrote must agree, not what it said */
                if (c.opts && c.opts.sameLog === false) delete o.log;
                results.push({ name: impl.name, outcome: o });
            }
            for (let i = 1; i < results.length; i++)
                assert.deepStrictEqual(results[i].outcome, results[0].outcome, results[i].name + ' differs from ' + results[0].name);
            console.log('ok   ' + c.name);
        } catch (e) {
            failed++;
            console.log('FAIL ' + c.name + '\n     ' + (e && e.stack));
        }
    }
    if (!only) {
        try { const r = await starterDiesWithWatcher(); console.log('ok   the boot decision\'s Node process ends with a watcher killed outright: ' + r); ran++; }
        catch (e) { ran++; failed++; console.log('FAIL the boot decision\'s Node process ends with a watcher killed outright\n     ' + (e && e.stack)); }
    }
    console.log(`${ran - failed}/${ran} passed`);
    process.exit(failed ? 1 : 0);
}

main();
