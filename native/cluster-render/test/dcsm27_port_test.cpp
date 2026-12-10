/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 IterioDev */
/* Host test for the iDrive 8 port (dcsm27_port.h) under the slot manager:
 * a request is an offer, parked once accepted, with no timeout, until the
 * cluster shows it; the cluster's ready request is answered; hide and
 * release park it again and keep the offer; release is a stop of the offer,
 * the scene going only once the cluster accepts it, and a request before
 * then waiting on the ladder (no new scene meanwhile); a refused offer
 * waits on the ladder and is offered again; events
 * for content not offered, or stopping, are ignored; two targets go their
 * own ways; the framework going away forgets everything. */
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "../src/dcsm27_port.h"
#include "log.h"

using namespace crs;

static int failures;
static std::vector<std::string> calls;

static void ok(const char *name, bool cond)
{
    std::printf("%-4s %s\n", cond ? "ok" : "FAIL", name);
    if (!cond) failures++;
}

static bool calls_are(const std::string &want)
{
    std::string got;
    for (auto &c : calls) got += (got.empty() ? "" : "; ") + c;
    calls.clear();
    if (got == want)
        return true;
    std::printf("     got  \"%s\"\n     want \"%s\"\n", got.c_str(), want.c_str());
    return false;
}

struct Wire : Dcsm27Wire {
    bool refuse = false;
    bool refuse_unfocus = false;
    bool refuse_stop = false;
    bool offer(const TargetSpec &t, std::string *why) override
    {
        calls.push_back("offer " + std::to_string(t.content) + " in " + std::to_string(t.slot));
        if (refuse)
            *why = "failure to send sendOfferContent message";
        return !refuse;
    }
    bool stop_offer(uint64_t c, std::string *) override
    {
        calls.push_back("stop " + std::to_string(c));
        return !refuse_stop;
    }
    bool ready(uint64_t c, std::string *) override
    {
        calls.push_back("ready " + std::to_string(c));
        return true;
    }
    bool focus(uint64_t c, bool enabled, std::string *) override
    {
        calls.push_back(std::string(enabled ? "focus " : "unfocus ") + std::to_string(c));
        return enabled || !refuse_unfocus;
    }
};

/* As Ramses27Gpu: a scene taken down while its content is offered or
 * stopping is retired until its offer is gone (on_stopped), and no new scene
 * with its id is built meanwhile. */
struct Scenes27 : Scenes {
    std::set<uint64_t> retired;
    std::function<bool(uint64_t)> offered;
    int published = 0;
    bool publish(const TargetSpec &t, std::string *err) override
    {
        if (retired.count(t.scene_id)) {
            *err = "its last offer is still stopping";
            return false;
        }
        published++;
        return true;
    }
    void unpublish(const TargetSpec &t) override
    {
        if (offered(t.scene_id))
            retired.insert(t.scene_id);
    }
};

static const uint64_t kCentre = 43204041, kWidget = 43204001;

struct Rig {
    Wire wire;
    Scenes27 scenes;
    Dcsm27Port port{&wire};
    SlotManager m{&port, &scenes};
    std::vector<std::string> evidence;
    std::vector<uint64_t> stopped;   /* scenes whose offer is gone */
    int64_t now = 10000;
    Rig()
    {
        port.on_stopped = [this](uint64_t scene) {
            stopped.push_back(scene);
            scenes.retired.erase(scene);
        };
        scenes.offered = [this](uint64_t scene) { return port.holds(scene); };
        TargetSpec a;
        a.name = "map"; a.slot = 43100201; a.content = kCentre; a.scene_id = 0x4d4755000108;
        a.width = 874; a.height = 749; a.linger_ms = 0;
        TargetSpec b;
        b.name = "widget"; b.slot = 43100301; b.content = kWidget; b.scene_id = 0x4d4755000001;
        b.width = 2240; b.height = 896; b.linger_ms = 3000;
        m.add(a);
        m.add(b);
        port.set_manager(&m);
        m.on_evidence = [this](Evidence e, const std::string &d, int64_t) {
            evidence.push_back(std::string(evidence_name(e)) + " " + d);
        };
        port.on_availability(true, now);
        now += 1500;
    }
    /* One pass of the unit's loop: the slot manager, then the answers. */
    void tick()
    {
        m.tick(now += 10);
        port.dispatch(now);
    }
    /* The map offered and parked. */
    void offered(int t = 0)
    {
        m.want(t, true, false);
        tick();
        calls.clear();
    }
};

