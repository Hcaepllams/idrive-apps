// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* Host test of the map feed (map_feed.h) against the shared cluster renderer
 * (cluster-render, the CR tree) on fake display backends, over its socket:
 * - the map is a contending content layer on the map target, covering the
 *   1088x480 slot; before a frame the app sees idle, with the first frames
 *   the slot is asked for (starting) and the map shown with the frames as
 *   they were decoded;
 * - the stock map taking the slot shows as starting with that reason; the
 *   contending map asks again, parks behind it, takes it over and is shown,
 *   the stock map parked behind it;
 * - frames stopping: idle after stall_ms, the slot released;
 * - the renderer restarting: starting while it is gone, an error once it
 *   stays gone 15 s, then the map again with the next frames;
 * - a lowered shared upload cap shows on the status line, with its reason in
 *   the status, and leaves the line once it is back at the ceiling;
 * - frames offered faster than they can be written are newest-wins;
 * - the stream not live: the layer hidden, idle, the slot released and the
 *   stock map back; live again: shown with the frames; frozen: hidden, the
 *   status says so; no longer frozen: shown again;
 * - before the stream is live the layer is made hidden;
 * - the stream's pictures through the change sampler and freeze watch, as
 *   the service runs them: a stream blank from its start (the car's burst,
 *   then a pause) never asks for the slot, the stock map stays and the app
 *   is told it waits for the phone's map; the first non-blank frame, with no frame
 *   after it, takes the slot over and shows that frame; blank spells
 *   shorter than blank_ms between pictures keep the map up without asking
 *   for the slot again; a picture blank for blank_ms gives the slot back to
 *   the stock map, and the next picture takes it again; a stream blank at
 *   full rate from its start is frozen, the stock map showing; live
 *   through a recent frame (no connection to read), a static map's frame
 *   every 10 s takes the slot over each time it makes the stream live;
 *   a frame of the ended stream decoded after it ended, seconds before the
 *   next stream is live, does not take the slot for it, while one decoded
 *   just before it is live does; the stream ending is logged once, whatever
 *   frames still come;
 * - the status is logged when its state, reason or target changes, not for
 *   the frame rate, the page or the upload cap;
 * - BMW's turn box (the layer's guide_hold): hidden by default, the hold of
 *   its slot following the map; the switch off releases it and the box
 *   shows, the map still showing; on again, held; off from the start,
 *   never held; the status never says the hold is disabled;
 * - only what the renderer needs goes: a picture repeated (as the producer
 *   hands over a picture the same as the last) keeps a static map showing
 *   past stall_ms; nothing reaches the renderer while the layer is hidden,
 *   and shown again it draws the newest picture first; after the renderer
 *   restarts, and on another target, repeats alone bring the picture;
 * - MapFeeds: the HUD off, on beside the cluster (scaled, at most hud_fps),
 *   beside the cluster's map on panel, its size and place, kept shown over
 *   BMW's pop-ups or giving way to them, alone, neither; a still map's repeats keep
 *   both layers, or the HUD alone, shown past stall_ms with no frame whole
 *   and none scaled, and moving again the HUD scales at most hud_fps while
 *   the cluster keeps its rate; a feed made beside the other starts from its
 *   picture;
 * - Off (neither), from the cluster alone and from both: the map's and the
 *   HUD's slots and the turn box's hold released, the stock map and box
 *   shown again, nothing asked of the renderer while off; the cluster, or
 *   both, again: the next frame shown, the hold back;
 * - hosted by another app's scene (hosting): the map in its scene at the
 *   host's rect with the host's part of the picture, its own slot released;
 *   hidden by the host, no layer and nothing sent; shown again; the host
 *   gone, back on its own target; no part asked of the decoder (by default);
 *   a host whose place cannot be drawn (its part misses the map, its rect
 *   too small): on its own target instead;
 * - unseen (unseen_map): parked behind the stock map no frame reaches the
 *   renderer, a repeat a second keeps the layer (every quarter of stall_ms
 *   at the smallest), never stalling it; seen again, the newest picture is
 *   the first written, never one sent as the slot was taken or held, then
 *   every frame; under an
 *   exclusive alert, still written, seen; hidden by a scene host, unseen;
 *   MapFeeds unseen only while every feed is (the HUD giving way to BMW's
 *   lists, also once resized), each unseen feed sending and scaling once a second beside a
 *   seen one;
 * - hosted by a theme's layers, no scene (layers_hosting): in the panel at
 *   the host's rect, its layer marked as the hosted map and so under the
 *   theme's layers; back on its own target while
 *   they are hidden, with shown 0 and once the theme is gone; with shown 0
 *   and hide, hidden: no layer, unseen;
 * - the cluster's map hosted (hosted_wake): a frame with the scaling worker
 *   wakes the service's loop to take it, and its part is drawn;
 * - hosted with hosted_vpp_scale (vpp_hosting): the host's part asked of the
 *   decoder at the size it is shown at, a whole frame meanwhile scaled by
 *   the worker, a VPP-made one sent as it is, one of another part dropped,
 *   the host's move asking for its new part, the panel taken (unseen:
 *   parts held, the loop not woken for them) and back (the newest part),
 *   the host gone, none;
 * - always_packed (always_packed_map): 0, the layer without always_packed and a still
 *   map exact; 1, every update packed, a still map's too, never exact; with
 *   hosted_vpp_scale the VPP-made part packed; a host's part not a multiple
 *   of 4 high as with 0, shown; cluster-render upgraded or downgraded under
 *   the feed, the layer made again for it (renderer_changed), and for fresh_ms
 *   (renderer_fresh_changed);
 * - the HUD's size changing in the hello (cluster-render's HUD found to be
 *   the F Series one): the layer made again inside the new size, and left
 *   as it is when a hello has the same size (renderer_hud_resized). */
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

/* cluster-render's service and fakes, from its tree (-I$(CR)) */
#include "src/service.h"
#include "src/video_layer.h"
#include "block_pack.h"
#include "cluster_render/protocol.h"
#include "test/fake_graph.h"
#include "test/fake_port.h"
#include "../src/map_feed.h"
#include "src/log.h"
#include "../src/map_feeds.h"
#include "../src/atlas_scale.h"

using namespace woc;

static int failures;

static void ok(const char *name, bool cond)
{
    std::printf("%-4s %s\n", cond ? "ok" : "FAIL", name);
    if (!cond) failures++;
}

static int rigs;
static const uint64_t kBox = 0x01000310, kGuide = 0x010004f1;

/* The feed's worker is still scaling a frame, or has one to take. */
template <class Feed> static bool scaling(const Feed &feed, int64_t)
{
    return feed.scaling_busy();
}

struct Rig {
    std::string path = "/tmp/woc-feed-test-" + std::to_string(getpid()) + "-" + std::to_string(++rigs) + ".sock";
    crs::FakeGpu gpu;
    crs::FakePort port;
    crs::ServiceConfig sc;
    std::unique_ptr<crs::Service> svc;
    std::unique_ptr<MapFeed> feed;
    int64_t now = 200000;
    std::vector<uint8_t> spare;   /* the buffer handed to the feed, as the producer's */
    /* watched: the frames' pictures drive the stream state, as in the
     * service's loop; otherwise the stream is live with a picture */
    bool watched;
    /* watched and > 0: live while a frame came within this long, as the
     * service decides without the stream's connection; 0: live while live
     * is set, as the stream's connection says */
    int64_t live_stall_ms = 0;
    bool live = true;
    /* frames the same as the last offered go as repeats, as the producer
     * hands them over */
    bool repeats = false;
    /* set: the frames are this part, made by VPP (hosted_vpp_scale) */
    OutputPart part;
    std::vector<uint8_t> offered;
    int64_t last_frame_ms = -1;
    FreezeWatch watch{FreezeConfig()};
    ChangeSampler sampler{1088, 480};
    cr::Client *other = nullptr;   /* another app of the renderer, polled with the feed */

    /* w: watched (above); hold: with the guide hold of the turn box's slot
     * following the map, as cluster-render.conf ships it; guide_hold: the
     * feed's setting; hud: the HUD target too. */
    explicit Rig(bool w = false, unsigned stall_ms = 6000, bool hold = false, bool guide_hold = true, bool hud = false)
        : watched(w)
    {
        crs::TargetSpec m, p, g, u;
        m.name = "map"; m.slot = 0x100; m.scene_id = 0x010004f0; m.width = 1088; m.height = 480; m.linger_ms = 1500;
        m.take_over_stock = true;   /* as cluster-render.conf ships it */
        p.name = "panel"; p.slot = 0x203; p.scene_id = 0x010004f8; p.width = 1920; p.height = 720; p.linger_ms = 3000;
        g.name = "guide_0x105"; g.slot = 0x105; g.scene_id = kGuide; g.width = g.height = 16; g.linger_ms = 0;
        g.take_over_stock = true; g.follows = "map"; g.take_over_contents = {kBox};
        u.name = "hud"; u.slot = 0x323; u.scene_id = 0x01000400; u.width = 800; u.height = 480; u.linger_ms = 3000;
        u.yield_slots = {0x321, 0x322};   /* as cluster-render.conf ships it */
        u.yield_ms = 1500;
        sc.targets = {m, p};
        if (hud)
            sc.targets.push_back(u);
        if (hold)
            sc.targets.push_back(g);
        sc.socket_path = path;
        sc.backend = "fake";
        start();
        FeedConfig fc;
        fc.socket = path;
        fc.video.level_bits = 0;
        fc.video.stall_ms = stall_ms;
        fc.guide_hold = guide_hold;
        feed.reset(new MapFeed(fc));
        watch.live(true, now);
        feed->set_stream(true, false, watched ? watch.picture(now) : Picture::Shown);
    }
    void start()
    {
        svc.reset(new crs::Service(&gpu, &port, sc));
        port.m = &svc->slots();
        port.pending.clear();
        std::string err;
        if (!svc->start(&err))
            std::printf("start: %s\n", err.c_str());
    }
    /* Simulated time; each step runs the socket exchange until idle, and
     * until the scaling worker (its own thread, in real time) has nothing
     * left for the feed to take, as the service's loop wakes for it. */
    void pump(int64_t ms, const std::vector<uint8_t> *frame = nullptr, int64_t frame_every = 65)
    {
        for (int64_t t = 0; t < ms; t += 5) {
            now += 5;
            if (frame && t % frame_every == 0) {
                if (repeats && offered == *frame) {
                    feed->repeat((uint64_t)now, now);
                } else {
                    spare.assign(frame->begin(), frame->end());
                    if (part.set())
                        feed->offer_part(&spare, (uint64_t)now, part, now);
                    else
                        feed->offer(&spare, (uint64_t)now, now);
                    offered = *frame;
                }
                if (watched) {
                    const bool changed = sampler.changed(frame->data());
                    watch.frame(now, changed, sampler.blank());
                    last_frame_ms = now;
                }
            }
            if (watched) {
                const bool on = live_stall_ms ? last_frame_ms >= 0 && now - last_frame_ms <= live_stall_ms : live;
                watch.live(on, now);
                feed->set_stream(on, watch.frozen(now), watch.picture(now));
            }
            for (int round = 0, waits = 0; round < 400; round++) {
                std::vector<pollfd> fds;
                size_t first = 0;
                if (svc)
                    first = svc->poll_fds(&fds);
                const int n = ::poll(fds.data(), fds.size(), 0);
                if (svc) {
                    port.tick(now);
                    svc->after_poll(fds, first, now);
                }
                const bool pending = feed->wants_write() || (other && other->wants_write());
                feed->poll(now);
                if (other)
                    other->poll(now);
                /* at most 2 s of real time a step for the worker */
                const bool wait = scaling(*feed, now) && waits < 2000;
                if (wait) {
                    usleep(1000);
                    waits++;
                    round--;
                }
                if (round > 0 && n <= 0 && !pending && !wait)
                    break;
            }
        }
    }
    FeedStatus st() { return feed->status("decode"); }
    /* The map status of content in the turn box's slot; -1: not mapped. */
    int in_box_slot(uint64_t content) const
    {
        const crs::SlotInfo *s = port.row(0x105, content);
        return s ? (int)s->map_status : -1;
    }
    const crs::Layer *map_layer()
    {
        for (const crs::Layer *l : svc->compositor().layers())
            return l;
        return nullptr;
    }
    /* The map layer's frames the renderer has counted: written, unchanged,
     * within the threshold, superseded. */
    unsigned long long received()
    {
        unsigned long long n[4] = {};
        if (const crs::Layer *l = map_layer())
            std::sscanf(l->stats().c_str(), "%llu sent, %llu unchanged, %llu within threshold, %llu superseded", &n[0],
                        &n[1], &n[2], &n[3]);
        return n[0] + n[1] + n[2] + n[3];
    }
    /* Whether the target's scene draws the map, and with this atlas. */
    bool drawing(const char *target, const std::vector<uint8_t> &f, bool *with)
    {
        crs::FakeGraph *g = gpu.graph(target);
        *with = false;
        if (!g || g->drawn().empty())
            return false;
        for (const auto &kv : g->shown.buffers)
            *with = *with || (kv.second.f == crs::TexFormat::R8 && kv.second.px == f);
        return true;
    }
};

static std::vector<uint8_t> atlas(int seed)
{
    std::vector<uint8_t> f(1088 * 720);
    for (size_t i = 0; i < f.size(); i++)
        f[i] = (uint8_t)(i < 1088 * 480 ? (i / 5 + seed * 17) & 0xff : 128);
    return f;
}

/* The app's switch for BMW's turn box: on by default, the hold following
 * the map and the box taken over; off, the hold released and the box
 * shown, the map still showing; on again, held. */
static void guide_hold()
{
    const std::vector<uint8_t> f = atlas(7);
    Rig h(false, 6000, true);
    h.port.stock_map(0x105, kBox);
    h.pump(1500, &f);
    ok("turn box: hidden by default, the hold shown in its slot with the box parked behind it",
       h.st().state == "showing" && h.st().guide_hold && h.in_box_slot(kGuide) == 1 && h.in_box_slot(kBox) == 3);
    h.feed->set_guide_hold(false);
    h.pump(500, &f);
    const size_t taken = h.port.taken_over.size();
    ok("turn box: the switch off releases the hold, the box shown, the map still showing, the status says so",
       h.in_box_slot(kGuide) == -1 && h.in_box_slot(kBox) == 1 && h.st().state == "showing" && !h.st().guide_hold);
    h.pump(5000, &f);
    ok("turn box: off, no take-over and no hold", h.port.taken_over.size() == taken && h.in_box_slot(kGuide) == -1);
    h.feed->set_guide_hold(true);
    h.pump(500, &f);
    ok("turn box: on again, held, the box taken over",
       h.in_box_slot(kGuide) == 1 && h.in_box_slot(kBox) == 3 && h.port.taken_over.back() == kBox);

    Rig off(false, 6000, true, false);
    off.port.stock_map(0x105, kBox);
    off.pump(3000, &f);
    ok("turn box: set off before the map is made, never held",
       off.st().state == "showing" && off.in_box_slot(kGuide) == -1 && off.in_box_slot(kBox) == 1);
    ok("turn box: the hold not disabled, the status says so", !h.st().guide_disabled);

}

