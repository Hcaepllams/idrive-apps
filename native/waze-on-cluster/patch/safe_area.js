// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* safe_area.js — the safe areas CarPlay's patch advertises by default
 * (PATCH.md "Safe area"): carplay_patch.js plans them, patchd reports a
 * patch holding its build's default as such. No dependencies, so patchd
 * reads it without loading the patcher.
 *
 * In the 1088x480 frame, y from below the native model badge. Where the
 * ShowUI URL edit asks the phone for the map alone, MAP_ALONE: 8 px wide,
 * centred on x 538, the middle of the map the cluster shows. Apple Maps,
 * Google Maps and Waze centre their car arrow in the safe area; Yandex Maps
 * puts it (width - 452) / 2 px right of the safe area's left edge, at the
 * edge in a narrower one, so a safe area this narrow puts every one's arrow
 * in the middle. On a build without that edit the phone draws its full
 * cluster page, with which Apple Maps showed a black cluster map or its
 * turn card alone in a safe area smaller than FULL_PAGE, 504x368 at
 * (286,72), the part of the map the gauges and native readouts leave
 * visible. Other advertised sizes scale them, at least 2 px wide.
 *
 * Node 8.16.2 on the unit. */
'use strict';

var FRAME = { w: 1088, h: 480 };
var MAP_ALONE = { x: 534, y: 72, w: 8, h: 368 };
var FULL_PAGE = { x: 286, y: 72, w: 504, h: 368 };

/* The default safe area of a w x h advertised size: MAP_ALONE where the
 * phone is asked for the map alone (mapAlone), else FULL_PAGE, scaled from
 * the frame. { safew, safeh, safex, safey }. */
function defaultSafe(w, h, mapAlone) {
    var d = mapAlone ? MAP_ALONE : FULL_PAGE;
    var x0 = Math.round(d.x * w / FRAME.w), x1 = Math.max(Math.round((d.x + d.w) * w / FRAME.w), x0 + 2);
    var y0 = Math.round(d.y * h / FRAME.h), y1 = Math.round((d.y + d.h) * h / FRAME.h);
    return { safew: x1 - x0, safeh: y1 - y0, safex: x0, safey: y0 };
}

/* The default safe area, as "WxH+X+Y", of the advertised size res ("WxH"),
 * or null for a res that is not one. */
function defaultSafeKey(res, mapAlone) {
    var m = /^([0-9]+)x([0-9]+)$/.exec(res || '');
    if (!m) return null;
    var g = defaultSafe(parseInt(m[1], 10), parseInt(m[2], 10), mapAlone);
    return g.safew + 'x' + g.safeh + '+' + g.safex + '+' + g.safey;
}

module.exports = { defaultSafe: defaultSafe, defaultSafeKey: defaultSafeKey };
