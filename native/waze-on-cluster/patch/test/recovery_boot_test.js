// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
'use strict';
/**
 * Boot recovery's boot step as waze-on-cluster-boot.service and
 * waze-on-cluster-aa-boot.service run it, a process on a head unit's files:
 * each case runs on recovery.js's own step and on the native one
 * (`woc-recovery boot`, when WOC_WATCHER names its build: make test builds
 * it), each in a world of its own set up the same way, and both must end
 * with the same state files, patch records, files in the preload folder and
 * log. recovery.js's step is the rule (recovery_test.js tests it case by
 * case); this holds the native one to it, and checks which boots the native
 * step decides itself and which it hands to recovery.js.
 *
 * Only systemd is faked: a systemctl that shows each unit as the case
 * writes it.
 *
 *   node patch/test/recovery_boot_test.js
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
const readJson = (f) => { try { return JSON.parse(fs.readFileSync(f, 'utf8')); } catch (e) { return null; } };

const BOOT = 'boot-1';
const PREV = 'boot-0';
const PLAN = 'wocplan 1\nbuild-id 00112233\nedit variant 10 0011 2233\nend 1\n';

function synthetic(seed) {
    const h = crypto.createHash('sha512').update(seed).digest(), out = Buffer.alloc(65536);
    for (let i = 0; i < out.length; i++) out[i] = h[i % h.length] ^ (i & 0xff);
    return out;
}

const SYSTEMCTL = `#!/bin/sh
D="$(dirname "$0")"
echo "$*" >> "$D/calls"
case "$1" in
show) cat "$D/units/$2" 2>/dev/null ;;
esac
exit 0
`;

/* One head unit for implementation impl, as the boot step finds it. */
function world(impl) {
    const dir = tmp.dir(), p = (...x) => path.join(dir, ...x);
    ['var', 'shm', 'run', 'proc', 'units', 'bin', 'sin', 'sin/recmgr', 'sin/crashhandler', 'kombi', 'mgu-deploy'].forEach((d) => fs.mkdirSync(p(d)));
    const uid = process.getuid(), gid = process.getgid();
    fs.writeFileSync(p('passwd'), `root:x:0:0::/:/bin/sh\nme:x:${uid}:${gid}::/:/bin/sh\n`);
    fs.writeFileSync(p('group'), `root:x:0:\nmine:x:${gid}:\nsystemd-journal:x:${gid}:\n`);
    fs.writeFileSync(p('boot_id'), BOOT + '\n');
    fs.writeFileSync(p('libwocpatch.so'), 'lib');
    fs.writeFileSync(p('systemctl'), SYSTEMCTL, { mode: 0o755 });
    fs.writeFileSync(p('cmdline'), 'console=ttyS0 hwvariant=HIGH quiet\n');
    fs.writeFileSync(p('libvsomeip3.so.3'), '');
    fs.writeFileSync(p('kombi', 'high_4_1'), '');
    fs.writeFileSync(p('mounts'), '/dev/root / ext4 ro 0 0\n');
    fs.writeFileSync(p('mount'), '#!/bin/sh\necho "$*" >> "' + p('mount.log') + '"\n', { mode: 0o755 });
    fs.writeFileSync(p('proc-stat'), 'cpu 1 2 3\nbtime ' + Math.floor(Date.now() / 1000 - 10) + '\n');
    const w = { dir, p, impl, carplay: p('bin', 'carplay'), aapd: p('bin', 'aapd'), aapdConf: p('bin', 'aapd.conf') };
    fs.writeFileSync(w.carplay, synthetic('carplay'), { mode: 0o755 });
    fs.chmodSync(w.carplay, 0o755);
    fs.writeFileSync(w.aapd, synthetic('aapd'), { mode: 0o755 });
    fs.chmodSync(w.aapd, 0o755);
    fs.writeFileSync(w.aapdConf, '{}\n');
    fs.chmodSync(w.aapdConf, 0o644);
    w.unit = (name, text) => fs.writeFileSync(p('units', name + '.service'), text);
    w.unit('carplay', 'Environment=LD_PRELOAD=/usr/lib/libschedconfig.so OTHER=1\nUser=me\n');
    w.unit('aapd', 'Environment=\nUser=me\n');
    w.env = Object.assign({}, process.env, {
        WOC_CARPLAY: w.carplay, WOC_AAPD: w.aapd, WOC_AAPD_CONF: w.aapdConf, WOC_AAPD_RUN_CONF: p('run', 'aapd.conf'),
        WOC_STATE_DIR: p('var'), WOC_PATCH_SOCK: p('shm', 'patch.sock'), WOC_PRELOAD_DIR: p('run', 'woc-preload'), WOC_PRELOAD_LIB: p('libwocpatch.so'),
        WOC_PROC: p('proc'), WOC_BOOT_ID: p('boot_id'), WOC_PROC_STAT: p('proc-stat'), WOC_SYSTEMCTL: p('systemctl'),
        WOC_PASSWD: p('passwd'), WOC_GROUP: p('group'), WOC_REMOUNT_LOCK: p('shm', 'remount.lock'), WOC_MOUNT: p('mount'), WOC_PROC_MOUNTS: p('mounts'),
        WOC_SIN_DIR: p('sin'), WOC_SQLITE: p('no-sqlite'), WOC_RESTART_RECORDS: p('var', 'restart-records'),
        WOC_CMDLINE: p('cmdline'), WOC_VSOMEIP3: p('libvsomeip3.so.3'), WOC_KOMBI: p('kombi'),
    });
    delete w.env.WOC_RECOVERY_STATE;
    const stateOf = (name) => p('var', name === 'aapd' ? 'aa-boot-recovery.json' : 'boot-recovery.json');
    /* the counter as a boot left it (fields over a count of nothing) */
    w.state = (name, fields) => fs.writeFileSync(stateOf(name), JSON.stringify(Object.assign({ fails: 0, unknown: 0, arm: null, prev: null, starts: null, ended: null, log: [] }, fields)) + '\n');
    /* an armed boot's record: the previous boot's unless boot is given */
    w.arm = (fields) => Object.assign({ boot: PREV, at: Date.now() - 600e3, patch: 'proven', crashes: 0, ran: false, confirmed: false, clean: false, crashKey: null, own: false, inmem: true }, fields);
    /* the patch in memory as patchd leaves it (fields over a proven one) */
    w.inmem = (name, fields) => {
        const target = name === 'aapd' ? w.aapd : w.carplay, st = fs.statSync(target), planSha = sha(Buffer.from(PLAN));
        fs.writeFileSync(p('var', 'inmem-' + name + '.plan'), PLAN);
        const rec = { v: name === 'aapd' ? 3 : 1, enabled: true, target, ino: st.ino, size: st.size, mtime: st.mtime.getTime(), sha256: sha(fs.readFileSync(target)), build: '00112233',
            planSha256: planSha, edits: ['variant'], args: ['--panel', 'high'], inputs: [], copies: {}, proven: true, coding: 7, future: { kept: [1, 'two'] }, at: '2026-01-01T00:00:00.000Z' };
        if (name === 'aapd') {
            const cst = fs.statSync(w.aapdConf), copy = Buffer.from('{"redirected":1}\n');
            fs.writeFileSync(p('var', 'inmem-aapd.conf'), copy);
            rec.inputs = [{ file: w.aapdConf, ino: cst.ino, size: cst.size, mtime: cst.mtime.getTime(), sha256: sha(fs.readFileSync(w.aapdConf)) }];
            rec.copies = { conf: sha(copy) };
            rec.args = ['--conf', w.aapdConf];
        }
        fs.writeFileSync(p('var', 'inmem-' + name + '.json'), JSON.stringify(Object.assign(rec, fields)) + '\n');
    };
    /* the shutdown mark of the previous boot */
    w.mark = (name, text) => fs.writeFileSync(p('var', name === 'aapd' ? 'shutdown-aapd' : 'shutdown'), PREV + ' ' + text + '\n');
    /* a restart record of recmgr's, msAgo old */
    w.restartInfo = (who, msAgo) => {
        const f = p('sin', who, 'restartInfo.xml');
        fs.writeFileSync(f, '<restartInfo>' + who + '</restartInfo>\n');
        const t = new Date(Date.now() - msAgo);
        fs.utimesSync(f, t, t);
    };
    /* the step started, not waited for: {child, exit (a promise of its code and signal)} */
    w.start = (name) => {
        const c = impl.boot(w.env, name);
        w.out = '';
        const child = cp.spawn(c.file, c.args, { env: c.env, stdio: ['ignore', 'pipe', 'pipe'] });
        child.stdout.on('data', (d) => { w.out += d; });
        child.stderr.on('data', (d) => { w.out += d; });
        return { child, exit: new Promise((r) => child.on('exit', (code, signal) => r({ code, signal }))) };
    };
    w.run = (name) => {
        const c = impl.boot(w.env, name);
        const r = cp.spawnSync(c.file, c.args, { env: c.env, encoding: 'utf8', timeout: 90000 });
        w.out = (r.stdout || '') + (r.stderr || '');
        w.status = r.status;
    };
    return w;
}

