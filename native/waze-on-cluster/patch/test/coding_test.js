#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* coding.js on the shapes /run/variant/kombi can have: each name the
 * firmware's provider writes, a folder not published yet, and folders it
 * never writes (an odd name, several names), which are a cluster the patch
 * is not made for; the status line patchd reads back; the folder's key for
 * patchd's status cache; and the CarPlay patcher's plan on each, on a
 * synthetic carplay build.
 *
 *   node coding_test.js
 */
'use strict';

var car = require('./head_unit_env.js');

var fs = require('fs');
var path = require('path');
var cp = require('child_process');
var tmp = require('./tmp.js');
var synthetic = require('./synthetic_carplay.js');
var coding = require('../coding.js');

var fails = 0;
function ok(name, cond, detail) {
    process.stdout.write((cond ? 'ok   ' : 'FAIL ') + name + (detail !== undefined && !cond ? '  — ' + detail : '') + '\n');
    if (!cond) fails++;
}

var dir = tmp.dir();
function folder(names) {
    var d = fs.mkdtempSync(path.join(dir, 'kombi-'));
    names.forEach(function (n) { fs.writeFileSync(path.join(d, n), ''); });
    return d;
}

/* The names the firmware's provider writes into /run/variant/kombi (its
 * KOMBI_HUD.KI_KOMBI_VARIANT table; a value outside it is nicht_aktiv). */
var PROVIDER = ['basic_35up_gen4', 'basis_4_5', 'high_35up', 'high_4_1', 'm_gmbh_high', 'mid_35up_apix', 'mid_35up_oabr', 'nicht_aktiv',
    'rr_35up', 'ic_box_high', 'ic_box_low', 'ic_box_mid', 'high_4_G70', 'high_4_I20'];
PROVIDER.forEach(function (n) {
    var cd = coding.readCoding(folder([n])), line = coding.statusText(cd), back = coding.STATUS_RE.exec(line);
    var why = coding.codingRefusal(cd);
    var want = n === 'high_4_1' ? null
        : n === 'nicht_aktiv' ? 'not supported on this car (kombi nicht_aktiv: no cluster display is coded)'
        : n === 'ic_box_high' || n === 'ic_box_mid' ? 'built in on this cluster (kombi ' + n + ': CarPlay and Android Auto stream the cluster map themselves)'
        : 'not supported on this cluster (kombi ' + n + '; the map is made for high_4_1)';
    ok('provider name ' + n + ': read, its status line read back, ' + (why ? 'refused' : 'planned'), cd.kombi === n && !!back && back[1] === n && why === want, line + ' / ' + why);
});

/* Not published yet: unreadable, planned as high_4_1 on trial. */
[['no folder', path.join(dir, 'none')], ['an empty folder', folder([])]].forEach(function (c) {
    var cd = coding.readCoding(c[1]);
    ok(c[0] + ': unreadable, no refusal, no status name', !!cd.err && coding.codingRefusal(cd) === null && !coding.STATUS_RE.exec(coding.statusText(cd)), JSON.stringify(cd));
});

/* Folders the provider never writes: a cluster the patch is not made for. */
[['a temporary file', ['high_4_1.tmp']], ['a hidden temporary file', ['.tmp']], ['a name with -', ['high-4-1']],
 ['a name with .', ['high.4.1']], ['a name with a space and brackets', ['<UNEXPECTED VALUE>']], ['a name with a newline', ['high_4_1\nx']],
 ['two names', ['high_4_1', 'ic_box_high']], ['a name and a temporary file', ['high_4_1', 'high_4_1.tmp']]].forEach(function (c) {
    var cd = coding.readCoding(folder(c[1])), line = coding.statusText(cd), back = coding.STATUS_RE.exec(line);
    ok(c[0] + ': kombi unexpected, refused as another cluster, what it holds in the status line, on one line',
        cd.kombi === coding.UNEXPECTED && coding.codingRefusal(cd) === 'not supported on this cluster (kombi unexpected; the map is made for high_4_1)' &&
        !!back && back[1] === coding.UNEXPECTED && line.indexOf(JSON.stringify(c[1].slice().sort())) > 0 && line.indexOf('\n') < 0, line);
});