static void basics()
{
    Rig r;
    r.m.want(0, true, true);
    r.m.tick(r.now += 10);
    ok("a request is an offer of the target's content in its category", calls_are("offer 43204041 in 43100201"));
    ok("answered in the next dispatch: acquiring until then", r.m.status(0).state == TargetState::Acquiring);
    r.port.dispatch(r.now);
    ok("an accepted offer is parked", r.m.status(0).state == TargetState::Parked &&
                                          r.m.status(0).holder == Holder::None);
    for (int k = 0; k < 1000; k++)
        r.tick();
    ok("10 s parked: no timeout, nothing sent", r.m.status(0).state == TargetState::Parked && calls_are(""));

    ContentArea a;
    a.has_render = a.has_rect = true;
    a.render_w = 874; a.render_h = 749;
    a.rect.w = 874; a.rect.h = 749;
    r.port.on_size(kCentre, a, r.now);
    r.port.on_ready_requested(kCentre, r.now);
    ok("the cluster's size taken, its ready request answered", calls_are("ready 43204041") &&
                                                                   r.m.status(0).state == TargetState::Parked);
    r.port.on_show(kCentre, r.now);
    ok("contentShow: shown", r.m.status(0).state == TargetState::Shown);
    r.port.on_hide(kCentre, r.now);
    ok("contentHide: parked, still offered", r.m.status(0).state == TargetState::Parked && calls_are(""));
    r.port.on_show(kCentre, r.now);
    r.port.on_release(kCentre, r.now);
    ok("contentRelease (a layout change): parked, still offered, no evidence",
       r.m.status(0).state == TargetState::Parked && calls_are("") && r.evidence.empty());
    r.port.on_ready_requested(kCentre, r.now);
    r.port.on_show(kCentre, r.now);
    ok("asked again and shown again", calls_are("ready 43204041") && r.m.status(0).state == TargetState::Shown);

    r.m.want(0, false, false);
    r.tick();
    r.tick();
    ok("not wanted (linger 0): the offer stops", calls_are("stop 43204041") &&
                                                    r.m.status(0).state == TargetState::Idle);
    r.port.on_show(kCentre, r.now);
    r.port.on_ready_requested(kCentre, r.now);
    ok("stopping: a late show is ignored, ready is not answered", calls_are("") &&
                                                                     r.m.status(0).state == TargetState::Idle);
    r.tick();
    ok("the scene stays until the cluster accepts the stop", r.stopped.empty());
    r.port.on_stop_accepted(kCentre, r.now);
    r.tick();
    ok("the stop accepted: nothing more sent, the scene may go", calls_are("") &&
                                                                    r.m.status(0).state == TargetState::Idle &&
                                                                    r.stopped.size() == 1 &&
                                                                    r.stopped[0] == 0x4d4755000108);
    r.port.on_show(kCentre, r.now);
    ok("events for content not offered are ignored", r.m.status(0).state == TargetState::Idle);
}