/* The app's Off (MapFeeds on neither), as the app sends it: from the cluster
 * alone the cluster off; from both each off. Off releases the map's slot and
 * the turn box's hold, so the stock map and box show again, and the HUD's
 * slot; nothing is asked of the renderer while off. A display chosen again
 * shows the next frame, the hold back with it. */
static void show_off()
{
    const std::vector<uint8_t> f1 = atlas(11), f2 = atlas(12), f3 = atlas(13);
    const uint64_t kStock = 0x01000101, kMap = 0x010004f0, kHud = 0x01000400;
    Rig b(false, 6000, true, true, true);
    b.feed.reset();
    b.start();
    b.port.stock_map(0x100, kStock);
    b.port.stock_map(0x105, kBox);
    FeedConfig fc;
    fc.socket = b.path;
    fc.video.level_bits = 0;
    fc.guide_hold = true;
    MapFeeds feeds(fc, true, false, 10);
    feeds.set_stream(true, false, Picture::Shown);
    std::vector<uint8_t> spare;
    bool asked = false;
    const auto pump = [&](int64_t ms, const std::vector<uint8_t> *frame) {
        for (int64_t t = 0; t < ms; t += 5) {
            b.now += 5;
            if (frame && t % 65 == 0 && feeds.wants_frames()) {   /* the service offers only then */
                spare.assign(frame->begin(), frame->end());
                spare[(size_t)(t / 65) % 1088] ^= 0x80;
                feeds.offer(&spare, (uint64_t)b.now, b.now);
            }
            for (int round = 0; round < 400; round++) {
                std::vector<pollfd> fds;
                const size_t first = b.svc->poll_fds(&fds);
                const int n = ::poll(fds.data(), fds.size(), 0);
                b.port.tick(b.now);
                b.svc->after_poll(fds, first, b.now);
                const bool pending = (feeds.cluster() && feeds.cluster()->wants_write()) || (feeds.hud_feed() && feeds.hud_feed()->wants_write());
                const bool busy = scaling(feeds, b.now);
                if (busy)
                    usleep(1000);
                feeds.poll(b.now);
                for (int i = 0; i < 4; i++)
                    asked = asked || b.svc->slots().requested(i);
                if (round > 0 && n <= 0 && !pending && !busy)
                    break;
            }
        }
    };
    const auto status_of = [&](uint64_t slot, uint64_t content) -> int {
        const crs::SlotInfo *r = b.port.row(slot, content);
        return r ? (int)r->map_status : -1;
    };
    const auto layers = [&]() { return b.svc->compositor().layers().size(); };
    const auto shown = [&](const char *target, const std::vector<uint8_t> &like) {
        crs::FakeGraph *g = b.gpu.graph(target);
        bool on = false;
        if (g)
            for (const auto &kv : g->shown.buffers)
                on = on || (kv.second.f == crs::TexFormat::R8 && kv.second.px.size() == like.size() &&
                            std::equal(kv.second.px.begin() + 1088, kv.second.px.end(), like.begin() + 1088));
        return on;
    };
    const auto map_up = [&]() {
        return status_of(0x100, kMap) == 1 && status_of(0x100, kStock) == 3 && status_of(0x105, kGuide) == 1 &&
               status_of(0x105, kBox) == 3;
    };
    const auto stock_back = [&]() {
        return status_of(0x100, kMap) == -1 && status_of(0x100, kStock) == 1 && status_of(0x105, kGuide) == -1 &&
               status_of(0x105, kBox) == 1 && status_of(0x323, kHud) == -1;
    };

    pump(2000, &f1);
    ok("Off: the cluster's map up first, the stock map and box parked behind it and the hold",
       map_up() && shown("map", f1) && feeds.status("decode").state == "showing");

    /* Off from the cluster alone: the app sends the cluster off */
    feeds.set_cluster(false);
    pump(5000, &f2);
    FeedStatus st = feeds.status("decode");
    ok("Off from the cluster: no feed or layer, nothing wanted, the map's slot and the hold released, the stock map and box back",
       !feeds.cluster() && !feeds.hud_feed() && layers() == 0 && !feeds.wants_frames() && stock_back() && st.state == "off" &&
           st.hud_state == "off" && !st.cluster && !st.hud);
    const int requests = b.port.requests;
    asked = false;
    pump(10000, &f2);
    ok("Off: nothing asked of the renderer for 10 s, no layer, the stock map and box still shown",
       b.port.requests == requests && !asked && layers() == 0 && stock_back());

    /* Cluster again: the next frame, the hold back */
    feeds.set_cluster(true);
    pump(2000, &f3);
    ok("Off then Cluster: the map with the next frame, the stock map and box parked again, the hold back",
       map_up() && shown("map", f3) && feeds.status("decode").state == "showing");

    /* Off from both: the app sends the cluster off, then the HUD off */
    feeds.set_hud(true);
    pump(2000, &f1);
    ok("Off: both up first, the HUD's scene in its slot", map_up() && status_of(0x323, kHud) == 1 &&
                                                         feeds.status("decode").hud_state == "showing");
    feeds.set_cluster(false);
    feeds.set_hud(false);
    pump(5000, &f2);
    st = feeds.status("decode");
    ok("Off from both: no feed or layer, the map's and the HUD's slots and the hold released, the stock map and box back",
       !feeds.cluster() && !feeds.hud_feed() && layers() == 0 && !feeds.wants_frames() && stock_back() && st.state == "off" &&
           st.hud_state == "off");
    feeds.set_hud(true);
    feeds.set_cluster(true);
    pump(2000, &f3);
    ok("Off then both: both back with the next frame", map_up() && status_of(0x323, kHud) == 1 && shown("map", f3) &&
                                                         feeds.status("decode").hud_state == "showing");
}

/* Only what the renderer needs goes over its socket. */
static void only_what_is_needed()
{
    const std::vector<uint8_t> f1 = atlas(1), f2 = atlas(2);
    Rig r(false, 6000);
    r.repeats = true;
    r.pump(1500, &f1);
    bool drawn = false;
    r.drawing("map", f1, &drawn);
    ok("repeats: the first frame whole, shown", r.st().state == "showing" && drawn);
    const unsigned long long first = r.received();
    bool steady = true;
    for (int s = 0; s < 10; s++) {
        r.pump(1000, &f1);
        steady = steady && r.st().state == "showing";
    }
    ok("repeats: a static map's repeated picture keeps it showing past stall_ms, each repeat counted",
       steady && r.map_layer()->params.visible && r.received() >= first + 150);
    int fps = 0;
    std::sscanf(r.st().page.c_str(), "map \xe2\x80\x94 %d frames/s", &fps);
    ok("repeats: the frame rate counts them, a frame each 65 ms", fps == 15 || fps == 16);

    r.feed->set_stream(false, false, Picture::Shown);
    r.pump(100, &f1);
    const unsigned long long hidden = r.received();
    r.pump(3000, &f2);
    ok("hidden: nothing reaches the renderer, frames or repeats", r.received() == hidden && r.st().state == "idle");
    r.feed->set_stream(true, false, Picture::Shown);
    bool first_drawn = false, newest_first = false;
    for (int step = 0; step < 300 && !first_drawn; step++) {
        r.pump(5);
        first_drawn = r.drawing("map", f2, &newest_first);
    }
    ok("shown again: the newest picture is what it draws first", first_drawn && newest_first);
    r.pump(1500, &f2);
    ok("shown again: showing", r.st().state == "showing");

    r.svc.reset();
    r.pump(100, &f2);
    r.start();
    r.pump(3000, &f2);
    r.drawing("map", f2, &drawn);
    ok("the renderer restarted: repeats alone bring the picture back", r.st().state == "showing" && drawn);
}

/* The w x h part at x, y of a 1088x480 atlas, as an atlas of its own. */
static std::vector<uint8_t> crop_of(const std::vector<uint8_t> &f, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    std::vector<uint8_t> c((size_t)w * (h + h / 2));
    for (uint32_t r = 0; r < h; r++)
        std::copy_n(&f[(size_t)(y + r) * 1088 + x], w, &c[(size_t)r * w]);
    for (uint32_t r = 0; r < h / 2; r++)
        for (uint32_t p = 0; p < 2; p++)
            std::copy_n(&f[(size_t)(480 + y / 2 + r) * 1088 + p * 544 + x / 2], w / 2, &c[(size_t)(h + r) * w + p * w / 2]);
    return c;
}

/* A scene with layers on the panel hosting the map (cluster-render
 * PROTOCOL.md "host"): the map's layer moves into it, at the host's rect,
 * its frames the host's part of the picture, the map's own slot released;
 * hidden by the host, no layer at all and nothing sent, idle with the
 * reason; shown again, the newest picture's part; the host gone, the map on
 * its own target again. */
static void hosting()
{
    char tmpl[] = "/tmp/woc-hosting-XXXXXX";
    const std::string root = mkdtemp(tmpl) ? tmpl : "/nonexistent";
    const std::string file = root + "/design.scene";
    std::ofstream(file) << "scene 0x010004f8\nnode plate -\npass main\n";
    chmod(file.c_str(), 0644);
    const std::vector<uint8_t> f = atlas(3), f2 = atlas(4);
    Rig r;
    r.sc.targets[1].scene_files = true;
    r.sc.scene_files.root = root;
    r.sc.scene_files.owner = getuid();
    r.start();
    r.pump(2000, &f);
    ok("hosting: the map shown on its own target", r.st().state == "showing" && r.st().target == "map" && !r.st().hosted);

    cr::Client design("design", r.path);
    r.other = &design;
    cr::SceneOptions so;
    so.target = "panel";
    so.file = file;
    so.sha256 = {crs::sha256_file(file)};
    so.layers = true;
    const uint32_t sc = design.scene(so);
    r.pump(500, &f);
    cr::Host h;
    h.target = "map";
    h.x = 700; h.y = 160; h.w = 560; h.h = 400;
    h.src_x = 264; h.src_y = 40; h.src_w = 560; h.src_h = 400;
    design.host(sc, h);
    r.pump(2500, &f);
    bool with = false;
    const int map_i = r.svc->slots().index("map");
    ok("hosted: the map in the panel's scene over the file, its frames the host's 560x400 part, the map's slot released",
       r.st().state == "showing" && r.st().target == "panel" && r.st().hosted && r.drawing("panel", crop_of(f, 264, 40, 560, 400), &with) &&
           with && r.gpu.graph("panel")->over_file && r.svc->compositor().layers().size() == 1 &&
           r.svc->slots().status(map_i).state == crs::TargetState::Idle);
    ok("hosted, hosted_vpp_scale off (the default): no part asked of the decoder, the part scaled by the worker",
       !r.feed->part().set() && r.feed->scaled_frames() > 0);

    h.shown = false;
    design.host(sc, h);
    r.pump(1000, &f2);
    ok("hidden by the host: no layer, nothing sent, idle with the reason",
       r.svc->compositor().layers().empty() && r.st().state == "idle" && r.st().reason == MapFeed::kHostHidden &&
           r.svc->slots().status(map_i).state == crs::TargetState::Idle);
    ok("hidden by the host: unseen (map_feed.h)", r.feed->unseen());
    h.shown = true;
    design.host(sc, h);
    r.pump(1500);
    ok("shown again by the host: seen", !r.feed->unseen());
    ok("shown again: the newest picture's part first", r.st().state == "showing" &&
                                                         r.drawing("panel", crop_of(f2, 264, 40, 560, 400), &with) && with);

    design.drop(sc);
    r.pump(2000, &f2);
    ok("the host gone: the map on its own target again",
       r.st().state == "showing" && r.st().target == "map" && !r.st().hosted && r.drawing("map", f2, &with) && with);

    /* A map smaller than the host's src (map_rect: half size, centred):
     * the host stretches src over its rect, so the map lands as that much
     * of the rect, at its place in src, not over the whole rect. */
    FeedConfig fc;
    fc.socket = r.path;
    fc.video.level_bits = 0;
    fc.rect = MapRect{272, 120, 544, 240};
    r.feed.reset(new MapFeed(fc));
    r.feed->set_stream(true, false, Picture::Shown);
    const uint32_t sc2 = design.scene(so);
    r.pump(500, &f);
    cr::Host whole;
    whole.target = "map";
    whole.x = 700; whole.y = 160; whole.w = 544; whole.h = 240;   /* the map target, half size, no src: all of it */
    design.host(sc2, whole);
    r.pump(2500, &f);
    const crs::Layer *placed = r.map_layer();
    ok("a map smaller than the host's src: the half-size map at its place in the rect (836,220 272x120), "
       "its frame scaled to that",
       r.st().hosted && placed && placed->params.rect.x == 836 && placed->params.rect.y == 220 &&
           placed->params.rect.w == 272 && placed->params.rect.h == 120 &&
           r.drawing("panel", f, &with));

    /* A host whose place cannot be drawn: the map stays on its own target,
     * never nowhere. */
    cr::Host missing = whole;
    missing.src_x = 0; missing.src_y = 0; missing.src_w = 200; missing.src_h = 100;   /* outside the half-size map */
    design.host(sc2, missing);
    r.pump(2500, &f);
    ok("a host's part that misses the map: the map on its own target instead",
       r.st().state == "showing" && r.st().target == "map" && !r.st().hosted && r.drawing("map", f, &with));
    cr::Host tiny = whole;
    tiny.w = 40; tiny.h = 20;
    design.host(sc2, tiny);
    r.pump(2500, &f);
    ok("a host's rect too small for the map: the map on its own target instead",
       r.st().state == "showing" && r.st().target == "map" && !r.st().hosted && r.drawing("map", f, &with));
    design.host(sc2, whole);
    r.pump(2500, &f);
    ok("a host that can be drawn again: hosted again", r.st().hosted && r.st().target == "panel");
    design.drop(sc2);
    r.pump(500, &f);
    r.other = nullptr;
    const int removed = std::system(("rm -rf " + root).c_str());
    (void)removed;
}

