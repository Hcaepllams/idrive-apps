/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu, sergey-olefir */
/* The loss guard (README.md "Loss guard"): an app whose content keeps
 * taking the KOMBI's display service down is kept off the display until the
 * next ignition cycle, while every other app keeps drawing.
 *
 * An app's layers too heavy for the KOMBI take the display service (Dcsm2)
 * away 1-3 s after they reach it; it comes back 8-60 s later, every target
 * still wanted is mapped again with the same content, and the KOMBI goes
 * down again, taking the cluster and the HUD with it each time.
 *
 * - When the display service goes away (gone()), the server names the
 *   apps with an event within window_ms before it: a target they draw on
 *   (a visible layer or a scene) mapped, or a layer, asset, canvas or
 *   scene made, or a layer's first content, on a target that is asked for
 *   (the suspects).
 * - When it comes back (back()) after less than ignition_ms, one suspect is
 *   struck. Two or more strike nobody: the server then lets the apps back
 *   one at a time (server.h), and a loss while it does so can only strike
 *   a candidate: the app let in last, one let in before that with an event
 *   in the window, or one whose turn ended before its content was shown.
 *   Two candidates in the window strike nobody the first time; at the
 *   second such loss in a row the one whose event came last before it (of
 *   those at once, the one let in latest) is struck.
 * - An absence of ignition_ms or more is an ignition cycle: no strike,
 *   every strike forgotten, every quarantine ended.
 * - `strikes` strikes against one app within span_ms quarantine it until
 *   the next ignition cycle or the service's next start. Nothing is
 *   written to disk.
 * - window_ms or strikes 0: no guard. */
#ifndef CRS_LOSS_GUARD_H
#define CRS_LOSS_GUARD_H

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace crs {

struct LossGuardConfig {
    int64_t window_ms = 10000;      /* an event this long before the loss: a suspect */
    int strikes = 2;                /* this many within span_ms quarantine */
    int64_t span_ms = 600000;
    int64_t ignition_ms = 120000;   /* away at least this long: an ignition cycle */
};

class LossGuard {
public:
    explicit LossGuard(const LossGuardConfig &cfg = LossGuardConfig()) : cfg_(cfg) {}
    bool on() const { return cfg_.window_ms > 0 && cfg_.strikes > 0; }
    const LossGuardConfig &config() const { return cfg_; }

    /* An app with an event after_ms before the loss: what ("the mapping of
     * panel", "a change on panel"). */
    struct Suspect {
        std::string app;
        int64_t after_ms = 0;
        std::string what;
    };
    /* The display service went away at now_ms after suspects (one each
     * app; those past window_ms are left out); candidates: while the apps
     * come back one at a time, the only apps that may be struck, let in
     * latest first; empty: any. Kept for back(); a second gone() before it
     * is ignored. */
    void gone(const std::vector<Suspect> &suspects, const std::vector<std::string> &candidates, int64_t now_ms);
    bool away() const { return gone_ms_ >= 0; }

    struct Verdict {
        bool ignition = false;                  /* away ignition_ms or more */
        bool suspected = false;                 /* some app had an event before the loss */
        std::vector<std::string> quarantined;   /* apps quarantined now */
        std::vector<std::string> released;      /* apps whose quarantine the ignition cycle ended */
    };
    /* The display service is back after away_ms (with no gone() before it:
     * nothing). */
    Verdict back(int64_t away_ms);

    /* An ignition cycle (why: how it was seen): every strike forgotten; the
     * apps whose quarantine it ended. */
    std::vector<std::string> ignition(const std::string &why);

    bool quarantined(const std::string &app) const;
    /* app's strikes within span_ms of now_ms. */
    int strikes(const std::string &app, int64_t now_ms) const;
    /* Why app is quarantined; empty: it is not. */
    std::string why(const std::string &app) const;
    /* Forgets strikes older than span_ms. */
    void expire(int64_t now_ms);
    /* One line each app with a strike or quarantined; empty: none. */
    std::string status_text() const;
    /* Changes whenever status_text() may have. */
    uint64_t generation() const { return gen_; }

private:
    struct Strike {
        int64_t at_ms = 0;      /* when the display service went away */
        int64_t after_ms = 0;   /* that long after what */
        int64_t away_ms = 0;    /* and came back after this long */
        std::string what;
    };
    struct App {
        std::deque<Strike> strikes;
        bool quarantined = false;
        std::string why;
    };
    void strike(const Suspect &s, int64_t at_ms, int64_t away_ms, Verdict *v);

    LossGuardConfig cfg_;
    std::map<std::string, App> apps_;
    std::vector<Suspect> suspects_;
    std::vector<std::string> candidates_;
    /* Losses in a row with more than one candidate in the window, while the
     * apps come back one at a time: at the second, one of them is struck,
     * so the loop ends whatever the order. */
    int ambiguous_ = 0;
    int64_t gone_ms_ = -1;   /* -1: the display service is not gone */
    uint64_t gen_ = 0;
};

}  // namespace crs

#endif