/* What two worlds must agree on: every file the step may write, as
 * written, with this world's folder, the times, inodes, pids and the uptime
 * taken out, and the log. */
function outcome(w) {
    const norm = (t) => t.split(w.dir).join('<W>').replace(/\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z/g, '<time>').replace(/ up \d+ s/g, '')
        .replace(/"(at|ino|mtime)":\d+/g, '"$1":<n>').replace(/\.tmp\.\d+/g, '.tmp.<pid>');
    const files = {};
    function walk(d, rel) {
        let names = [];
        try { names = fs.readdirSync(d).sort(); } catch (e) { return; }
        names.forEach((n) => {
            const f = path.join(d, n), r = rel + '/' + n, st = fs.lstatSync(f);
            if (st.isDirectory()) { files[r + '/'] = (st.mode & 0o7777).toString(8); walk(f, r); return; }
            files[r] = (st.mode & 0o7777).toString(8) + ' ' + norm(fs.readFileSync(f, 'utf8'));
        });
    }
    ['var', 'run', 'shm'].forEach((d) => walk(w.p(d), d));
    ['carplay', 'aapd', 'aapd.conf'].forEach((n) => { files['bin/' + n] = (fs.statSync(w.p('bin', n)).mode & 0o7777).toString(8) + ' ' + sha(fs.readFileSync(w.p('bin', n))); });
    let mounts = '';
    try { mounts = fs.readFileSync(w.p('mount.log'), 'utf8'); } catch (e) {}
    const log = w.out.split('\n').filter(Boolean).map((l) => norm(l.replace(/^\[[^\]]*\] /, '')).replace(/ in \d+ ms(, \d+ ms since node started)?$/, ' in <n> ms')
        .replace(/ after \d+ ms/g, ' after <n> ms'));
    return { status: w.status, files, mounts, log };
}

