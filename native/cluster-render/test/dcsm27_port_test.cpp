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
    bool refuse_focus = false;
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
        return enabled ? !refuse_focus : !refuse_unfocus;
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
    Dcsm27Port port;
    SlotManager m{&port, &scenes};
    std::vector<std::string> evidence;
    std::vector<uint64_t> stopped;   /* scenes whose offer is gone */
    int64_t now = 10000;
    explicit Rig(const std::string &path = {}) : port(&wire, path)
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

static void release_while_lingering(const std::string &path, bool hidden)
{
    Rig r(path);
    r.offered(1);
    TargetSpec other;
    other.content = other.scene_id = kWidget + 1;
    other.slot = 43100301;
    r.port.request(other);
    r.port.dispatch(r.now);
    calls.clear();
    r.port.on_layout(kWidget, 4, r.now);
    if (hidden)
        r.port.set_remember(kWidget, true);
    r.port.on_show(kWidget, r.now);
    if (hidden) {
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, r.now);
        r.port.on_hide(kWidget, r.now);
        /* Put the manager back in Shown so it can linger while the port is hidden. */
        r.m.on_shown(0x4d4755000001, r.now);
    }
    r.m.want(1, false, false);
    r.tick();
    ok("the widget is lingering before contentRelease", r.m.status(1).state == TargetState::Lingering);
    r.wire.refuse_stop = true;
    r.port.on_release(kWidget, r.now);
    r.port.dispatch(r.now);
    r.port.dispatch(r.now + 300);
    ok(hidden ? "a hidden release can erase the offer during park without scheduling focus"
              : "a refused stop during contentRelease retires the offer and notifies its scene once",
       calls_are("stop 43204001") && !r.port.holds(0x4d4755000001) &&
           r.stopped == std::vector<uint64_t>{0x4d4755000001} && r.port.wake_in_ms(r.now + 300) == -1);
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

static const uint64_t kHud = 43204012;
static const uint64_t kOtherWidget = 43204002, kPopUp = 43204003;
static std::string selection_path;

struct MemoryRig {
    Wire wire;
    int64_t now = 0;
    Dcsm27Port port;

    explicit MemoryRig(const std::string &path = selection_path) : port(&wire, path)
    {
        port.on_availability(true, 0);
    }

    TargetSpec offer(uint64_t content, bool remember = true, bool static_focus = false)
    {
        TargetSpec t;
        t.content = t.scene_id = content;
        t.slot = content == kCentre ? 43100201 : content == kHud ? 43100202 : 43100301;
        t.static_focus = static_focus;
        port.request(t);
        port.set_remember(content, remember);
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

    void safe_height(uint32_t height, int64_t now)
    {
        ContentArea a;
        a.has_safe = true;
        a.safe.w = 630;
        a.safe.h = height;
        port.on_size(kWidget, a, now);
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
    r.port.dispatch(3400);
    ok("transient NotFocused and the original timeout preserve the shown widget and its selection",
       calls_are("") && saved() == kWidget);
    r.port.on_hide(kWidget, 3500);
    r.port.dispatch(3500);
    ok("hiding the restored widget releases its focus immediately", calls_are("unfocus 43204001"));
    r.size(kWidget, 4, 3510);
    r.port.dispatch(3900);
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

static void layout_switch_before_park()
{
    for (const bool released : {false, true}) {
        seed_selection();
        WidgetMemory(selection_path).remember(5, kWidget);
        MemoryRig r;
        r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.port.on_show(kWidget, 20);
        r.port.on_layout(kWidget, 5, 30);
        if (released) {
            r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 40);
            r.port.on_release(kWidget, 50);
        } else {
            r.port.on_hide(kWidget, 40);
            r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 50);
        }

        const int64_t restore_at = released ? 350 : 340;
        ok("the new layout's restore timer starts when the old widget parks",
           r.port.wake_in_ms(50) == restore_at - 50);
        r.port.dispatch(restore_at);
        ok("the saved widget in the new layout is restored after the old hide or release",
           calls_are("focus 43204001"));
        r.port.dispatch(2050);
        ok("the old hide or release and NotFocused preserve both layouts' selections",
           saved(4) == kWidget && saved(5) == kWidget);
    }
}

static void layout_reported_by_map()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.offer(kCentre, false);
    r.offer(kHud, false);
    r.size(kWidget, 5, 10);
    r.size(kCentre, 4, 20);
    r.port.on_layout(kHud, 4, 30);
    r.port.dispatch(400);
    ok("map and HUD layout reports do not restore a widget", calls_are(""));
    r.port.on_show(kWidget, 410);
    ok("non-widget reports leave the widget layout unchanged", saved(5) == kWidget);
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

static void layout_after_last_widget_stops_with_map()
{
    seed_selection();
    WidgetMemory(selection_path).remember(5, kWidget);
    MemoryRig r;
    const TargetSpec map = r.offer(kCentre, false);
    r.port.on_show(kCentre, 5);
    const TargetSpec widget = r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.release(widget);
    r.port.on_stop_accepted(kWidget, 20);

    r.now = 30;
    r.offer(kWidget);
    r.size(kCentre, 5, 40);
    r.port.dispatch(350);
    ok("a reoffered widget waits for a fresh widget layout while the map remains offered",
       r.port.holds(map.scene_id) && calls_are(""));
    r.size(kWidget, 5, 360);
    r.port.dispatch(660);
    ok("the fresh widget layout restores its saved selection", calls_are("focus 43204001"));

    r.port.release(widget);
    r.port.on_stop_accepted(kWidget, 670);
    r.now = 680;
    r.offer(kOtherWidget);
    r.port.on_show(kOtherWidget, 690);
    ok("a show before the fresh widget layout leaves the previous layout's selection intact",
       saved(5) == kWidget);
    r.size(kOtherWidget, 6, 700);
    ok("the new widget's selection is saved in the fresh layout",
       saved(4) == kWidget && saved(5) == kWidget && saved(6) == kOtherWidget);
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
    next.port.stop_remembering(510);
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
    ok("showing an opted-out widget cancels the restore and forgets the layout's pick",
       calls_are("") && saved() == 0);
    MemoryRig next;
    next.offer(kWidget);
    next.size(kWidget, 4, 20);
    next.port.dispatch(500);
    ok("the forgotten widget is not restored on the next start", calls_are(""));
}

static void opted_out_selection_before_first_layout()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.offer(kOtherWidget, false);
    r.port.on_show(kOtherWidget, 10);
    ok("an opted-out show waits for the widget layout before clearing its selection", saved() == kWidget);
    r.size(kOtherWidget, 4, 20);
    r.port.dispatch(320);
    ok("the first layout clears its saved selection and leaves focus with the opted-out widget",
       saved() == 0 && calls_are(""));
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
    r.offer(kOtherWidget, false);
    r.size(kOtherWidget, 4, 10);
    r.now = 100;
    r.offer(kWidget);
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
    blocked.size(kWidget, 4, 510);
    blocked.port.on_show(kPopUp, 520);
    blocked.port.release(popup);
    blocked.port.on_stop_accepted(popup.content, 700);
    blocked.port.dispatch(800);
    ok("a late offer waits for the pop-up's stop and the restore delay", calls_are("stop 43204003"));
    blocked.port.dispatch(1000);
    ok("a restore blocked by a pop-up runs once it has stopped", calls_are("focus 43204001"));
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
    r.port.dispatch(340);
    ok("hide and release preserve the selection and request focus", saved() == kWidget && calls_are("focus 43204001"));
    r.port.on_show(kWidget, 2210);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2220);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::Unknown, 2230);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2240);
    r.port.on_release(kWidget, 2300);
    r.port.dispatch(2300);
    ok("a direct release drops the restored widget's focus request", calls_are("unfocus 43204001"));
    ok("renewed NotFocused while shown qualifies a direct release for clearing", r.port.wake_in_ms(2300) == 2000);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::Unknown, 2310);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2320);
    r.port.dispatch(4500);
    ok("Unknown cancels the clear and renewed NotFocused while parked cannot rearm it",
       saved() == kWidget && r.port.wake_in_ms(4500) == -1);
    r.port.on_show(kWidget, 4520);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 4525);
    r.port.on_release(kWidget, 4530);
    r.port.on_show(kWidget, 4540);
    r.port.dispatch(6600);
    ok("showing again cancels a pending clear", saved() == kWidget);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 6605);
    r.port.on_release(kWidget, 6610);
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