static void restop()
{
    Rig r;
    r.offered();
    r.port.on_show(kCentre, r.now);
    r.m.want(0, false, false);
    r.tick();
    r.tick();
    ok("released: the offer stopping", calls_are("stop 43204041"));
    TargetSpec centre;
    centre.content = kCentre;
    ok("its scene stays published, warm, the release not confirmed",
       r.m.published(0) && r.scenes.retired.empty() && !r.port.confirmed(centre));
    r.m.want(0, true, false);
    for (int k = 0; k < 50; k++)
        r.tick();
    ok("wanted again before the stop is accepted: no offer (the library would refuse it), waiting for it",
       calls_are("") && r.m.status(0).state == TargetState::Idle && r.evidence.empty());
    r.port.on_stop_accepted(kCentre, r.now);
    ok("the stop accepted: confirmed", r.port.confirmed(centre));
    for (int k = 0; k < 60; k++)
        r.tick();
    ok("offered again after the request gap in the same scene, and parked",
       calls_are("offer 43204041 in 43100201") && r.m.status(0).state == TargetState::Parked &&
           r.stopped.size() == 1 && r.scenes.published == 1);

    Rig s;
    s.offered();
    s.m.want(0, false, false);
    s.tick();
    s.tick();
    calls.clear();
    s.m.want(0, true, false);
    for (int k = 0; k < 110; k++)
        s.tick();
    ok("no acceptance within kConfirmMs: asked anyway, refused without an offer, the ladder",
       calls_are("") && s.m.status(0).state == TargetState::Waiting && s.m.status(0).retry_ms > 0 &&
           s.m.status(0).reason.find("not accepted yet") != std::string::npos && s.evidence.empty());
    s.port.on_stop_accepted(kCentre, s.now);
    for (int k = 0; k < 250; k++)
        s.tick();
    ok("offered again at the ladder's first step, and parked",
       calls_are("offer 43204041 in 43100201") && s.m.status(0).state == TargetState::Parked);

    Rig c;
    c.offered();
    c.m.want(0, false, false);
    c.tick();
    c.now += 1000;
    c.m.want(0, true, false);
    c.tick();
    c.m.want(0, false, false);
    for (int k = 0; k < 1000; k++)
        c.tick();
    calls.clear();
    c.port.on_stop_accepted(kCentre, c.now);
    ok("wanted again, then not, before the stop is accepted: not offered", calls_are("") &&
                                                                             c.m.status(0).state == TargetState::Idle);
}

static void refused()
{
    Rig r;
    r.wire.refuse = true;
    r.m.want(0, true, true);
    r.tick();
    ok("a refused offer waits on the ladder, no evidence",
       calls_are("offer 43204041 in 43100201") && r.m.status(0).state == TargetState::Waiting &&
           r.m.status(0).retry_ms > 0 && r.m.status(0).reason.find("sendOfferContent") != std::string::npos &&
           r.evidence.empty());
    r.tick();
    ok("its scene may go at once: nothing to stop", r.stopped.size() == 1 && r.stopped[0] == 0x4d4755000108);
    r.wire.refuse = false;
    for (int k = 0; k < 250; k++)
        r.tick();
    ok("offered again at the ladder's first step", calls_are("offer 43204041 in 43100201") &&
                                                      r.m.status(0).state == TargetState::Parked);
}

static void two_targets()
{
    Rig r;
    r.m.want(0, true, false);
    r.m.want(1, true, false);
    r.tick();
    ok("map and widget offered at once", calls_are("offer 43204041 in 43100201; offer 43204001 in 43100301") &&
                                             r.m.status(0).state == TargetState::Parked &&
                                             r.m.status(1).state == TargetState::Parked);
    r.port.on_show(kWidget, r.now);
    ok("the widget picked: only it shown", r.m.status(1).state == TargetState::Shown &&
                                               r.m.status(0).state == TargetState::Parked);
    r.m.want(1, false, false);
    r.tick();
    ok("not wanted: the widget lingers", r.m.status(1).state == TargetState::Lingering && calls_are(""));
    r.port.on_hide(kWidget, r.now);
    ok("hidden while lingering: released at once", calls_are("stop 43204001") &&
                                                       r.m.status(1).state == TargetState::Idle &&
                                                       r.m.status(0).state == TargetState::Parked);
}

static void gone()
{
    Rig r;
    r.offered();
    r.port.on_show(kCentre, r.now);
    const int errors = cld::log_errors;
    ContentArea a;
    a.has_render = true;
    a.render_w = 1000; a.render_h = 500;
    r.port.on_size(kCentre, a, r.now);
    ok("a canvas other than the target's is a warning, not an error", cld::log_errors == errors);
    r.port.on_availability(false, r.now);
    ok("the framework gone: unavailable, nothing sent", r.m.status(0).state == TargetState::Unavailable &&
                                                            calls_are(""));
    r.port.on_show(kCentre, r.now);
    r.port.on_stop_accepted(kCentre, r.now);
    ok("later events are ignored", r.m.status(0).state == TargetState::Unavailable && calls_are(""));
}

