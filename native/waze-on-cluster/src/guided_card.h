// SPDX-License-Identifier: GPL-3.0-or-later
/* The turn card's manoeuvre from the navigation (guidance_link.h): the route
 * box's, held a while when the box empties while the navigation still
 * guides.
 *
 * The box empties on its own while the navigation guides: for about 1 s at
 * each recalculation, and right after a route starts, where a drive's box
 * (2026-11-21) showed the way out ("towards ...", no distance) for a few ms
 * and then nothing for 47 s, until the first turn was 20 m away, the
 * central display's box too, while CarPlay kept that instruction on the
 * phone. Whether the navigation guides comes from the Guidance service
 * (0xFB1A): its guidanceState (event 0x8002: 0 inactive, 1 calculating the
 * route, 2 active), for BMW's own route, and its guidingProvider (event
 * 0x8015: 0 none, 1 CarPlay, 2 Android Auto, 3 CarLife, 4 other), for a
 * phone's guidance that the navigation shows, which a drive with CarPlay had
 * at 1 from each route's start, through those empty boxes, and at 0 on
 * arriving or when the route was cancelled. The navigation guides while
 * either says so, and does not once those known say it does not. While it
 * guides the card keeps
 *  - an instruction with no distance (the way out);
 *  - one with a distance for kGraceMs, so a recalculation does not blink
 *    it and one already passed does not stay.
 * Not guiding, or neither known (no such event came), an empty box is no
 * card at once. */
#ifndef WOC_GUIDED_CARD_H
#define WOC_GUIDED_CARD_H

#include <stdint.h>

#include "turn_card.h"

namespace woc {

class GuidedCard {
public:
    static const int64_t kGraceMs = 2500;

    /* The route box's manoeuvre at now; kind none: the box is empty. */
    void set_box(const Maneuver &m, int64_t now)
    {
        box_ = m;
        if (m.kind != Maneuver::None) {
            last_ = m;
            empty_since_ = -1;
        } else if (empty_since_ < 0) {
            empty_since_ = now;
        }
    }
    /* No box at all (its service gone): nothing shown, nothing held. */
    void clear_box()
    {
        box_ = last_ = Maneuver();
        empty_since_ = -1;
    }
    /* guidanceState (0xFB1A 0x8002) and guidingProvider (0xFB1A 0x8015)
     * as they come; -1: not known (the Guidance service gone). Once the
     * navigation does not guide (arrived, the route cancelled) the
     * manoeuvre held is forgotten; while it guides it is kept, as the box's
     * first one may come a few ms before. */
    void set_state(int state)
    {
        state_ = state;
        follow();
    }
    void set_provider(int provider)
    {
        provider_ = provider;
        follow();
    }
    int state() const { return state_; }
    int provider() const { return provider_; }
    /* 1 guiding, 0 not, -1 not known */
    int guiding() const
    {
        if (state_ == 1 || state_ == 2 || provider_ > 0)
            return 1;
        return state_ < 0 && provider_ < 0 ? -1 : 0;
    }

    /* The manoeuvre the card shows at now. */
    Maneuver shown(int64_t now) const
    {
        if (box_.kind != Maneuver::None)
            return box_;
        if (guiding() != 1 || last_.kind == Maneuver::None)
            return Maneuver();
        if (last_.distance.empty())   /* the way out: while the navigation guides */
            return last_;
        if (empty_since_ >= 0 && now - empty_since_ < kGraceMs)
            return last_;
        return Maneuver();
    }

private:
    void follow()
    {
        if (guiding() == 0)
            last_ = Maneuver();
    }

    Maneuver box_, last_;   /* last_: the box's last manoeuvre */
    int64_t empty_since_ = -1;
    int state_ = -1, provider_ = -1;   /* -1 not known */
};

}  // namespace woc

#endif