const cases = [];
/* by: 'native' when the native step decides the boot itself, 'js' when it
 * hands it to recovery.js */
function test(name, by, fn) { cases.push({ name, by, fn }); }

/* ---- the boots the native step decides ---- */

test('no patch: nothing to do, nothing written', 'native', (w) => { w.run('carplay'); });

test('no patch, a count left from a patch since removed: the count cleared', 'native', (w) => {
    w.state('carplay', { fails: 2, unknown: 1, arm: w.arm({ patch: 'unproven', inmem: false }) });
    w.run('carplay');
});

test('a proven patch in memory: this boot recorded and its start armed', 'native', (w) => {
    w.inmem('carplay');
    w.run('carplay');
});

test('aapd\'s patch in memory: armed with its copy of aapd.conf', 'native', (w) => {
    w.inmem('aapd', { proven: false, trial: true });
    w.run('aapd');
});

test('armed already this boot: nothing counted, nothing written again', 'native', (w) => {
    w.inmem('carplay');
    w.run('carplay');
    w.run('carplay');
});

test('this boot\'s arm saved, its start not armed (a step cut short): armed', 'native', (w) => {
    w.inmem('carplay');
    w.state('carplay', { arm: w.arm({ boot: BOOT, at: Date.now() }) });
    w.run('carplay');
});

