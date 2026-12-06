// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* MapFeed: the decoded map as a video layer of the shared cluster renderer
 * (cluster-render, its PROTOCOL.md), and what the app is told about it.
 *
 * One video layer, class content and contending with the stock map, on the
 * target the map goes to: `map` (the native central-map slot 0x100, whose
 * 1088x480 scene the map fills) for the cluster, `hud` for the HUD, where
 * it is the centred map area (map_geometry.h).
 * The renderer draws every frame the way waze-on-cluster always has (one
 * persistent R8 atlas written in changed tiles, packed fast motion, the
 * frame clock, newest frame only) within the budget all its clients share,
 * and maps the slot from the first frame the visible layer has. The layer
 * is visible while CarPlay's cluster stream is live, not frozen and shows a
 * picture (set_stream, freeze_watch.h): hidden, the renderer lets the slot
 * go and the stock map comes back. stall_ms, which releases the slot once
 * the frames stop that long, is only a backstop, since how often a static
 * map sends a frame depends on the phone (one about every ten seconds,
 * another about 30 a second).
 *
 * Only what the renderer needs goes: a frame whose picture is the last one
 * again goes as a repeat (the client's), and nothing goes while the layer
 * is hidden or the renderer is not reachable. The newest frame not sent is
 * held, and goes with the next frame or repeat; when the layer shows again
 * it goes (or a repeat of the last one sent) before the layer is made
 * visible, so the renderer never draws an older picture first. A new
 * layer (a host taking or dropping the map, a new size) starts from a copy
 * of the old one's newest. A layer that scales (the HUD's) keeps the
 * newest picture whole, scales it once, at most video.fps a second (the
 * renderer's fps_cap when lower), and sends a repeat as a repeat of its
 * last scaled frame.
 *
 * The app's status line follows the stream, the layer and its target: idle
 * until the first frame or while the stream is not live, idle with kWaiting
 * while the stream's picture is blank, frozen while the stream is, starting
 * while the slot is asked for or held by the stock map and while the
 * renderer starts, showing with the frames handed over a second, error when
 * the renderer refused the layer or stays unreachable. Showing, and idle
 * while the stream is live, carry the stream's own reason (stream_health.h:
 * the stream lost) when it has one, in place of kWaiting.
 *
 * Hosted: while a scene on another target hosts the feed's target
 * (cluster-render PROTOCOL.md "host"), the layer is there instead, where its
 * part lands in the host's rect (host_crop), and nothing is on the feed's
 * own target, so the renderer lets
 * that slot go. Its frames are the part of the picture the host's src
 * covers (host_crop), scaled on the head unit to at most the rect's size by
 * the scaling worker, as the HUD's are: one decode, one upload, of that part
 * only. Hidden by the host, there is no layer at all and nothing goes to the
 * renderer; the newest picture is held, and goes first when shown again.
 * The host ending, or the renderer going away, puts the layer back on the
 * feed's own target.
 *
 * With hosted_vpp_scale (FeedConfig::vpp_scale), the part and its size go
 * to the decoder instead (part()), whose VPP makes them on the GPU: such a
 * frame goes as it is (offer_part), after any the worker has, and one of a
 * part the layer no longer shows (the host moved or went) is dropped. Only
 * a whole frame (before VPP has the part, or when it cannot make it) goes
 * through the worker. A layer made for another part, or for none, starts
 * from the next frame, not a part of the old one.
 *
 * Unseen: while the renderer reports the visible layer waiting with its
 * target parked, waiting or unavailable (the cluster shows other content
 * in the slot, the slot is locked, the HUD gives way to BMW's lists, the
 * display service is down), states in which it writes nothing of the
 * target, and while its host hides it, nothing of the map is seen. No frame
 * goes then and nothing is scaled; a repeat of the last frame keeps the
 * layer from stalling (at least every quarter of stall_ms, at most every
 * kUnseenMs), and the newest picture is held. The moment it is seen again
 * (the renderer reports it shown, or the host shows it), the newest picture
 * goes first, as a frame, scaled where the layer scales: the producer's
 * when one is on its way (set_picture_coming; the one at hand waits up to
 * kAwaitMs for it), else the one at hand. The layer's fresh_ms keeps a
 * frame of its own from before (one sent as the slot was taken) from being
 * written ahead of it, unless the target waits on the layer meanwhile
 * (cluster-render PROTOCOL.md "fresh_ms"); with a renderer that does not
 * take fresh_ms, a layer is never unseen. A layer the stream hides is not
 * unseen: its frames go nowhere, as above. */