static void layer_hide_during_deselect()
{
    for (bool hide_layer : {true, false}) {
        seed_selection();
        Rig r(selection_path);
        r.m.want(1, true, false, true, true, false, true);
        r.tick();
        ContentArea area;
        area.has_layout = true;
        area.layout = 4;
        r.port.on_size(kWidget, area, r.now);
        r.port.on_show(kWidget, r.now);
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, r.now += 10);
        r.port.on_release(kWidget, r.now += 1200);
        r.port.dispatch(r.now + 5);
        if (hide_layer)
            r.m.want(1, true, false, true, true, false, false);   /* fade still wants the offer */
        r.port.dispatch(r.now + 1999);
        ok("the debounce leaves layout 4 saved before its deadline", saved(4) == kWidget);
        r.port.dispatch(r.now + 3005);
        ok(hide_layer ? "layer hidden 5 ms after a deselection release preserves layout 4"
                      : "layer still active after a deselection release clears layout 4",
           saved(4) == (hide_layer ? kWidget : 0));
        calls.clear();
    }

    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.dispatch(310);
    r.port.on_show(kWidget, 320);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 325);
    r.port.on_release(kWidget, 330);
    r.port.dispatch(330);
    r.port.dispatch(335);
    r.port.set_remember(kWidget, false);
    r.port.dispatch(3335);
    ok("opt-out 5 ms after a deselection release preserves the selection and cancels focus work",
       calls_are("focus 43204001; unfocus 43204001") && saved() == kWidget && r.port.wake_in_ms(3335) == -1);
}

static void temporary_hide_returns()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.on_show(kWidget, 20);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 100);
    r.port.on_hide(kWidget, 120);
    r.port.dispatch(2120);
    ok("a temporary hide has no clear timer or focus request",
       saved() == kWidget && calls_are("") && r.port.wake_in_ms(2120) == -1);
    r.port.dispatch(8119);
    ok("the selection survives a hide that lasts almost 8 s", saved() == kWidget && calls_are(""));
    r.port.on_show(kWidget, 8119);
    r.port.dispatch(38120);
    ok("showing again keeps the original selection without requesting focus",
       saved() == kWidget && calls_are(""));
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 38200);
    r.port.on_release(kWidget, 39400);
    r.port.dispatch(41399);
    ok("a direct release after a temporary hide keeps the selection during the 2 s debounce", saved() == kWidget);
    r.port.dispatch(41400);
    ok("a direct release after a temporary hide clears the selection after 2 s", saved() == 0 && calls_are(""));
}

static void hide_then_release_at_shutdown()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.on_show(kWidget, 20);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 100);
    r.port.on_hide(kWidget, 120);
    r.port.dispatch(8120);
    r.port.on_release(kWidget, 8120);
    r.port.dispatch(8420);
    r.port.dispatch(11420);
    r.port.dispatch(22120);
    ok("the selection is still saved 14 s after a release that followed a hide",
       saved() == kWidget && calls_are("focus 43204001; unfocus 43204001"));
    r.port.set_remember(kWidget, false);
    r.port.dispatch(52120);
    ok("opting out at shutdown preserves the selection without a clear timer",
       saved() == kWidget && calls_are("") && r.port.wake_in_ms(52120) == -1);
}