static const uint64_t kOtherWidget = 43204002, kPopUp = 43204003;
static std::string selection_path;

struct MemoryRig {
    Wire wire;
    int64_t now = 0;
    Dcsm27Port port;

    explicit MemoryRig(const std::string &path = selection_path) : port(&wire, path, [this] { return now; })
    {
        port.on_availability(true, 0);
    }

    TargetSpec offer(uint64_t content, bool remember = true, bool static_focus = false)
    {
        TargetSpec t;
        t.content = t.scene_id = content;
        t.slot = content == kCentre ? 43100201 : 43100301;
        t.remember = remember;
        t.static_focus = static_focus;
        port.request(t);
        port.dispatch(now);
        calls.clear();
        return t;
    }

    void size(uint64_t content, uint32_t layout, int64_t now)
    {
        ContentArea a;
        a.has_layout = true;
        a.layout = layout;
        port.on_size(content, a, now);
    }
};

static void seed_selection()
{
    unlink(selection_path.c_str());
    WidgetMemory(selection_path).remember(4, kWidget);
}

static uint64_t saved(uint32_t layout = 4) { return WidgetMemory(selection_path).selection(layout); }

static void cold_restore()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 20);
    r.size(kWidget, 4, 200);
    r.port.dispatch(319);
    ok("a cold restore waits 300 ms after the widget's first layout report", calls_are(""));
    r.port.dispatch(320);
    ok("a cold restore asks for the saved widget", calls_are("focus 43204001"));
    r.port.on_show(kWidget, 340);
    r.port.dispatch(340);
    ok("showing the restored widget holds its request at the steady dispatch rate",
       calls_are("") && !r.port.transitioning());
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 410);
    r.port.dispatch(410);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::Focused, 600);
    r.port.dispatch(3000);
    ok("transient NotFocused and the original timeout preserve the shown widget and its selection",
       calls_are("") && saved() == kWidget);
    r.port.on_hide(kWidget, 3100);
    r.port.dispatch(3100);
    ok("hiding the restored widget releases its focus immediately", calls_are("unfocus 43204001"));
    r.size(kWidget, 4, 3110);
    r.port.dispatch(3500);
    ok("repeated size updates in the same layout do not request focus again", calls_are(""));

    MemoryRig disabled("");
    disabled.offer(kWidget);
    disabled.size(kWidget, 4, 20);
    disabled.port.dispatch(1000);
    ok("an empty selection path never requests focus", calls_are(""));

    MemoryRig opted_out;
    opted_out.offer(kWidget, false);
    opted_out.size(kWidget, 4, 20);
    opted_out.port.dispatch(1000);
    ok("a saved widget that no longer opts in never requests focus", calls_are(""));

    unlink(selection_path.c_str());
    MemoryRig empty;
    empty.offer(kWidget);
    empty.size(kWidget, 4, 20);
    empty.port.dispatch(1000);
    ok("an opted-in widget with no saved selection never requests focus", calls_are(""));
}

static void layout_selections()
{
    unlink(selection_path.c_str());
    MemoryRig r;
    r.offer(kWidget);
    r.offer(kOtherWidget);
    r.port.on_show(kWidget, 10);
    ok("a show before the first layout waits to write the file", saved() == 0);
    r.size(kWidget, 4, 20);
    r.port.on_hide(kWidget, 30);
    r.size(kOtherWidget, 5, 40);
    r.port.on_show(kOtherWidget, 50);
    ok("layouts 4 and 5 remember their own widget", saved(4) == kWidget && saved(5) == kOtherWidget);
    r.port.on_release(kOtherWidget, 60);
    r.size(kOtherWidget, 4, 70);
    r.size(kWidget, 4, 80);
    r.port.dispatch(380);
    ok("changing to layout 4 restores its widget", calls_are("focus 43204001"));
    r.port.on_show(kWidget, 400);
    r.port.dispatch(400);
    ok("the shown layout 4 widget keeps its focus request", calls_are(""));
    r.port.on_release(kWidget, 410);
    r.port.dispatch(410);
    ok("a release from the cluster ends the held request", calls_are("unfocus 43204001"));
    r.size(kOtherWidget, 5, 420);
    r.port.dispatch(720);
    ok("changing to layout 5 restores its widget", calls_are("focus 43204002"));
    r.port.on_availability(false, 730);
    ok("disconnect releases an outstanding request and preserves both selections",
       calls_are("unfocus 43204002") && saved(4) == kWidget && saved(5) == kOtherWidget);
}