#ifndef WOC_MAP_FEED_H
#define WOC_MAP_FEED_H

#include <poll.h>
#include <stdint.h>
#include <map>
#include <string>
#include <vector>

#include "atlas_scale.h"
#include "cluster_render/client.h"
#include "freeze_watch.h"
#include "map_rect.h"
#include "map_geometry.h"

namespace woc {

/* The HUD map's widest size, % of the HUD's width: wider is cut off at its
 * edges. A larger hud_width_pct is held to it. */
const unsigned kHudMaxPct = 85;
/* The F Series HUD's scene (cluster-render's hud target in slot 0x373), and
 * the HUD map's default width there, % of the HUD's width: about the share
 * the kit's fitted box takes of the 800x480 HUD, so it sits inside what the
 * windshield shows with room to move. Every other HUD size takes the kit's
 * fitted box. */
const uint32_t kFSeriesHudWidth = 480, kFSeriesHudHeight = 240;
const unsigned kHudStandardPct = 57;

struct FeedConfig {
    std::string socket = "/dev/shm/cluster-render/render.sock";
    std::string target = "map";
    cr::VideoOptions video;   /* w and h are the decoded frame's */
    MapRect rect;             /* where in the target; unset: the map area */
    bool guide_hold = true;   /* the layer's guide_hold: BMW's turn box hidden while the map shows */
    /* On the HUD: the map's width in percent of the HUD's (its height follows
     * the picture's shape, at most the HUD's), centred. 0: the kit's fitted
     * box (about 57 %), or kHudStandardPct on the F Series HUD. */
    unsigned hud_width_pct = 0;
    /* On the HUD: the map moved from its centred place, in the HUD scene's
     * pixels (+x right, +y down), held inside the HUD's scene. */
    int hud_offset_x = 0, hud_offset_y = 0;
    /* On the HUD: kept shown over the stock HMI's pop-ups (the layer's
     * yield 0); else it gives way to them (cluster-render's hud_yield_slots). */
    bool hud_keep_shown = false;
    /* A target shown smaller than the decoded frame (the HUD) gets the frame
     * scaled on the head unit to the size it is shown at (atlas_scale.h), on
     * a worker thread, at most video.fps a second, rounded to these level
     * bits. */
    bool scale_down = true;
    unsigned scaled_level_bits = 2;
    /* the HUD map's corners rounded (a twelfth of its height, at least 6 px) */
    bool hud_round_corners = true;
    /* the HUD map's dark background made black (see-through on a HUD) */
    bool hud_black_background = true;
    /* hosted_vpp_scale: hosted, the host's part is made by the decoder's VPP
     * (MapFeed::part) rather than scaled by the worker */
    bool vpp_scale = false;
    /* always_packed: every update of the layer as packed 4x4 blocks, the
     * changed ones only (cluster-render's always_packed), where the
     * renderer's hello (each connection's) takes it and the frame's width
     * and height are multiples of 4; else as pan_blocks decides, with one
     * log line */
    bool always_packed = false;
};

/* The status the app shows (its render socket's "status" event), with
 * the shared upload cap and why it is what it is, for the diagnostics. */
struct FeedStatus {
    std::string state = "idle";   /* idle, starting, showing, frozen, error */
    std::string target;           /* where the map is drawn: the host's target while hosted */
    bool hosted = false;          /* inside another app's scene (MapFeed, "Hosted") */
    std::string page;
    std::string reason;
    bool stream_reason = false;   /* the reason is the stream's (MapFeed::status) */
    unsigned upload_cap_kb = 0;   /* 0 until the renderer reports it */
    std::string upload_reason;
    bool guide_hold = true;
    bool guide_disabled = false;   /* cluster-render reports the turn box's hold disabled */
    bool disabled = false;         /* cluster-render reports the target disabled */
    bool cluster = true;           /* the cluster setting (MapFeeds) */
    bool hud = false;              /* the HUD setting (MapFeeds) */
    std::string hud_state = "off";   /* off, disabled, or the HUD feed's state */
    unsigned hud_width_pct = 0;   /* the HUD map's size setting (0: the default) */
    int hud_offset_x = 0, hud_offset_y = 0;   /* and where it is moved to from the centre */
    bool hud_keep_shown = false;   /* the HUD map kept shown over the stock HMI's pop-ups */
};

/* Whether a status is worth a log line: its state, reason or target differs
 * from the last one logged. The page (the frame rate, the bytes captured)
 * and the upload cap change every second and do not count. A change of the
 * reason alone to or from the stream's waits until kStreamMs after the last
 * such line, so a flaky link's losses, which have lines of their own, do not
 * fill the log; a change of state or target is logged at once. Called
 * with every status, so a change that waited is logged when due. */
class StatusLog {
public:
    static const int64_t kStreamMs = 10000;
    bool due(const FeedStatus &s, int64_t now_ms);

private:
    std::string state_, reason_;
    bool stream_ = false, logged_ = false;
    int64_t stream_ms_ = 0;
};

class MapFeed {
public:
    /* The reason while the stream is live and its picture blank. */
    static const char *const kWaiting;
    /* The reason while hosted and hidden by the host. */
    static const char *const kHostHidden;
    /* How often poll() looks for the worker's frame while it scales. */
    static const int64_t kScaleWaitMs = 5;
    /* Unseen (the header's "Unseen"): a repeat at least this often. */
    static const int64_t kUnseenMs = 1000;
    /* The layer's fresh_ms (cluster-render PROTOCOL.md). */
    static const unsigned kFreshMs = 250;
    /* Seen again: how long the picture at hand waits for the producer's
     * newest, within kFreshMs. */
    static const int64_t kAwaitMs = 200;