for (const [what, mark, arm, extra, setup] of [
    ['ran healthy, ended with no record', null, { confirmed: true, ran: true }],
    ['ran healthy, ended in a switch-off', 'running up 300', { confirmed: true, ran: true }],
    ['two crashes the watcher saw', null, { crashes: 2, ran: true }],
    ['a crash at the shutdown', 'failed up 20', { ran: true }],
    ['a crash restart recmgr asked for', 'running crash up 20', { ran: true }],
    ['never ran', 'stopped up 5', {}],
    ['a switch-off before a healthy run', 'running up 30', { ran: true }],
    ['ended with no record', null, { ran: true }],
    ['the second in a row to end with no record', null, { ran: true }, { unknown: 1 }],
    ['stopped in order', null, { ran: true, clean: true }],
    ['a restart asked for in the Store', null, { ran: true }, null, (w) => fs.writeFileSync(w.p('mgu-deploy', 'restart-requested'), PREV + '\n')],
    ['a restart asked for in patchd', null, { ran: true }, null, (w) => fs.writeFileSync(w.p('var', 'restart-requested'), PREV + '\n')],
    ['the other service\'s crash', null, { ran: true }, null, (w) => w.state('aapd', { fails: 1, prev: w.arm({ crashes: 1 }) })],
    ['the other service failed at the shutdown', null, { ran: true }, null, (w) => {
        w.state('aapd', { arm: w.arm({}) });
        fs.writeFileSync(w.p('var', 'shutdown-aapd'), PREV + ' failed up 9\n');
    }],
    ['a crash in recmgr\'s table since the arm', null, { confirmed: true, ran: true, crashKey: 5 }, null, (w) => {
        fs.writeFileSync(w.p('sin', 'recmgr', 'recmgr_stats.db'), 'db');
        fs.writeFileSync(w.p('sqlite3'), '#!/bin/sh\n[ "$1" = "file:' + w.p('sin', 'recmgr', 'recmgr_stats.db') + '?mode=ro" ] && echo 7\n', { mode: 0o755 });
        w.env.WOC_SQLITE = w.p('sqlite3');
    }],
    ['recmgr\'s table as it was at the arm', null, { confirmed: true, ran: true, crashKey: 7 }, null, (w) => {
        fs.writeFileSync(w.p('sin', 'recmgr', 'recmgr_stats.db'), 'db');
        fs.writeFileSync(w.p('sqlite3'), '#!/bin/sh\necho 7\n', { mode: 0o755 });
        w.env.WOC_SQLITE = w.p('sqlite3');
    }],
    ['recmgr\'s table unreadable', null, { confirmed: true, ran: true, crashKey: 7 }, null, (w) => {
        fs.writeFileSync(w.p('sin', 'recmgr', 'recmgr_stats.db'), 'db');
        fs.writeFileSync(w.p('sqlite3'), '#!/bin/sh\nexit 1\n', { mode: 0o755 });
        w.env.WOC_SQLITE = w.p('sqlite3');
    }],
    ['a legacy count (0.8.1) starts again', null, { ran: true }, { unknown: undefined, fails: 4 }],
    ['an arm 0.7.5 wrote', null, { state: 'confirmed', confirmed: undefined, ran: undefined, crashes: undefined, crashKey: undefined, own: undefined, inmem: undefined }],
]) {
    for (const name of ['carplay', 'aapd']) test(name + ': the last patched boot ' + what, 'native', (w) => {
        w.inmem(name, { proven: false, trial: true });
        w.state(name, Object.assign({ fails: 1, unknown: 0, arm: w.arm(arm) }, extra));
        if (mark) w.mark(name, mark);
        if (setup) setup(w);
        w.run(name);
    });
}