/* A theme drawing the panel with layers only hosting the map, no scene
 * (cluster-render PROTOCOL.md "Hosting from layers"): the map moves into the
 * panel at the host's rect, with the host's part, its own slot released,
 * and, its layer marked as the hosted map, is drawn under the theme's
 * layers though made after them; every theme layer hidden: back on its own
 * target; shown: hosted again; the theme gone: back on its own target.
 * Nothing in the feed knows the host has no scene. */
static void layers_hosting()
{
    const std::vector<uint8_t> f = atlas(5);
    Rig r;
    r.pump(2000, &f);
    ok("layer host: the map shown on its own target", r.st().state == "showing" && r.st().target == "map" &&
                                                          !r.st().hosted);
    std::unique_ptr<cr::Client> theme(new cr::Client("theme", r.path));
    r.other = theme.get();
    r.pump(100, &f);
    const cr::EffectOptions fx{"#version 100\nvoid main(){gl_FragColor=vec4(0.0);}", "", 0};
    cr::LayerOptions bg, frame;
    bg.target = frame.target = "panel";
    frame.x = 690; frame.y = 150; frame.w = 580; frame.h = 420;
    const uint32_t bg_ref = theme->effect(bg, fx), frame_ref = theme->effect(frame, fx);
    r.pump(1500, &f);
    cr::Host h;
    h.into = "panel";
    h.target = "map";
    h.x = 700; h.y = 160; h.w = 560; h.h = 400;
    h.src_x = 264; h.src_y = 40; h.src_w = 560; h.src_h = 400;
    theme->host(h);
    r.pump(2500, &f);
    bool with = false;
    const int map_i = r.svc->slots().index("map");
    crs::FakeGraph *g = r.gpu.graph("panel");
    const std::vector<int> stack = g ? g->visible() : std::vector<int>();
    const bool under = stack.size() == 3 && g->shown.quads.at(stack[0]).r.x == 700 &&
                       g->shown.quads.at(stack[0]).r.w == 560 && g->shown.quads.at(stack[1]).r.w == 1920 &&
                       g->shown.quads.at(stack[2]).r.w == 580;
    ok("layer host: the map in the panel at the host's rect with its part, under the theme's background and frame, "
       "the map's slot released",
       r.st().state == "showing" && r.st().target == "panel" && r.st().hosted &&
           r.drawing("panel", crop_of(f, 264, 40, 560, 400), &with) && with && under &&
           r.svc->slots().status(map_i).state == crs::TargetState::Idle);

    bg.visible = frame.visible = false;
    theme->set(bg_ref, bg);
    theme->set(frame_ref, frame);
    r.pump(2500, &f);
    ok("layer host: every theme layer hidden: the map on its own target again",
       r.st().state == "showing" && r.st().target == "map" && !r.st().hosted && r.drawing("map", f, &with) && with);
    bg.visible = frame.visible = true;
    theme->set(bg_ref, bg);
    theme->set(frame_ref, frame);
    r.pump(2500, &f);
    ok("layer host: shown again: hosted again", r.st().target == "panel" && r.st().hosted);

    /* The theme on a page without the map: shown 0. Without hide, the map
     * on its own target, under the panel; with hide, hidden: no layer at
     * all, unseen. */
    const auto videos = [&r]() {
        int n = 0;
        for (const crs::Layer *l : r.svc->compositor().layers())
            n += std::string(l->kind()) == "video";
        return n;
    };
    cr::Host nowhere = h;
    nowhere.shown = false;
    theme->host(nowhere);
    r.pump(2500, &f);
    ok("layer host: shown 0 without hide: the map on its own target, seen",
       r.st().state == "showing" && r.st().target == "map" && !r.st().hosted && !r.feed->unseen());
    nowhere.hide = true;
    theme->host(nowhere);
    r.pump(2500, &f);
    ok("layer host: shown 0 with hide: hidden, no layer anywhere, the map's slot released, unseen",
       r.st().state == "idle" && r.st().reason == MapFeed::kHostHidden && r.feed->unseen() && videos() == 0 &&
           r.svc->slots().status(map_i).state == crs::TargetState::Idle);
    const std::vector<uint8_t> f2 = atlas(6);
    r.pump(500, &f2);
    theme->host(h);
    r.pump(2500);
    ok("layer host: shown 1 again: hosted, the newest picture's part, seen",
       r.st().state == "showing" && r.st().target == "panel" && !r.feed->unseen() &&
           r.drawing("panel", crop_of(f2, 264, 40, 560, 400), &with) && with);

    r.other = nullptr;
    theme.reset();
    r.pump(2500, &f);
    ok("layer host: the theme gone: the map on its own target again",
       r.st().state == "showing" && r.st().target == "map" && !r.st().hosted && r.drawing("map", f, &with) && with);
}

/* The cluster's map hosted (MapFeeds, as the service runs it): its worker
 * scales the host's part, so the service's loop is woken (wake_in_ms) to
 * take the scaled frame and draws it without waiting for another frame. */
static void hosted_wake()
{
    char tmpl[] = "/tmp/woc-hosted-wake-XXXXXX";
    const std::string root = mkdtemp(tmpl) ? tmpl : "/nonexistent";
    const std::string file = root + "/design.scene";
    std::ofstream(file) << "scene 0x010004f8\nnode plate -\npass main\n";
    chmod(file.c_str(), 0644);
    const std::vector<uint8_t> f = atlas(5), f2 = atlas(6);
    Rig r;
    r.feed.reset();
    r.sc.targets[1].scene_files = true;
    r.sc.scene_files.root = root;
    r.sc.scene_files.owner = getuid();
    r.start();
    FeedConfig fc;
    fc.socket = r.path;
    fc.video.level_bits = 0;
    MapFeeds feeds(fc, true, false, 10);
    feeds.set_stream(true, false, Picture::Shown);
    cr::Client design("design", r.path);
    std::vector<uint8_t> spare;
    /* as the service's loop: woken for the feeds' wake_in_ms (real time,
     * at most 2 s a step) */
    const auto pump = [&](int64_t ms, const std::vector<uint8_t> *frame) {
        for (int64_t t = 0; t < ms; t += 5) {
            r.now += 5;
            if (frame && t % 65 == 0) {
                spare = *frame;
                feeds.offer(&spare, (uint64_t)r.now, r.now);
            }
            for (int round = 0, waits = 0; round < 400; round++) {
                std::vector<pollfd> fds;
                const size_t first = r.svc->poll_fds(&fds);
                const int n = ::poll(fds.data(), fds.size(), 0);
                r.port.tick(r.now);
                r.svc->after_poll(fds, first, r.now);
                const bool pending = feeds.cluster()->wants_write() || design.wants_write();
                feeds.poll(r.now);
                design.poll(r.now);
                const bool wait = scaling(feeds, r.now) && waits < 2000;
                if (wait) {
                    usleep(1000);
                    waits++;
                    round--;
                }
                if (round > 0 && n <= 0 && !pending && !wait)
                    break;
            }
        }
    };
    pump(1000, &f);
    cr::SceneOptions so;
    so.target = "panel";
    so.file = file;
    so.sha256 = {crs::sha256_file(file)};
    so.layers = true;
    const uint32_t sc = design.scene(so);
    pump(500, &f);
    cr::Host h;
    h.target = "map";
    h.x = 700; h.y = 160; h.w = 560; h.h = 400;
    h.src_x = 264; h.src_y = 40; h.src_w = 560; h.src_h = 400;
    design.host(sc, h);
    pump(2500, &f);
    ok("hosted cluster map: shown in the host's scene", feeds.status("decode").state == "showing" &&
                                                          feeds.status("decode").hosted);
    pump(200, nullptr);   /* the worker's last frame taken, the next one due */
    spare = f2;
    feeds.offer(&spare, (uint64_t)r.now, r.now);
    ok("hosted cluster map: a frame with its worker signals its scale_fd without 5 ms polling",
       scaling(*feeds.cluster(), r.now) && feeds.cluster()->scale_fd() >= 0 &&
           feeds.wake_in_ms(r.now) != MapFeed::kScaleWaitMs);
    pump(500, nullptr);
    bool with = false;
    ok("hosted cluster map: that frame's part drawn", r.drawing("panel", crop_of(f2, 264, 40, 560, 400), &with) && with);
    design.drop(sc);
    pump(500, &f2);
    const int removed = std::system(("rm -rf " + root).c_str());
    (void)removed;
}

/* hosted_vpp_scale on (FeedConfig::vpp_scale): hosted, the feed asks the
 * decoder for the host's part at the size it is shown at; whole frames that
 * come meanwhile go through the worker, a frame of the part goes as it is,
 * one of another part is dropped; the host's move asks for its new part, and
 * the host gone, for none, the whole frame on the map's own target. */
static void vpp_hosting()
{
    char tmpl[] = "/tmp/woc-vpp-hosting-XXXXXX";
    const std::string root = mkdtemp(tmpl) ? tmpl : "/nonexistent";
    const std::string file = root + "/design.scene";
    std::ofstream(file) << "scene 0x010004f8\nnode plate -\npass main\n";
    chmod(file.c_str(), 0644);
    const std::vector<uint8_t> f = atlas(5), f2 = atlas(6), f3 = atlas(7);
    Rig r;
    r.sc.targets[1].scene_files = true;
    r.sc.scene_files.root = root;
    r.sc.scene_files.owner = getuid();
    r.start();
    FeedConfig fc;
    fc.socket = r.path;
    fc.video.level_bits = 0;
    fc.vpp_scale = true;
    r.feed.reset(new MapFeed(fc));
    r.feed->set_stream(true, false, Picture::Shown);
    r.pump(2000, &f);
    ok("vpp: on its own target, no part asked for", r.st().target == "map" && !r.feed->part().set());

    cr::Client design("design", r.path);
    r.other = &design;
    cr::SceneOptions so;
    so.target = "panel";
    so.file = file;
    so.sha256 = {crs::sha256_file(file)};
    so.layers = true;
    const uint32_t sc = design.scene(so);
    r.pump(500, &f);
    cr::Host h;
    h.target = "map";
    h.x = 700; h.y = 160; h.w = 560; h.h = 400;
    h.src_x = 264; h.src_y = 40; h.src_w = 560; h.src_h = 400;
    design.host(sc, h);
    r.pump(2500, &f);
    bool with = false;
    const OutputPart want{264, 40, 560, 400, 560, 400};
    ok("vpp: hosted, the host's part asked for at the size it is shown at", r.st().hosted && r.feed->part() == want);
    ok("vpp: a whole frame meanwhile scaled by the worker",
       r.drawing("panel", crop_of(f, 264, 40, 560, 400), &with) && with && r.feed->scaled_frames() > 0);

    const std::vector<uint8_t> p2 = crop_of(f2, 264, 40, 560, 400), p3 = crop_of(f3, 264, 40, 560, 400);
    r.part = want;
    r.pump(200, &p2);   /* a whole frame the worker still had, done and taken */
    const uint64_t scaled = r.feed->scaled_frames();
    r.pump(1300, &p2);
    ok("vpp: a frame of the part sent as it is, not through the worker",
       r.st().state == "showing" && r.drawing("panel", p2, &with) && with && r.feed->scaled_frames() == scaled);
    OutputPart other = want;
    other.x = 200;
    r.part = other;
    r.pump(1000, &p3);
    ok("vpp: a frame of another part dropped", r.drawing("panel", p2, &with) && with);

    h.src_x = 200;
    design.host(sc, h);
    r.pump(500);
    ok("vpp: the host moved, its new part asked for", r.feed->part() == other);
    r.pump(1000, &p3);
    ok("vpp: the new part's frames shown", r.drawing("panel", p3, &with) && with && r.feed->scaled_frames() == scaled);

    /* The stock HMI takes the panel: unseen; the part's frames held, none
     * sent, the loop not woken for them; the panel back, the newest part. */
    const std::vector<uint8_t> p4 = crop_of(f2, 200, 40, 560, 400);
    r.port.steal(r.sc.targets[1], 0x01000201);
    r.pump(1000, &p3);
    int spins = 0;
    for (int step = 0; step < 200; step++) {
        r.pump(5, &p4, 5);
        spins += r.feed->wake_in_ms(r.now) <= 5;
    }
    ok("vpp: the panel taken: unseen, the part's frames held, the loop not woken for them",
       r.feed->unseen() && r.drawing("panel", p3, &with) && with && spins <= 3);
    /* back with the producer's newest picture on its way: the part at hand
     * waits for it and is never written */
    r.feed->set_picture_coming(true);
    r.port.stock_unmap(0x203, 0x01000201);
    for (int step = 0; step < 600 && r.st().state != "showing"; step++)
        r.pump(5);
    r.feed->set_picture_coming(false);
    r.pump(50);
    const bool waited = r.drawing("panel", p3, &with) && with;
    const std::vector<uint8_t> p5 = crop_of(f, 200, 40, 560, 400);
    bool older = false;
    r.pump(5, &p5, 5);
    for (int step = 0; step < 40; step++) {
        r.pump(5);
        r.drawing("panel", p4, &with);
        older = older || with;
    }
    ok("vpp: the panel back, the producer's picture on its way: the part at hand waits, the newest written first",
       !r.feed->unseen() && waited && !older && r.drawing("panel", p5, &with) && with);

    design.drop(sc);
    r.part = OutputPart();
    r.pump(2000, &f2);
    ok("vpp: the host gone, no part asked for, the whole frame on the map's own target",
       !r.feed->part().set() && r.st().target == "map" && !r.st().hosted && r.drawing("map", f2, &with) && with);
    r.other = nullptr;
    const int removed = std::system(("rm -rf " + root).c_str());
    (void)removed;
}

/* Whether the target's scene shows f (a w x h atlas) packed, and in *exact
 * whether it shows an exact atlas. */
static bool shows_packed(Rig &r, const char *target, const std::vector<uint8_t> &f, uint32_t w, uint32_t h, bool *exact)
{
    crs::FakeGraph *g = r.gpu.graph(target);
    *exact = false;
    if (!g || g->drawn().empty())
        return false;
    std::vector<uint8_t> want(crk::block_bytes(w, h));
    crk::pack_blocks(f.data(), w, h, want.data(), 1);
    bool with = false;
    for (const auto &q : g->shown.quads) {
        auto t = q.second.textures.find("u_image");
        if (!q.second.visible || t == q.second.textures.end())
            continue;
        auto b = g->shown.buffers.find(t->second);
        if (b == g->shown.buffers.end())
            continue;
        if (b->second.f == crs::TexFormat::R8)
            *exact = true;
        else if (b->second.px == want)
            with = true;
    }
    return with;
}