    explicit MapFeed(const FeedConfig &cfg);

    /* The layer's guide_hold from now on. */
    void set_guide_hold(bool hold);
    /* The turn card (turn_card.h) drawn over the map from now on: w x h of
     * RGBA at x, y of the map's picture; rgba null: none. It has a layer
     * only while the map is shown and its video live (not stalled, before
     * its first frame or refused), on a cluster target of the feed's own
     * where the picture is shown at its size (not hosted, not scaled, not
     * the HUD); that layer never asks for or holds the slot or BMW's turn
     * box. Pixels that differ from the last card's go as one rectangle. */
    void set_card(const std::vector<uint8_t> *rgba, unsigned w, unsigned h, int x, int y);
    /* The card has a layer (for the tests and the status). */
    bool card_drawn() const { return card_layer_ != 0; }
    const std::string &target() const { return cfg_.target; }
    /* The HUD map's size (FeedConfig::hud_width_pct), applied at once to a
     * map on the HUD. */
    void set_hud_width(unsigned pct);
    /* The HUD map moved (FeedConfig::hud_offset_x/y), at once: the layer
     * only changes place, no new texture. Held inside the HUD: the offset
     * the map is at (hud_offset_x/y, the status's) then is as far as it
     * goes, and the one asked for is kept for the next size. */
    void set_hud_offset(int dx, int dy);
    int hud_offset_x() const { return placed_x_; }
    int hud_offset_y() const { return placed_y_; }
    /* The HUD map kept shown over the stock HMI's pop-ups or not
     * (FeedConfig::hud_keep_shown), at once. */
    void set_hud_keep_shown(bool keep);
    /* A layer to take frames: made, and not reported disabled by
     * cluster-render. */
    bool takes_frames() const { return layer_ && !disabled(); }
    bool connected() const { return client_.connected(); }
    int fd() const { return client_.fd(); }
    int scale_fd() const { return worker_.done_fd(); }
    bool scaling_busy() const { return scaling_ && layer_ && !worker_.idle(); }
    bool wants_write() const { return client_.wants_write(); }
    void poll(int64_t now_ms, short revents = POLLIN | POLLOUT);
    /* Until poll() has work: a scaled frame to take, or the next one due
     * (-1: none). */
    int64_t wake_in_ms(int64_t now_ms) const;