test('aapd: a restart record of the armed boot counts the crash restart', 'native', (w) => {
    w.inmem('aapd');
    w.state('aapd', { arm: w.arm({ ran: true }) });
    w.restartInfo('recmgr', 300e3);
    w.run('aapd');
});

test('aapd: a restart record ahead of the clock is one the clock cannot place', 'native', (w) => {
    w.inmem('aapd');
    w.state('aapd', { arm: w.arm({ confirmed: true, ran: true }) });
    w.restartInfo('crashhandler', -3600e3);
    w.run('aapd');
});

test('aapd: a restart record from before the arm counts nothing', 'native', (w) => {
    w.inmem('aapd');
    w.state('aapd', { arm: w.arm({ ran: true }) });
    w.restartInfo('crashhandler', 3600e3);
    w.run('aapd');
});

test('at the threshold: the patch turned off and this start stock', 'native', (w) => {
    w.inmem('carplay', { proven: false, trial: true });
    w.state('carplay', { fails: 2, arm: w.arm({ patch: 'unproven', crashes: 1, ran: true }) });
    fs.mkdirSync(w.p('run', 'woc-preload'));
    fs.writeFileSync(w.p('run', 'woc-preload', 'carplay.env'), 'LD_PRELOAD=x\n');
    w.run('carplay');
});

test('a proven patch: five failed boots to the threshold', 'native', (w) => {
    w.inmem('carplay');
    w.state('carplay', { fails: 3, arm: w.arm({ crashes: 1, ran: true }) });
    w.run('carplay');
    w.state('carplay', Object.assign(readJson(w.p('var', 'boot-recovery.json')), { arm: w.arm({ crashes: 1, ran: true }) }));
    w.run('carplay');
});

test('aapd: its own crash turns the patch off at once', 'native', (w) => {
    w.inmem('aapd');
    w.state('aapd', { arm: w.arm({ crashes: 1, ran: true }) });
    w.run('aapd');
});

test('the count cannot be saved: the patch turned off', 'native', (w) => {
    w.inmem('carplay');
    fs.mkdirSync(w.p('var', 'boot-recovery.json'));
    w.run('carplay');
});

test('the patch cannot be turned off: the restore fails and the count stays', 'native', (w) => {
    w.inmem('carplay', { proven: false });
    w.state('carplay', { fails: 2, arm: w.arm({ patch: 'unproven', crashes: 1, ran: true }) });
    fs.mkdirSync(w.p('run', 'woc-preload'));
    fs.mkdirSync(w.p('run', 'woc-preload', 'carplay.env'));
    fs.writeFileSync(w.p('run', 'woc-preload', 'carplay.env', 'x'), '');
    w.run('carplay');
});

test('no preload library: not armed, it starts stock, why kept', 'native', (w) => {
    w.inmem('carplay');
    fs.unlinkSync(w.p('libwocpatch.so'));
    w.run('carplay');
});

test('a unit with no user: not armed', 'native', (w) => {
    w.inmem('carplay');
    w.unit('carplay', 'Environment=\n');
    w.run('carplay');
});

test('systemctl cannot be read: not armed', 'native', (w) => {
    w.inmem('carplay');
    w.env.WOC_SYSTEMCTL = w.p('no-systemctl');
    w.run('carplay');
});

test('a preload folder that is not ours: not armed', 'native', (w) => {
    w.inmem('carplay');
    fs.writeFileSync(w.p('run', 'woc-preload'), '');
    w.run('carplay');
});

