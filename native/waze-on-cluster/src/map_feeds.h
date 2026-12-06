// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* MapFeeds: the decoded map on the cluster, on the HUD, on both or on
 * neither, as the two settings say.
 *
 * The cluster's feed (map_feed.h), on `map`, is there while the cluster is
 * on; off, nothing of it exists, so the KOMBI shows its own content and no
 * guide hold is asked for. The HUD's is made while the HUD is on, beside
 * the cluster's. Off, nothing
 * of it exists: no connection, no layer, no thread, no copy. With neither,
 * wants_frames() is false: the capture decodes without pictures. With
 * feeds none of which is seen (MapFeed "Unseen"), unseen() is true: the
 * capture makes kUnseenFps pictures a second (picture_pace.h).
 *
 * Each feed is its own connection to the cluster renderer and its own
 * layer, so each slot is asked for, held and released on its own. A new
 * picture goes to the cluster's feed without a copy; the HUD's feed gets a
 * copy of the newest (MapFeed::latest) when its next frame is due, at most
 * hud_fps a second, and scales it on a worker thread to the size it is
 * shown at. A picture the same as the last goes to each feed as a repeat:
 * the cluster's last frame and the HUD's last scaled one again, with no
 * copy and no scaling, so both layers stay fed. cluster-render writes the
 * HUD's frames from the HUD's share of the upload budget (its README.md
 * "Upload budget"): a frame goes while the share has any allowance left,
 * exact, into debt, or as packed 4x4 blocks while it moves and the
 * cluster's writes wait (pan_blocks, as the cluster's), and waits while the
 * share is in debt.
 *
 * The HUD alone takes each frame itself, without a copy, with the whole
 * upload budget, at most hud_fps a second, and repeats as with the cluster.
 * A feed made while the other is there starts from its newest picture.
 *
 * The app's status is the cluster's (state off while it is off), with the
 * HUD's own state beside it (FeedStatus::hud_state): off, disabled as
 * cluster-render reports it, or its feed's state. */
#ifndef WOC_MAP_FEEDS_H
#define WOC_MAP_FEEDS_H

#include <poll.h>
#include <stdint.h>

#include <memory>
#include <string>
#include <vector>

#include "map_feed.h"
#include "turn_card.h"

namespace woc {

class MapFeeds {
public:
    /* base: the cluster's feed; cluster, hud: each on from the start, the
     * HUD at hud_fps frames a second at most. */
    MapFeeds(const FeedConfig &base, bool cluster, bool hud, unsigned hud_fps);

    /* The cluster and the HUD on or off, each at once. */
    void set_cluster(bool on);
    void set_hud(bool on);
    /* A feed takes frames: the cluster's, or the HUD's with its layer made
     * and not disabled. */
    bool wants_frames() const;
    /* Of those, none is seen (MapFeed::unseen): the pictures go down to
     * kUnseenFps a second (picture_pace.h) until one is. */
    bool unseen() const;
    void set_picture_coming(bool coming);
    /* The HUD map's size and place as asked, kept for a HUD feed made
     * later; the status has the place as far as the HUD's feed puts it. */
    void set_hud_width(unsigned pct);
    void set_hud_offset(int dx, int dy);
    /* The HUD map kept shown over the stock HMI's pop-ups or not, kept for a
     * HUD feed made later. */
    void set_hud_keep_shown(bool keep);
    int hud_offset_x() const { return base_.hud_offset_x; }
    int hud_offset_y() const { return base_.hud_offset_y; }
    /* The cluster map layer's guide_hold. */
    void set_guide_hold(bool hold);
    /* The turn card over the cluster's map (turn_card.h): the manoeuvre it
     * shows (kind None: none) and where (top: at the top of the map; else
     * below the phone's position arrow), or no card at all while !on. Kept
     * for a cluster feed made later. */
    void set_turn_card(bool on, bool top);
    void set_maneuver(const Maneuver &m);
    const Maneuver &maneuver() const { return maneuver_; }

    /* For poll(): each feed's renderer socket and scale-worker wakeup fd, appended. */
    size_t poll_fds(std::vector<pollfd> *fds) const;
    void poll(int64_t now_ms);
    /* Polls each feed using revents from fds[first..]; returns true when any
     * renderer socket reported input/hangup/error or its connection changed. */
    bool poll(int64_t now_ms, const std::vector<pollfd> &fds, size_t first);
    bool connected() const;
    bool scaling_busy() const;
    /* Until poll() has work for a feed that scales (the HUD's, or the
     * cluster's while hosted): a scaled frame to take, or the next one due
     * (-1: none). */
    int64_t wake_in_ms(int64_t now_ms) const;

    void offer(std::vector<uint8_t> *atlas, uint64_t id, int64_t now_ms);
    void repeat(uint64_t id, int64_t now_ms);
    /* hosted_vpp_scale: the part the cluster's feed asks the decoder for
     * (MapFeed::part), while the HUD is off (its feed scales the whole
     * frame); and a frame that is a part, to the cluster's feed only. */
    OutputPart part() const { return cluster_ && !hud_ ? cluster_->part() : OutputPart(); }
    void offer_part(std::vector<uint8_t> *atlas, uint64_t id, const OutputPart &part, int64_t now_ms);
    void set_stream(bool live, bool frozen, Picture picture);

    FeedStatus status(const std::string &decode, const std::string &stream = std::string()) const;
    void request_report();
    std::string report() const;

    /* The cluster's renderer holds its map layer to this many updates a
     * second for another app (MapFeed::fps_cap); 0: not held, or no
     * cluster feed. The HUD's pictures come from the same decode at
     * hud_fps, which picture_rate keeps as a floor. */
    unsigned fps_cap() const { return cluster_ ? cluster_->fps_cap() : 0; }
    std::string fps_cap_app() const { return cluster_ ? cluster_->fps_cap_app() : std::string(); }

    /* The cluster's feed while there is one, else null. */
    MapFeed *cluster() { return cluster_.get(); }
    /* The HUD's feed while there is one, else null. */
    MapFeed *hud_feed() { return hud_.get(); }

private:
    /* Each feed made or dropped to match its setting. */
    void follow();
    /* The HUD's copy of the newest picture, when it is due. */
    void feed_hud(int64_t now_ms);
    /* The card the settings and the manoeuvre make, to the cluster's feed. */
    void send_card();

    FeedConfig base_;
    unsigned hud_fps_;
    bool cluster_on_, hud_on_;
    std::unique_ptr<MapFeed> cluster_, hud_;
    std::vector<uint8_t> copy_;   /* a picture on its way from one feed to the other */
    uint64_t id_ = 0;   /* the newest frame's */
    bool live_ = false, frozen_ = false;
    Picture picture_ = Picture::None;
    bool card_on_ = false, card_top_ = false;
    Maneuver maneuver_;
    std::vector<uint8_t> card_;
};

}  // namespace woc

#endif