    /* The newest decoded frame (the whole atlas), taken without a copy;
     * replaces one not yet sent. *atlas comes back as a buffer to fill next
     * (its size and contents undefined). A layer that scales keeps it and
     * hands it to its worker when one is due (poll). */
    void offer(std::vector<uint8_t> *atlas, uint64_t id, int64_t now_ms);
    /* The newest decoded frame, whose picture is the last one offered
     * again. */
    void repeat(uint64_t id, int64_t now_ms);
    /* hosted_vpp_scale: the part of the decoded frame the layer shows, at
     * the size it is sent at, for the decoder to make; unset unless hosted,
     * shown and vpp_scale. */
    const OutputPart &part() const { return part_; }
    /* The newest decoded frame as that part (part's size), taken as offer()
     * takes it; dropped unless it is part(). */
    void offer_part(std::vector<uint8_t> *atlas, uint64_t id, const OutputPart &part, int64_t now_ms);
    /* The newest decoded frame, held for the layer to take when it can
     * (swapped, as offer does): a feed made after it starts from it. */
    void hold(std::vector<uint8_t> *atlas, uint64_t id);
    /* A new picture that another feed holds (the cluster's, beside the
     * HUD's): taken with offer() once wants_picture(). */
    void changed(uint64_t id);
    /* changed()'s picture is not here yet. */
    bool picture_elsewhere() const { return elsewhere_; }
    /* The picture changed() named is due here: offer() a copy of it. */
    bool wants_picture(int64_t now_ms) const;
    /* A copy of the newest picture into *out; false when this feed has none
     * at hand. */
    bool latest(std::vector<uint8_t> *out) const;
    /* cluster-render reports the target disabled. */
    bool disabled() const;
    /* Nothing of the map is seen (the header's "Unseen"). */
    bool unseen() const;
    /* The producer has the newest frame's picture on its way (VideoProducer::
     * picture_pending), for the moment the map is seen again. */
    void set_picture_coming(bool coming) { picture_coming_ = coming; }
    /* Frames scaled for this feed. */
    uint64_t scaled_frames() const { return worker_.frames(); }

    /* Whether CarPlay's cluster stream is live, whether it is frozen and
     * what it has to show: the layer is visible only while it is live, not
     * frozen and shows a picture. */
    void set_stream(bool live, bool frozen, Picture picture);

    /* The status for the app, with decode the capture and decode part of
     * the line and stream why the picture is not whole (empty: it is). */
    FeedStatus status(const std::string &decode, const std::string &stream = std::string()) const;
    /* The renderer's own status text (targets, layers, the upload cap),
     * asked for again once the last request is answered. */
    void request_report();
    const std::string &report() const { return report_; }
    /* Another app's layer on the cluster asks for the other videos' upload
     * bandwidth (cluster-render PROTOCOL.md "Bandwidth for a layer"): the renderer
     * writes this feed's layer at most this many times a second, and a
     * layer that scales scales no more often; 0: not held, and while the
     * renderer is not reachable. */
    unsigned fps_cap() const { return client_.fps_cap; }
    const std::string &fps_cap_app() const { return client_.fps_cap_app; }

private:
    void make_layer();
    /* The host of the feed's target from now on (into empty: none): the
     * layer made again where it goes, or none while hidden. */
    void set_host(const cr::Host &h);
    /* Hosted, and the host's place can be drawn (else on the feed's own
     * target until the host changes: the map is never nowhere). */
    bool hosted() const { return !host_.into.empty() && !host_unusable_; }
    /* The target the layer is on: the host's, or the feed's own. */
    const std::string &drawn_target() const { return hosted() ? host_.into : cfg_.target; }
    /* A layer that scales: the scaled frame to the renderer, and the newest
     * frame to the worker once the frame rate allows (offer and poll). */
    void send_pending(int64_t now_ms);
    /* Before the layer goes: the next layer starts from the newest
     * picture. */
    void keep_newest();
    /* On the HUD also notes the offset it places the map at. */
    crk::QuadRect quad(uint32_t tw, uint32_t th) const;
    void count_second(int64_t now_ms);
    /* The layer is visible or about to be, on a connection. */
    bool sending() const;
    /* The newest picture to the layer: the held frame, else a repeat. */
    void send_newest();
    /* Makes the layer visible once the newest frame has gone. */
    void show_when_sent();
    void follow_seen(int64_t now_ms);
    /* The newest picture at hand to the layer, as a frame. */
    void send_at_hand();
    /* Seen again with the producer's picture on its way: the one at hand
     * held for it (follow_await sends it when it does not come). */
    bool awaiting(int64_t now_ms) const;
    void follow_await(int64_t now_ms);
    /* Unseen: a repeat when one is due, so the layer never stalls. */
    void keep_layer(int64_t now_ms);
    int64_t keep_every_ms() const;
    /* The card's layer made, moved, shown, hidden or dropped to match the
     * card set and the map's layer. */
    void sync_card();