/* The map layer's video settings as the renderer took them; null: none. */
static const crs::VideoParams *map_video(Rig &r)
{
    const crs::Layer *l = r.map_layer();
    return l && std::string(l->kind()) == "video" ? &static_cast<const crs::VideoLayer *>(l)->video() : nullptr;
}

/* The cluster and the HUD both on, a moving map, the cap at 2500 KB/s (as a
 * car remembers it): the HUD's moving frames go packed while the
 * cluster's writes wait, so the HUD keeps its 10 a second and the cluster most of the
 * rest; the HUD alone goes exact, past the cap too. */
static void hud_and_cluster_share()
{
    Rig b(false, 6000, false, true, true);
    b.feed.reset();
    b.sc.targets[2].share = true;
    b.sc.budget.max_bps = 2500 * 1024;
    b.start();
    FeedConfig fc;
    fc.socket = b.path;
    fc.video.level_bits = 0;
    fc.hud_width_pct = 70;   /* 560x244 on the 800x480 HUD */
    MapFeeds feeds(fc, true, true, 10);
    feeds.set_stream(true, false, Picture::Shown);
    std::vector<uint8_t> spare;
    int seed = 0;
    /* a new picture every 33 ms, each unlike the last in every byte, its
     * colour planes too */
    const auto pump = [&](int64_t ms) {
        for (int64_t t = 0; t < ms; t += 5) {
            b.now += 5;
            if (t % 33 < 5) {
                spare.resize(1088 * 720);
                seed++;
                for (size_t i = 0; i < spare.size(); i++)
                    spare[i] = (uint8_t)((i / 5 + seed * 17) & 0xff);
                feeds.offer(&spare, (uint64_t)b.now, b.now);
            }
            for (int round = 0; round < 400; round++) {
                std::vector<pollfd> fds;
                const size_t first = b.svc->poll_fds(&fds);
                const int n = ::poll(fds.data(), fds.size(), 0);
                b.port.tick(b.now);
                b.svc->after_poll(fds, first, b.now);
                const bool pending = (feeds.cluster() && feeds.cluster()->wants_write()) ||
                                     (feeds.hud_feed() && feeds.hud_feed()->wants_write());
                const bool busy = scaling(feeds, b.now);
                if (busy)
                    usleep(1000);
                feeds.poll(b.now);
                if (round > 0 && n <= 0 && !pending && !busy)
                    break;
            }
        }
    };
    const auto video = [&](int target) -> const crs::VideoLayer * {
        for (const crs::Layer *x : b.svc->compositor().layers())
            if (x->target() == target && std::string(x->kind()) == "video")
                return static_cast<const crs::VideoLayer *>(x);
        return nullptr;
    };
    /* the layer's frames sent and of them packed */
    const auto counts = [&](int target, unsigned long long *packed) {
        unsigned long long sent = 0;
        *packed = 0;
        if (const crs::VideoLayer *l = video(target)) {
            const std::string s = l->stats();
            std::sscanf(s.c_str(), "%llu sent", &sent);
            const size_t at = s.find(" rects, ");
            if (at != std::string::npos)
                std::sscanf(s.c_str() + at + 8, "%llu packed", packed);
        }
        return sent;
    };
    pump(3000);
    unsigned long long cp0, hp0;
    const unsigned long long c0 = counts(0, &cp0), h0 = counts(2, &hp0);
    pump(10000);
    unsigned long long cp1, hp1;
    const unsigned long long c1 = counts(0, &cp1), h1 = counts(2, &hp1);
    const crs::VideoLayer *hud = video(2);
    char name[240];
    std::snprintf(name, sizeof name,
                  "both, moving, cap 2500 KB/s: the HUD's frames packed while the cluster waits (%llu of %llu "
                  "in 10 s), the HUD at 10 a second, the cluster at %llu a second",
                  hp1 - hp0, h1 - h0, (c1 - c0) / 10);
    ok(name, hud && hud->video().pan_blocks && hp1 - hp0 >= (h1 - h0) / 2 && h1 - h0 >= 90 && (c1 - c0) / 10 >= 7);

    feeds.set_cluster(false);
    pump(3000);
    unsigned long long hp2, hp3;
    const unsigned long long h2 = counts(2, &hp2);
    pump(10000);
    const unsigned long long h3 = counts(2, &hp3);
    std::snprintf(name, sizeof name, "the HUD alone, moving: the whole budget, its frames exact (%llu of %llu packed)",
                  hp3 - hp2, h3 - h2);
    ok(name, h3 - h2 >= 90 && hp3 - hp2 <= (h3 - h2) / 10);

    /* the largest HUD map (85%, 680x300): more than the cap at 10 a second,
     * still exact, as many as the budget takes */
    feeds.set_hud_width(85);
    pump(3000);
    unsigned long long hp4, hp5;
    const unsigned long long h4 = counts(2, &hp4);
    pump(10000);
    const unsigned long long h5 = counts(2, &hp5);
    std::snprintf(name, sizeof name,
                  "the HUD alone at 85%%, moving, past the cap: its frames exact (%llu of %llu packed)", hp5 - hp4,
                  h5 - h4);
    ok(name, h5 - h4 >= 60 && hp5 == hp4);
}

/* always_packed: 0 (the default), the layer without always_packed, a still map
 * exact; 1, every update packed, the still map's too, never the exact atlas
 * or back to it; with hosted_vpp_scale, the VPP-made part packed; a host's
 * part not a multiple of 4 high goes as with 0, and shows. */
static void always_packed_map()
{
    const std::vector<uint8_t> f1 = atlas(11), f2 = atlas(12);
    bool exact = false, with = false;
    {
        Rig r;
        r.pump(2000, &f1);
        const crs::VideoParams *vp = map_video(r);
        ok("always_packed 0: the layer without it, pan_blocks as set, the still map exact",
           vp && !vp->always_packed && vp->pan_blocks && r.st().state == "showing" && r.drawing("map", f1, &with) &&
               with && !shows_packed(r, "map", f1, 1088, 480, &exact) && exact);
    }
    {
        Rig r;
        FeedConfig fc;
        fc.socket = r.path;
        fc.video.level_bits = 0;
        fc.always_packed = true;
        r.feed.reset(new MapFeed(fc));
        r.feed->set_stream(true, false, Picture::Shown);
        r.pump(1000, &f1);
        r.pump(1000, &f2);   /* one change, then a still map */
        crs::FakeGraph *g = r.gpu.graph("map");
        const uint64_t still0 = g ? g->flushed_bytes : 0;
        r.pump(2000, &f2);
        const crs::VideoParams *vp = map_video(r);
        const std::string s = r.map_layer() ? r.map_layer()->stats() : std::string();
        ok("always_packed 1: the layer with it", vp && vp->always_packed && vp->pan_blocks);
        ok("always_packed 1: a still map sends nothing", g && g->flushed_bytes == still0);
        ok("always_packed 1: the still map packed, the exact atlas never shown",
           r.st().state == "showing" && shows_packed(r, "map", f2, 1088, 480, &exact) && !exact);
        ok("always_packed 1: every write packed, none exact or back to exact",
           s.find(" 0 whole, 0 partial, 0 rects, ") != std::string::npos && s.find("rects, 0 packed") == std::string::npos &&
               s.find(" 0 back to exact") != std::string::npos);
    }
    char tmpl[] = "/tmp/woc-packed-XXXXXX";
    const std::string root = mkdtemp(tmpl) ? tmpl : "/nonexistent";
    const std::string file = root + "/design.scene";
    std::ofstream(file) << "scene 0x010004f8\nnode plate -\npass main\n";
    chmod(file.c_str(), 0644);
    {
        Rig r;
        r.sc.targets[1].scene_files = true;
        r.sc.scene_files.root = root;
        r.sc.scene_files.owner = getuid();
        r.start();
        FeedConfig fc;
        fc.socket = r.path;
        fc.video.level_bits = 0;
        fc.always_packed = true;
        fc.vpp_scale = true;
        r.feed.reset(new MapFeed(fc));
        r.feed->set_stream(true, false, Picture::Shown);
        r.pump(1000, &f1);
        cr::Client design("design", r.path);
        r.other = &design;
        cr::SceneOptions so;
        so.target = "panel";
        so.file = file;
        so.sha256 = {crs::sha256_file(file)};
        so.layers = true;
        const uint32_t sc = design.scene(so);
        r.pump(500, &f1);
        cr::Host h;
        h.target = "map";
        h.x = 700; h.y = 160; h.w = 560; h.h = 400;
        h.src_x = 264; h.src_y = 40; h.src_w = 560; h.src_h = 400;
        design.host(sc, h);
        r.pump(1500, &f1);
        r.part = OutputPart{264, 40, 560, 400, 560, 400};
        const std::vector<uint8_t> p2 = crop_of(f2, 264, 40, 560, 400);
        r.pump(1500, &p2);
        const crs::VideoParams *vp = map_video(r);
        ok("always_packed with hosted_vpp_scale: the VPP-made part packed, never exact",
           vp && vp->always_packed && r.st().hosted && shows_packed(r, "panel", p2, 560, 400, &exact) && !exact);

        /* The host moves the map: a new layer, its first write the whole
         * packed part once, then nothing while the part stands still. */
        crs::FakeGraph *pg = r.gpu.graph("panel");
        const uint64_t moved0 = pg ? pg->flushed_bytes : 0;
        h.src_x = 200;
        design.host(sc, h);
        r.part = OutputPart{200, 40, 560, 400, 560, 400};
        const std::vector<uint8_t> p3 = crop_of(f2, 200, 40, 560, 400);
        r.pump(1500, &p3);
        const uint64_t moved = pg ? pg->flushed_bytes - moved0 : 0;
        char name[200];
        std::snprintf(name, sizeof name, "always_packed: the host moved, the new part's whole packed frame once (%llu B), "
                      "then nothing", (unsigned long long)moved);
        ok(name, moved == crk::block_bytes(560, 400) && shows_packed(r, "panel", p3, 560, 400, &exact) && !exact);
        h.src_x = 264;

        h.h = 430;
        h.src_h = 430;
        design.host(sc, h);
        r.part = OutputPart();
        r.pump(2000, &f1);
        vp = map_video(r);
        ok("always_packed: a host's part 430 high (not a multiple of 4) as with 0, and shown",
           vp && !vp->always_packed && r.st().state == "showing" && r.st().hosted &&
               r.drawing("panel", crop_of(f1, 264, 40, 560, 430), &with) && with);
        design.drop(sc);
        r.pump(500, &f1);
        r.other = nullptr;
    }
    const int removed = std::system(("rm -rf " + root).c_str());
    (void)removed;
}

/* A cluster-render from before always_packed: its hello without it (with
 * packed, a newer one's, with it); every JSON message a client sends on the
 * current connection kept. */
struct OldRenderer {
    std::string path = "/tmp/woc-old-render-" + std::to_string(getpid()) + ".sock";
    int lfd = -1, cfd = -1;
    std::string in;
    std::vector<std::string> ops;
    bool packed = false, fresh = false;
    std::string targets = "map:1088x480,panel:1920x720";   /* its hello's */

    OldRenderer()
    {
        unlink(path.c_str());
        lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        std::snprintf(a.sun_path, sizeof a.sun_path, "%s", path.c_str());
        if (bind(lfd, (const sockaddr *)&a, sizeof a) != 0 || listen(lfd, 4) != 0)
            std::printf("old renderer: %s not listening\n", path.c_str());
    }
    ~OldRenderer()
    {
        if (cfd >= 0)
            close(cfd);
        close(lfd);
        unlink(path.c_str());
    }
    void poll()
    {
        if (cfd < 0)
            cfd = accept4(lfd, nullptr, nullptr, SOCK_NONBLOCK);
        if (cfd < 0)
            return;
        char buf[65536];
        ssize_t n;
        while ((n = read(cfd, buf, sizeof buf)) > 0)
            in.append(buf, (size_t)n);
        size_t off = 0;
        for (;;) {
            size_t used = 0, len = 0;
            uint8_t type = 0;
            const char *body = nullptr;
            bool bad = false;
            if (!cr::next_message(in.data() + off, in.size() - off, &used, &type, &body, &len, &bad))
                break;
            off += used;
            if (type != cr::kJson)
                continue;
            ops.emplace_back(body, len);
            cr::Json j;
            if (cr::parse_json(ops.back(), &j) && j["op"] == "hello") {
                std::vector<std::pair<std::string, std::string>> kv = {
                    {"ev", cr::json_quote("hello")}, {"proto", "1"}, {"backend", cr::json_quote("id7")},
                    {"targets", cr::json_quote(targets)}, {"repeat", "1"}};
                if (packed)
                    kv.push_back({"always_packed", "1"});
                if (fresh)
                    kv.push_back({"fresh_ms", "1"});
                const std::string h = cr::encode(cr::kJson, cr::json_object(kv));
                if (write(cfd, h.data(), h.size()) != (ssize_t)h.size())
                    std::printf("old renderer: hello not written\n");
            }
        }
        in.erase(0, off);
    }
    /* the last layer op */
    std::string layer_op() const
    {
        for (auto o = ops.rbegin(); o != ops.rend(); ++o)
            if (o->find("\"layer\"") != std::string::npos && o->find("\"kind\"") != std::string::npos)
                return *o;
        return std::string();
    }
    /* The connection ends (the service restarted, as an upgrade does). */
    void hang_up()
    {
        close(cfd);
        cfd = -1;
        in.clear();
        ops.clear();
    }
};

/* Compatibility: the map's layer to a cluster-render whose hello does not
 * take always_packed carries no always_packed field, set or not (with it
 * set, logged once, the map as pan_blocks decides); and by default the
 * field is never sent, so a cluster-render of any age gets the layer it
 * always did. */
static void old_renderer()
{
    for (int packed = 0; packed < 2; packed++) {
        OldRenderer old;
        FeedConfig fc;
        fc.socket = old.path;
        fc.always_packed = packed == 1;
        MapFeed feed(fc);
        feed.set_stream(true, false, Picture::Shown);
        int64_t now = 100000;
        for (int i = 0; i < 400 && old.layer_op().empty(); i++) {
            now += 5;
            old.poll();
            feed.poll(now);
            old.poll();
        }
        const std::string op = old.layer_op();
        ok(packed ? "an older cluster-render: always_packed 1 sends the layer without always_packed"
                  : "always_packed 0: the layer without always_packed",
           !op.empty() && op.find("always_packed") == std::string::npos && op.find("pan_blocks") != std::string::npos);
    }
}

/* always_packed follows each connection's hello: cluster-render upgraded
 * (or downgraded) under a running feed gets the map's layer made again for
 * what it takes, with the one log line when it no longer takes it. */