static void layout_status_before_size()
{
    seed_selection();
    WidgetMemory(selection_path).remember(5, kOtherWidget);
    MemoryRig r;
    r.offer(kWidget);
    r.offer(kOtherWidget);
    r.size(kWidget, 4, 10);
    r.port.on_show(kWidget, 20);
    r.port.on_hide(kWidget, 30);
    r.port.on_layout(kOtherWidget, 5, 40);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 50);
    r.port.dispatch(340);
    ok("layout status can restore a widget before its size report", calls_are("focus 43204002"));
    r.port.dispatch(2050);
    ok("NotFocused after layout status preserves the previous layout's selection", saved(4) == kWidget);

    r.port.on_show(kOtherWidget, 2060);
    ok("show before size uses the layout from status", saved(4) == kWidget && saved(5) == kOtherWidget);
    r.port.dispatch(2060);
    ok("show holds the focus request from layout status", calls_are(""));
    r.size(kOtherWidget, 5, 2080);
    r.port.dispatch(2380);
    ok("a size report for the same layout does not restore again", calls_are(""));
    r.port.on_layout(kWidget, 4, 2390);
    r.port.dispatch(2390);
    ok("a layout change releases a shown widget's request before any hide", calls_are("unfocus 43204002"));
}

static void layout_reported_by_map()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.offer(kCentre, false);
    r.size(kWidget, 5, 10);
    r.size(kCentre, 4, 20);
    r.port.dispatch(319);
    ok("a map layout change waits 300 ms before restoring the parked widget", calls_are(""));
    r.port.dispatch(320);
    ok("a map layout change restores the parked widget without its own layout report", calls_are("focus 43204001"));
}

static void layout_after_last_stop()
{
    for (const bool refuse_stop : {false, true}) {
        seed_selection();
        MemoryRig r;
        r.wire.refuse_stop = refuse_stop;
        const TargetSpec old = r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.port.release(old);
        if (!refuse_stop)
            r.port.on_stop_accepted(kWidget, 20);

        const TargetSpec next = r.offer(kOtherWidget);
        r.port.on_show(kOtherWidget, 30);
        ok(refuse_stop ? "after a refused stop, show waits for a fresh layout" :
                         "after the last stop is accepted, show waits for a fresh layout",
           saved(4) == kWidget && saved(5) == 0);
        r.size(kOtherWidget, 5, 40);
        ok("the first layout after idle records the new widget", saved(4) == kWidget && saved(5) == kOtherWidget);

        r.port.release(next);
        if (!refuse_stop)
            r.port.on_stop_accepted(kOtherWidget, 50);
        r.offer(kWidget);
        r.port.on_show(kWidget, 60);
        r.port.release(old);
        if (!refuse_stop)
            r.port.on_stop_accepted(kWidget, 70);
        r.offer(kCentre, false);
        r.size(kCentre, 5, 80);
        ok("ending the last offer discards a selection awaiting its first layout", saved(5) == kOtherWidget);
    }
}

static void newer_selection()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.offer(kOtherWidget);
    r.size(kWidget, 4, 10);
    r.size(kOtherWidget, 4, 20);
    r.port.on_show(kOtherWidget, 100);
    r.port.dispatch(500);
    ok("showing another widget cancels the pending restore and replaces the selection",
       calls_are("") && saved() == kOtherWidget);
    MemoryRig next;
    next.offer(kWidget);
    next.offer(kOtherWidget);
    next.size(kWidget, 4, 10);
    next.size(kOtherWidget, 4, 20);
    next.port.dispatch(500);
    ok("only the last widget selected in the same layout is restored", calls_are("focus 43204002"));
    next.port.stop_remembering();
    ok("shutdown releases an outstanding request", calls_are("unfocus 43204002"));
}