    FeedConfig cfg_;
    cr::Client client_;
    cr::Host host_;   /* the feed's target's host, from the renderer's events */
    bool host_unusable_ = false;
    bool remake_ = false;          /* the renderer refused the hosted layer: make it again, unhosted */
    /* The host's place cannot be drawn (why): the layer on the feed's own
     * target instead, until the host changes. */
    void fall_back(const std::string &why);
    /* The layer made again, its newest picture kept for the new one: now
     * while connected, else at the next connection (on_ready). */
    void remake_layer();
    uint32_t layer_ = 0;
    cr::LayerOptions lo_;   /* the layer's options as last sent */
    /* the turn card as set, its layer (0: none) and its options as last sent */
    std::vector<uint8_t> card_px_;
    unsigned card_w_ = 0, card_h_ = 0;
    int card_x_ = 0, card_y_ = 0;
    bool card_refused_ = false;   /* the renderer refused its layer: none until the card is set again */
    uint32_t card_layer_ = 0;
    cr::LayerOptions card_lo_;
    bool show_due_ = false;   /* visible once the frame waiting has gone */
    /* The newest frame, while held_new_; on a layer that scales, once there
     * is one, unless another feed or the worker has it. */
    std::vector<uint8_t> held_;
    bool held_new_ = false;       /* the newest picture has not gone to the layer */
    bool elsewhere_ = false;      /* another feed has it (changed) */
    bool in_worker_ = false;      /* the worker has it, given back with its scaled frame */
    uint64_t id_ = 0;             /* the newest frame's */
    bool live_ = false, frozen_ = false;
    Picture picture_ = Picture::None;
    const char *stream_line_ = nullptr;   /* the stream's state as last logged */
    std::string layer_state_ = "stalled", layer_reason_;
    std::string target_state_, holder_;
    /* the HUD map's offset as quad() last placed it; as asked until then */
    mutable int placed_x_ = 0, placed_y_ = 0;
    unsigned cap_kb_ = 0, max_kb_ = 0;
    std::string budget_reason_, refused_, report_;
    bool connected_ = false, status_asked_ = false;
    /* Unreachable this long (it starts with the first client): an error. */
    static const int64_t kUnreachableMs = 15000;
    int64_t down_since_ms_ = -1;
    bool down_long_ = false;
    int64_t second_ms_ = 0;
    int frames_ = 0, rate_ = 0;
    ScaleWorker worker_;
    ScaleShape shape_;
    bool scaling_ = false;
    std::vector<uint8_t> scaled_;
    int64_t next_send_ms_ = 0;
    OutputPart part_;
    /* Set: the newest picture is a VPP-made frame of this part, held_ while
     * held_new_ (else the layer's last), never a whole picture. */
    OutputPart held_part_;
    const char *unpacked_why_ = nullptr;   /* why always_packed did not apply, as last logged */
    /* every target's state as the renderer last reported it on this
     * connection: it reports a target's again only when it changes */
    std::map<std::string, std::string> target_states_;
    bool unseen_ = false;                  /* unseen() at the last poll */
    int64_t kept_ms_ = 0;                  /* unseen: when it went unseen or the last repeat went */
    bool picture_coming_ = false;
    bool layer_fresh_ = false;             /* the layer was made with fresh_ms (made again when that changes) */
    /* The target's size in the hello the layer was made with (made again
     * when a later hello has another: the HUD found to be the F Series one). */
    uint32_t made_w_ = 0, made_h_ = 0;
    uint64_t await_id_ = 0;                /* awaiting: the picture at hand's id */
    int64_t await_until_ms_ = -1;
};

}  // namespace woc

#endif