static void hide_then_release_without_shutdown()
{
    for (const bool release_first : {false, true}) {
        seed_selection();
        MemoryRig r;
        r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.port.on_show(kWidget, 20);
        if (!release_first)
            r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 100);
        r.port.on_hide(kWidget, 120);
        r.port.dispatch(8120);
        ok("the selection is saved just before formal release", saved() == kWidget && calls_are(""));
        r.port.on_release(kWidget, 8120);
        if (release_first)
            r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 8130);
        ok("either order of hidden release and NotFocused schedules the same restore", r.port.wake_in_ms(8130) == 290);
        r.port.dispatch(8420);
        r.port.dispatch(11420);
        ok("a hidden release makes one bounded focus request", calls_are("focus 43204001; unfocus 43204001"));
        for (const int64_t at : {28131, 68131}) {
            r.port.dispatch(at);
            ok("a hidden release preserves the selection and leaves focus with the cluster",
               saved() == kWidget && calls_are("") && r.port.wake_in_ms(at) == -1);
        }
        r.port.on_show(kWidget, 68200);
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 68300);
        r.port.on_release(kWidget, 69500);
        r.port.dispatch(71499);
        ok("the next direct release starts a 2 s clear timer",
           saved() == kWidget && r.port.wake_in_ms(71499) == 1);
        r.port.dispatch(71500);
        ok("the next direct release clears the selection without requesting focus", saved() == 0 && calls_are(""));
    }
}

static void hidden_release_after_focus_change()
{
    for (const auto status : {WidgetFocusStatus::Unknown, WidgetFocusStatus::Focused}) {
        seed_selection();
        MemoryRig r;
        r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.port.on_show(kWidget, 20);
        r.port.on_hide(kWidget, 30);
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 100);
        r.port.on_focus_status(kWidget, status, 200);
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 300);
        ok("focus changes while hidden leave the selection without a timer", r.port.wake_in_ms(300) == -1);
        r.port.on_release(kWidget, 8030);
        r.port.on_focus_status(kWidget, status, 8100);
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 8200);
        ok("renewed NotFocused after a hidden release leaves the restore deadline unchanged",
           r.port.wake_in_ms(8200) == 130);
        r.port.dispatch(8330);
        r.port.dispatch(11330);
        r.port.dispatch(69000);
        ok("focus changes across a hidden release preserve the selection after one request",
           saved() == kWidget && calls_are("focus 43204001; unfocus 43204001"));
    }
}

static void static_popup_during_hide()
{
    for (const bool released : {false, true}) {
        seed_selection();
        MemoryRig r;
        r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.port.on_show(kWidget, 20);
        r.port.on_hide(kWidget, 30);
        if (released)
            r.port.on_release(kWidget, 40);
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 45);
        r.now = 50;
        const TargetSpec popup = r.offer(kPopUp, false, true);
        r.port.on_show(kPopUp, 60);
        r.port.release(popup);
        r.port.on_stop_accepted(kPopUp, 70);
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 100);
        r.port.dispatch(2100);
        ok(released ? "a static pop-up keeps a hidden release protected"
                    : "a static pop-up leaves a hidden widget waiting for release",
           saved() == kWidget && r.port.wake_in_ms(2100) == -1 && calls_are("stop 43204003"));
        r.port.dispatch(62000);
        ok("the selection survives the pop-up without requesting focus", saved() == kWidget && calls_are(""));
    }
}

static void hide_before_first_layout()
{
    for (const bool release_first : {false, true}) {
        unlink(selection_path.c_str());
        MemoryRig r;
        r.offer(kWidget);
        r.port.on_show(kWidget, 10);
        r.port.on_hide(kWidget, 20);
        if (release_first)
            r.port.on_release(kWidget, 8020);
        const int64_t layout_at = release_first ? 8030 : 30;
        r.size(kWidget, 4, layout_at);
        r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, layout_at + 10);
        r.port.dispatch(layout_at + 300);
        ok("first layout remembers a widget covered by the system without requesting focus",
           saved() == kWidget && calls_are("") && r.port.wake_in_ms(layout_at + 300) == -1);
        if (!release_first) {
            r.port.on_release(kWidget, 8020);
            r.port.dispatch(8320);
        }
        r.port.dispatch(11320);
        ok("only a release with a known layout restores the covered widget",
           calls_are(release_first ? "" : "focus 43204001; unfocus 43204001"));
        r.port.dispatch(69000);
        ok("a hidden release around the first layout preserves the selection without a clear timer",
           saved() == kWidget && calls_are("") && r.port.wake_in_ms(69000) == -1);
    }
}

static void shown_not_focused_then_release_clears_selection()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.dispatch(310);
    r.port.on_show(kWidget, 320);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 400);
    r.port.on_release(kWidget, 1300);
    r.port.dispatch(1300);
    ok("manual switch-away releases focus and arms only the clear timer",
       calls_are("focus 43204001; unfocus 43204001") && r.port.wake_in_ms(1300) == 2000);
    r.port.dispatch(1600);
    r.port.dispatch(3299);
    ok("a direct release after NotFocused while shown keeps the selection until the 2 s deadline",
       saved() == kWidget && r.port.wake_in_ms(3299) == 1 && calls_are(""));
    r.port.dispatch(3300);
    ok("a direct release clears the selection at the 2 s deadline", saved() == 0 && calls_are(""));
}

static void shutdown_release_then_not_focused_keeps_selection()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.safe_height(426, 15);
    r.port.on_show(kWidget, 20);
    r.port.on_release(kWidget, 100);
    r.safe_height(570, 105);
    ok("safe expansion after a direct release does not arm a restore", r.port.wake_in_ms(105) == -1);
    // The layer stays opted in while KOMBI parks the widget at shutdown.
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 114);
    ok("NotFocused 14 ms after shutdown release does not start a clear timer", r.port.wake_in_ms(114) == -1);
    r.port.dispatch(2114);
    r.port.dispatch(30000);
    ok("shutdown release preserves the selection with the layer still opted in",
       saved() == kWidget && r.port.wake_in_ms(30000) == -1 && calls_are(""));
}