static void opted_out_selection_cancels_restore()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.offer(kOtherWidget, false);
    r.size(kWidget, 4, 10);
    r.port.on_show(kOtherWidget, 100);
    r.port.dispatch(310);
    ok("showing an opted-out widget cancels the restore and preserves the saved selection",
       calls_are("") && saved() == kWidget);
}

static void held_focus_yields()
{
    seed_selection();
    MemoryRig r;
    TargetSpec popup = r.offer(kWidget);
    r.offer(kOtherWidget);
    r.size(kWidget, 4, 10);
    r.port.dispatch(310);
    r.port.on_show(kWidget, 320);
    r.port.dispatch(320);
    ok("the restored widget holds focus while another widget is offered", calls_are("focus 43204001"));
    r.port.on_show(kOtherWidget, 400);
    r.port.dispatch(400);
    ok("showing another widget releases the held request and saves the new selection",
       calls_are("unfocus 43204001") && saved() == kOtherWidget);

    r.port.on_hide(kOtherWidget, 410);
    r.port.on_layout(kOtherWidget, 5, 420);
    r.port.on_layout(kOtherWidget, 4, 430);
    r.port.dispatch(730);
    r.port.on_show(kOtherWidget, 740);
    r.port.dispatch(740);
    ok("the newly selected widget also holds focus on restore", calls_are("focus 43204002"));
    popup.content = popup.scene_id = kPopUp;
    popup.remember = false;
    popup.static_focus = true;
    r.port.request(popup);
    r.port.dispatch(750);
    ok("offering a static-focus pop-up releases the shown widget's request",
       calls_are("offer 43204003 in 43100301; unfocus 43204002"));
}

static void late_offer_restores_selection()
{
    seed_selection();
    MemoryRig r;
    r.offer(kCentre, false);
    r.size(kCentre, 4, 10);
    r.now = 100;
    r.offer(kWidget);
    r.port.on_show(kCentre, 150);
    r.port.dispatch(399);
    ok("a late offer waits 300 ms from the offer", calls_are(""));
    r.port.dispatch(400);
    ok("a late offer restores the saved widget without its own layout report", calls_are("focus 43204001"));

    WidgetMemory(selection_path).remember(0, kWidget);
    MemoryRig no_layout;
    no_layout.offer(kWidget);
    no_layout.port.dispatch(300);
    ok("an offer without a layout does not restore", calls_are(""));

    MemoryRig blocked;
    const TargetSpec popup = blocked.offer(kPopUp, false, true);
    blocked.size(kPopUp, 4, 400);
    blocked.now = 500;
    blocked.offer(kWidget);
    blocked.port.release(popup);
    blocked.port.on_stop_accepted(popup.content, 700);
    blocked.port.dispatch(800);
    ok("a late offer during a pop-up does not queue a restore", calls_are("stop 43204003"));
}

static void cancel_clear()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.on_show(kWidget, 20);
    r.port.on_hide(kWidget, 30);
    r.port.on_release(kWidget, 40);
    r.port.dispatch(2200);
    ok("hide and release by themselves preserve the selection", saved() == kWidget && calls_are(""));
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2210);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::Unknown, 2220);
    r.port.dispatch(4500);
    ok("Unknown leaves the selection intact", saved() == kWidget);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 4510);
    r.port.on_show(kWidget, 4520);
    r.port.on_hide(kWidget, 4530);
    r.port.dispatch(6600);
    ok("showing again cancels a pending clear", saved() == kWidget);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 6610);
    r.size(kWidget, 5, 6620);
    r.port.dispatch(8700);
    ok("a layout change cancels a pending clear", saved() == kWidget);
    r.size(kWidget, 4, 8710);
    r.port.on_show(kWidget, 8720);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 8730);
    r.port.on_hide(kWidget, 8740);
    r.port.on_release(kWidget, 8750);
    r.port.on_availability(false, 8760);
    r.port.dispatch(11000);
    ok("hide, release and provider loss before the debounce preserve the selection", saved() == kWidget);
}

