#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* Writes daemon/THIRD_PARTY_NOTICES, shipped beside the daemons: the
 * licence notices of what their static binaries hold besides our code.
 * Each crate Cargo.lock names, by its own LICENSE-MIT (every one is under
 * MIT among its choices); the Rust standard library, by the pinned
 * toolchain's copyright notices; musl, the C library of the musl target,
 * by its MIT notice and that of the one file linked from it with its own.
 * Run it from daemon/ after Cargo.lock or rust-toolchain.toml changes;
 * units_test.js checks the file names every crate at its locked version.
 *
 *   node tools/notices.js     (in daemon/, with the crates fetched: cargo fetch)
 */
'use strict';
var fs = require('fs');
var path = require('path');
var cp = require('child_process');
var os = require('os');

var here = path.join(__dirname, '..');
var lock = fs.readFileSync(path.join(here, 'Cargo.lock'), 'utf8');
var crates = lock.split('[[package]]').slice(1).map(function (b) {
    return { name: /name = "([^"]+)"/.exec(b)[1], version: /version = "([^"]+)"/.exec(b)[1], registry: /source = "registry/.test(b) };
}).filter(function (c) { return c.registry; });
var home = process.env.CARGO_HOME || path.join(os.homedir(), '.cargo');
var src = path.join(home, 'registry', 'src');
var regs = fs.readdirSync(src).map(function (d) { return path.join(src, d); });
function crateDir(c) {
    for (var i = 0; i < regs.length; i++) {
        var d = path.join(regs[i], c.name + '-' + c.version);
        if (fs.existsSync(d)) return d;
    }
    throw new Error(c.name + ' ' + c.version + ' not fetched (cargo fetch)');
}
var sysroot = cp.execFileSync('rustc', ['--print', 'sysroot'], { cwd: here, encoding: 'utf8' }).trim();
var rustVersion = /^rustc (\S+)/.exec(cp.execFileSync('rustc', ['--version'], { cwd: here, encoding: 'utf8' }))[1];
var stdHtml = fs.readFileSync(path.join(sysroot, 'share', 'doc', 'rust', 'COPYRIGHT-library.html'), 'utf8');
var std = stdHtml.replace(/<[^>]+>/g, '').replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"')
    .replace(/&#(\d+);/g, function (m, n) { return String.fromCodePoint(Number(n)); }).replace(/&#x([0-9a-f]+);/gi, function (m, n) { return String.fromCodePoint(parseInt(n, 16)); })
    .replace(/&amp;/g, '&')
    .split('\n').map(function (l) { return l.trim(); }).filter(function (l, i, a) { return l || (a[i - 1] && a[i - 1].trim()); }).join('\n').trim();
var MIT = fs.readFileSync(path.join(sysroot, 'share', 'doc', 'rust', 'licenses', 'MIT.txt'), 'utf8').trim();

var out = ['Third-party notices for woc-recovery and woc-journal',
    '',
    'These static binaries hold, besides waze-on-cluster\'s own code (GPL-3.0-or-later),',
    'the following, each used under the MIT license (one of the licenses it offers).', ''];
var rule = '-'.repeat(72);
crates.forEach(function (c) {
    out.push(rule, c.name + ' ' + c.version, rule, fs.readFileSync(path.join(crateDir(c), 'LICENSE-MIT'), 'utf8').trim(), '');
});
out.push(rule, 'musl libc (the C library of the x86_64-unknown-linux-musl target)', rule,
    'Copyright © 2005-2020 Rich Felker, et al.', '', MIT.replace(/^.*?Permission/s, 'Permission'), '',
    /* the one file the binaries link from musl with a notice of its own
     * (src/thread/x86_64/__set_thread_area.s; musl's math, regex, crypt
     * and qsort code under other notices is not linked) */
    'The x86_64 port: Copyright 2011-2012 Nicholas J. Kain, licensed under the same MIT license.', '');
out.push(rule, 'The Rust Standard Library ' + rustVersion, rule, std, '');
fs.writeFileSync(path.join(here, 'THIRD_PARTY_NOTICES'), out.join('\n') + '\n');
console.log('THIRD_PARTY_NOTICES: ' + crates.map(function (c) { return c.name + ' ' + c.version; }).join(', ') + ', musl, Rust ' + rustVersion);