static void static_focus()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 20);
    const TargetSpec popup = r.offer(kPopUp, false, true);
    r.safe_height(426, 30);
    r.safe_height(570, 40);
    r.port.dispatch(400);
    ok("an offered pop-up cancels a pending widget restore", calls_are(""));
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 410);
    r.port.dispatch(2200);
    r.port.on_show(kPopUp, 2210);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2220);
    r.port.release(popup);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2230);
    r.port.on_stop_accepted(popup.content, 2240);
    r.port.dispatch(2539);
    ok("NotFocused while the pop-up is stopping preserves the selection after its stop is accepted",
       saved() == kWidget && calls_are("stop 43204003"));
    r.port.dispatch(2540);
    ok("an unseen widget starts a fresh restore after the pop-up stops", calls_are("focus 43204001"));
    r.port.on_show(kWidget, 2550);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 4310);
    r.port.stop_remembering(4320);
    r.port.dispatch(6500);
    ok("shutdown releases the restored widget and preserves its selection",
       saved() == kWidget && calls_are("unfocus 43204001"));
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
    r.port.on_release(kWidget, 2200);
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
    r.port.on_release(kWidget, 50);
    r.port.dispatch(2050);
    ok("initial NotFocused in a new layout preserves the saved selection", saved() == kWidget);

    r.port.on_show(kWidget, 2100);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 2110);
    r.port.on_release(kWidget, 3310);
    r.port.dispatch(5309);
    ok("after show, a parked widget keeps its selection during the debounce", saved() == kWidget);
    r.port.dispatch(5310);
    ok("after show, a parked widget that stays NotFocused loses its saved selection", saved() == 0);
}

static void layout_during_popup()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    const TargetSpec popup = r.offer(kPopUp, false, true);
    r.size(kWidget, 4, 10);
    r.port.on_show(kPopUp, 20);
    r.port.dispatch(500);
    ok("the first widget layout cannot restore through a static-focus pop-up", calls_are(""));
    r.port.release(popup);
    r.port.on_stop_accepted(kPopUp, 550);
    r.port.dispatch(850);
    ok("the first layout still restores after the pop-up ends", calls_are("stop 43204003; focus 43204001"));
}

static void layout_before_hide()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.port.on_show(kWidget, 10);
    r.size(kWidget, 4, 20);
    r.port.dispatch(400);
    ok("the first layout does not request focus while the widget is shown", calls_are(""));
    r.port.on_hide(kWidget, 450);
    r.port.dispatch(8450);
    ok("hide after the first layout report preserves the selection without requesting focus",
       saved() == kWidget && calls_are(""));

    MemoryRig clear;
    clear.offer(kWidget);
    clear.port.on_show(kWidget, 10);
    clear.size(kWidget, 4, 20);
    clear.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 30);
    clear.port.on_release(kWidget, 40);
    clear.port.dispatch(400);
    clear.port.dispatch(2040);
    ok("a widget already shown at the first layout can be deselected", saved() == 0 && calls_are(""));
}

static void pre_layout_selection_lifetime()
{
    enum Event { Release, Stop, StopAccepted, OptOut, OtherShow, OtherOptedOut, Disconnect };
    for (Event event : {Release, Stop, StopAccepted, OptOut, OtherShow, OtherOptedOut, Disconnect}) {
        unlink(selection_path.c_str());
        MemoryRig r;
        TargetSpec widget = r.offer(kWidget);
        r.offer(kOtherWidget, event != OtherOptedOut);
        r.port.on_show(kWidget, 10);
        switch (event) {
        case Release: r.port.on_release(kWidget, 20); break;
        case Stop: r.port.release(widget); break;
        case StopAccepted: r.port.on_stop_accepted(kWidget, 20); break;
        case OptOut: r.port.set_remember(kWidget, false); break;
        case OtherShow:
        case OtherOptedOut: r.port.on_show(kOtherWidget, 20); break;
        case Disconnect:
            r.port.on_availability(false, 20);
            r.port.on_availability(true, 30);
            r.offer(kOtherWidget);
            break;
        }
        r.size(kOtherWidget, 4, 40);
        const char *names[] = {"cluster release", "stopping offer", "accepted stop", "opt-out",
                               "another widget", "another opted-out widget", "disconnect"};
        ok((std::string("selection before first layout expires on ") + names[event]).c_str(),
           saved() == (event == OtherShow ? kOtherWidget : 0));
    }
}

static void live_remember()
{
    unlink(selection_path.c_str());
    MemoryRig r;
    r.offer(kWidget, false);
    r.size(kWidget, 4, 10);
    r.port.on_show(kWidget, 20);
    r.port.set_remember(kWidget, true);
    ok("opting in while shown saves the widget", saved() == kWidget);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 30);
    r.port.on_release(kWidget, 40);
    r.port.set_remember(kWidget, false);
    r.port.dispatch(3000);
    ok("opting out cancels a pending clear", saved() == kWidget && calls_are(""));

    r.port.set_remember(kWidget, true);
    r.port.dispatch(3100);
    r.port.set_remember(kWidget, false);
    r.port.dispatch(4000);
    ok("opting out cancels a pending restore", calls_are(""));
    r.port.set_remember(kWidget, true);
    r.port.dispatch(5000);
    r.port.dispatch(5299);
    ok("a parked opt-in waits 300 ms from its next dispatch", calls_are(""));
    r.port.dispatch(5300);
    r.port.on_show(kWidget, 5310);
    ok("a parked opt-in restores without a new offer", calls_are("focus 43204001"));
    r.port.set_remember(kWidget, false);
    r.port.dispatch(5320);
    ok("opting out while shown releases held focus", calls_are("unfocus 43204001"));
}