static void static_focus()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 20);
    const TargetSpec popup = r.offer(kPopUp, false, true);
    r.port.dispatch(400);
    ok("an offered pop-up cancels a pending widget restore", calls_are(""));
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 410);
    r.port.dispatch(2200);
    r.port.on_show(kPopUp, 2210);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2220);
    r.port.release(popup);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2230);
    r.port.on_stop_accepted(popup.content, 2240);
    r.port.dispatch(4300);
    ok("NotFocused while the pop-up is stopping preserves the selection after its stop is accepted",
       saved() == kWidget && calls_are("stop 43204003"));
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 4310);
    r.port.stop_remembering();
    r.port.dispatch(6500);
    ok("shutdown cancels a pending clear", saved() == kWidget && calls_are(""));
}

static void clear_selection()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.on_show(kWidget, 20);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 30);
    r.port.dispatch(2100);
    ok("NotFocused alone never clears a still shown widget", saved() == kWidget);
    r.port.on_hide(kWidget, 2200);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 3000);
    r.port.dispatch(4199);
    ok("a parked widget keeps its selection during the 2 s debounce", saved() == kWidget);
    r.port.dispatch(4200);
    ok("a parked widget that stays NotFocused loses its saved selection", saved() == 0);
    MemoryRig next;
    next.offer(kWidget);
    next.size(kWidget, 4, 10);
    next.port.dispatch(1000);
    ok("a cleared widget is not restored on the next start", calls_are(""));
}

static void clear_requires_show_in_current_layout()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 5, 10);
    r.port.on_show(kWidget, 20);
    r.port.on_hide(kWidget, 30);
    r.size(kWidget, 4, 40);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 50);
    r.port.on_hide(kWidget, 50);
    r.port.dispatch(2050);
    ok("initial NotFocused in a new layout preserves the saved selection", saved() == kWidget);

    r.port.on_show(kWidget, 2100);
    r.port.on_hide(kWidget, 2110);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2120);
    r.port.dispatch(4119);
    ok("after show, a parked widget keeps its selection during the debounce", saved() == kWidget);
    r.port.dispatch(4120);
    ok("after show, a parked widget that stays NotFocused loses its saved selection", saved() == 0);
}

static void bounded_focus()
{
    seed_selection();
    MemoryRig r;
    const TargetSpec t = r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.dispatch(310);
    ok("a parked widget can receive a restore request", calls_are("focus 43204001"));
    r.port.dispatch(2309);
    ok("a restore that has not shown is held for up to 2 s", calls_are(""));
    r.wire.refuse_unfocus = true;
    r.port.dispatch(2310);
    r.port.dispatch(2330);
    r.port.dispatch(10000);
    ok("the focus hold expires and a refused release is retried only once",
       calls_are("unfocus 43204001; unfocus 43204001"));
    r.port.release(t);
    r.port.on_size(kWidget, ContentArea{}, 10010);
    r.size(kWidget, 5, 10020);
    r.size(kWidget, 4, 10030);
    r.port.dispatch(11000);
    ok("a stopping widget never asks for focus again", calls_are("stop 43204001"));
    r.port.on_stop_accepted(kWidget, 11010);
    ok("stopping and accepting the stop preserve the selection", saved() == kWidget);

    MemoryRig stopping;
    const TargetSpec pending = stopping.offer(kWidget);
    stopping.size(kWidget, 4, 10);
    stopping.port.release(pending);
    stopping.port.dispatch(500);
    ok("stopping before the restore delay cancels the pending request", calls_are("stop 43204001"));
}

int main()
{
    basics();
    restop();
    refused();
    two_targets();
    gone();
    char dir[] = "/tmp/dcsm27_port_test.XXXXXX";
    if (!mkdtemp(dir))
        return 1;
    selection_path = std::string(dir) + "/widget-selection";
    cold_restore();
    layout_selections();
    layout_status_before_size();
    layout_reported_by_map();
    layout_after_last_stop();
    newer_selection();
    opted_out_selection_cancels_restore();
    held_focus_yields();
    late_offer_restores_selection();
    cancel_clear();
    static_focus();
    clear_selection();
    clear_requires_show_in_current_layout();
    bounded_focus();
    unlink(selection_path.c_str());
    rmdir(dir);
    std::printf(failures ? "%d FAILED\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