static void renderer_changed()
{
    for (int up = 0; up < 2; up++) {
        OldRenderer r;
        r.packed = !up;
        FeedConfig fc;
        fc.socket = r.path;
        fc.always_packed = true;
        MapFeed feed(fc);
        feed.set_stream(true, false, Picture::Shown);
        int64_t now = 100000;
        auto run = [&] {
            for (int i = 0; i < 400; i++) {
                now += 5;
                r.poll();
                feed.poll(now);
                r.poll();
            }
        };
        run();
        const bool before = r.layer_op().find("always_packed") != std::string::npos;
        uint64_t seq = 0;
        std::vector<std::string> lines;
        cld::log_lines_since(&seq, &lines);
        lines.clear();
        r.packed = up;
        r.hang_up();
        run();
        const std::string op = r.layer_op();
        cld::log_lines_since(&seq, &lines);
        int logged = 0;
        for (const std::string &line : lines)
            logged += line.find("render: always_packed:") != std::string::npos;
        if (up)
            ok("always_packed: an older cluster-render upgraded under the feed: the layer with always_packed after the "
               "reconnect",
               !before && op.find("\"always_packed\"") != std::string::npos && logged == 0);
        else
            ok("always_packed: cluster-render downgraded under the feed: the layer without always_packed after the "
               "reconnect, logged once",
               before && !op.empty() && op.find("always_packed") == std::string::npos && logged == 1);
    }
}

/* cluster-render upgraded or downgraded under the feed (fresh_ms): after
 * the reconnect the layer made again with fresh_ms, or without it. */
static void renderer_fresh_changed()
{
    for (int up = 0; up < 2; up++) {
        OldRenderer r;
        r.fresh = !up;
        FeedConfig fc;
        fc.socket = r.path;
        MapFeed feed(fc);
        feed.set_stream(true, false, Picture::Shown);
        int64_t now = 100000;
        auto run = [&] {
            for (int i = 0; i < 400; i++) {
                now += 5;
                r.poll();
                feed.poll(now);
                r.poll();
            }
        };
        run();
        const bool before = r.layer_op().find("\"fresh_ms\"") != std::string::npos;
        r.fresh = up;
        r.hang_up();
        run();
        const std::string op = r.layer_op();
        const bool after = op.find("\"fresh_ms\"") != std::string::npos;
        if (up)
            ok("fresh_ms: an older cluster-render upgraded under the feed: the layer with fresh_ms after the reconnect",
               !before && after);
        else
            ok("fresh_ms: cluster-render downgraded under the feed: the layer without fresh_ms after the reconnect",
               before && !op.empty() && !after);
    }
}

/* cluster-render's HUD found to be the F Series one: the HUD feed's
 * connection closed, its next hello with hud:480x240 instead of 800x480:
 * the layer made again inside 480x240; a hello with the same size again
 * leaves it as it is. On 480x240 the map has room to move. */
static void renderer_hud_resized()
{
    OldRenderer r;
    r.targets = "map:1088x480,panel:1920x720,hud:800x480";
    FeedConfig fc;
    fc.socket = r.path;
    fc.target = "hud";
    MapFeed feed(fc);
    feed.set_stream(true, false, Picture::Shown);
    int64_t now = 100000;
    auto run = [&] {
        for (int i = 0; i < 400; i++) {
            now += 5;
            r.poll();
            feed.poll(now);
            r.poll();
        }
    };
    /* the layer op's rect: x + w and y + h */
    auto extent = [](const std::string &op, unsigned *right, unsigned *bottom) {
        cr::Json j;
        if (op.empty() || !cr::parse_json(op, &j))
            return false;
        *right = (unsigned)(std::strtoul(j["x"].c_str(), nullptr, 10) + std::strtoul(j["w"].c_str(), nullptr, 10));
        *bottom = (unsigned)(std::strtoul(j["y"].c_str(), nullptr, 10) + std::strtoul(j["h"].c_str(), nullptr, 10));
        return true;
    };
    run();
    unsigned right = 0, bottom = 0;
    const bool first = extent(r.layer_op(), &right, &bottom);
    ok("HUD resized: the layer first made for 800x480, the kit's fitted box (452x200 at 173,140)",
       first && right == 625 && bottom == 340);
    r.targets = "map:1088x480,panel:1920x720,hud:480x240";
    r.hang_up();
    run();
    const bool second = extent(r.layer_op(), &right, &bottom);
    ok("HUD resized: after the reconnect made again inside 480x240", second && right <= 480 && bottom <= 240);
    ok("HUD resized: 480x240's default box 57 % wide, centred with room around it (273x120 at 103,60, shown "
       "272x120)",
       second && right == 375 && bottom == 180);
    feed.set_hud_offset(-30, 20);
    ok("HUD resized: the map moves on 480x240", feed.hud_offset_x() == -30 && feed.hud_offset_y() == 20);
    feed.set_hud_offset(-800, 800);
    ok("HUD resized: held inside 480x240 (103 left, 60 down at most)",
       feed.hud_offset_x() == -103 && feed.hud_offset_y() == 60);
    feed.set_hud_offset(0, 0);
    const size_t layers = std::count_if(r.ops.begin(), r.ops.end(), [](const std::string &o) {
        return o.find("\"layer\"") != std::string::npos && o.find("\"kind\"") != std::string::npos;
    });
    r.hang_up();
    run();
    const size_t again = std::count_if(r.ops.begin(), r.ops.end(), [](const std::string &o) {
        return o.find("\"layer\"") != std::string::npos && o.find("\"kind\"") != std::string::npos;
    });
    ok("HUD resized: the same size in the next hello: the layer sent once, as it was",
       again == 1 && extent(r.layer_op(), &right, &bottom) && right <= 480 && bottom <= 240 && layers >= 1);
    r.targets = "map:1088x480,panel:1920x720,hud:800x480";
    r.hang_up();
    run();
    ok("HUD resized back to 800x480: the kit's fitted box as before (452x200 at 173,140)",
       extent(r.layer_op(), &right, &bottom) && right == 625 && bottom == 340);
    r.targets = "map:1088x480,panel:1920x720,hud:353x203";
    r.hang_up();
    run();
    ok("HUD of another size (353x203): the kit's fitted box, the whole width (352x156 at 0,23)",
       extent(r.layer_op(), &right, &bottom) && right == 352 && bottom == 179);
}

/* An exclusive alert of another app over a target: every layer under it
 * suspended, still written by the renderer. */
static uint32_t alert_over(cr::Client *c, const char *target)
{
    cr::LayerOptions lo;
    lo.target = target;
    lo.klass = "alert";
    lo.exclusive = true;
    lo.w = lo.h = 64;
    cr::ImageOptions io;
    io.w = io.h = 64;
    const uint32_t a = c->image(lo, io);
    const std::vector<uint8_t> px(64 * 64 * 4, 255);
    c->pixels(a, {}, px.data(), px.size());
    return a;
}

/* Unseen (map_feed.h): the stock map taking the slot, the map parked behind
 * it (no take-over), is not seen; its frames reach the renderer at most once
 * a second, enough that it never stalls, the app told the stock map holds
 * the slot; the stock map gone, the map seen again draws the newest picture
 * first, at once, and takes every frame again. Under another app's
 * exclusive alert, which the renderer keeps writing it under, it is seen.
 * Hidden by a scene host: unseen too (hosting above). MapFeeds: unseen only
 * while every feed that takes frames is: the cluster's parked with the
 * HUD's shown is seen; the HUD giving way to BMW's lists as well, unseen;
 * the cluster's alone, unseen; each feed, unseen, scales and sends at most
 * once a second while the other takes its frames at its rate. */
static void unseen_map()
{
    const uint64_t kStock = 0x01000101;
    const std::vector<uint8_t> f1 = atlas(21), f2 = atlas(22);
    Rig r(false, 6000);
    r.sc.targets[0].take_over_stock = false;
    r.start();
    r.pump(1500, &f1);
    ok("unseen: shown, seen", r.st().state == "showing" && !r.feed->unseen());
    cr::Client app("alerting", r.path);
    r.other = &app;
    const uint32_t a = alert_over(&app, "map");
    r.pump(1000, &f1);
    const unsigned long long under = r.received();
    r.pump(2000, &f1);
    ok("under another app's exclusive alert, still written: seen, every frame reaches the renderer",
       r.st().reason == "under an alert on the cluster" && !r.feed->unseen() && r.received() - under >= 28);
    app.drop(a);
    r.pump(1000, &f1);
    r.other = nullptr;

    r.port.steal(r.sc.targets[0], kStock);
    r.pump(1000, &f1);
    ok("unseen: parked behind the stock map, not seen, the app told why",
       r.feed->unseen() && r.st().state == "starting" && r.st().reason == "the stock map holds the slot");
    const unsigned long long before = r.received();
    r.pump(8000, &f1);   /* 123 frames, at a frame each 65 ms */
    const unsigned long long sent = r.received() - before;
    ok("unseen: no frame, a repeat a second reaches the renderer", sent >= 4 && sent <= 9);
    ok("unseen: past stall_ms, still fed: parked, not stalled",
       r.feed->unseen() && r.st().reason == "the stock map holds the slot");
    r.port.stock_unmap(0x100, kStock);
    for (int step = 0; step < 400 && r.st().state != "showing"; step++)
        r.pump(5);
    r.pump(500, &f1);

    /* The first write when it is seen again: a frame sent as the slot is
     * taken (before the feed knows) is never written, nor the pictures held
     * meanwhile; the newest is, at once. */
    const std::vector<uint8_t> f_pend = atlas(23), f_mid = atlas(24), f_new = atlas(25);
    r.port.steal(r.sc.targets[0], kStock);
    r.spare.assign(f_pend.begin(), f_pend.end());
    r.feed->offer(&r.spare, (uint64_t)r.now, r.now);
    r.pump(1000, &f_mid);
    r.spare.assign(f_new.begin(), f_new.end());
    r.feed->offer(&r.spare, (uint64_t)r.now, r.now);
    bool stale = false;
    const auto drawn = [&r](const std::vector<uint8_t> &f) {
        bool w = false;
        r.drawing("map", f, &w);
        return w;
    };
    ok("unseen: the frames sent and held while parked never written",
       r.feed->unseen() && !drawn(f_pend) && !drawn(f_mid));
    r.port.stock_unmap(0x100, kStock);
    int steps = 0;
    for (; steps < 400 && r.st().state != "showing"; steps++) {
        r.pump(5);
        stale = stale || drawn(f_pend) || drawn(f_mid);
    }
    bool fresh = false;
    for (int step = 0; step < 20 && !fresh; step++) {
        r.pump(5);
        stale = stale || drawn(f_pend) || drawn(f_mid);
        fresh = drawn(f_new);
    }
    ok("seen again: the first picture written is the newest, within 100 ms, never an older one",
       steps < 400 && fresh && !stale && !r.feed->unseen());
    /* Seen again with the producer's picture on its way that never comes:
     * the picture at hand after kAwaitMs. */
    const std::vector<uint8_t> f_hand = atlas(26);
    r.port.steal(r.sc.targets[0], kStock);
    r.pump(1000, &f1);
    r.spare.assign(f_hand.begin(), f_hand.end());
    r.feed->offer(&r.spare, (uint64_t)r.now, r.now);
    r.feed->set_picture_coming(true);
    r.port.stock_unmap(0x100, kStock);
    for (int step = 0; step < 400 && r.st().state != "showing"; step++)
        r.pump(5);
    r.pump(100);
    const bool held_back = !drawn(f_hand);
    r.pump(200);
    r.feed->set_picture_coming(false);
    ok("seen again, the producer's picture on its way never comes: the picture at hand after kAwaitMs",
       held_back && drawn(f_hand));
    const unsigned long long again = r.received();
    r.pump(2000, &f1);
    ok("seen again: every frame reaches the renderer", r.received() - again >= 28 && r.st().state == "showing");

    /* The smallest stall_ms (idle_ms 1000): parked for 5 s (asking for the
     * slot again now and then), kept by repeats, never stalled. */
    {
        Rig q(false, 1000);
        q.sc.targets[0].take_over_stock = false;
        q.start();
        q.pump(1500, &f1);
        q.port.steal(q.sc.targets[0], kStock);
        q.pump(500, &f1);
        bool kept = true;
        int unseen_steps = 0, repeated = 0;
        for (int step = 0; step < 50; step++) {
            const bool was = q.feed->unseen();
            const unsigned long long n = q.received();
            q.pump(100, &f1);
            kept = kept && q.st().state == "starting";
            if (was && q.feed->unseen()) {
                unseen_steps++;
                repeated += q.received() != n;
            }
        }
        ok("unseen, stall_ms 1000: parked 5 s, never stalled, unseen most of it, a repeat every quarter of stall_ms",
           kept && unseen_steps >= 30 && repeated * 100 >= unseen_steps * 30);
    }

    /* MapFeeds, the cluster's and the HUD's */
    Rig b(false, 6000, false, true, true);
    b.feed.reset();
    b.sc.targets[0].take_over_stock = false;
    b.start();
    FeedConfig fc;
    fc.socket = b.path;
    fc.video.level_bits = 0;
    MapFeeds feeds(fc, true, true, 10);
    feeds.set_stream(true, false, Picture::Shown);
    std::vector<uint8_t> spare;
    unsigned seq = 0;
    const auto pump = [&](int64_t ms) {
        for (int64_t t = 0; t < ms; t += 5) {
            b.now += 5;
            if (t % 65 == 0) {
                spare.assign(f1.begin(), f1.end());
                spare[(seq++) % 1088] ^= 0x80;   /* a moving map: each frame another picture */
                feeds.offer(&spare, (uint64_t)b.now, b.now);
            }
            for (int round = 0; round < 400; round++) {
                std::vector<pollfd> fds;
                const size_t first = b.svc->poll_fds(&fds);
                const int n = ::poll(fds.data(), fds.size(), 0);
                b.port.tick(b.now);
                b.svc->after_poll(fds, first, b.now);
                const bool pending = (feeds.cluster() && feeds.cluster()->wants_write()) ||
                                     (feeds.hud_feed() && feeds.hud_feed()->wants_write());
                const bool busy = scaling(feeds, b.now);
                if (busy)
                    usleep(1000);
                feeds.poll(b.now);
                if (round > 0 && n <= 0 && !pending && !busy)
                    break;
            }
        }
    };
    const auto frames_on = [&](const char *target) {
        unsigned long long sum = 0;
        for (const crs::Layer *l : b.svc->compositor().layers()) {
            if (b.svc->slots().targets()[l->target()].name != target || std::string(l->kind()) != "video")
                continue;
            unsigned long long n[4] = {};
            std::sscanf(l->stats().c_str(), "%llu sent, %llu unchanged, %llu within threshold, %llu superseded",
                        &n[0], &n[1], &n[2], &n[3]);
            sum += n[0] + n[1] + n[2] + n[3];
        }
        return sum;
    };
    pump(2000);
    ok("MapFeeds: both shown, seen", !feeds.unseen() && feeds.status("d").state == "showing" &&
                                         feeds.status("d").hud_state == "showing");
    b.port.steal(b.sc.targets[0], kStock);
    pump(1000);
    unsigned long long m0 = frames_on("map"), h0 = frames_on("hud");
    pump(4000);
    const unsigned long long map_sent = frames_on("map") - m0, hud_sent = frames_on("hud") - h0;
    ok("MapFeeds: the cluster's parked, the HUD's shown: seen",
       !feeds.unseen() && feeds.cluster()->unseen() && !feeds.hud_feed()->unseen());
    ok("MapFeeds: the unseen cluster's a repeat a second, the HUD's frames at hud_fps",
       map_sent >= 2 && map_sent <= 6 && hud_sent >= 30);
    b.port.stock_map(0x322, 0x01000322);   /* BMW's list on the HUD: it gives way */
    pump(1000);
    m0 = frames_on("map");
    h0 = frames_on("hud");
    pump(4000);
    ok("MapFeeds: the HUD giving way to BMW's list too: unseen", feeds.unseen() && feeds.hud_feed()->unseen());
    const unsigned long long hud_unseen = frames_on("hud") - h0;
    ok("MapFeeds: the unseen HUD scales nothing, a repeat a second", hud_unseen >= 2 && hud_unseen <= 6);
    feeds.set_hud_width(60);   /* a new layer at the new size, its target's state unchanged */
    pump(1000);
    h0 = frames_on("hud");
    pump(3000);
    ok("MapFeeds: the HUD resized while giving way: its new layer unseen, once a second",
       feeds.hud_feed()->unseen() && frames_on("hud") - h0 >= 2 && frames_on("hud") - h0 <= 5);
    b.port.stock_unmap(0x322, 0x01000322);
    pump(3000);
    ok("MapFeeds: the list gone, the HUD back: seen", !feeds.unseen() && !feeds.hud_feed()->unseen() &&
                                                       feeds.status("d").hud_state == "showing");
    feeds.set_hud(false);
    pump(500);
    ok("MapFeeds: the cluster's alone, parked: unseen", feeds.unseen());
    b.port.stock_unmap(0x100, kStock);
    pump(1000);
    ok("MapFeeds: the stock map gone: seen, showing", !feeds.unseen() && feeds.status("d").state == "showing");
    feeds.set_cluster(false);
    ok("MapFeeds: neither: not unseen (no pictures at all)", !feeds.unseen() && !feeds.wants_frames());
}

