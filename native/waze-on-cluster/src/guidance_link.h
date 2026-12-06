// SPDX-License-Identifier: GPL-3.0-or-later
/* The BMW navigation's route box on the cluster (route_box.h), read from
 * SOME/IP the way the HMI reads it: GuidanceEventList 0xFB1B major 5,
 * instance 0x0080, event 0x8002 in eventgroup 0x0002. The turn card shows
 * its next manoeuvre while the navigation guides, CarPlay's included.
 *
 * A vsomeip application of this process ("woc-guidance", not one of the
 * unit's fixed client ids), with the unit's own /etc/vsomeip: uid 5000's
 * security policy allows requests to 0xFB1A, 0xFB1B and 0xFB1C (the unit's
 * /etc/vsomeip/5000_5000/vsomeip_security.json; cluster-render's
 * dcsm/DCSM.md "Running as uid 5000"). It only reads: no method is
 * called, nothing is offered.
 *
 * The event is requested with no type of its own (ET_UNKNOWN) and its group
 * subscribed only once the navigation has offered the service for
 * kSettleMs: a request that comes before the provider's registration, and
 * names a type, can stand in the routing manager's table in its place.
 *
 * It also reads, from the Guidance service (0xFB1A major 7, instance
 * 0x0080), which uid 5000's policy allows too, subscribed the same way:
 * whether the navigation guides, its guidanceState (event 0x8002 in
 * eventgroup 0x0002) and guidingProvider (event 0x8015 in eventgroup
 * 0x0015), each a u32, with which the card holds its manoeuvre through the
 * box's empty spells (guided_card.h); and the destination's arrival time
 * and the time left, its finalDestinationInfo (event 0x8005 in eventgroup
 * 0x0005, arrival.h). They go with the navigation's manoeuvre on the card,
 * dropped when the navigation stops guiding or guidance passes from one
 * phone to another (ArrivalShown). The arrival time shows only as it checks
 * against the car's clock, KombiIF's statusShowTimeDate (0xB51B major 1,
 * instance 1, event 0x801E in eventgroup 1, which uid 5000's policy allows
 * as well; only that event is handled), plus the time left (arrival.h),
 * once as each payload comes, its outcome kept until the next; the clock's
 * first payload is logged in hex, and each change of the check's outcome. The log has that event's length and its
 * first 26 bytes in hex, the ones the card reads, never the rest (the
 * destination's position and more): a change of them at most once a
 * minute, or once every 10 s when what the card shows changes, to check
 * their layout against a drive.
 *
 * vsomeip is the unit's libvsomeip3.so.3, loaded at start(), which main
 * calls once the turn card is first on: the binary does not link it, so it
 * starts on head-unit software without vsomeip 3 too.
 *
 * vsomeip's thread parses each notification and keeps the box's manoeuvre,
 * the guiding and the arrival time; fd() turns readable when one comes, and
 * take() hands the card's manoeuvre to the main loop, each pass, as the
 * hold's time runs out too. The route box's service gone, the card shows
 * and holds nothing; the Guidance service's, the guiding and the arrival
 * time are not known.
 * The log names event kinds, directions and units the card does not know
 * yet (route_box.h; the first 64 of each), and guidanceState's and
 * guidingProvider's changes, never a road. */
#ifndef WOC_GUIDANCE_LINK_H
#define WOC_GUIDANCE_LINK_H

#include <stdint.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "arrival.h"
#include "guided_card.h"
#include "turn_card.h"

namespace vsomeip_v3 { class application; class message; }

namespace woc {

class GuidanceLink {
public:
    static const int64_t kSettleMs = 5000;

    GuidanceLink();
    ~GuidanceLink();

    /* Starts the application and its thread. false (and why) if vsomeip
     * cannot be loaded or does not initialise: the card then shows only the
     * app's example. */
    bool start(std::string *err);
    void stop();

    /* Readable when a notification came, or a subscription may be due;
     * -1 before start. */
    int fd() const { return wake_[0]; }
    /* On the main loop, each pass: subscribes once due; true and the card's
     * manoeuvre when it changed since the last call. */
    bool take(Maneuver *m);
    /* The navigation's guidingProvider: 0 none, 1 CarPlay, 2 Android Auto,
     * ...; -1 not known. Any thread. */
    int provider() const { return provider_.load(); }

private:
    void wake();
    void on_availability(bool up);
    void on_guide_availability(bool up);
    void on_message(const std::shared_ptr<vsomeip_v3::message> &msg);
    void on_guiding(const std::shared_ptr<vsomeip_v3::message> &msg, bool provider);
    void on_destination(const std::shared_ptr<vsomeip_v3::message> &msg);
    void on_kombi_availability(bool up);
    void on_clock(const std::shared_ptr<vsomeip_v3::message> &msg);
    /* Logs a change of the arrival time's check (arrival.h); under mutex_. */
    void note_check();

    int wake_[2] = {-1, -1};
    std::shared_ptr<vsomeip_v3::application> app_;
    std::thread thread_;

    std::mutex mutex_;   /* what follows: written by vsomeip's thread */
    bool up_ = false;    /* the route box's service */
    std::chrono::steady_clock::time_point up_since_;
    bool subscribed_ = false;
    bool guide_up_ = false;   /* the Guidance service */
    std::chrono::steady_clock::time_point guide_up_since_;
    bool guide_subscribed_ = false;
    bool kombi_up_ = false;   /* KombiIF, the car's clock */
    std::chrono::steady_clock::time_point kombi_up_since_;
    bool kombi_subscribed_ = false;
    bool clock_logged_ = false;
    GuidedCard card_;
    LocalClock clock_;       /* the car's local time of day (arrival.h) */
    ArrivalShown arrival_;   /* the arrival time and time left (arrival.h) */
    int64_t arrival_ms_ = 0; /* when the last 0x8005 payload came (steady_ms) */
    ArrivalCheck noted_check_ = ArrivalCheck::None;
    std::string logged_destination_;   /* the 0x8005 payload last logged */
    std::chrono::steady_clock::time_point destination_logged_at_;
    Maneuver published_;   /* the card's manoeuvre take() last handed over */
    /* events (kind << 16 | direction) and units not known, not logged yet */
    std::set<uint32_t> new_events_, new_units_;
    std::set<uint32_t> logged_events_, logged_units_;
    uint64_t notifications_ = 0;
    bool first_logged_ = false;
    std::atomic<int> provider_{-1};
};

}  // namespace woc

#endif
