// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
'use strict';
/* The journal keeper a test runs as waze-on-cluster-journal.service and
 * var-opt-ro.service's drop-in do: the native one (woc-journal) when
 * WOC_JOURNAL_KEEPER names its build (make test builds it for the host),
 * else journal_keep.js.
 *
 *   var k = require('./keeper.js');
 *   k.command(args)           {file, args}: the keeper with args ([] or ['keep', why])
 *   k.spawn(args, opts), k.spawnSync(args, opts)   child_process's, of that command
 *   k.implementations()       [{name: 'js' | 'native', command(args)}]: each keeper at hand
 */
var path = require('path');

var JS = path.join(__dirname, '..', 'journal_keep.js');

function js(args) { return { file: process.execPath, args: [JS].concat(args || []) }; }
function native(args) { return { file: process.env.WOC_JOURNAL_KEEPER, args: args || [] }; }
function command(args) { return process.env.WOC_JOURNAL_KEEPER ? native(args) : js(args); }
var cp = require('child_process');
function spawn(args, opts) { var c = command(args); return cp.spawn(c.file, c.args, opts); }
function spawnSync(args, opts) { var c = command(args); return cp.spawnSync(c.file, c.args, opts); }
function implementations() {
    return [{ name: 'js', command: js }].concat(process.env.WOC_JOURNAL_KEEPER ? [{ name: 'native', command: native }] : []);
}

module.exports = { command: command, spawn: spawn, spawnSync: spawnSync, implementations: implementations, JS: JS };