static void opt_in_during_layout_change()
{
    seed_selection();
    WidgetMemory(selection_path).remember(5, kOtherWidget);
    MemoryRig r;
    r.offer(kWidget, false);
    r.offer(kOtherWidget);
    r.size(kWidget, 4, 10);
    r.port.on_show(kWidget, 20);
    r.size(kOtherWidget, 5, 30);
    r.port.set_remember(kWidget, true);
    r.port.on_release(kWidget, 40);
    r.port.dispatch(330);
    ok("opting in before the old widget parks preserves and restores the new layout's selection",
       saved(5) == kOtherWidget && calls_are("focus 43204002"));
}

static void opt_in_before_saved_widget_parks()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget, false);
    r.size(kWidget, 5, 10);
    r.port.on_show(kWidget, 20);
    r.size(kWidget, 4, 30);
    r.port.set_remember(kWidget, true);
    r.port.dispatch(400);
    ok("the saved widget cannot request focus while still shown in the old layout", calls_are(""));
    r.port.on_release(kWidget, 410);
    r.port.dispatch(709);
    ok("opting in starts the new layout's delay when the saved widget parks", calls_are(""));
    r.port.dispatch(710);
    ok("the newly opted-in widget restores after parking", calls_are("focus 43204001"));
}

static void first_layout_consumes_restore()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.port.on_show(kWidget, 10);
    r.size(kWidget, 4, 20);
    r.port.on_release(kWidget, 30);
    r.port.dispatch(330);
    ok("direct release after the first layout does not restore a widget that already showed",
       calls_are("") && r.port.wake_in_ms(330) == -1);
}

static void restore_waits_for_release()
{
    seed_selection();
    WidgetMemory(selection_path).remember(5, kOtherWidget);
    MemoryRig r;
    r.offer(kWidget);
    r.offer(kOtherWidget);
    r.size(kWidget, 4, 10);
    r.port.dispatch(310);
    r.port.on_show(kWidget, 320);
    r.wire.refuse_unfocus = true;
    r.size(kOtherWidget, 5, 400);
    r.port.dispatch(400);
    r.port.dispatch(700);
    ok("a due restore waits for release of the previous request",
       calls_are("focus 43204001; unfocus 43204001; unfocus 43204001"));
    r.wire.refuse_unfocus = false;
    r.port.dispatch(719);
    r.port.dispatch(720);
    ok("the due restore runs as soon as release succeeds", calls_are("unfocus 43204001; focus 43204002"));
}

static void bounded_focus()
{
    seed_selection();
    MemoryRig r;
    const TargetSpec t = r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.port.dispatch(310);
    ok("a parked widget can receive a restore request", calls_are("focus 43204001"));
    r.port.dispatch(3309);
    ok("a restore that has not shown is held for up to 3 s", calls_are(""));
    r.wire.refuse_unfocus = true;
    r.port.dispatch(3310);
    r.port.dispatch(3329);
    ok("a failed release waits 20 ms", calls_are("unfocus 43204001"));
    r.port.dispatch(3330);
    r.port.dispatch(3350);
    ok("a refused release keeps retrying while offered", calls_are("unfocus 43204001; unfocus 43204001"));
    r.wire.refuse_unfocus = false;
    r.port.dispatch(3370);
    r.port.dispatch(5369);
    ok("release retries stop on success and start the restore cooldown", calls_are("unfocus 43204001"));
    r.port.dispatch(5370);
    ok("the restore retries once the release cooldown ends", calls_are("focus 43204001"));
    r.port.dispatch(8370);
    ok("a retry also releases after 3 s without show", calls_are("unfocus 43204001"));
    r.port.release(t);
    r.port.on_size(kWidget, ContentArea{}, 10010);
    r.size(kWidget, 5, 10020);
    r.size(kWidget, 4, 10030);
    r.port.dispatch(11000);
    ok("a stopping widget never asks for focus again", calls_are("stop 43204001"));
    r.port.on_stop_accepted(kWidget, 11010);
    ok("stopping and accepting the stop preserve the selection", saved() == kWidget);

    MemoryRig draining;
    const TargetSpec held = draining.offer(kWidget);
    draining.size(kWidget, 4, 10);
    draining.port.dispatch(310);
    draining.wire.refuse_unfocus = true;
    draining.port.stop_remembering(320);
    draining.port.dispatch(340);
    ok("shutdown keeps retrying a failed focus release while still offered",
       calls_are("focus 43204001; unfocus 43204001; unfocus 43204001"));
    draining.port.release(held);
    draining.port.dispatch(400);
    draining.port.on_stop_accepted(kWidget, 420);
    draining.port.dispatch(500);
    ok("the stop ends retries even if the final disable failed", calls_are("unfocus 43204001; stop 43204001"));

    MemoryRig stopping;
    const TargetSpec pending = stopping.offer(kWidget);
    stopping.size(kWidget, 4, 10);
    stopping.port.release(pending);
    stopping.port.dispatch(500);
    ok("stopping before the restore delay cancels the pending request", calls_are("stop 43204001"));
}

static void show_after_refused_timeout_release()
{
    enum class Cancel { None, Layout, PopUp, OptOut };
    for (Cancel cancel : {Cancel::None, Cancel::Layout, Cancel::PopUp, Cancel::OptOut}) {
        seed_selection();
        if (cancel == Cancel::Layout)
            WidgetMemory(selection_path).remember(5, kWidget);
        MemoryRig r;
        r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.port.dispatch(310);
        r.wire.refuse_unfocus = true;
        r.port.dispatch(3310);
        ok("the focus timeout attempts release and schedules a retry on refusal",
           calls_are("focus 43204001; unfocus 43204001") && r.port.wake_in_ms(3310) == 20);

        switch (cancel) {
        case Cancel::None: break;
        case Cancel::Layout: r.size(kWidget, 5, 3315); break;
        case Cancel::PopUp: r.offer(kPopUp, false, true); break;
        case Cancel::OptOut: r.port.set_remember(kWidget, false); break;
        }
        r.port.on_show(kWidget, 3316);
        r.wire.refuse_unfocus = false;
        r.port.dispatch(3330);
        r.port.dispatch(6000);
        if (cancel == Cancel::None)
            ok("show after a refused timeout release keeps focus and cancels the retry",
               calls_are("") && r.port.wake_in_ms(6000) == -1);
        else
            ok("show after an explicit cancellation lets the focus release retry finish",
               calls_are("unfocus 43204001"));
    }
}