test('a patch turned off by the user: nothing armed, the count cleared', 'native', (w) => {
    w.inmem('carplay', { enabled: false, by: 'user' });
    w.state('carplay', { fails: 1, arm: w.arm({ ran: true }) });
    fs.mkdirSync(w.p('run', 'woc-preload'));
    fs.writeFileSync(w.p('run', 'woc-preload', 'carplay.env'), 'LD_PRELOAD=x\n');
    w.run('carplay');
});

test('an unknown service: nothing', 'native', (w) => { w.run('radio'); });

test('the count unparseable: counted from nothing, written whole again', 'native', (w) => {
    w.inmem('carplay');
    fs.writeFileSync(w.p('var', 'boot-recovery.json'), '{"fails": 2, "arm": {');
    w.run('carplay');
});

test('an arm with fields of other types', 'native', (w) => {
    w.inmem('carplay', { proven: false });
    w.state('carplay', { fails: 1, arm: { boot: 5, at: String(Math.floor(Date.now() / 3600e3) * 3600e3 - 3600e3), patch: 7, crashes: 0, ran: 1, confirmed: 'yes', clean: 0, crashKey: '7', own: 'x', inmem: [] } });
    w.run('carplay');
});

test('an arm that is no object', 'native', (w) => {
    w.inmem('carplay');
    w.state('carplay', { fails: 1, unknown: 1, arm: 'boot-0', prev: 'boot-0' });
    w.run('carplay');
});

test('crashes held as the string "2"', 'native', (w) => {
    w.inmem('carplay', { proven: false });
    w.state('carplay', { fails: 0, arm: w.arm({ crashes: '2', ran: true }) });
    w.run('carplay');
});

test('the count held as strings', 'native', (w) => {
    w.inmem('carplay', { proven: false });
    w.state('carplay', { fails: '2', unknown: '1', arm: w.arm({ ran: true }) });
    w.run('carplay');
});

test('a hung sqlite3: recmgr\'s table unreadable once it is killed', 'native', (w) => {
    w.inmem('carplay');
    w.state('carplay', { arm: w.arm({ confirmed: true, ran: true, crashKey: 5 }) });
    fs.writeFileSync(w.p('sin', 'recmgr', 'recmgr_stats.db'), 'db');
    fs.writeFileSync(w.p('sqlite3'), '#!/bin/sh\nexec sleep 30\n', { mode: 0o755 });
    w.env.WOC_SQLITE = w.p('sqlite3');
    w.run('carplay');
});

test('a hung systemctl: not armed once it is killed', 'native', (w) => {
    w.inmem('carplay');
    fs.writeFileSync(w.p('systemctl'), '#!/bin/sh\nexec sleep 60\n', { mode: 0o755 });
    w.run('carplay');
});

test('the preload library where the step is installed', 'native', (w) => {
    w.inmem('carplay');
    delete w.env.WOC_PRELOAD_LIB;
    w.run('carplay');
});

test('a v2 record of a plan made while the coding was unreadable', 'native', (w) => {
    w.inmem('carplay', { v: 2, coding: 'unreadable' });
    w.run('carplay');
});

/* ---- the boots it hands to recovery.js ---- */

test('a head unit that refuses our parts', 'js', (w) => {
    w.inmem('carplay');
    fs.writeFileSync(w.p('cmdline'), 'console=ttyS0 quiet\n');
    w.run('carplay');
});

test('software without vsomeip 3', 'js', (w) => {
    w.inmem('aapd');
    fs.unlinkSync(w.p('libvsomeip3.so.3'));
    w.run('aapd');
});

test('carplay not readable by its user', 'js', (w) => {
    w.inmem('carplay');
    fs.chmodSync(w.carplay, 0o700);
    w.run('carplay');
});

test('aapd.conf not readable by its user', 'js', (w) => {
    fs.chmodSync(w.aapdConf, 0o600);
    w.run('aapd');
});

