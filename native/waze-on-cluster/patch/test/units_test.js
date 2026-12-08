// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
'use strict';
/* What keeps the journal and logs units from restarting the head unit or
 * holding up its boot: each service's name in both recmgr lists; no ordering
 * against a unit not ours, no unit of the head unit's waiting for them (the
 * journal service comes from a timer, the logs service from its socket);
 * a core limit on every service, root only in node (on the crash handler's
 * list) or in the firewall unit, whose limit its children inherit; bounded
 * restarts and resources; and an update restarting only the journal
 * service. */
var assert = require('assert'), fs = require('fs'), path = require('path');

var root = path.join(__dirname, '..', '..');
var c = JSON.parse(fs.readFileSync(path.join(root, 'component.json'), 'utf8'));
var SERVICES = ['waze-on-cluster-journal.service', 'waze-on-cluster-logs.service', 'waze-on-cluster-logs-fw.service'];
var NEW = SERVICES.concat(['waze-on-cluster-journal.timer', 'waze-on-cluster-logs.socket']);
var OURS = /^waze-on-cluster-(journal|logs|logs-fw)\.(service|socket|timer)$/;

function unit(name) {
    var text = fs.readFileSync(path.join(root, 'systemd', name), 'utf8'), keys = {};
    text.split('\n').forEach(function (l) {
        var m = /^([A-Za-z]+)=(.*)$/.exec(l);
        if (m) (keys[m[1]] = keys[m[1]] || []).push(m[2]);
    });
    return keys;
}
/* cmd, a unit's sh command, run with a current/ holding the native daemon
 * bin that runs and knows the unit's mode (--check mode prints it), one
 * that knows the binary's other mode only, one that answers every --check
 * (a build of the binary before it had modes), one that does not run,
 * none, and none but a file of that name that is not executable: the daemon
 * runs (exec'd, with args) in the first, node with js and args in the
 * others. modes: the modes bin knows. */
function fallback(cmd, bin, js, args, modes) {
    var cp = require('child_process'), os = require('os');
    var m = /^\/bin\/sh -c '(.*)'$/.exec(cmd);
    assert(m, 'a sh command: ' + cmd);
    var mode = (/ --check (\w+) /.exec(m[1]) || [])[1];
    assert(modes.indexOf(mode) >= 0, 'the unit checks a mode the binary knows: ' + cmd);
    var tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'woc-units-')), node = path.join(tmp, 'node');
    fs.writeFileSync(node, '#!/bin/sh\necho "node $*"\n', { mode: 0o755 });
    function knows(list) {
        return '#!/bin/sh\nif [ "$1" = --check ]; then case "$2" in ' + list.join('|') + ') echo "$2"; exit 0;; esac; exit 2; fi\necho "native $*"\n';
    }
    function run(kind) {
        var cur = path.join(tmp, kind), f = path.join(cur, bin);
        fs.mkdirSync(cur);
        if (kind === 'runs') fs.writeFileSync(f, knows(modes), { mode: 0o755 });
        if (kind === 'other-mode') fs.writeFileSync(f, knows(modes.filter(function (x) { return x !== mode; })), { mode: 0o755 });
        if (kind === 'no-modes') fs.writeFileSync(f, '#!/bin/sh\n[ "$1" = --check ] && exit 0\necho "native $*"\n', { mode: 0o755 });
        if (kind === 'fails') fs.writeFileSync(f, '#!/bin/sh\nexit 1\n', { mode: 0o755 });
        if (kind === 'unexecutable') fs.writeFileSync(f, '#!/bin/sh\necho "native $*"\n', { mode: 0o644 });
        /* systemd turns $$ into $ */
        var sh = m[1].replace(/\$\$/g, '$').split('/var/opt/waze-on-cluster/current').join(cur).split('/usr/bin/node').join(node);
        return cp.execFileSync('/bin/sh', ['-c', sh], { encoding: 'utf8' }).trim();
    }
    var want = 'node ' + path.join(tmp, '%s', js) + (args ? ' ' + args : '');
    assert.strictEqual(run('runs'), ('native ' + args).trim(), cmd);
    ['other-mode', 'no-modes', 'fails', 'missing', 'unexecutable'].forEach(function (k) { assert.strictEqual(run(k), want.replace('%s', k), k + ': ' + cmd); });
    cp.execFileSync('rm', ['-rf', tmp]);
    checked.push({ bin: bin, mode: mode });
}
var checked = [];
var RECOVERY_MODES = ['watch', 'boot'], JOURNAL_MODES = ['follow', 'keep'];
function list(u, k) { return (u[k] || []).join(' ').split(/\s+/).filter(Boolean); }