/* The image layer of the turn card, if the renderer has one. */
static const crs::Layer *card_layer(Rig *r)
{
    for (const crs::Layer *l : r->svc->compositor().layers())
        if (std::string(l->kind()) == "image")
            return l;
    return nullptr;
}

/* The turn card (MapFeed::set_card): an image layer over the map at its
 * place in the picture, which never asks for the slot, holds it or holds
 * BMW's turn box; no layer while the map is hidden or its video stalled,
 * so a stalled video releases the slot with the card set; gone when
 * cleared; the map's own state as it was throughout. */
static void turn_card()
{
    const std::vector<uint8_t> f = atlas(21);
    Rig r;
    r.pump(1500, &f);
    Maneuver m;
    m.kind = Maneuver::Left;
    m.distance = "200 m";
    m.road = "Av. Brasil";
    std::vector<uint8_t> card;
    render_turn_card(m, &card);
    r.feed->set_card(&card, kTurnCardW, kTurnCardH, kTurnCardX, kTurnCardBottomY);
    r.pump(500, &f);
    const crs::Layer *c = card_layer(&r);
    ok("turn card: an image layer over the map, 360x56 where it was put, shown, the map still showing",
       c && c->params.visible && c->params.rect.x == kTurnCardX && c->params.rect.y == kTurnCardBottomY &&
           c->params.rect.w == 360 && c->params.rect.h == 56 && c->params.z == 1 && r.st().state == "showing" &&
           r.feed->card_drawn());
    ok("turn card: it neither asks for nor holds the slot, BMW's turn box or the target over pop-ups",
       c && !c->params.contend && c->params.guide_hold && c->params.yield);
    crs::FakeGraph *g = r.gpu.graph("map");
    bool pixels = false;
    if (g)
        for (const auto &kv : g->shown.buffers)
            pixels = pixels || kv.second.px == card;
    ok("turn card: its pixels in the map's scene", pixels);
    m.distance = "150 m";
    std::vector<uint8_t> next;
    render_turn_card(m, &next);
    r.feed->set_card(&next, kTurnCardW, kTurnCardH, kTurnCardX, kTurnCardBottomY);
    r.pump(1000, &f);
    pixels = false;
    for (const auto &kv : g->shown.buffers)
        pixels = pixels || kv.second.px == next;
    ok("turn card: another distance replaces the pixels, the same layer", pixels && card_layer(&r) == c);
    r.feed->set_card(&next, kTurnCardW, kTurnCardH, kTurnCardX, kTurnCardTopY);
    r.pump(300, &f);
    c = card_layer(&r);
    ok("turn card: moved to the top", c && c->params.rect.y == kTurnCardTopY && c->params.visible);
    /* below the arrow the compact one: another shape, a new layer */
    std::vector<uint8_t> low;
    render_turn_card(m, &low, true);
    r.feed->set_card(&low, kTurnCardW, kTurnCardCompactH, kTurnCardX, kTurnCardBottomY);
    r.pump(300, &f);
    c = card_layer(&r);
    ok("turn card: the compact one below the arrow, its own height, shown",
       c && c->params.rect.y == kTurnCardBottomY && c->params.rect.h == (int)kTurnCardCompactH && c->params.visible);
    r.feed->set_card(&next, kTurnCardW, kTurnCardH, kTurnCardX, kTurnCardTopY);
    r.pump(300, &f);
    c = card_layer(&r);
    ok("turn card: and back at the top, two lines again",
       c && c->params.rect.y == kTurnCardTopY && c->params.rect.h == 56 && c->params.visible);
    r.feed->set_stream(true, false, Picture::Blank);
    r.pump(300, &f);
    ok("turn card: no layer while the map is hidden", !card_layer(&r) && !r.feed->card_drawn() && r.st().state == "idle");
    r.feed->set_stream(true, false, Picture::Shown);
    r.pump(1500, &f);
    c = card_layer(&r);
    ok("turn card: shown again with the map", c && c->params.visible && r.st().state == "showing");
    /* The video stalls (no frame for stall_ms) with the card set: the card
     * goes, so nothing keeps the slot, which the map releases after its
     * linger; frames again bring both back. */
    const int releases = r.port.releases;
    r.pump(6100);
    ok("turn card: the video stalled: no card layer, the map idle", !card_layer(&r) && !r.feed->card_drawn() && r.st().state == "idle");
    r.pump(2000);
    ok("turn card: the video stalled: the slot released", r.port.releases > releases && r.st().state == "idle");
    r.pump(2500, &f);
    c = card_layer(&r);
    ok("turn card: frames again: the map and its card back", c && c->params.visible && r.st().state == "showing" && r.feed->card_drawn());
    r.feed->set_card(nullptr, 0, 0, 0, 0);
    r.pump(300, &f);
    ok("turn card: cleared, no layer, the map still showing",
       !card_layer(&r) && !r.feed->card_drawn() && r.st().state == "showing");
}

