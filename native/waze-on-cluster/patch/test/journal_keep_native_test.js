// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
'use strict';
/**
 * The journal keeper as its units run it, on journal_keep.js and on the
 * native keeper (woc-journal, when WOC_JOURNAL_KEEPER names its build: make
 * test builds it), each in a folder of its own fed the same journal: both
 * must write the same files, byte for byte. journal_keep.js is the rule
 * (journal_keep_test.js tests it case by case); this holds the native one to
 * it, over a journal that holds every kind of line each rule tells apart.
 *
 *   node patch/test/journal_keep_native_test.js
 */
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const keeper = require('./keeper.js');
const tmp = require('./tmp.js');

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function until(fn, ms, what) {
    for (const t = Date.now(); Date.now() - t < ms;) { if (fn()) return; await sleep(25); }
    assert(fn(), 'timed out waiting for ' + what);
}

/* A seeded generator, so every run feeds the same journal. */
let seed = 7;
function rnd(n) { seed = (seed * 1103515245 + 12345) & 0x7fffffff; return seed % n; }
function pick(list) { return list[rnd(list.length)]; }

const T0 = Date.UTC(2026, 10, 3, 7) * 1000;
const UNITS = ['waze-on-cluster.service', 'waze-on-cluster-patchd.service', 'waze-on-cluster-recovery.service', 'waze-on-cluster-journal.service',
    'cluster-render.service', 'carplay.service', 'aapd.service', 'recmgr.service', 'crashhandler.service', 'waze-on-cluster-boot.service'];
const OTHER_UNITS = ['hmi.service', 'avbstreamhandler.service', 'init.scope', 'waze-on-cluster.socket', 'cluster-render.socket', 'dlt.service'];
const NOISE = ['[sched] Intercepting function pthread_create', '[x_1] Blocked function setpriority', '[a] Notice in function: findThreadByName x',
    'Coding base: Shm object data is available', '   ipcLib: msg 12', 'DLT ~FIFO /run/dlt cannot be opened. Retrying later...',
    'DLT ~Logging (re-)enabled', 'DLT ~Buffer: 3 lost'];
const KERNEL_NOISE = ['Blocking unknown connection: IN= OUT=wlan SRC=1.2.3.4', 'Blocking unknown connections', 'CFG80211-ERROR) wl_run_escan : scan',
    'x LEGACY_SCAN sync ID 4', 'dhd_prot_flow_ring_create x', 'dhd_prot_ioctl: status ret value -23', 'dhd_bus_cmn_writeshared: a',
    'WLC_E_IF: NO_IF set, event Ignored', 'ignore event 44, not interested', 'Set : op_mode=2', 'Set AC=3, txop=0', 'netdev_ifidx(2), chan_type 1',
    '0000: de ad be ef 00 11', 'de ad be ef', '   ', '', 'ring_info_raw: x', 'PKCS7: Unknown OID: 1.2', 'HTB: quantum of class 10001 is big',
    'audit: type=1300 audit(1.2:3): arch=c000003e', 'audit: type=1400 audit(1.2:3): apparmor', 'kauditd_printk_skb: 12 callbacks suppressed',
    'ignore event x, not interested', 'Set AC=, txop=0'];
const WORDS = ['map', 'frames/s', 'decoder', 'stream', '0x3f', 'abc12', '12:34:56', 'deadbeef', 'v1.2.3', 'ÄÖü', 'ünïcödé', '日本語', '💥', 'ok', 'run-4'];
const FAILS = ['error reading', 'Failed to mount', 'segfault at 0', 'Out of memory: Killed process 42', 'BUG: soft lockup', 'I/O ERROR', 'timed out',
    'xerror', 'oom-kill:constraint', 'call trace:', 'RDONLY-ALERT', 'corruption found', 'faults', 'hung task'];
const TRIGGERS = ['W waze-on-cluster: INCIDENT map lost', 'recovery: carplay boot check: restored (x)', 'recovery: restoring the original aapd',
    'recovery: aapd crashes while patched: 1', 'recovery: starting aapd failed: x', 'patchd: patch removed', 'INCIDENTS not one', 'recovery: carplay stays down: x'];

function words(n) { const w = []; for (let i = 0; i < n; i++) w.push(pick(WORDS)); return w.join(' '); }

