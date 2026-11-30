/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
/* Host test for the loss guard's decisions (loss_guard.h): a lone suspect
 * struck, quarantined at the second strike with the timings named; two
 * suspects no strike; while the apps come back one at a time only a
 * candidate (the app let in last, or one let in before its targets were
 * shown) struck, nobody when none is in the window or two are, the one
 * whose event came last (or let in latest) when two are a second time in a
 * row; suspects
 * past the window left out; strikes older than the span not counted and
 * expired; an absence of ignition_ms or more no strike, every strike
 * forgotten and every quarantine ended; a second gone() before back()
 * ignored; window or strikes 0: no guard. */
#include <cstdio>
#include <string>
#include <vector>

#include "../src/loss_guard.h"

using namespace crs;

static int failures;

static void ok(const char *name, bool cond)
{
    std::printf("%-4s %s\n", cond ? "ok" : "FAIL", name);
    if (!cond) failures++;
}

static LossGuard::Suspect sus(const std::string &app, int64_t after, const std::string &what = "the mapping of map")
{
    LossGuard::Suspect s;
    s.app = app;
    s.after_ms = after;
    s.what = what;
    return s;
}

/* One loss at at_ms with suspects, back after away_ms. */
static LossGuard::Verdict loss(LossGuard &g, const std::vector<LossGuard::Suspect> &s, int64_t at_ms,
                               int64_t away_ms = 9000, const std::vector<std::string> &candidates = {})
{
    g.gone(s, candidates, at_ms);
    return g.back(away_ms);
}