static void delayed_wake_restore()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    ok("the first restore timer wakes the loop at 300 ms", r.port.wake_in_ms(309) == 1);
    r.port.dispatch(310);
    ok("the first focus request times out at 3 s",
       calls_are("focus 43204001") && r.port.wake_in_ms(3309) == 1);
    r.port.dispatch(3310);
    r.port.dispatch(5309);
    ok("timeout releases focus and waits 2 s before the next request",
       calls_are("unfocus 43204001") && r.port.wake_in_ms(5309) == 1);
    r.port.dispatch(5310);
    r.port.dispatch(8310);
    r.port.dispatch(10310);
    ok("the third attempt is still available at the end of a 10 s startup popup",
       calls_are("focus 43204001; unfocus 43204001; focus 43204001"));
    r.port.on_show(kWidget, 10320);
    r.port.dispatch(30010);
    ok("show ends the restore timers and keeps focus held",
       calls_are("") && r.port.wake_in_ms(30010) == -1 && saved() == kWidget);
}

static void restore_window_expires()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    for (int now = 310; now < 20010; now += 5000) {
        r.port.dispatch(now);
        ok("a restore request starts within the window", calls_are("focus 43204001"));
        r.port.dispatch(now + 3000);
        ok("each request releases after 3 s", calls_are("unfocus 43204001"));
    }
    r.port.dispatch(20310);
    r.port.dispatch(30310);
    ok("an expired restore keeps the saved layout and has no pending timer",
       calls_are("") && saved() == kWidget && r.port.wake_in_ms(30310) == -1);
}

static void release_before_first_show()
{
    for (const int64_t release_at : {320, 18010}) {
        seed_selection();
        MemoryRig r;
        r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.port.dispatch(release_at - 10);
        ok("a saved widget requests focus before its first show", calls_are("focus 43204001"));
        r.port.on_release(kWidget, release_at);
        r.port.dispatch(release_at);
        ok("release before first show drops the held focus request", calls_are("unfocus 43204001"));
        r.port.dispatch(release_at + 1999);
        ok("release before first show respects the 2 s cooldown", calls_are(""));
        r.port.dispatch(release_at + 2000);
        if (release_at == 320)
            ok("release before first show retries within the restore window", calls_are("focus 43204001"));
        else
            ok("the cooldown cannot schedule a retry at the end of the restore window",
               calls_are("") && r.port.wake_in_ms(release_at + 2000) == -1);
    }
}

static void safe_area_restore()
{
    for (const bool show : {true, false}) {
        seed_selection();
        MemoryRig r;
        r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.safe_height(426, 20);
        for (int now = 310; now < 20010; now += 5000) {
            r.port.dispatch(now);
            r.port.dispatch(now + 3000);
        }
        calls.clear();
        r.port.dispatch(25000);
        ok("the normal restore window is already over", calls_are(""));
        r.safe_height(570, 25010);
        r.port.dispatch(25309);
        ok("safe-area expansion waits 300 ms", calls_are("") && r.port.wake_in_ms(25309) == 1);
        r.port.dispatch(25310);
        ok("safe-area expansion requests focus after the window", calls_are("focus 43204001"));
        if (show) {
            r.safe_height(426, 25311);
            r.safe_height(570, 25320);
            r.port.on_show(kWidget, 25320);
            r.port.dispatch(30000);
            ok("show in the same dispatch as an expansion keeps the focus request and selection",
               calls_are("") && saved() == kWidget);
        } else {
            for (int now : {25400, 25800, 26200}) {
                r.safe_height(426, now - 10);
                r.safe_height(570, now);
                r.port.dispatch(now);
                r.port.dispatch(now + 300);
                ok("only the first three expansions can restart focus",
                   calls_are(now == 26200 ? "" : "unfocus 43204001; focus 43204001"));
            }
            r.port.dispatch(29099);
            ok("the final focus request is held until its deadline", calls_are(""));
            r.port.dispatch(29100);
            r.port.dispatch(32000);
            ok("the final expansion attempt releases after 3 s without retrying",
               calls_are("unfocus 43204001") && saved() == kWidget);
        }
    }
}

static void unseen_restore_requires_same_layout_safe_area()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    ContentArea safe;
    safe.has_layout = safe.has_safe = true;
    safe.layout = 5;
    safe.safe.w = 612;
    safe.safe.h = 527;
    r.port.on_size(kWidget, safe, 10);
    r.port.on_layout(kWidget, 4, 20);
    r.port.dispatch(320);
    ok("the new layout requests focus for its saved widget", calls_are("focus 43204001"));

    safe.layout = 4;
    safe.safe.w = 630;
    safe.safe.h = 570;
    r.port.on_size(kWidget, safe, 330);
    r.port.dispatch(330);
    r.port.dispatch(630);
    ok("the first safe-area sample in the new layout keeps the unseen widget's focus request",
       calls_are("") && r.port.wake_in_ms(630) == 2690);
}

static const int64_t kOverlayReleaseAt = 9100;
static const int64_t kOverlayRestoreAt = kOverlayReleaseAt + 300;