/* patchd's status cache: one name replaced by another with the folder's
 * stat as it was (the same tick) changes the key. */
(function () {
    var d = folder(['high_4_1']), before = coding.folderKey(d), st = fs.statSync(d);
    fs.renameSync(path.join(d, 'high_4_1'), path.join(d, 'ic_box_high'));
    fs.utimesSync(d, st.atime, st.mtime);
    var after = coding.folderKey(d), st2 = fs.statSync(d);
    ok('the cache key follows the name, where the folder\'s stat does not', before !== after && st2.ino === st.ino && st2.mtime.getTime() === st.mtime.getTime(), before + ' ' + after);
    ok('the cache key of a missing folder', coding.folderKey(path.join(dir, 'none')) === '-');
})();

/* The CarPlay patcher's plan on a synthetic build: planned on high_4_1
 * and on a folder not published yet, refused on any other. */
(function () {
    var tgt = path.join(dir, 'carplay'), out = path.join(dir, 'carplay.plan');
    fs.writeFileSync(tgt, synthetic.build({}).buf, { mode: 0o755 });
    function plan(kombi) {
        try { fs.unlinkSync(out); } catch (e) {}
        var r = cp.spawnSync(process.execPath, [path.join(__dirname, '..', 'carplay_patch.js'), 'plan', '--panel', 'high', '--target', tgt, '--out', out, '--kombi', kombi], { encoding: 'utf8' });
        return { code: r.status, out: (r.stdout || '') + (r.stderr || ''), planned: fs.existsSync(out) };
    }
    var r = plan(folder(['high_4_1']));
    ok('plan: high_4_1 planned', r.code === 0 && r.planned, r.out);
    r = plan(folder([]));
    ok('plan: not published yet: planned as high_4_1, the coding unreadable', r.code === 0 && r.planned && /"coding":"unreadable"/.test(r.out), r.out);
    [['high_4_1', 'high_4_1.tmp'], ['high-4-1']].forEach(function (names) {
        r = plan(folder(names));
        ok('plan: ' + JSON.stringify(names) + ': refused, nothing written', r.code !== 0 && !r.planned &&
            r.out === 'error: refusing: not supported on this cluster (kombi unexpected; the map is made for high_4_1)\n', r.out);
    });
})();

/* The status line read back from a file (the root snapshot's coding.txt,
 * for the logs service's user): the same line for every shape. */
[['high_4_1'], ['nicht_aktiv'], ['high_4_1', 'x.tmp'], ['a-b'], []].forEach(function (names) {
    var cd = coding.readCoding(folder(names)), f = path.join(dir, 'coding-' + Math.random().toString(36).slice(2) + '.txt');
    fs.writeFileSync(f, coding.statusText(cd) + '\n');
    ok('the coding line read back: ' + JSON.stringify(names), coding.statusText(coding.readStatusFile(f)) === coding.statusText(cd), coding.statusText(coding.readStatusFile(f)));
});
ok('no coding line file: unreadable', /^unreadable \(.* unreadable\)$/.test(coding.statusText(coding.readStatusFile(path.join(dir, 'none.txt')))));

/* A folder the provider is rewriting: two names or a temporary one for a
 * moment, then one name. Nothing acts on the passing reading. A folder
 * that keeps changing is unreadable; one that holds another cluster is that
 * cluster. With the patcher's plan, the rewrite comes from another process
 * while the plan waits. */
function rewrite(d, steps) {
    /* steps: [[ms, names], ...] from now, in another process */
    var js = 'var fs = require("fs"), path = require("path"), d = process.argv[1], steps = JSON.parse(process.argv[2]);\n' +
        'steps.forEach(function (s) { setTimeout(function () { fs.readdirSync(d).forEach(function (n) { fs.unlinkSync(path.join(d, n)); });\n' +
        '  s[1].forEach(function (n) { fs.writeFileSync(path.join(d, n), ""); }); }, s[0]); });\n';
    return cp.spawn(process.execPath, ['-e', js, d, JSON.stringify(steps)], { stdio: 'ignore' });
}
/* The same in this process, for settled(), whose waits are timers; the
 * promise settles after its last step. */