test('our backup beside carplay', 'js', (w) => {
    fs.writeFileSync(w.carplay + '.woc-orig', synthetic('carplay'), { mode: 0o600 });
    w.run('carplay');
});

test('our backup beside aapd.conf', 'js', (w) => {
    w.inmem('aapd');
    fs.writeFileSync(w.aapdConf + '.woc-orig', '{}\n', { mode: 0o600 });
    w.run('aapd');
});

test('carplay: restart records to keep', 'js', (w) => {
    w.inmem('carplay');
    w.state('carplay', { arm: w.arm({ ran: true }) });
    w.restartInfo('recmgr', 300e3);
    w.run('carplay');
});

test('a plan still to make', 'js', (w) => {
    fs.writeFileSync(w.p('var', 'inmem-carplay.json'), JSON.stringify({ v: 1, enabled: true, needsPlan: true, args: ['--panel', 'high'], error: 'x', build: null }) + '\n');
    w.run('carplay');
});

test('a plan for the file as it was (the same bytes since rewritten)', 'js', (w) => {
    w.inmem('carplay');
    const t = new Date(Date.now() - 5000);
    fs.utimesSync(w.carplay, t, t);
    w.run('carplay');
});

test('the cluster coding not published', 'js', (w) => {
    w.inmem('carplay');
    fs.unlinkSync(w.p('kombi', 'high_4_1'));
    w.run('carplay');
});

test('another cluster coding than high_4_1', 'js', (w) => {
    w.inmem('carplay');
    fs.renameSync(w.p('kombi', 'high_4_1'), w.p('kombi', 'ic_box_high'));
    w.run('carplay');
});

test('aapd\'s copy of aapd.conf changed since the plan', 'js', (w) => {
    w.inmem('aapd');
    fs.writeFileSync(w.p('var', 'inmem-aapd.conf'), 'other\n');
    w.run('aapd');
});

test('a plan made for another coding', 'js', (w) => {
    w.inmem('aapd', { coding: 9 });
    w.run('aapd');
});

/* ---- what only the native step can be made to meet here ---- */

const nativeCases = [];
/* a case for the native step alone, asserting what it does */
function nativeTest(name, fn) { nativeCases.push({ name, fn }); }

const CLOCK_FLOOR_MS = Date.UTC(2025, 0, 1);
const elapsed = (t0) => Date.now() - t0;

nativeTest('the wall clock set during the wait: the step waits for it, then arms', async (w) => {
    w.inmem('carplay');
    w.env.WOC_WALL_OFFSET_MS = String(CLOCK_FLOOR_MS - Date.now() - 600);
    w.run('carplay');
    assert(/recovery: carplay: wall clock set after \d+ ms\n/.test(w.out), w.out);
    const ms = Number(/wall clock set after (\d+) ms/.exec(w.out)[1]);
    assert(ms >= 300 && ms < 5000, w.out);
    assert(/carplay boot check: armed \(proven patch, 0 failed\)/.test(w.out), w.out);
    assert(readJson(w.p('var', 'boot-recovery.json')).arm.at >= CLOCK_FLOOR_MS);
});

nativeTest('the wall clock still unset after the wait: the step goes on and arms', async (w) => {
    w.inmem('carplay');
    w.env.WOC_WALL_OFFSET_MS = String(-3650 * 86400e3);
    w.env.WOC_RECOVERY_STEP_MS = '700';
    const t0 = Date.now();
    w.run('carplay');
    assert(/recovery: carplay: wall clock still unset after \d+ ms; continuing\n/.test(w.out), w.out);
    assert(/carplay boot check: armed/.test(w.out) && elapsed(t0) >= 700, w.out);
});