static void release_widget_under_system_overlay(MemoryRig &r, bool strip = false)
{
    r.offer(kWidget);
    r.port.on_layout(kWidget, 4, 10);
    if (strip)
        r.safe_height(570, 10);
    r.port.dispatch(310);
    r.port.on_show(kWidget, 320);
    ok("the remembered widget is shown with focus before ignition", calls_are("focus 43204001"));

    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 1000);
    r.port.on_hide(kWidget, 1000);
    r.port.dispatch(1000);
    ok("the widget yields focus as soon as the system hides it", calls_are("unfocus 43204001") &&
                                                               r.port.wake_in_ms(1000) == -1);
    if (strip)
        r.safe_height(426, 1001);
    r.port.on_release(kWidget, kOverlayReleaseAt);
    r.port.dispatch(kOverlayReleaseAt);
    ok("release after 8.1 s preserves the selection and schedules recall in 300 ms",
       calls_are("") && saved() == kWidget && r.port.wake_in_ms(kOverlayReleaseAt) == 300);
}

static void restore_after_system_overlay()
{
    enum class Result { Shown, TimedOut, ShownAfterRefusedUnfocus };
    for (Result result : {Result::Shown, Result::TimedOut, Result::ShownAfterRefusedUnfocus}) {
        seed_selection();
        MemoryRig r;
        release_widget_under_system_overlay(r);
        r.port.dispatch(kOverlayRestoreAt - 1);
        ok("a hidden release without a size report waits 300 ms",
           calls_are("") && r.port.wake_in_ms(kOverlayRestoreAt - 1) == 1);
        r.port.dispatch(kOverlayRestoreAt);
        ok("a hidden release requests focus without a safe-area change", calls_are("focus 43204001"));

        const int64_t timeout_at = kOverlayRestoreAt + 3000;
        if (result == Result::Shown) {
            r.port.on_show(kWidget, kOverlayRestoreAt + 10);
        } else {
            r.port.dispatch(timeout_at - 1);
            ok("the single restore has a 3 s hold", calls_are("") && r.port.wake_in_ms(timeout_at - 1) == 1);
            r.wire.refuse_unfocus = result == Result::ShownAfterRefusedUnfocus;
            r.port.dispatch(timeout_at);
            ok("the single restore releases its request at 3 s", calls_are("unfocus 43204001"));
            if (result == Result::ShownAfterRefusedUnfocus) {
                r.port.on_show(kWidget, timeout_at + 10);
                r.wire.refuse_unfocus = false;
            } else {
                r.port.dispatch(timeout_at + 2000);
                ok("the normal retry deadline sends no second request",
                   calls_are("") && r.port.wake_in_ms(timeout_at + 2000) == -1);
            }
        }
        r.port.dispatch(40000);
        ok("the single restore leaves no timer and preserves the saved selection",
           calls_are("") && r.port.wake_in_ms(40000) == -1 && saved() == kWidget);
        if (result != Result::TimedOut) {
            r.port.on_hide(kWidget, 40010);
            r.port.dispatch(40010);
            ok("a restored widget keeps its request until the next hide", calls_are("unfocus 43204001"));
        }
    }
}

static void overlay_restore_waits_for_unfocus()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.port.on_layout(kWidget, 4, 10);
    r.port.dispatch(310);
    r.port.on_show(kWidget, 320);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 1000);
    r.port.on_hide(kWidget, 1000);
    r.port.on_release(kWidget, 1001);
    ok("hide and release in one dispatch still wake immediately to yield focus", r.port.wake_in_ms(1001) == 0);
    r.wire.refuse_unfocus = true;
    r.port.dispatch(1001);
    r.port.dispatch(1301);
    ok("the due overlay request waits while the old request is being released",
       calls_are("focus 43204001; unfocus 43204001; unfocus 43204001") && r.port.wake_in_ms(1301) == 20);
    r.wire.refuse_unfocus = false;
    r.port.dispatch(1321);
    ok("the overdue request runs as soon as the old request clears",
       calls_are("unfocus 43204001; focus 43204001") && r.port.wake_in_ms(1321) == 3000);
}

static void overlay_safe_expansion_fallback(bool refused)
{
    seed_selection();
    MemoryRig r;
    release_widget_under_system_overlay(r, true);
    r.wire.refuse_focus = refused;
    r.port.dispatch(kOverlayRestoreAt);
    r.wire.refuse_focus = false;
    ok("a top strip does not delay the first request", calls_are("focus 43204001"));
    if (refused)
        ok("a refused request leaves no focus timer", r.port.wake_in_ms(kOverlayRestoreAt) == -1);
    const int64_t timeout_at = kOverlayRestoreAt + 3000;
    r.port.dispatch(timeout_at);
    ok("a long overlay exhausts the first request without a retry timer",
       calls_are(refused ? "" : "unfocus 43204001") && r.port.wake_in_ms(timeout_at) == -1);
    r.safe_height(570, 24000);
    r.port.dispatch(24299);
    ok("the later safe expansion waits 300 ms", calls_are("") && r.port.wake_in_ms(24299) == 1);
    r.port.dispatch(24300);
    ok("the expansion starts one fallback request", calls_are("focus 43204001"));
    r.port.dispatch(27300);
    ok("the fallback expires after 3 s", calls_are("unfocus 43204001"));
    r.safe_height(426, 27400);
    r.safe_height(570, 27500);
    r.port.dispatch(27800);
    r.port.dispatch(40000);
    ok("the consumed fallback cannot run again",
       calls_are("") && saved() == kWidget && r.port.wake_in_ms(40000) == -1);
}