function rewriteHere(d, steps) {
    return Promise.all(steps.map(function (st) {
        return new Promise(function (r) {
            setTimeout(function () {
                fs.readdirSync(d).forEach(function (n) { fs.unlinkSync(path.join(d, n)); });
                st[1].forEach(function (n) { fs.writeFileSync(path.join(d, n), ''); });
                r();
            }, st[0]);
        });
    }));
}
function exited(c) { return new Promise(function (r) { if (c.exitCode !== null) r(); else c.on('exit', function () { r(); }); }); }
var pending = [];
pending.push(new Promise(function (done) {
    var d = folder(['high_4_1', 'high_35up']), w = rewriteHere(d, [[20, ['high_4_1']]]);
    coding.settled(d, function (cd) {
        ok('settled: two names for a moment, then high_4_1: high_4_1', cd.kombi === 'high_4_1', JSON.stringify(cd));
        w.then(done);
    });
}));
pending.push(new Promise(function (done) {
    var d = folder(['high_4_1.tmp']), w = rewriteHere(d, [[20, ['high_35up']]]);
    coding.settled(d, function (cd) {
        ok('settled: a temporary name, then high_35up: high_35up (read twice)', cd.kombi === 'high_35up', JSON.stringify(cd));
        w.then(done);
    });
}));
pending.push(new Promise(function (done) {
    var d = folder(['a.tmp']), w = rewriteHere(d, [[25, ['b.tmp']], [75, ['c.tmp']], [125, ['d.tmp']], [175, ['e.tmp']]]);
    coding.settled(d, function (cd) {
        ok('settled: a folder that keeps changing: unreadable', !!cd.err && /kept changing/.test(cd.err), JSON.stringify(cd));
        w.then(done);
    });
}));
Promise.all(pending).then(function () {
    var tgt = path.join(dir, 'carplay-settle'), out = path.join(dir, 'settle.plan');
    fs.writeFileSync(tgt, synthetic.build({}).buf, { mode: 0o755 });
    function plan(d, ms) {
        try { fs.unlinkSync(out); } catch (e) {}
        var r = cp.spawnSync(process.execPath, [path.join(__dirname, '..', 'carplay_patch.js'), 'plan', '--panel', 'high', '--target', tgt, '--out', out, '--kombi', d],
            { encoding: 'utf8', env: Object.assign({}, process.env, { WOC_CODING_SETTLE_MS: String(ms) }) });
        return { code: r.status, out: (r.stdout || '') + (r.stderr || ''), planned: fs.existsSync(out) };
    }
    var d = folder(['high_4_1', 'high_4_1.tmp']), w = rewrite(d, [[100, ['high_4_1']]]);
    var r = plan(d, 400);
    ok('plan: the folder mid-rewrite, then high_4_1: planned, the coding read as high_4_1', r.code === 0 && r.planned && /"coding":"ok"/.test(r.out), r.out);
    return exited(w).then(function () {
        var d2 = folder(['high_4_1', 'high_4_1.tmp']), w2 = rewrite(d2, [[100, ['high_35up']]]);
        r = plan(d2, 400);
        ok('plan: the folder mid-rewrite, then high_35up: refused as that cluster', r.code !== 0 && !r.planned &&
            r.out === 'error: refusing: not supported on this cluster (kombi high_35up; the map is made for high_4_1)\n', r.out);
        return exited(w2);
    });
}).then(function () {
    cp.execFileSync('rm', ['-rf', dir]);
    car.coding(7);
    process.stdout.write(fails ? fails + ' FAILED\n' : 'all passed\n');
    process.exit(fails ? 1 : 0);
});