let i = 0;
function entry(fields) {
    i++;
    return Object.assign({ __CURSOR: 'c' + i, __REALTIME_TIMESTAMP: String(T0 + i * 1000 + rnd(999)), __MONOTONIC_TIMESTAMP: String(20e6 + i * 1000) }, fields);
}

/* This boot so far: the kernel's start, then everything else. */
function journal(n, liveOnly) {
    const out = [];
    if (!liveOnly) {
        out.push(entry({ _TRANSPORT: 'kernel', SYSLOG_IDENTIFIER: 'kernel', PRIORITY: '5', MESSAGE: 'Linux version 4.14.198-apl', _SOURCE_MONOTONIC_TIMESTAMP: '0',
            __MONOTONIC_TIMESTAMP: '0' }));
        out.push(entry({ _TRANSPORT: 'kernel', MESSAGE: 'Command line: console=ttyS0 serial=WBA123 hwvariant=HIGH  hwrevision=D1 key=abc ABL.boot=1',
            _SOURCE_MONOTONIC_TIMESTAMP: '10', __MONOTONIC_TIMESTAMP: '10' }));
        out.push(entry({ _TRANSPORT: 'kernel', MESSAGE: 'Kernel command line: serial=WBA123 hwvariant=HIGH', _SOURCE_MONOTONIC_TIMESTAMP: '20',
            __MONOTONIC_TIMESTAMP: '20' }));
        for (let k = 0; k < 80; k++) {
            const m = rnd(10) === 0 ? pick(FAILS) : rnd(12) === 0 ? pick(KERNEL_NOISE) : 'pci 0000:00:' + k + '.0: [8086:5af0] ' + words(2);
            out.push(entry({ _TRANSPORT: 'kernel', MESSAGE: m, PRIORITY: pick(['6', '3', '2', '7', undefined, 'x', '']), _SOURCE_MONOTONIC_TIMESTAMP: String(30 + k * 100000),
                __MONOTONIC_TIMESTAMP: String(30 + k * 100000) }));
        }
    }
    for (let k = 0; k < n; k++) {
        const r = rnd(20);
        const unit = pick(UNITS), ident = unit.replace(/\.service$/, '');
        if (r === 0) out.push(entry({ _TRANSPORT: 'kernel', MESSAGE: rnd(3) ? pick(KERNEL_NOISE) : rnd(2) ? pick(FAILS) : words(5) }));
        else if (r === 1) out.push(entry({ _PID: '1', _SYSTEMD_UNIT: 'init.scope', UNIT: pick(UNITS.concat(OTHER_UNITS)), SYSLOG_IDENTIFIER: 'systemd',
            MESSAGE: pick(['Started x.', 'Stopped x.', 'Starting x...', 'x: Main process exited, code=dumped, status=11/SEGV', 'x: Failed with result \'core-dump\'.',
                'x: Killing process 4', 'x: Watchdog timeout', 'Reloading.']) }));
        else if (r === 2) out.push(entry({ _SYSTEMD_UNIT: unit, SYSLOG_IDENTIFIER: ident, _PID: String(100 + rnd(900)), MESSAGE: pick(NOISE) }));
        else if (r === 3) out.push(entry({ _SYSTEMD_UNIT: unit, SYSLOG_IDENTIFIER: ident, _PID: '42', MESSAGE: pick(TRIGGERS) }));
        else if (r === 4) out.push(entry({ _SYSTEMD_UNIT: unit, SYSLOG_IDENTIFIER: ident, _PID: '7', MESSAGE: 'line one\r\nline two\n\nthree ' + words(3) }));
        else if (r === 5) {
            const b = Buffer.concat([Buffer.from('bin '), crypto.randomBytes(0), Buffer.from([0xff, 0xc3, 0x28, 0xe2, 0x82, 0x41, 0xf0, 0x9f, 0x92, 0xa5, 0xed, 0xa0, 0x80, 0x0a, 0x7a])]);
            out.push(entry({ _SYSTEMD_UNIT: unit, SYSLOG_IDENTIFIER: [0x63, 0x70], _PID: '8', MESSAGE: Array.from(b) }));
        } else if (r === 6) {
            /* past LINE_MAX, a multi-byte character across the cut */
            const pad = 'x'.repeat(940 + rnd(60));
            out.push(entry({ _SYSTEMD_UNIT: unit, SYSLOG_IDENTIFIER: ident, _PID: '9', MESSAGE: pad + '日本語💥'.repeat(40) }));
        } else if (r === 7) out.push(entry({ _SYSTEMD_UNIT: unit, SYSLOG_IDENTIFIER: ident, MESSAGE: 'no pid ' + words(2) }));
        else if (r === 8) out.push(entry({ UNIT: 'hmi.service', _PID: '1', SYSLOG_IDENTIFIER: 'systemd', MESSAGE: 'hmi.service: Failed with result \'timeout\'.' }));
        else if (r === 9) out.push(Object.assign(entry({ _SYSTEMD_UNIT: unit, MESSAGE: 'no time' }), { __REALTIME_TIMESTAMP: undefined }));
        else out.push(entry({ _SYSTEMD_UNIT: unit, SYSLOG_IDENTIFIER: ident, _PID: String(100 + rnd(900)), MESSAGE: 'I ' + ident + ': ' + words(1 + rnd(8)) }));
    }
    return out.map((e) => JSON.stringify(e));
}