int main()
{
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, nullptr, _IONBF, 0);
    hosting();
    layers_hosting();
    hosted_wake();
    vpp_hosting();
    always_packed_map();
    old_renderer();
    renderer_changed();
    renderer_fresh_changed();
    renderer_hud_resized();
    unseen_map();
    turn_card();
    Rig r;
    r.pump(100);
    const crs::Layer *l = r.map_layer();
    ok("connected: one contending content layer on the map target, covering the 1088x480 slot",
       l && l->target() == 0 && l->params.contend && l->params.klass == crs::Klass::Content && l->params.rect.x == 0 &&
           l->params.rect.y == 0 && l->params.rect.w == 1088 && l->params.rect.h == 480);
    ok("no frame yet: idle, and the slot is not asked for", r.st().state == "idle" && r.port.requests == 0);

    const std::vector<uint8_t> f1 = atlas(1);
    r.pump(20, &f1);
    ok("the first frame asks for the slot: starting", r.st().state == "starting" && r.port.requests == 1);
    r.pump(1100, &f1);
    crs::FakeGraph *g = r.gpu.graph("map");
    bool drawn = false;
    if (g)
        for (const auto &kv : g->shown.buffers)
            drawn = drawn || (kv.second.f == crs::TexFormat::R8 && kv.second.px == f1);
    ok("granted: showing, with the decoded frame in the slot's scene",
       r.st().state == "showing" && drawn && r.st().page.find("map — ") == 0);
    ok("the status line counts the frames handed over", r.st().page.find("15 frames/s") != std::string::npos);
    const std::string lost = "Stream lost";   /* until the layer stalls */
    ok("showing carries the stream's reason", r.feed->status("decode", lost).state == "showing" &&
                                                  r.feed->status("decode", lost).reason == lost &&
                                                  r.feed->status("decode", lost).stream_reason);

    r.port.steal(r.sc.targets[0]);
    r.pump(20, &f1);
    ok("the stock map takes the slot: starting, with that reason",
       r.st().state == "starting" && r.st().reason == "the stock map holds the slot");
    r.pump(2200, &f1);
    const crs::SlotInfo *ours = r.port.row(0x100, 0x010004f0), *stock = r.port.row(0x100, 0x01000101);
    ok("the map contends: it takes the stock map over and is shown, the stock map parked behind it",
       r.st().state == "showing" && r.port.requests == 2 && r.port.taken_over.size() == 1 &&
           r.port.taken_over[0] == 0x01000101 && ours && ours->map_status == 1 && stock && stock->map_status == 3);

    /* Many frames between two writes: only the newest is drawn. */
    const std::vector<uint8_t> f2 = atlas(2), f3 = atlas(3);
    std::vector<uint8_t> b2 = f2, b3 = f3;
    r.feed->offer(&b2, 2, r.now);
    r.feed->offer(&b3, 3, r.now);
    /* b2 takes the place of the frame sent last, whose buffer comes back. For b3, the returned buffer is
     * either an earlier frame's recycled buffer (when f2 went out via shared memory or a large socket buffer)
     * or a fresh buffer when f2 is still queued on the socket (client.h, frame()). Never a copy of f3. */
    ok("a frame is taken without a copy: an earlier frame's buffer comes back, then one of them or a new one",
       b2.size() == f2.size() && b3.size() == f3.size() && b2 == f1 && b3 != f3);
    r.pump(200);
    g = r.gpu.graph("map");
    bool newest = false, stale = false;
    for (const auto &kv : g->shown.buffers)
        if (kv.second.f == crs::TexFormat::R8) {
            newest = newest || kv.second.px == f3;
            stale = stale || kv.second.px == f2;
        }
    ok("frames faster than the writes: the newest is drawn", newest && !stale);

    const int releases = r.port.releases;
    r.pump(6100);
    ok("frames stop: idle after stall_ms", r.st().state == "idle");
    const std::string waiting = "Stream lost";
    ok("idle while the stream is live carries the stream's reason", r.feed->status("decode", waiting).reason == waiting);
    r.pump(2000);   /* the fade out, then the linger */
    ok("and the slot is released after the linger",
       r.port.releases > releases && !r.port.row(0x100, 0x010004f0));

    r.svc.reset();
    r.pump(100);
    ok("the renderer gone: starting while it may be starting", r.st().state == "starting" &&
                                                               r.st().reason == "waiting for the cluster renderer");
    r.pump(15000);
    ok("still gone 15 s on: an error the app shows", r.st().state == "error" &&
                                                     r.st().reason == "cluster renderer not reachable");
    r.start();
    r.pump(3000, &f1);
    ok("it comes back: the map layer made again, showing with the next frames",
       r.map_layer() && r.st().state == "showing");

    /* the governor counts evidence seen while writes go */
    r.svc->compositor().governor().activity(r.now);
    r.svc->compositor().governor().evidence(crs::Evidence::LinkStall, r.now);
    r.svc->compositor().governor().evidence(crs::Evidence::LinkStall, r.now);
    r.pump(100, &f1);
    ok("a lowered shared upload cap shows on the status line",
       r.st().page.find("upload cap 5000 KB/s") != std::string::npos);
    ok("the status carries the cap and why",
       r.st().upload_cap_kb == 5000 && r.st().upload_reason.find("lowered from 5500 KB/s") == 0 &&
           r.st().upload_reason.find("heartbeat replies silent") != std::string::npos);
    /* A minute of healthy upload raises it back to the ceiling, which the
     * status line leaves out. */
    for (int s = 0; s < 62; s++) {
        r.svc->compositor().governor().activity(r.now);
        r.pump(1000, &f1);
    }
    ok("back at the ceiling after healthy upload: the cap leaves the status line, its reason stays",
       r.st().upload_cap_kb == 5500 && r.st().page.find("upload cap") == std::string::npos &&
           r.st().upload_reason.find("raised from 5000 KB/s") == 0);
    /* the stream's liveness drives the layer, whatever the frames do */
    const int before = r.port.releases;
    r.feed->set_stream(false, false, Picture::Shown);
    r.pump(2000, &f1);   /* the fade out, then the linger */
    stock = r.port.row(0x100, 0x01000101);
    ok("the stream not live: the layer hidden, idle, and the slot released, the parked stock map shown",
       r.map_layer() && !r.map_layer()->params.visible && r.st().state == "idle" && r.port.releases > before &&
           !r.port.row(0x100, 0x010004f0) && stock && stock->map_status == 1);
    ok("and no stream reason", r.feed->status("decode", waiting).reason.empty());
    r.feed->set_stream(true, false, Picture::Shown);
    r.pump(1200, &f1);
    ok("live again: visible and showing with the frames", r.map_layer()->params.visible && r.st().state == "showing");
    r.feed->set_stream(true, true, Picture::Blank);
    r.pump(100, &f1);
    ok("frozen: hidden, and the status says why",
       !r.map_layer()->params.visible && r.st().state == "frozen" && r.st().reason == "the phone's cluster stream froze");
    r.feed->set_stream(true, false, Picture::Shown);
    r.pump(1200, &f1);
    ok("no longer frozen: shown again", r.map_layer()->params.visible && r.st().state == "showing");

    Rig h;
    h.feed->set_stream(false, false, Picture::None);
    h.svc.reset();
    h.start();
    h.pump(3000, &f1);
    ok("a layer made while the stream is not live is hidden: idle, the slot not asked for",
       h.map_layer() && !h.map_layer()->params.visible && h.st().state == "idle" && h.port.requests == 0);

    /* The stream's own pictures, from a stream start with the stock map up. */
    std::vector<uint8_t> black(1088 * 720, 128);
    std::fill(black.begin(), black.begin() + 1088 * 480, 16);
    Rig b(true, 60000);
    b.port.stock_map(0x100, 0x01000101);
    b.pump(100);
    ok("blank start: live, no frame yet: idle, no reason, the slot not asked for",
       b.st().state == "idle" && b.st().reason.empty() && b.port.requests == 0);
    b.pump(2000, &black, 20);   /* the car's start: about 100 blank frames in 2 s */
    b.pump(60000);              /* then a pause */
    const crs::SlotInfo *stock_b = b.port.row(0x100, 0x01000101);
    ok("blank start: the burst and a minute's pause never ask for the slot; the stock map stays",
       b.port.requests == 0 && !b.port.row(0x100, 0x010004f0) && stock_b && stock_b->map_status == 1 &&
           b.map_layer() && !b.map_layer()->params.visible);
    ok("blank start: idle, and the app told it waits for the phone's map",
       b.st().state == "idle" && b.st().reason == MapFeed::kWaiting && !b.st().stream_reason &&
           b.st().reason == "Waiting for the phone's map");
    ok("blank start: a lost stream's reason comes first",
       b.feed->status("decode", lost).reason == lost && b.feed->status("decode", lost).stream_reason);
    b.pump(5, &f1);   /* one non-blank frame, then nothing */
    b.pump(1500);
    g = b.gpu.graph("map");
    drawn = false;
    if (g)
        for (const auto &kv : g->shown.buffers)
            drawn = drawn || (kv.second.f == crs::TexFormat::R8 && kv.second.px == f1);
    stock_b = b.port.row(0x100, 0x01000101);
    ok("first picture: the slot asked for once, the stock map taken over, that frame shown",
       b.st().state == "showing" && drawn && b.port.requests == 1 && b.port.taken_over.size() == 1 && stock_b &&
           stock_b->map_status == 3);
    for (int spell = 0; spell < 6; spell++) {
        b.pump(9000, &black, 1000);   /* a blank frame a second for 9 s */
        b.pump(5, &f1);
    }
    ok("blank spells of 9 s between pictures: showing throughout, the slot not asked for again",
       b.st().state == "showing" && b.port.requests == 1 && b.map_layer()->params.visible);
    const int rel_b = b.port.releases;
    b.pump(5, &black);   /* one blank frame, then nothing */
    b.pump(9900);
    ok("one blank frame, then nothing: the map stays until blank_ms",
       b.st().state == "showing" && b.port.releases == rel_b);
    b.pump(2500);   /* blank_ms, then the fade out and the linger */
    stock_b = b.port.row(0x100, 0x01000101);
    ok("blank for blank_ms: hidden, the slot given back, the stock map shown, the app told it waits for the phone's map",
       !b.map_layer()->params.visible && b.port.releases > rel_b && !b.port.row(0x100, 0x010004f0) && stock_b &&
           stock_b->map_status == 1 && b.st().state == "idle" && b.st().reason == MapFeed::kWaiting);
    b.pump(5, &f1);
    b.pump(1500);
    ok("the next picture takes the slot again", b.st().state == "showing" && b.port.requests == 2);

    Rig fz(true, 60000);
    fz.port.stock_map(0x100, 0x01000101);
    fz.pump(31000, &black, 65);   /* blank at 15 fps from the start */
    ok("blank at full rate from the start: frozen after 30 s, the slot never asked for",
       fz.st().state == "frozen" && fz.port.requests == 0 && !fz.map_layer()->params.visible);

    Rig lf(true, 60000);
    lf.live_stall_ms = 6000;
    lf.port.stock_map(0x100, 0x01000101);
    lf.pump(100);
    bool every = true;
    for (int k = 0; k < 3; k++) {
        lf.pump(5, &f1);   /* one frame, then nothing for 10 s */
        lf.pump(1500);
        every = every && lf.st().state == "showing" && lf.map_layer()->params.visible;
        lf.pump(8500);
        every = every && lf.st().state == "idle";
    }
    ok("live through a recent frame: a static map's frame every 10 s is shown each time it makes the stream live",
       every && lf.port.requests == 3);

    Rig nl(true, 60000);
    nl.port.stock_map(0x100, 0x01000101);
    nl.pump(1500, &f1);
    ok("reconnect: the first stream shows", nl.st().state == "showing" && nl.port.requests == 1);
    uint64_t seq = 0;
    std::vector<std::string> lines;
    cld::log_lines_since(&seq, &lines);
    lines.clear();
    nl.live = false;   /* the connection ends */
    nl.pump(2000);
    nl.pump(5, &f1);   /* the ended stream's last frame, still on its way */
    nl.pump(200, &black, 20);
    nl.pump(3500);
    nl.live = true;   /* the next connection */
    nl.pump(1500);
    const crs::SlotInfo *stock_nl = nl.port.row(0x100, 0x01000101);
    ok("reconnect: a frame decoded after the end, the next stream live seconds later: idle, hidden, the stock map shown",
       nl.st().state == "idle" && nl.st().reason.empty() && !nl.map_layer()->params.visible &&
           nl.port.requests == 1 && stock_nl && stock_nl->map_status == 1);
    cld::log_lines_since(&seq, &lines);
    int not_live = 0;
    for (const std::string &line : lines)
        not_live += line.find("cluster stream is not live") != std::string::npos;
    ok("reconnect: the stream ending is logged once, whatever frames still come", not_live == 1);
    nl.live = false;
    nl.pump(2000);
    nl.pump(5, &f1);
    nl.pump(500);
    nl.live = true;   /* a new stream's first frame, decoded before its connection is read */
    nl.pump(1500);
    ok("reconnect: a frame decoded just before the stream is live takes the slot",
       nl.st().state == "showing" && nl.port.requests == 2);

    StatusLog sl;
    FeedStatus a;
    a.state = "showing";
    a.target = "map";
    a.page = "map — 15 frames/s";
    int64_t t = 1000000;
    ok("status log: the first status", sl.due(a, t));
    a.page = "map — 14 frames/s";
    a.upload_cap_kb = 5500;
    a.upload_reason = "slow flushes";
    ok("status log: not for the page or the upload cap", !sl.due(a, t));
    a.reason = "Stream lost";
    a.stream_reason = true;
    ok("status log: the stream's reason", sl.due(a, t));
    a.reason.clear();
    a.stream_reason = false;
    ok("status log: the stream whole again within 10 s waits", !sl.due(a, t + 2000));
    a.reason = "Stream lost";
    a.stream_reason = true;
    ok("status log: so does its next loss; the logged reason is the same, nothing to log",
       !sl.due(a, t + 4000) && !sl.due(a, t + 10000));
    a.reason.clear();
    a.stream_reason = false;
    ok("status log: a change still standing 10 s after the last such line is logged",
       !sl.due(a, t + 9000) && sl.due(a, t + 10500));
    a.state = "idle";
    a.reason = "Stream lost";
    a.stream_reason = true;
    ok("status log: a state change is logged at once, with its reason", sl.due(a, t + 11000));
    a.state = "starting";
    a.reason = "the stock map holds the slot";
    a.stream_reason = false;
    ok("status log: a state and reason", sl.due(a, t + 11100));
    ok("status log: the same again is not", !sl.due(a, t + 11200));
    a.reason = "another app holds the slot";
    ok("status log: a reason of the feed's own alone, at once", sl.due(a, t + 11300));
    a.target = "panel";
    ok("status log: a target alone", sl.due(a, t + 11400));

    guide_hold();
    show_off();
    only_what_is_needed();
    hud_and_cluster_share();
    {   /* (its own scope: the names of the rest of main) */
    /* ---- MapFeeds: the cluster, and the HUD's copy when it is on ---- */
    Rig b(false, 6000, false, true, true);
    b.feed.reset();   /* the rig's single feed is not used here */
    b.sc.targets[2].share = true;
    b.start();
    FeedConfig bfc;
    bfc.socket = b.path;
    bfc.video.level_bits = 0;
    MapFeeds feeds(bfc, true, false, 10);
    feeds.set_stream(true, false, Picture::Shown);
    std::vector<uint8_t> bspare, boffered;
    bool hud_asked = false;
    /* vary: each frame differs from the one before (a moving map); a frame
     * the same as the last offered goes as a repeat, as the producer hands
     * it over */
    const auto bpump = [&](int64_t ms, const std::vector<uint8_t> *frame, bool vary = false) {
        for (int64_t t = 0; t < ms; t += 5) {
            b.now += 5;
            if (frame && t % 65 == 0) {
                bspare.assign(frame->begin(), frame->end());
                if (vary)
                    bspare[(size_t)(t / 65) % 1088] ^= 0x80;
                if (bspare == boffered) {
                    feeds.repeat((uint64_t)b.now, b.now);
                } else {
                    boffered = bspare;
                    feeds.offer(&bspare, (uint64_t)b.now, b.now);
                }
            }
            for (int round = 0; round < 400; round++) {
                std::vector<pollfd> fds;
                const size_t first = b.svc->poll_fds(&fds);
                const int n = ::poll(fds.data(), fds.size(), 0);
                b.port.tick(b.now);
                b.svc->after_poll(fds, first, b.now);
                const bool pending = (feeds.cluster() && feeds.cluster()->wants_write()) || (feeds.hud_feed() && feeds.hud_feed()->wants_write());
                const bool busy = scaling(feeds, b.now);
                if (busy)
                    usleep(1000);
                feeds.poll(b.now);
                hud_asked = hud_asked || b.svc->slots().requested(2);
                if (round > 0 && n <= 0 && !pending && !busy)
                    break;
            }
        }
    };
    const auto layer_on = [&](int target) -> const crs::Layer * {
        for (const crs::Layer *x : b.svc->compositor().layers())
            if (x->target() == target)
                return x;
        return nullptr;
    };
    const auto shown_r8 = [&](const char *target, const std::vector<uint8_t> &px) {
        crs::FakeGraph *g = b.gpu.graph(target);
        bool on = false;
        if (g)
            for (const auto &kv : g->shown.buffers)
                on = on || (kv.second.f == crs::TexFormat::R8 && kv.second.px == px);
        return on;
    };
    bpump(1500, &f1);
    ok("HUD off (the default): the map on the cluster, no HUD feed, layer or request",
       layer_on(0) && shown_r8("map", f1) && !feeds.hud_feed() && !layer_on(2) && !hud_asked &&
           feeds.status("decode").state == "showing" && feeds.status("decode").hud_state == "off" && !feeds.status("decode").hud);
    ok("HUD off: no hud scene ever published", !b.gpu.graph("hud"));

    feeds.set_hud(true);
    bpump(1500, &f1);
    /* the HUD shows the map smaller: its frame is scaled on the head unit */
    AtlasScaler ref;
    std::vector<uint8_t> f1_hud;
    ref.configure(1088, 480, 452, 200, 2);   /* FeedConfig::scaled_level_bits */
    ref.set_corner_radius(200 / 12);         /* FeedConfig::hud_round_corners */
    ref.set_black_background(true);          /* FeedConfig::hud_black_background */
    ref.scale(f1.data(), &f1_hud);
    const crs::Layer *bh = layer_on(2);
    ok("HUD on: a layer on each target, the frame on the cluster whole and on the HUD scaled to 452x200, showing",
       layer_on(0) && bh && shown_r8("map", f1) && shown_r8("hud", f1_hud) && feeds.status("decode").state == "showing" &&
           feeds.status("decode").hud_state == "showing" && feeds.status("decode").target == "map");
    ok("HUD on: its map fitted inside its 800x480 scene",
       bh && bh->params.rect.w <= 800 && bh->params.rect.h <= 480 && bh->params.rect.x + bh->params.rect.w <= 800);
    {
        const uint64_t before = feeds.hud_feed()->scaled_frames();
        bpump(2000, &f2, true);
        const uint64_t scaled = feeds.hud_feed()->scaled_frames() - before;
        char name[160];
        std::snprintf(name, sizeof name, "HUD on: at most 10 frames a second while the cluster takes 15 (%llu in 2 s)",
                      (unsigned long long)scaled);
        ok(name, scaled >= 15 && scaled <= 21);
        /* one more frame right after a HUD frame went, then none: it is not
         * due yet, and still reaches the HUD */
        const auto hud_px = [&]() {
            crs::FakeGraph *g = b.gpu.graph("hud");
            std::vector<uint8_t> px;
            if (g)
                for (const auto &kv : g->shown.buffers)
                    if (kv.second.f == crs::TexFormat::R8)
                        px = kv.second.px;
            return px;
        };
        const std::vector<uint8_t> before_last = hud_px(), f3 = atlas(3);
        bspare.assign(f3.begin(), f3.end());
        boffered = f3;
        feeds.offer(&bspare, (uint64_t)b.now, b.now);
        bpump(600, nullptr);
        ok("HUD on: the newest frame, offered between two HUD frames, reaches the HUD once the stream stops",
           shown_r8("map", f3) && !before_last.empty() && hud_px() != before_last);
        const uint64_t still_from = feeds.hud_feed()->scaled_frames();
        bpump(8000, &f3);   /* past the layers' stall_ms (6 s) */
        const crs::Layer *hs = layer_on(2);
        std::string why;
        ok("HUD on, a still map: the same frame not scaled again, the HUD layer kept fed past its stall time",
           feeds.hud_feed()->scaled_frames() == still_from && shown_r8("map", f3) && hs &&
               b.svc->compositor().state(hs->id(), &why) == crs::LayerState::Shown &&
               feeds.status("decode").hud_state == "showing");
    }


    /* ---- the HUD map's size ---- */
    const crs::Layer *hl = layer_on(2);
    const unsigned default_w = hl ? hl->params.rect.w : 0;
    ok("the default HUD map is the kit's fitted box, narrower than the HUD", hl && default_w > 0 && default_w < 800);
    feeds.set_hud_width(100);
    bpump(300, &f2);
    hl = layer_on(2);
    ok("100 %: held to the widest, 85 % (680x300), the picture's shape kept, centred",
       hl && hl->params.rect.w == 680 && hl->params.rect.h == 300 && hl->params.rect.x == 60 && hl->params.rect.y == 90 &&
           feeds.status("decode").hud_width_pct == 85);
    feeds.set_hud_width(40);
    bpump(300, &f2);
    hl = layer_on(2);
    ok("40 %: resized live, centred", hl && hl->params.rect.w == 320 && hl->params.rect.h == 140 &&
                                      hl->params.rect.x == 240 && hl->params.rect.y == 169);
    /* the frame goes at the size it is shown: 320x140, 67,200 B instead of 783,360 */
    crs::FakeGraph *g40 = b.gpu.graph("hud");
    bool small = false;
    if (g40)
        for (const auto &kv : g40->shown.buffers)
            small = small || (kv.second.f == crs::TexFormat::R8 && kv.second.px.size() == 320u * 210);
    ok("40 %: the HUD's texture is the scaled frame, 320x140 (67,200 B)", small);
    ok("the size leaves the cluster's map alone", layer_on(0) && layer_on(0)->params.rect.w == 1088);
    feeds.set_hud(false);
    bpump(2500, &f2);
    ok("HUD off again: its layer gone, the cluster's map as it was", !layer_on(2) && layer_on(0) && shown_r8("map", f2));
    feeds.set_hud(true);
    bpump(2500, &f2);
    ok("a HUD feed made later takes the size", layer_on(2) && layer_on(2)->params.rect.w == 320);
    feeds.set_hud_width(0);
    bpump(300, &f2);
    ok("0: back to the default box", layer_on(2) && layer_on(2)->params.rect.w == default_w);

    /* ---- where the HUD map is ---- */
    feeds.set_hud_width(40);
    bpump(300, &f2);
    const crs::Layer *at40 = layer_on(2);
    const uint32_t ref40 = at40 ? at40->id() : 0;
    feeds.set_hud_offset(100, -50);
    bpump(300, &f2);
    hl = layer_on(2);
    ok("moved: 100 right, 50 up from the centre (240,169 -> 340,119)", hl && hl->params.rect.x == 340 && hl->params.rect.y == 119 &&
                                                                          hl->params.rect.w == 320 && hl->params.rect.h == 140);
    ok("moved: the same layer, only its place changed (no new texture)", hl && hl->id() == ref40);
    ok("moved: the status carries the offset", feeds.status("decode").hud_offset_x == 100 && feeds.status("decode").hud_offset_y == -50);
    feeds.set_hud_offset(800, 800);
    bpump(300, &f2);
    hl = layer_on(2);
    ok("moved too far: held inside the HUD (its bottom right corner)",
       hl && hl->params.rect.x + hl->params.rect.w == 800 && hl->params.rect.y + hl->params.rect.h >= 479 && hl->params.rect.y + hl->params.rect.h <= 480);
    ok("moved too far: the offset reported as far as it goes (240,170 for 320x140)",
       feeds.status("decode").hud_offset_x == 240 && feeds.status("decode").hud_offset_y == 170);
    feeds.set_hud_offset(-800, -800);
    bpump(300, &f2);
    hl = layer_on(2);
    ok("moved too far the other way: the top left corner", hl && hl->params.rect.x == 0 && hl->params.rect.y == 0);
    feeds.set_hud_offset(-30, 20);
    feeds.set_hud_width(60);
    bpump(300, &f2);
    hl = layer_on(2);
    ok("resized while moved: the new size, still moved (60 %: 480x211 centred at 160,134, so 130,154)",
       hl && hl->params.rect.w == 480 && hl->params.rect.x == 130 && hl->params.rect.y == 154);
    feeds.set_hud_offset(200, 0);
    feeds.set_hud_width(85);
    bpump(300, &f2);
    feeds.set_hud_width(40);
    bpump(300, &f2);
    hl = layer_on(2);
    ok("moved, made larger (held to 60 px) and smaller again: back where it was asked (240+200 = 440)",
       hl && hl->params.rect.x == 440 && feeds.status("decode").hud_offset_x == 200);
    feeds.set_hud_offset(-30, 20);
    feeds.set_hud_width(60);
    bpump(300, &f2);
    ok("the offset leaves the cluster's map alone", layer_on(0) && layer_on(0)->params.rect.x == 0 && layer_on(0)->params.rect.y == 0);
    feeds.set_hud_offset(0, 0);
    feeds.set_hud_width(0);

    /* ---- the HUD map over BMW's pop-ups ---- */
    bpump(300, &f2);
    ok("by default the HUD map gives way (its layer's yield 1)",
       layer_on(2) && layer_on(2)->params.yield && !feeds.status("decode").hud_keep_shown);
    b.port.stock_map(0x322, 0x01000251);   /* the media source list on the HUD */
    bpump(300, &f2);
    ok("by default: a list on the HUD releases the HUD map",
       b.svc->slots().status(2).state == crs::TargetState::Waiting);
    const uint32_t yield_ref = layer_on(2) ? layer_on(2)->id() : 0;
    feeds.set_hud_keep_shown(true);
    bpump(2500, &f2);
    ok("kept shown: the same layer with yield 0, shown over the list, the status says so",
       layer_on(2) && layer_on(2)->id() == yield_ref && !layer_on(2)->params.yield &&
           b.svc->slots().status(2).state == crs::TargetState::Shown && feeds.status("decode").hud_keep_shown);
    ok("kept shown: the cluster's map layer untouched", layer_on(0) && layer_on(0)->params.yield);
    feeds.set_hud(false);
    bpump(2500, &f2);
    feeds.set_hud(true);
    bpump(2500, &f2);
    ok("a HUD feed made later keeps it shown", layer_on(2) && !layer_on(2)->params.yield &&
                                                 b.svc->slots().status(2).state == crs::TargetState::Shown);
    feeds.set_hud_keep_shown(false);
    bpump(300, &f2);
    ok("giving way again: released for the list", layer_on(2) && layer_on(2)->params.yield &&
                                                     b.svc->slots().status(2).state == crs::TargetState::Waiting);
    b.port.stock_unmap(0x322, 0x01000251);
    bpump(2500, &f2);
    ok("the list gone: the HUD map shown again", b.svc->slots().status(2).state == crs::TargetState::Shown);

    /* ---- where the map shows: the cluster, the HUD, both, neither ---- */
    {
        const std::vector<uint8_t> f4 = atlas(4), f5 = atlas(5);
        feeds.set_cluster(false);
        bool map_asked = false;
        for (int k = 0; k < 100; k++) {   /* the map's linger (1.5 s) and fade first */
            bpump(50, &f4, true);
            map_asked = map_asked || (k > 50 && b.svc->slots().requested(0));
        }
        FeedStatus st = feeds.status("decode");
        ok("the HUD alone: no cluster feed or map layer, the map target let go, the HUD showing, status off/on",
           !feeds.cluster() && !layer_on(0) && !map_asked && layer_on(2) && feeds.wants_frames() && st.state == "off" &&
               !st.cluster && st.hud && st.hud_state == "showing");
        const uint64_t alone_from = feeds.hud_feed()->scaled_frames();
        bpump(2000, &f4, true);
        const uint64_t alone = feeds.hud_feed()->scaled_frames() - alone_from;
        char name[160];
        std::snprintf(name, sizeof name, "the HUD alone: its frames taken without a copy, at most 10 a second (%llu in 2 s)",
                      (unsigned long long)alone);
        ok(name, alone >= 15 && alone <= 21);
        feeds.set_hud(false);
        bpump(2500, &f4, true);
        st = feeds.status("decode");
        ok("neither: no feed, no layer, no frames wanted, status off/off",
           !feeds.cluster() && !feeds.hud_feed() && !layer_on(0) && !layer_on(2) && !feeds.wants_frames() &&
               st.state == "off" && st.hud_state == "off" && !st.cluster && !st.hud);
        bspare.assign(f4.begin(), f4.end());
        feeds.offer(&bspare, 1, b.now);
        ok("neither: an offered frame goes nowhere", !layer_on(0) && !layer_on(2));
        feeds.set_cluster(true);
        bpump(1500, &f5);
        ok("the cluster on again: its layer back, the next frame shown, the HUD still off",
           layer_on(0) && shown_r8("map", f5) && !layer_on(2) && feeds.status("decode").state == "showing" &&
               feeds.wants_frames());
        feeds.set_hud(true);
        bpump(1500, &f5);
        ok("both again: the HUD's layer back beside the cluster's", layer_on(0) && layer_on(2) &&
                                                                     feeds.status("decode").hud_state == "showing");
        feeds.set_cluster(false);
        feeds.set_cluster(true);
        bpump(1500, &f5);
        ok("the cluster off and on with the HUD on: both shown, the HUD kept", layer_on(0) && layer_on(2) && shown_r8("map", f5));
    }

    /* ---- repeats: a still map costs nothing on either target ---- */
    {
        /* frames whole, and every frame the renderer counted (whole, repeats
         * and the frames they superseded) */
        const auto counted = [&](int target, unsigned long long *whole) {
            unsigned long long n[4] = {};
            if (const crs::Layer *l = layer_on(target))
                std::sscanf(l->stats().c_str(), "%llu sent, %llu unchanged, %llu within threshold, %llu superseded",
                            &n[0], &n[1], &n[2], &n[3]);
            *whole = n[0];
            return n[0] + n[1] + n[2] + n[3];
        };
        const auto shown = [&](int target) {
            const crs::Layer *l = layer_on(target);
            std::string why;
            return l && b.svc->compositor().state(l->id(), &why) == crs::LayerState::Shown;
        };
        const auto hud_r8 = [&]() {
            std::vector<uint8_t> px;
            if (crs::FakeGraph *g = b.gpu.graph("hud"))
                for (const auto &kv : g->shown.buffers)
                    if (kv.second.f == crs::TexFormat::R8)
                        px = kv.second.px;
            return px;
        };
        const std::vector<uint8_t> f6 = atlas(6), f7 = atlas(7);
        bpump(1500, &f6);
        unsigned long long cw0, hw0;
        const unsigned long long c0 = counted(0, &cw0), h0 = counted(2, &hw0);
        const uint64_t s0 = feeds.hud_feed()->scaled_frames();
        const std::vector<uint8_t> still_hud = hud_r8();
        bpump(8000, &f6);   /* repeats only, past the layers' stall_ms (6 s) */
        unsigned long long cw1, hw1;
        const unsigned long long c1 = counted(0, &cw1), h1 = counted(2, &hw1);
        const uint64_t s1 = feeds.hud_feed()->scaled_frames();
        char name[200];
        std::snprintf(name, sizeof name,
                      "both, a still map: repeats keep both layers shown past stall_ms, no frame whole and none scaled "
                      "(cluster %llu, HUD %llu counted in 8 s)",
                      c1 - c0, h1 - h0);
        ok(name, cw1 == cw0 && hw1 == hw0 && s1 == s0 && c1 - c0 >= 100 && h1 - h0 >= 100 && shown(0) && shown(2) &&
                     shown_r8("map", f6) && hud_r8() == still_hud && feeds.status("decode").state == "showing" &&
                     feeds.status("decode").hud_state == "showing");
        bpump(2000, &f7, true);   /* moving */
        unsigned long long cw2, hw2;
        const unsigned long long c2 = counted(0, &cw2);
        counted(2, &hw2);
        const uint64_t s2 = feeds.hud_feed()->scaled_frames();
        std::snprintf(name, sizeof name,
                      "still, then moving: the HUD scales at most 10 a second (%llu in 2 s) and is written (%llu), "
                      "the cluster keeps its rate (%llu frames in 2 s, %llu in 2 s still)",
                      (unsigned long long)(s2 - s1), hw2 - hw1, c2 - c1, (c1 - c0) / 4);
        ok(name, s2 - s1 >= 15 && s2 - s1 <= 21 && hw2 - hw1 >= 5 && hud_r8() != still_hud && cw2 - cw1 >= 25 &&
                     c2 - c1 + 3 >= (c1 - c0) / 4 && shown(0) && shown(2));

        /* the HUD alone, from both with a still map: its picture kept, and
         * repeats of its last scaled frame */
        bpump(1500, &f6);
        feeds.set_cluster(false);
        bpump(2500, &f6);
        unsigned long long hw3;
        const unsigned long long h3 = counted(2, &hw3);
        const uint64_t s3 = feeds.hud_feed()->scaled_frames();
        bpump(8000, &f6);
        unsigned long long hw4;
        const unsigned long long h4 = counted(2, &hw4);
        ok("the HUD alone, a still map: repeats keep it shown past stall_ms, no frame whole and none scaled",
           !layer_on(0) && hw4 == hw3 && h4 - h3 >= 100 && feeds.hud_feed()->scaled_frames() == s3 && shown(2) &&
               feeds.status("decode").hud_state == "showing");
        bpump(2000, &f7, true);
        const uint64_t s5 = feeds.hud_feed()->scaled_frames();
        ok("the HUD alone, then moving: scaled at most 10 a second", s5 - s3 >= 15 && s5 - s3 <= 21 && shown(2));

        /* a feed made beside the other starts from its picture: no new one
         * comes, the map is still */
        bpump(1500, &f6);
        feeds.set_cluster(true);
        bpump(1500, &f6);
        ok("the cluster on beside the HUD, a still map: the picture shown from the HUD's at once",
           shown(0) && shown_r8("map", f6) && shown(2));
        feeds.set_hud(false);
        bpump(1500, &f6);
        feeds.set_hud(true);
        feeds.set_cluster(false);
        bpump(2500, &f6);
        ok("the cluster's map moved to the HUD, a still map: the HUD shows it, scaled once",
           !layer_on(0) && shown(2) && feeds.hud_feed()->scaled_frames() == 1 && !hud_r8().empty());
        feeds.set_cluster(true);
        bpump(1500, &f6);
    }

    feeds.set_stream(false, false, Picture::None);
    bpump(200, &f2);
    ok("the stream not live reaches both feeds: idle", feeds.status("decode").state == "idle" &&
                                                      feeds.status("decode").hud_state == "idle");
    }

    {   /* ---- before the renderer: the HUD's place as saved ---- */
    FeedConfig nfc;
    nfc.socket = "/tmp/woc-feed-no-renderer-" + std::to_string(getpid()) + ".sock";
    nfc.hud_offset_x = 30;
    nfc.hud_offset_y = -20;
    MapFeeds none(nfc, true, true, 10);
    none.poll(1000);
    ok("HUD on, no renderer yet: the status has the saved place, not the centre",
       none.status("decode").hud_offset_x == 30 && none.status("decode").hud_offset_y == -20);
    none.set_hud_offset(40, -20);
    ok("and a move then is taken as asked", none.status("decode").hud_offset_x == 40);
    }

    std::printf(failures ? "%d FAILED\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