NEW.forEach(function (name) {
    var u = unit(name);
    assert(c.units.some(function (x) { return x.name === name; }), name + ' installed');
    assert(!u.Before, name + ' orders itself before nothing');
    ['After', 'Wants', 'Requires', 'BindsTo', 'PartOf', 'Requisite'].forEach(function (k) {
        list(u, k).forEach(function (other) { assert(OURS.test(other), name + ' ' + k + '=' + other + ': only our own units'); });
    });
    assert(!u.DefaultDependencies, name + ' keeps systemd\'s default dependencies');
    list(u, 'WantedBy').forEach(function (t) { assert(t === 'timers.target' || t === 'sockets.target', name + ' WantedBy=' + t); });
});
SERVICES.forEach(function (name) {
    var u = unit(name);
    assert(c.recmgr.indexOf(name.replace(/\.service$/, '')) >= 0, name + ' in recmgr');
    assert(!u.WantedBy, name + ' is started by its timer, socket or service, nothing else');
    assert.deepStrictEqual(u.LimitCORE, ['1'], name);
    assert(u.Restart && u.RestartSec && Number(u.StartLimitBurst) > 0, name + ' restarts, bounded');
    assert(u.MemoryLimit && u.CPUQuota && u.TasksMax, name + ' bounded');
    ['ExecStartPre', 'ExecStart', 'ExecStopPost'].forEach(function (k) {
        (u[k] || []).forEach(function (cmd) {
            assert(!/ulimit/.test(cmd), cmd);
            if (/^-?\+/.test(cmd)) assert(/^-?\+(\/usr\/bin\/node \S+\.js \w+|\/bin\/sh -c '.*')$/.test(cmd), 'a root command runs node or a shell helper: ' + cmd);
        });
    });
});
['waze-on-cluster-journal.service', 'waze-on-cluster-logs.service'].forEach(function (name) {
    var u = unit(name);
    assert.deepStrictEqual(u.DynamicUser, ['yes'], name);
    assert.deepStrictEqual(u.Nice, ['19'], name);
    assert.deepStrictEqual(u.IOSchedulingClass, ['idle'], name);
});
var fw = unit('waze-on-cluster-logs-fw.service');
assert(!fw.User, 'the firewall unit runs as root, in its own service so LimitCORE covers nft');
assert.deepStrictEqual(fw.BindsTo, ['waze-on-cluster-logs.service']);
assert.deepStrictEqual(fw.ExecStopPost, ['/usr/bin/node /var/opt/waze-on-cluster/current/logs_fw.js close']);
assert.deepStrictEqual(fw.ExecStart, ['/usr/bin/node /var/opt/waze-on-cluster/current/logs_fw.js watch']);
var logs = unit('waze-on-cluster-logs.service');
assert(list(logs, 'Wants').indexOf('waze-on-cluster-logs-fw.service') >= 0 && list(logs, 'After').indexOf('waze-on-cluster-logs-fw.service') >= 0);
assert(!(logs.ExecStartPre || []).length && !(logs.ExecStopPost || []).length, 'nothing in the logs service runs as root');
/* The journal service starts about 10 s after boot, so a start the head
 * unit resets within its first minute still leaves its lines, and nothing
 * waits for it. */
var timer = unit('waze-on-cluster-journal.timer');
assert(/^\d+$/.test(timer.OnBootSec[0]) && Number(timer.OnBootSec[0]) >= 5 && Number(timer.OnBootSec[0]) <= 15, 'OnBootSec=' + timer.OnBootSec);
assert.deepStrictEqual(timer.AccuracySec, ['1s']);
/* The firewall unit (root) prepares the saved-logs directory and takes the
 * snapshot of what only root reads before the logs service starts; a failure
 * of either is no failure of the unit. */