int main()
{
    {
        LossGuard g;
        LossGuard::Verdict v = loss(g, {sus("heavy", 2100)}, 1000000);
        ok("a lone suspect: struck, not quarantined", g.strikes("heavy", 1000000) == 1 && !g.quarantined("heavy") &&
                                                          v.suspected && v.quarantined.empty() && !v.ignition);
        ok("  the status names it",
           g.status_text().find("heavy: 1 strike of 2, the last 2100 ms after the mapping of map") !=
               std::string::npos);
        v = loss(g, {sus("heavy", 800, "a change on panel")}, 1020000);
        ok("a second within the span: quarantined, told why with both timings",
           g.quarantined("heavy") && v.quarantined.size() == 1 && v.quarantined[0] == "heavy" &&
               g.why("heavy") == "the display service went away 2100 ms after the mapping of map and 800 ms after a "
                                 "change on panel within 20 s");
        const uint64_t gen = g.generation();
        v = loss(g, {sus("heavy", 100)}, 1040000);
        ok("a quarantined app: no further strike", v.quarantined.empty() && g.generation() == gen);
        ok("  never another app's quarantine", !g.quarantined("waze"));
    }
    {
        LossGuard g;
        LossGuard::Verdict v = loss(g, {sus("heavy", 2000), sus("waze", 2000)}, 1000000);
        ok("two suspects: no strike, suspected (the apps let back one at a time)",
           v.suspected && g.strikes("heavy", 1000000) == 0 && g.strikes("waze", 1000000) == 0);
        v = loss(g, {sus("heavy", 2000), sus("waze", 2500)}, 1030000, 9000, {"heavy"});
        ok("one at a time: only the app let in last struck",
           g.strikes("heavy", 1030000) == 1 && g.strikes("waze", 1030000) == 0);
        v = loss(g, {sus("waze", 2000)}, 1060000, 9000, {"heavy"});
        ok("one at a time, the app let in last not in the window: no strike",
           g.strikes("heavy", 1060000) == 1 && g.strikes("waze", 1060000) == 0 && v.suspected);
        v = loss(g, {sus("heavy", 1500), sus("theme", 4000)}, 1090000, 9000, {"waze", "theme"});
        ok("one at a time, the app let in last and one let in before its targets were shown both candidates: only "
           "the one in the window struck",
           g.strikes("theme", 1090000) == 1 && g.strikes("waze", 1090000) == 0 && g.strikes("heavy", 1090000) == 1);
        v = loss(g, {sus("heavy", 1500), sus("waze", 4000)}, 1100000, 9000, {"waze", "heavy"});
        ok("two candidates in the window: no strike", g.strikes("heavy", 1100000) == 1 && !g.quarantined("waze"));
        v = loss(g, {sus("heavy", 1500)}, 1120000, 9000, {"heavy"});
        ok("its second: quarantined, waze never", g.quarantined("heavy") && !g.quarantined("waze"));
    }
    {
        /* Two candidates in the window twice in a row: at the second, the
         * one whose event came last struck (of two at once, the first
         * candidate, the one let in latest), so the loop ends. */
        LossGuard g;
        loss(g, {sus("late", 3000), sus("waze", 2000)}, 1000000, 9000, {"waze", "late"});
        ok("two candidates in the window: no strike the first time",
           g.strikes("late", 1000000) == 0 && g.strikes("waze", 1000000) == 0);
        loss(g, {sus("late", 3000), sus("waze", 2000)}, 1030000, 9000, {"waze", "late"});
        ok("  the second time in a row: the one whose event came last struck",
           g.strikes("waze", 1030000) == 1 && g.strikes("late", 1030000) == 0);
        loss(g, {sus("late", 2000), sus("waze", 2000)}, 1060000, 9000, {"late", "waze"});
        loss(g, {sus("late", 2000), sus("waze", 2000)}, 1070000, 9000, {"late", "waze"});
        ok("  events at once: the candidate let in latest struck, the other not",
           g.strikes("late", 1070000) == 1 && g.strikes("waze", 1070000) == 1 && !g.quarantined("waze"));
        loss(g, {sus("late", 2000), sus("theme", 3000)}, 1080000, 9000, {"theme", "late"});
        loss(g, {sus("late", 1000)}, 1090000, 9000, {"theme"});
        loss(g, {sus("late", 2000), sus("theme", 3000)}, 1100000, 9000, {"theme", "late"});
        ok("  a loss with no two candidates in between starts the count over",
           g.strikes("late", 1100000) == 1 && g.strikes("theme", 1100000) == 0);
    }
    {
        LossGuard g;
        LossGuard::Verdict v = loss(g, {sus("heavy", 10001)}, 1000000);
        ok("a suspect past the window: left out", !v.suspected && g.strikes("heavy", 1000000) == 0);
        v = loss(g, {}, 1010000);
        ok("no suspect: nothing", !v.suspected && g.status_text().empty());
    }
    {
        LossGuard g;
        loss(g, {sus("heavy", 2000)}, 1000000);
        loss(g, {sus("heavy", 2000)}, 1000000 + 600001);
        ok("strikes more than the span apart: never quarantined", !g.quarantined("heavy") &&
                                                                      g.strikes("heavy", 1000000 + 600001) == 1);
        g.expire(1000000 + 600001 + 600001);
        ok("a strike past the span: expired", g.status_text().empty());
    }
    {
        LossGuard g;
        loss(g, {sus("heavy", 2000)}, 1000000);
        LossGuard::Verdict v = loss(g, {sus("heavy", 2000)}, 1020000, 120000);
        ok("an absence of ignition_ms: an ignition cycle, no strike, every strike forgotten",
           v.ignition && !v.suspected && g.strikes("heavy", 1020000) == 0 && !g.quarantined("heavy"));
        loss(g, {sus("heavy", 2000)}, 2000000);
        loss(g, {sus("heavy", 2000)}, 2020000);
        ok("quarantined again", g.quarantined("heavy"));
        v = loss(g, {}, 3000000, 119999);
        ok("away just under ignition_ms: still quarantined", g.quarantined("heavy") && !v.ignition);
        v = loss(g, {}, 4000000, 3600000);
        ok("an ignition cycle ends the quarantine",
           v.ignition && !g.quarantined("heavy") && v.released.size() == 1 && v.released[0] == "heavy");
    }
    {
        LossGuard g;
        g.gone({sus("heavy", 2000)}, {}, 1000000);
        g.gone({sus("waze", 100)}, {}, 1001000);
        LossGuard::Verdict v = g.back(9000);
        ok("a second gone() before back(): ignored", g.strikes("heavy", 1000000) == 1 && g.strikes("waze", 1000000) == 0);
        v = g.back(9000);
        ok("back() with no gone(): nothing", !v.suspected && !v.ignition);
    }
    {
        LossGuardConfig c;
        c.window_ms = 0;
        LossGuard g(c);
        LossGuard::Verdict v = loss(g, {sus("heavy", 0)}, 1000000);
        loss(g, {sus("heavy", 0)}, 1010000);
        ok("window 0: no guard", !g.on() && !v.suspected && !g.quarantined("heavy"));
        LossGuardConfig d;
        d.strikes = 0;
        ok("strikes 0: no guard", !LossGuard(d).on());
    }
    std::printf(failures ? "%d FAILED\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