function files(dir) {
    const out = {};
    for (const n of fs.readdirSync(dir).sort()) {
        if (n[0] === '.' || n === 'kept-last') continue;
        out[n] = fs.readFileSync(path.join(dir, n));
    }
    return out;
}

/* A kept file: its two head lines carry the time, boot and uptime. */
function keptBody(buf) {
    return buf.toString('latin1').replace(/^\S+ journal-keep: boot \S*, up \d+ s\n\S+ /, '<head> ');
}
function keptNames(dir) {
    return Object.keys(files(dir)).map((n) => n.replace(/\d{8}T\d{6}Z/, '<stamp>'));
}

/* One keeper over the journal: this boot so far, then live lines (a
 * failure among them), then a stop; inRam: the folder whose files it
 * starts from (a restart). */
async function service(impl, backlog, live, inRam) {
    const d = tmp.dir(), ram = path.join(d, 'ram'), kept = path.join(d, 'kept');
    fs.mkdirSync(ram); fs.mkdirSync(kept);
    if (inRam) require('child_process').execFileSync('cp', ['-R', inRam + '/.', ram]);
    fs.writeFileSync(path.join(d, 'backlog'), backlog.join('\n') + '\n');
    fs.writeFileSync(path.join(d, 'live'), live.join('\n') + '\n');
    const ctl = path.join(d, 'journalctl');
    fs.writeFileSync(ctl, '#!/bin/sh\ncase " $* " in *" -f "*) cat "' + path.join(d, 'live') + '"; exec sleep 60;; *) cat "' + path.join(d, 'backlog') + '";; esac\n',
        { mode: 0o755 });
    const env = Object.assign({}, process.env, { WOC_JOURNAL_DIR: ram, WOC_JOURNAL_KEPT: kept, WOC_JOURNALCTL: ctl, WOC_JOURNAL_FLUSH_MS: '50',
        WOC_JOURNAL_KEEP_DELAY_MS: '200', WOC_JOURNAL_KEEP_AFTER_MS: '100000', WOC_JOURNAL_KEEP_GAP_MS: '100000', WOC_JOURNAL_LOAD_MS: '600000' });
    const c = impl.command([]);
    const child = require('child_process').spawn(c.file, c.args, { env, stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    child.stdout.on('data', (b) => { out += b; });
    child.stderr.on('data', (b) => { out += b; });
    const exit = new Promise((r) => child.on('exit', (code) => r(code)));
    const lastLive = JSON.parse(live[live.length - 1]).MESSAGE;
    const all = () => Object.keys(files(ram)).filter((n) => /^journal\.log/.test(n)).map((n) => fs.readFileSync(path.join(ram, n), 'latin1')).join('');
    await until(() => all().indexOf(String(lastLive).slice(0, 20)) >= 0, 15000, impl.name + ' the live lines');
    await until(() => Object.keys(files(kept)).length >= 1, 5000, impl.name + ' the failure kept');
    await sleep(200);
    child.kill('SIGTERM');
    assert.strictEqual(await exit, 0, impl.name + ' exits 0 at a stop: ' + out);
    return { d, ram, kept, out };
}

function sameFiles(a, b, what) {
    const fa = files(a), fb = files(b);
    assert.deepStrictEqual(Object.keys(fb), Object.keys(fa), what + ': the same files');
    for (const n of Object.keys(fa)) {
        if (!fa[n].equals(fb[n])) {
            const la = fa[n].toString('latin1').split('\n'), lb = fb[n].toString('latin1').split('\n');
            const k = la.findIndex((l, j) => l !== lb[j]);
            assert.fail(what + ': ' + n + ' differs at line ' + (k + 1) + ':\n  js:     ' + JSON.stringify(la[k]) + '\n  native: ' + JSON.stringify(lb[k]));
        }
    }
}

function sameKept(a, b, what) {
    assert.deepStrictEqual(keptNames(b), keptNames(a), what + ': the same kept files');
    const fa = files(a), fb = files(b), na = Object.keys(fa), nb = Object.keys(fb);
    na.forEach((n, j) => {
        const ba = keptBody(fa[n]), bb = keptBody(fb[nb[j]]);
        if (ba !== bb) {
            const la = ba.split('\n'), lb = bb.split('\n'), k = la.findIndex((l, x) => l !== lb[x]);
            assert.fail(what + ': ' + n + ' differs at line ' + (k + 1) + ':\n  js:     ' + JSON.stringify(la[k]) + '\n  native: ' + JSON.stringify(lb[k]));
        }
    });
}

const tests = [];
function test(name, fn) { tests.push({ name, fn }); }

test('this boot so far and live lines: the same lines in the same files, the same failure and stop kept', async (impls) => {
    seed = 7; i = 0;
    const backlog = journal(3000), live = journal(150, true).concat([JSON.stringify(entry({ _SYSTEMD_UNIT: 'waze-on-cluster.service', SYSLOG_IDENTIFIER: 'waze-on-cluster',
        _PID: '7', MESSAGE: 'W waze-on-cluster: INCIDENT the last live line' }))]);
    const runs = [];
    for (const impl of impls) runs.push(await service(impl, backlog, live));
    if (runs.length < 2) return;
    sameFiles(runs[0].ram, runs[1].ram, 'RAM');
    sameKept(runs[0].kept, runs[1].kept, '/var/opt');
});

test('a restart: only what follows the newest line kept, over the other keeper\'s files too', async (impls) => {
    if (impls.length < 2) return;
    seed = 11; i = 0;
    const first = journal(400), l1 = JSON.stringify(entry({ _SYSTEMD_UNIT: 'waze-on-cluster.service', SYSLOG_IDENTIFIER: 'woc', _PID: '3', MESSAGE: 'INCIDENT before the restart' }));
    const more = journal(200, true), l2 = JSON.stringify(entry({ _SYSTEMD_UNIT: 'cluster-render.service', SYSLOG_IDENTIFIER: 'cr', _PID: '5', MESSAGE: 'INCIDENT after the restart' }));
    const rings = [];
    for (const [a, b] of [[impls[0], impls[1]], [impls[1], impls[0]], [impls[0], impls[0]]]) {
        const r1 = await service(a, first, [l1]);
        rings.push((await service(b, first.concat([l1], more), [l2], r1.ram)).ram);
    }
    const text = (dir) => Object.keys(files(dir)).filter((n) => /^journal\.log/.test(n)).sort().reverse().map((n) => fs.readFileSync(path.join(dir, n), 'latin1')).join('')
        .split('\n').filter((l) => !/ journal-keep: dropped /.test(l)).join('\n');
    assert.strictEqual(text(rings[0]), text(rings[2]), 'js, then native over its files: as js alone');
    assert.strictEqual(text(rings[1]), text(rings[2]), 'native, then js over its files: as js alone');
});

/* A flood of tool lines past the tools' share. The bucket refills while the
 * flood is read (RATE / 2 a minute, about 2.2 bytes a ms), so how many of
 * the lines past the first full bucket get through depends on how fast
 * each keeper reads: every flood line is cut to LINE_MAX, the backlog holds
 * no tool line, so the first RATE / 2 / LINE_MAX are kept by both; the rest,
 * and the drops counted, may differ by what each run's own time can have
 * refilled, and everything else must be the same. */
test('a live flood past the tools\' share: the same lines kept and the drops counted', async (impls) => {
    if (impls.length < 2) return;
    const jk = require('../journal_keep.js'), FIT = jk.RATE / 2 / jk.LINE_MAX, N = FIT + 12;
    seed = 5; i = 0;
    const backlog = journal(0);
    const live = [];
    for (let k = 0; k < N; k++) live.push(JSON.stringify(entry({ _SYSTEMD_UNIT: 'waze-on-cluster.service', SYSLOG_IDENTIFIER: 'woc', _PID: '7', MESSAGE: 'flood ' + k + ' ' + 'x'.repeat(1100) })));
    live.push(JSON.stringify(entry({ _SYSTEMD_UNIT: 'carplay.service', SYSLOG_IDENTIFIER: 'carplay', _PID: '5', MESSAGE: 'INCIDENT after the flood' })));
    const runs = [];
    for (const impl of impls) {
        const t0 = Date.now(), r = await service(impl, backlog, live);
        runs.push(Object.assign(r, { ms: Date.now() - t0 }));
    }
    const lines = (dir) => Object.keys(files(dir)).filter((n) => /^journal\.log/.test(n)).sort().reverse().map((n) => fs.readFileSync(path.join(dir, n), 'latin1')).join('').split('\n');
    const read = (r) => {
        const all = lines(r.ram), flood = [], rest = [];
        let dropped = 0;
        all.forEach((l) => {
            const m = /^\S+ waze-on-cluster\.service woc\[7\]: flood (\d+) x+$/.exec(l), d = /^\S+ journal-keep: dropped (\d+) tool lines/.exec(l);
            if (m) flood.push(Number(m[1])); else if (d) dropped += Number(d[1]); else rest.push(l);
        });
        return { flood, dropped, rest };
    };
    const a = read(runs[0]), b = read(runs[1]);
    assert.deepStrictEqual(b.rest, a.rest, 'everything but the flood the same');
    assert(a.rest.some((l) => /INCIDENT after the flood/.test(l)), 'the line after the flood kept');
    [a, b].forEach((x, k) => {
        const slack = Math.ceil(runs[k].ms * (jk.RATE / 2) / 60000 / jk.LINE_MAX);
        assert.deepStrictEqual(x.flood.slice(0, FIT), Array.from({ length: FIT }, (v, j) => j), impls[k].name + ': the first full bucket kept, in order');
        assert(x.flood.length <= FIT + slack && x.dropped > 0 && x.flood.length + x.dropped === N,
            impls[k].name + ': ' + x.flood.length + ' kept, ' + x.dropped + ' dropped, of ' + N + ' in ' + runs[k].ms + ' ms');
    });
});

test('keep shutdown over the same files: the same file kept, condensed, windowed and cut alike', async (impls) => {
    seed = 3;
    const base = tmp.dir(), lines = [];
    let t = Date.UTC(2026, 10, 3, 6, 0, 0) * 1000;
    for (let k = 0; k < 9000; k++) {
        t += 100000 + rnd(500000);
        const iso = new Date(Math.floor(t / 1000)).toISOString().slice(0, 19) + '.' + String(t % 1e6).padStart(6, '0') + 'Z';
        const m = rnd(4) === 0 ? 'I waze-on-cluster: map ' + rnd(60) + ' frames/s at 0x' + rnd(4096).toString(16) + ' ab' + rnd(9) + 'cd 1.2:3' :
            rnd(5) === 0 ? 'decoder: keyframe ' + words(2) : 'carplay: ' + words(1 + rnd(6));
        lines.push(iso + ' waze-on-cluster.service waze-on-cluster[7]: ' + m);
        if (rnd(400) === 0) lines.push('not a timestamped line ' + words(2));
        if (rnd(700) === 0) lines.push(iso + ' journal-keep: dropped 3 other lines (1 KiB) over the rate limit');
    }
    /* the ring as the keeper leaves it: rotations, a multi-byte character cut at a file's end */
    const text = Buffer.from(lines.join('\n') + '\n');
    const max = 384 * 1024;
    const chunks = [];
    for (let off = text.length; off > 0; off -= max) chunks.push(text.slice(Math.max(0, off - max), off));
    chunks.forEach((c, k) => fs.writeFileSync(path.join(base, 'journal.log' + (k ? '.' + k : '')), c));
    fs.writeFileSync(path.join(base, 'kept-last'), lines[lines.length - 2000] + '\n');
    const outs = [];
    for (const impl of impls) {
        const d = tmp.dir(), ram = path.join(d, 'ram'), kept = path.join(d, 'kept');
        require('child_process').execFileSync('cp', ['-R', base + '/.', ram]);
        fs.mkdirSync(kept);
        for (let k = 0; k < 18; k++) fs.writeFileSync(path.join(kept, 'journal-202611' + String(10 + k) + 'T000000Z-' + (k % 3 ? 'crash' : 'stop') + '.log'), 'x'.repeat(150000));
        fs.writeFileSync(path.join(kept, 'journal-20261101T000000Z-shutdown-2.log'), 'old');
        fs.writeFileSync(path.join(kept, 'other.txt'), 'kept');
        const env = Object.assign({}, process.env, { WOC_JOURNAL_DIR: ram, WOC_JOURNAL_KEPT: kept });
        const r = keeper.implementations().find((x) => x.name === impl.name).command(['keep', 'shutdown']);
        const res = require('child_process').spawnSync(r.file, r.args, { env, encoding: 'utf8' });
        assert.strictEqual(res.status, 0, impl.name + ': ' + res.stderr);
        assert(/^journal-keep: kept journal-\d{8}T\d{6}Z-shutdown\.log$/.test(res.stdout.trim()), impl.name + ': ' + res.stdout);
        const again = require('child_process').spawnSync(r.file, r.args, { env, encoding: 'utf8' });
        assert.strictEqual(again.stdout.trim(), 'journal-keep: nothing new to keep', impl.name + ': ' + again.stdout);
        outs.push({ ram, kept });
    }
    if (outs.length < 2) return;
    sameKept(outs[0].kept, outs[1].kept, 'keep shutdown');
    sameFiles(outs[0].ram, outs[1].ram, 'the mark');
    assert.strictEqual(fs.readFileSync(path.join(outs[1].ram, 'kept-last'), 'latin1'), fs.readFileSync(path.join(outs[0].ram, 'kept-last'), 'latin1'));
});

test('keep with nothing to keep, an empty ring, a link in place of a file: the same answer', async (impls) => {
    const answers = [];
    for (const impl of impls) {
        const d = tmp.dir(), ram = path.join(d, 'ram'), kept = path.join(d, 'kept');
        fs.mkdirSync(ram); fs.mkdirSync(kept);
        const env = Object.assign({}, process.env, { WOC_JOURNAL_DIR: ram, WOC_JOURNAL_KEPT: kept });
        const r = impl.command(['keep', 'shutdown']);
        const run = () => require('child_process').spawnSync(r.file, r.args, { env, encoding: 'utf8' });
        const a = [run().stdout.trim()];
        fs.symlinkSync('/etc/passwd', path.join(ram, 'journal.log'));
        const l = run();
        a.push(l.status === 0 ? 'ok' : 'refused', /is not a file|ELOOP|symbolic/.test(l.stderr + l.stdout) ? 'link' : l.stderr + l.stdout);
        const bad = impl.command(['keep', 'Bad']);
        a.push(require('child_process').spawnSync(bad.file, bad.args, { env, encoding: 'utf8' }).status);
        answers.push(a);
    }
    for (let k = 1; k < answers.length; k++) assert.deepStrictEqual(answers[k], answers[0]);
    assert.deepStrictEqual(answers[0], ['journal-keep: nothing new to keep', 'refused', 'link', 2]);
});

(async function main() {
    const impls = keeper.implementations();
    if (impls.length < 2) console.log('note: WOC_JOURNAL_KEEPER unset: journal_keep.js only');
    let failed = 0;
    for (const t of tests.filter((x) => !process.env.TEST_ONLY || x.name.indexOf(process.env.TEST_ONLY) >= 0)) {
        try { await t.fn(impls); console.log('ok   ' + t.name); } catch (e) { failed++; console.log('FAIL ' + t.name + '\n     ' + (e && e.stack)); }
    }
    console.log(failed ? failed + ' failed' : 'journal_keep_native: all passed');
    process.exit(failed ? 1 : 0);
})();