assert.strictEqual(fw.ExecStartPre.length, 2, 'fw ExecStartPre count');
assert(/^-\/bin\/sh -c '.*\/var\/opt\/waze-on-cluster\/saved.*chown 0:systemd-journal.*chmod 2770/.test(fw.ExecStartPre[0]), fw.ExecStartPre[0]);
assert.strictEqual(fw.ExecStartPre[1], '-/usr/bin/node /var/opt/waze-on-cluster/current/logs_extra.js snapshot');
assert(c.files.some(function (f) { return f.path === 'logs_extra.js' && f.from === 'patch/logs_extra.js'; }), 'logs_extra.js installed');
assert(c.enable.some(function (e) { return e.unit === 'waze-on-cluster-journal.timer' && e.target === 'timers.target'; }));
assert(c.enable.some(function (e) { return e.unit === 'waze-on-cluster-logs.socket' && e.target === 'sockets.target'; }));
assert(!c.enable.some(function (e) { return /journal\.service|logs(-fw)?\.service/.test(e.unit); }), 'no service enabled on its own');
/* The deploy tool restarts the journal service on an update and checks it is
 * up 10 s later; the logs services, which their socket starts and which exit
 * by themselves, are left to run out their window. */
assert(c.restart.indexOf('waze-on-cluster-journal.service') >= 0);
assert(c.restart.indexOf('waze-on-cluster-logs.service') < 0 && c.restart.indexOf('waze-on-cluster-logs-fw.service') < 0);
/* The journal service writes only its RAM folder and its folder on
 * /var/opt; var-opt-ro.service has it write its newest lines there at each
 * shutdown, after the boot recovery's marks, a failure holding up nothing. */
assert.deepStrictEqual(unit('waze-on-cluster-journal.service').ReadWritePaths, ['-/run/waze-on-cluster-journal -/var/opt/waze-on-cluster/journal']);
var ro = unit('var-opt-ro.service.d/50-waze-on-cluster.conf');
assert.strictEqual(ro.ExecStartPre[0], '-/bin/sh /var/opt/waze-on-cluster/current/shutdown_mark.sh');
/* The native daemon, or the JavaScript where current/ holds none that runs
 * (a rollback to an earlier release keeps the newer units), each command
 * run as systemd runs it, over a current/ of each kind. */
fallback(ro.ExecStartPre[1].replace(/^-/, ''), 'woc-journal', 'journal_keep.js', 'keep shutdown', JOURNAL_MODES);
fallback(unit('waze-on-cluster-journal.service').ExecStart[0], 'woc-journal', 'journal_keep.js', '', JOURNAL_MODES);
assert(c.files.some(function (f) { return f.path === 'woc-journal' && f.from === 'build/target/woc-journal' && f.mode === '0755'; }), 'woc-journal installed');
/* The daemons' third-party notices ship beside them, naming every crate
 * Cargo.lock locks at its version (daemon/tools/notices.js writes them). */
assert(c.files.some(function (f) { return f.path === 'THIRD_PARTY_NOTICES' && f.from === 'daemon/THIRD_PARTY_NOTICES'; }), 'notices installed');
var notices = fs.readFileSync(path.join(root, 'daemon', 'THIRD_PARTY_NOTICES'), 'utf8');
fs.readFileSync(path.join(root, 'daemon', 'Cargo.lock'), 'utf8').split('[[package]]').slice(1).filter(function (b) { return /source = "registry/.test(b); })
    .forEach(function (b) {
        var n = /name = "([^"]+)"/.exec(b)[1], v = /version = "([^"]+)"/.exec(b)[1];
        assert(notices.indexOf('\n' + n + ' ' + v + '\n') >= 0, 'THIRD_PARTY_NOTICES names ' + n + ' ' + v + ': run daemon/tools/notices.js');
    });
assert(/\nmusl libc /.test(notices) && /\nThe Rust Standard Library \d/.test(notices), 'musl and the Rust standard library noticed');
/* The turn card's font is Roboto, under the Apache License 2.0: its text
 * ships beside the binary that holds the glyphs. */
assert(c.files.some(function (f) { return f.path === 'LICENSE-Apache-2.0.txt' && f.from === 'LICENSES/Apache-2.0.txt' && f.mode === '0644'; }) &&
    /Apache License\s+Version 2\.0/.test(fs.readFileSync(path.join(root, 'LICENSES', 'Apache-2.0.txt'), 'utf8')), 'the Apache License 2.0 installed');
/* The road font's packs of other scripts are drawn from Noto, under the SIL
 * Open Font License 1.1: every pack in fonts/ installed under its name, the
 * license's text beside them. */
fs.readdirSync(path.join(root, 'fonts')).forEach(function (n) {
    assert(c.files.some(function (f) { return f.path === 'fonts/' + n && f.from === 'fonts/' + n && f.mode === '0644'; }), n + ' installed');
});
assert(c.files.some(function (f) { return f.path === 'LICENSE-OFL-1.1.txt' && f.from === 'LICENSES/OFL-1.1.txt' && f.mode === '0644'; }) &&
    /SIL OPEN FONT LICENSE Version 1\.1/.test(fs.readFileSync(path.join(root, 'LICENSES', 'OFL-1.1.txt'), 'utf8')), 'the SIL Open Font License 1.1 installed');
assert(c.files.some(function (f) { return f.path === 'journal_keep.js'; }), 'journal_keep.js installed: what the units run in an earlier release\'s current/');
console.log('ok   journal and logs units: in recmgr, ordered against none of the head unit\'s, started by a timer 10 s after boot or on demand, no core dumps, root only in node and the firewall unit');

/* On a head unit that refuses it the capture stays up and exits only on a
 * stop, with 0: restarted on a failure only, so a clean stop stays stopped. */
var capture = unit('waze-on-cluster.service');
assert.deepStrictEqual(capture.Restart, ['on-failure']);
assert.deepStrictEqual(capture.User, ['hmi_5000']);
console.log('ok   waze-on-cluster.service: restarted on a failure only, as hmi_5000');

/* The capture waits for BMW's media bus by ordering alone: a requirement on
 * a head-unit unit could start or stop it, and a Before= of ours on the bus
 * units could delay them or close an ordering cycle, which systemd breaks by
 * dropping a job. */
var MEDIA = ['ufipc_daemon.service', 'avbstreamhandler.service'];
MEDIA.forEach(function (m) { assert(list(capture, 'After').indexOf(m) >= 0, 'waze-on-cluster.service After=' + m); });
['Wants', 'Requires', 'BindsTo', 'PartOf', 'Requisite'].forEach(function (k) {
    list(capture, k).forEach(function (other) {
        assert(/^(waze-on-cluster|cluster-render)[\w.-]*$/.test(other), 'waze-on-cluster.service ' + k + '=' + other + ': only our own units');
    });
});
c.units.forEach(function (x) {
    list(unit(x.name), 'Before').forEach(function (other) {
        assert(MEDIA.concat(['gptp.service', 'early.target']).indexOf(other) < 0, x.name + ' Before=' + other);
    });
});
console.log('ok   waze-on-cluster.service: after ufipc_daemon and avbstreamhandler, ordering only, none of ours before them');

/* The DLT capture runs in patchd, as root: no capture unit is installed and
 * its recmgr name stays, so a waze-on-cluster-capture.service (one a
 * downgrade lays, or one an update cut short left) never restarts the head
 * unit when it stops. patchd starts after dlt.service, so it stops before it
 * and its restore reaches the DLT daemon; ExecStopPost restores a capture
 * left open, except while a capture unit is installed or runs. Boot
 * recovery and the journal keeper stay services of their own: recovery's
 * crash watch apart from every other part, the journal keeper unprivileged. */
var pd = unit('waze-on-cluster-patchd.service');
assert(!c.units.some(function (x) { return x.name === 'waze-on-cluster-capture.service'; }), 'no capture unit');
assert(!c.enable.some(function (e) { return e.unit === 'waze-on-cluster-capture.service'; }) && c.restart.indexOf('waze-on-cluster-capture.service') < 0);
assert(!fs.existsSync(path.join(root, 'systemd', 'waze-on-cluster-capture.service')));
assert(c.recmgr.indexOf('waze-on-cluster-capture') >= 0, 'the capture unit\'s recmgr name kept');
assert(c.files.some(function (f) { return f.path === 'dlt_capture.js'; }), 'dlt_capture.js installed');
assert.deepStrictEqual(pd.ExecStart, ['/usr/bin/node /var/opt/waze-on-cluster/current/patchd.js --dlt-capture']);
assert(!pd.User && !pd.DynamicUser && !pd.Group, 'patchd runs as root');
assert(list(pd, 'After').indexOf('dlt.service') >= 0 && !pd.Wants && !pd.Requires && !pd.Before);
assert.deepStrictEqual(pd.Restart, ['always']);
assert.deepStrictEqual(pd.ExecStopPost, ["-/bin/sh -c '[ -e /etc/systemd/system/waze-on-cluster-capture.service ] || " +
    "systemctl -q is-active waze-on-cluster-capture.service || exec /usr/bin/node /var/opt/waze-on-cluster/current/dlt_capture.js restore'"]);
var rec = unit('waze-on-cluster-recovery.service');
assert.strictEqual(rec.ExecStart.length, 1);
fallback(rec.ExecStart[0], 'woc-recovery', 'recovery.js', '', RECOVERY_MODES);
['carplay', 'aapd'].forEach(function (svc) {
    var b = unit(svc === 'aapd' ? 'waze-on-cluster-aa-boot.service' : 'waze-on-cluster-boot.service').ExecStart;
    assert.strictEqual(b.length, 1);
    fallback(b[0].replace(/^-/, ''), 'woc-recovery', 'recovery.js', 'boot ' + svc, RECOVERY_MODES);
});
assert(c.files.some(function (f) { return f.path === 'woc-recovery' && f.from === 'build/target/woc-recovery' && f.mode === '0755'; }), 'woc-recovery installed');
assert(c.files.some(function (f) { return f.path === 'recovery.js'; }), 'recovery.js installed: the boot steps, the watcher\'s boot decision, an earlier release\'s unit');
assert(c.enable.some(function (e) { return e.unit === 'waze-on-cluster-recovery.service'; }) && c.restart.indexOf('waze-on-cluster-recovery.service') >= 0);
['waze-on-cluster.service', 'waze-on-cluster-patchd.service', 'waze-on-cluster-recovery.service'].forEach(function (name) {
    var u = unit(name);
    assert.deepStrictEqual(u.LimitCORE, ['1'], name + ' LimitCORE=1');
    if (name === 'waze-on-cluster.service') assert.deepStrictEqual(u.MemoryLimit, ['256M'], name + ' MemoryLimit=256M');
    else assert(!u.MemoryLimit, name + ' has no MemoryLimit');
});
assert(c.files.some(function (f) { return f.path === 'coding.js' && f.from === 'patch/coding.js'; }), 'coding.js installed');
console.log('ok   the DLT capture in patchd (root, after dlt.service, restored at its stop), its recmgr name kept; recovery and the journal keeper on their own');

/* The real daemons (make test builds them for the host: WOC_WATCHER,
 * WOC_JOURNAL_KEEPER) answer each unit's --check with its mode, so the
 * units run them and not the JavaScript, and refuse every argument they do
 * not know. */
(function () {
    var cp = require('child_process');
    var real = { 'woc-recovery': process.env.WOC_WATCHER, 'woc-journal': process.env.WOC_JOURNAL_KEEPER };
    if (!real['woc-recovery'] || !real['woc-journal']) { console.log('note: WOC_WATCHER or WOC_JOURNAL_KEEPER unset: the daemons\' own --check not run'); return; }
    function run(bin, args) { return cp.spawnSync(real[bin], args, { encoding: 'utf8', timeout: 5000, env: Object.assign({}, process.env, { WOC_STATE_DIR: '/nonexistent' }) }); }
    assert.strictEqual(checked.length, 5, 'every unit command checked');
    checked.forEach(function (x) {
        var r = run(x.bin, ['--check', x.mode]);
        assert.deepStrictEqual([r.status, r.stdout], [0, x.mode + '\n'], x.bin + ' --check ' + x.mode);
    });
    [['woc-recovery', ['--check']], ['woc-recovery', ['--check', 'keep']], ['woc-recovery', ['--check', 'boot', 'x']], ['woc-recovery', ['watcher-start']],
        ['woc-recovery', ['boot', 'carplay', 'x']], ['woc-recovery', ['--bogus']],
        ['woc-journal', ['--check']], ['woc-journal', ['--check', 'boot']], ['woc-journal', ['--check', 'keep', 'x']], ['woc-journal', ['--bogus']]].forEach(function (c) {
        var r = run(c[0], c[1]);
        assert.deepStrictEqual([r.status, r.signal, r.stdout], [2, null, ''], c[0] + ' ' + c[1].join(' ') + ': ' + r.stderr);
    });
    console.log('ok   the daemons answer each unit\'s --check with its mode and refuse arguments they do not know');
})();
