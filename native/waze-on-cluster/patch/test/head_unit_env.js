// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
'use strict';
/* The kernel command line the host tests give head_unit.js: WOC_CMDLINE,
 * a file in a temporary folder this process and every child it spawns
 * read. Required, it is the owner's car's (HIGH); set() rewrites it, null
 * removes it. The head-unit software's libvsomeip3.so.3, WOC_VSOMEIP3,
 * likewise: there; vsomeip3(false) removes it. The cluster coding, as the
 * firmware's provider publishes it, which the patchers here read
 * (WOC_KOMBI, a folder holding the one file named for it: coding.js), and
 * as CodingShmApp's image, which the released patchers the tests run read
 * (WOC_CODING): KI_KOMBI_VARIANT 7, high_4_1,
 * the owner's car's; coding(v, flags) rewrites both for KI_KOMBI_VARIANT v
 * (NAMES; flags other than 0x09 make the coding unreadable), null removes
 * them.
 */
var fs = require('fs');
var path = require('path');
var tmp = require('./tmp.js');

var dir = tmp.dir();
var CMDLINE = process.env.WOC_CMDLINE = path.join(dir, 'cmdline');
var CODING = process.env.WOC_CODING = path.join(dir, 'rawcodingdata');
var VSOMEIP3 = process.env.WOC_VSOMEIP3 = path.join(dir, 'libvsomeip3.so.3');
var KOMBI = process.env.WOC_KOMBI = path.join(dir, 'kombi');
/* A coding other than high_4_1 is read again before anything acts on it
 * (coding.js settled): 50 ms apart here, not a second. */
if (!process.env.WOC_CODING_SETTLE_MS) process.env.WOC_CODING_SETTLE_MS = '50';

/* The provider's name of each KI_KOMBI_VARIANT the tests use. */
var NAMES = { 0: 'nicht_aktiv', 1: 'high_35up', 2: 'mid_35up_apix', 7: 'high_4_1', 9: 'ic_box_high', 10: 'ic_box_mid' };

var HIGH = 'console=ttyS0 hwvariant=HIGH hwrevision=D1 quiet\n';
var HIGHF = 'console=ttyS0 hwvariant=HIGHF quiet\n';
var MID = 'hwvariant=MID hwrevision=D1\n';
/* A unit the tool refuses: its variant cannot be read. */
var NONE = 'console=ttyS0 quiet\n';
/* The refusal NONE gets. */
var REFUSED = 'head unit: unknown variant is not supported (no hwvariant= on the kernel command line)';

function set(cmdline) {
    if (cmdline === null) { try { fs.unlinkSync(CMDLINE); } catch (e) {} return; }
    fs.writeFileSync(CMDLINE, cmdline);
}

/* A coding image as CodingShmApp publishes it, as releases up to 0.14.28
 * read it (a 0x2c byte header, flags at 0x28, 0x09 valid; KOMBI_HUD at
 * block offset 0x75a, KI_KOMBI_VARIANT in bits 1-6), with
 * KI_KOMBI_VARIANT v. */
var IMAGE = { size: 0x1030, flags: 0x28, valid: 0x09, at: 0x2c + 0x75a };
function codingImage(v, flags) {
    var b = Buffer.alloc(IMAGE.size);
    b[IMAGE.flags] = flags === undefined ? IMAGE.valid : flags;
    b[IMAGE.at] = (v << 1) | 0x01;
    return b;
}
/* The provider's folder for KI_KOMBI_VARIANT v at dir (null: no folder;
 * unreadable: an empty one). */
function kombiDir(d, v, unreadable) {
    try { fs.readdirSync(d).forEach(function (n) { fs.unlinkSync(path.join(d, n)); }); fs.rmdirSync(d); } catch (e) {}
    if (v === null) return;
    if (!(v in NAMES)) throw new Error('head_unit_env: no provider name for KI_KOMBI_VARIANT ' + v);
    fs.mkdirSync(d);
    if (!unreadable) fs.writeFileSync(path.join(d, NAMES[v]), '');
}
function coding(v, flags) {
    kombiDir(KOMBI, v, flags !== undefined && flags !== IMAGE.valid);
    if (v === null) { try { fs.unlinkSync(CODING); } catch (e) {} return; }
    fs.writeFileSync(CODING, codingImage(v, flags));
}

function vsomeip3(there) {
    if (there) fs.writeFileSync(VSOMEIP3, '');
    else { try { fs.unlinkSync(VSOMEIP3); } catch (e) {} }
}

set(HIGH);
vsomeip3(true);
coding(7);

module.exports = { set: set, vsomeip3: vsomeip3, NAMES: NAMES, KOMBI: KOMBI, kombiDir: kombiDir, HIGH: HIGH, HIGHF: HIGHF, MID: MID, NONE: NONE, REFUSED: REFUSED, coding: coding, codingImage: codingImage, CODING: CODING };