nativeTest('no patch: no wait for the wall clock', async (w) => {
    w.env.WOC_WALL_OFFSET_MS = String(-3650 * 86400e3);
    const t0 = Date.now();
    w.run('carplay');
    assert(!/wall clock/.test(w.out) && /carplay boot check: idle/.test(w.out) && elapsed(t0) < 3000, w.out);
});

nativeTest('a stop while it waits for the wall clock: it ends at once, deciding nothing', async (w) => {
    w.inmem('carplay');
    w.env.WOC_WALL_OFFSET_MS = String(-3650 * 86400e3);
    const s = w.start('carplay');
    await new Promise((r) => setTimeout(r, 400));
    const t0 = Date.now();
    s.child.kill('SIGTERM');
    assert.deepStrictEqual(await s.exit, { code: 0, signal: null });
    assert(elapsed(t0) < 1000, 'ended at once');
    assert(!fs.existsSync(w.p('var', 'boot-recovery.json')) && !fs.existsSync(w.p('run', 'woc-preload')), 'nothing decided');
    assert(!/boot check/.test(w.out), w.out);
    assert.deepStrictEqual(fs.readdirSync(w.p('shm')), [], 'no lock left');
});

nativeTest('a systemctl that ignores SIGTERM: killed past its bound, not armed', async (w) => {
    w.inmem('carplay');
    fs.writeFileSync(w.p('systemctl'), '#!/bin/sh\ntrap "" TERM\nexec sleep 60\n', { mode: 0o755 });
    const t0 = Date.now();
    w.run('carplay');
    assert(elapsed(t0) < 14000, 'bounded: ' + elapsed(t0) + ' ms');
    assert(/carplay: not armed \(cannot read carplay\.service's environment\); it starts stock/.test(w.out), w.out);
});

nativeTest('unknown arguments: refused, nothing run', async (w) => {
    w.inmem('carplay');
    const c = w.impl.boot(w.env, 'carplay');
    const r = cp.spawnSync(c.file, ['boot', 'carplay', 'extra'], { env: c.env, encoding: 'utf8', timeout: 5000 });
    assert.deepStrictEqual([r.status, r.stdout], [2, '']);
    assert(!fs.existsSync(w.p('var', 'boot-recovery.json')));
});

async function main() {
    const impls = watcher.implementations();
    if (impls.length < 2) console.log('note: WOC_WATCHER unset: recovery.js\'s step only');
    const only = process.env.TEST_ONLY;
    let failed = 0, ran = 0;
    for (const c of cases.filter((x) => !only || x.name.indexOf(only) >= 0)) {
        ran++;
        try {
            const results = [];
            for (const impl of impls) {
                const w = world(impl);
                try { c.fn(w); } catch (e) { throw new Error(impl.name + ': ' + (e && e.message) + '\n--- its log:\n' + w.out); }
                if (impl.name === 'native') {
                    const by = /since node started/.test(w.out) ? 'js' : 'native';
                    assert.strictEqual(by, c.by, 'decided by ' + by + ':\n' + w.out);
                }
                results.push({ name: impl.name, outcome: outcome(w) });
            }
            for (let i = 1; i < results.length; i++)
                assert.deepStrictEqual(results[i].outcome, results[0].outcome, results[i].name + ' differs from ' + results[0].name);
            console.log('ok   ' + c.name);
        } catch (e) {
            failed++;
            console.log('FAIL ' + c.name + '\n     ' + (e && e.stack));
        }
    }
    const native = impls.filter((i) => i.name === 'native')[0];
    for (const c of native ? nativeCases.filter((x) => !only || x.name.indexOf(only) >= 0) : []) {
        ran++;
        const w = world(native);
        try {
            await c.fn(w);
            console.log('ok   native: ' + c.name);
        } catch (e) {
            failed++;
            console.log('FAIL native: ' + c.name + '\n     ' + (e && e.stack) + '\n--- its log:\n' + w.out);
        }
    }
    console.log(`${ran - failed}/${ran} passed`);
    process.exit(failed ? 1 : 0);
}

main();