static void cancel_system_overlay_restore()
{
    enum class Cancel { OptOut, Layout, PopUp, Hide, Release };
    for (bool holding : {false, true}) {
        for (Cancel cancel : {Cancel::OptOut, Cancel::Layout, Cancel::PopUp, Cancel::Hide, Cancel::Release}) {
            seed_selection();
            MemoryRig r;
            release_widget_under_system_overlay(r);
            const int64_t cancel_at = holding ? kOverlayRestoreAt + 10 : kOverlayReleaseAt + 10;
            r.port.dispatch(cancel_at);
            ok("focus starts only after the overlay restore delay", calls_are(holding ? "focus 43204001" : ""));
            switch (cancel) {
            case Cancel::OptOut: r.port.set_remember(kWidget, false); break;
            case Cancel::Layout: r.size(kWidget, 5, cancel_at); break;
            case Cancel::PopUp: {
                TargetSpec popup;
                popup.content = popup.scene_id = kPopUp;
                popup.slot = 43100301;
                popup.static_focus = true;
                r.port.request(popup);
                ok("a static-focus pop-up is offered", calls_are("offer 43204003 in 43100301"));
                break;
            }
            case Cancel::Hide: r.port.on_hide(kWidget, cancel_at); break;
            case Cancel::Release: r.port.on_release(kWidget, cancel_at); break;
            }
            r.port.dispatch(cancel_at);
            ok("cancellation releases any held request and removes the restore timer",
               calls_are(holding ? "unfocus 43204001" : "") && r.port.wake_in_ms(cancel_at) == -1);
            r.port.dispatch(40000);
            ok("a cancelled overlay restore sends no later focus request", calls_are("") && saved() == kWidget);
        }
    }
}

static void system_overlay_requires_same_layout_safe_area()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.safe_height(426, 20);
    r.size(kWidget, 5, 30);
    r.port.on_show(kWidget, 40);
    r.port.on_hide(kWidget, 100);
    r.port.on_release(kWidget, 8100);
    r.port.dispatch(8400);
    r.port.dispatch(11400);
    ok("the first request runs independently of safe-area samples", calls_are("focus 43204001; unfocus 43204001"));
    r.safe_height(570, 11500);
    r.port.dispatch(11800);
    ok("a safe-area sample from the previous layout cannot trigger the fallback",
       calls_are("") && saved(5) == kWidget && r.port.wake_in_ms(11800) == -1);
}

static void remember_toggle_during_system_overlay()
{
    for (const bool released : {false, true}) {
        seed_selection();
        MemoryRig r;
        r.offer(kWidget);
        r.size(kWidget, 4, 10);
        r.safe_height(426, 10);
        r.port.on_show(kWidget, 20);
        r.port.on_hide(kWidget, 100);
        if (released)
            r.port.on_release(kWidget, 8100);
        r.port.set_remember(kWidget, false);
        r.port.set_remember(kWidget, true);
        r.port.dispatch(8200);
        r.port.dispatch(8500);
        ok(released ? "re-enabling memory does not rearm a cancelled overlay request"
                    : "re-enabling memory while hidden still waits for release",
           calls_are("") && r.port.wake_in_ms(8500) == -1);
        if (!released)
            r.port.on_release(kWidget, 8600);
        r.safe_height(570, 8700);
        r.port.dispatch(8900);
        ok(released ? "safe expansion cannot replace a cancelled first attempt"
                    : "early safe expansion does not postpone the release timer",
           calls_are(released ? "" : "focus 43204001"));
        r.port.dispatch(9000);
        ok("the expansion adds no second request", calls_are(""));
    }
}

static void manual_deselect_during_safe_expand()
{
    seed_selection();
    MemoryRig r;
    r.offer(kWidget);
    r.size(kWidget, 4, 10);
    r.safe_height(570, 10);
    r.port.dispatch(310);
    r.port.on_show(kWidget, 320);
    r.port.on_focus_status(kWidget, WidgetFocusStatus::NotFocused, 325);
    r.safe_height(426, 329);
    r.port.on_release(kWidget, 330);
    r.port.dispatch(330);
    r.safe_height(570, 335);
    r.port.dispatch(335);
    ok("safe expansion after a deselection release leaves the clear timer armed",
       calls_are("focus 43204001; unfocus 43204001") && r.port.wake_in_ms(335) == 1995);
    r.safe_height(426, 350);
    r.safe_height(570, 360);
    r.port.dispatch(360);
    r.port.dispatch(660);
    r.port.dispatch(2329);
    ok("safe expansion cannot restore a deselected widget during the debounce",
       calls_are("") && saved() == kWidget);
    r.port.dispatch(2330);
    r.port.dispatch(30000);
    ok("2 s of NotFocused clears the selection and sends no more focus requests",
       calls_are("") && saved() == 0);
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
    release_while_lingering(selection_path, false);
    release_while_lingering(selection_path, true);
    cold_restore();
    layout_selections();
    layout_status_before_size();
    layout_switch_before_park();
    layout_reported_by_map();
    layout_after_last_stop();
    layout_after_last_widget_stops_with_map();
    newer_selection();
    opted_out_selection_cancels_restore();
    opted_out_selection_before_first_layout();
    held_focus_yields();
    late_offer_restores_selection();
    cancel_clear();
    layer_hide_during_deselect();
    temporary_hide_returns();
    hide_then_release_at_shutdown();
    hide_then_release_without_shutdown();
    hidden_release_after_focus_change();
    static_popup_during_hide();
    hide_before_first_layout();
    shown_not_focused_then_release_clears_selection();
    shutdown_release_then_not_focused_keeps_selection();
    static_focus();
    clear_selection();
    clear_requires_show_in_current_layout();
    layout_during_popup();
    layout_before_hide();
    pre_layout_selection_lifetime();
    live_remember();
    opt_in_during_layout_change();
    opt_in_before_saved_widget_parks();
    first_layout_consumes_restore();
    restore_waits_for_release();
    bounded_focus();
    show_after_refused_timeout_release();
    delayed_wake_restore();
    restore_window_expires();
    release_before_first_show();
    safe_area_restore();
    unseen_restore_requires_same_layout_safe_area();
    restore_after_system_overlay();
    overlay_restore_waits_for_unfocus();
    overlay_safe_expansion_fallback(false);
    overlay_safe_expansion_fallback(true);
    cancel_system_overlay_restore();
    system_overlay_requires_same_layout_safe_area();
    remember_toggle_during_system_overlay();
    manual_deselect_during_safe_expand();
    unlink(selection_path.c_str());
    rmdir(dir);
    std::printf(failures ? "%d FAILED\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
