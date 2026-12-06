// SPDX-License-Identifier: GPL-3.0-or-later
#include "guidance_link.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <vector>

#include <vsomeip/vsomeip.hpp>

#include "arrival.h"
#include "log.h"
#include "route_box.h"

namespace woc {

namespace {

const vsomeip::service_t kService = 0xFB1B;   /* GuidanceEventList */
const vsomeip::instance_t kInstance = 0x0080;
const vsomeip::major_version_t kMajor = 5;
const vsomeip::event_t kEvent = 0x8002;        /* the route box of each screen */
const vsomeip::eventgroup_t kGroup = 0x0002;
const vsomeip::service_t kGuidance = 0xFB1A;   /* Guidance */
const vsomeip::major_version_t kGuidanceMajor = 7;
/* Guidance's fields the card reads, each an event in a group of its own */
const struct {
    vsomeip::event_t event;
    vsomeip::eventgroup_t group;
    const char *name;
} kGuidanceFields[] = {
    {0x8002, 0x0002, "guidanceState"},          /* u32: 0 inactive, 1 calculating, 2 active */
    {0x8015, 0x0015, "guidingProvider"},        /* u32: 0 none, 1 CarPlay, 2 Android Auto, ... */
    {0x8005, 0x0005, "finalDestinationInfo"},   /* arrival.h */
};
const vsomeip::event_t kGuidanceState = 0x8002, kGuidingProvider = 0x8015, kDestination = 0x8005;
const vsomeip::service_t kKombi = 0xB51B;   /* KombiIF */
const vsomeip::instance_t kKombiInstance = 0x0001;
const vsomeip::major_version_t kKombiMajor = 1;
const vsomeip::event_t kShowTimeDate = 0x801E;   /* statusShowTimeDate: the car's clock (arrival.h) */
const vsomeip::eventgroup_t kKombiGroup = 0x0001;   /* every KombiIF field */
const char kAppName[] = "woc-guidance";
const char kVsomeipLib[] = "libvsomeip3.so.3";
/* finalDestinationInfo in the log: its length and its fixed part, the
 * bytes the card reads (arrival.h), never what follows (the destination's
 * position and more); a change of that part at most once a minute, or
 * once every 10 s when what the card shows of it changes */
const std::chrono::seconds kDestinationLogEvery(60), kDestinationLogMin(10);
/* Route box event kinds and units not known yet, each logged once: at most
 * this many of each */
const size_t kMaxLogged = 64;

int64_t steady_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/* vsomeip's runtime from the unit's library, loaded now (vsomeip_v3::
 * runtime::get(), the one function of it called by name); null and why when
 * it cannot be. */
std::shared_ptr<vsomeip::runtime> load_runtime(std::string *err)
{
    void *lib = dlopen(kVsomeipLib, RTLD_NOW | RTLD_GLOBAL);
    if (!lib) {
        const char *e = dlerror();
        *err = std::string(kVsomeipLib) + " not loaded (" + (e ? e : "no reason given") + ")";
        return nullptr;
    }
    using Get = std::shared_ptr<vsomeip::runtime> (*)();
    const Get get = reinterpret_cast<Get>(dlsym(lib, "_ZN10vsomeip_v37runtime3getEv"));
    if (!get) {
        *err = std::string(kVsomeipLib) + " has no vsomeip_v3::runtime::get()";
        return nullptr;
    }
    return get();
}

/* A big-endian u32 payload (an enum), or -1 when it is shorter. */
int u32_payload(const vsomeip::byte_t *d, vsomeip::length_t n)
{
    if (!d || n < 4)
        return -1;
    const uint32_t v = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | (uint32_t)d[3];
    return v > 0xFFFF ? 0xFFFF : (int)v;
}

std::string hex(const vsomeip::byte_t *d, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; i++) {
        out += digits[d[i] >> 4];
        out += digits[d[i] & 15];
    }
    return out;
}

}  // namespace

const int64_t GuidanceLink::kSettleMs;

GuidanceLink::GuidanceLink()
{
    if (pipe2(wake_, O_NONBLOCK | O_CLOEXEC) < 0)
        wake_[0] = wake_[1] = -1;
}

GuidanceLink::~GuidanceLink()
{
    stop();
    if (wake_[0] >= 0) close(wake_[0]);
    if (wake_[1] >= 0) close(wake_[1]);
}

void GuidanceLink::wake()
{
    char c = 0;
    ssize_t n = write(wake_[1], &c, 1);
    (void)n;
}

bool GuidanceLink::start(std::string *err)
{
    if (wake_[0] < 0) {
        *err = "pipe failed";
        return false;
    }
    const std::shared_ptr<vsomeip::runtime> rt = load_runtime(err);
    if (!rt)
        return false;
    /* No VSOMEIP_CONFIGURATION: the unit's /etc/vsomeip, as the HMI and
     * cluster-render have it. */
    app_ = rt->create_application(kAppName);
    if (!app_ || !app_->init()) {
        app_.reset();
        *err = "vsomeip application did not initialise";
        return false;
    }
    app_->register_availability_handler(
        kService, kInstance, [this](vsomeip::service_t, vsomeip::instance_t, bool up) { on_availability(up); },
        vsomeip::ANY_MAJOR, vsomeip::ANY_MINOR);
    app_->register_message_handler(kService, kInstance, kEvent,
                                   [this](const std::shared_ptr<vsomeip::message> &m) { on_message(m); });
    app_->register_subscription_status_handler(
        kService, kInstance, kGroup, kEvent,
        [](const vsomeip::service_t, const vsomeip::instance_t, const vsomeip::eventgroup_t, const vsomeip::event_t,
           const uint16_t code) {
            if (code == 0)
                log_info("guidance: the navigation's route box subscribed");
            else
                log_warn("guidance: the route box's subscription refused (%u)", (unsigned)code);
        },
        true);
    app_->register_availability_handler(
        kGuidance, kInstance, [this](vsomeip::service_t, vsomeip::instance_t, bool up) { on_guide_availability(up); },
        vsomeip::ANY_MAJOR, vsomeip::ANY_MINOR);
    app_->register_message_handler(kGuidance, kInstance, kGuidanceState,
                                   [this](const std::shared_ptr<vsomeip::message> &m) { on_guiding(m, false); });
    app_->register_message_handler(kGuidance, kInstance, kGuidingProvider,
                                   [this](const std::shared_ptr<vsomeip::message> &m) { on_guiding(m, true); });
    app_->register_message_handler(kGuidance, kInstance, kDestination,
                                   [this](const std::shared_ptr<vsomeip::message> &m) { on_destination(m); });
    for (const auto &f : kGuidanceFields) {
        const char *name = f.name;
        app_->register_subscription_status_handler(
            kGuidance, kInstance, f.group, f.event,
            [name](const vsomeip::service_t, const vsomeip::instance_t, const vsomeip::eventgroup_t,
                   const vsomeip::event_t, const uint16_t code) {
                if (code == 0)
                    log_info("guidance: the navigation's %s subscribed", name);
                else
                    log_warn("guidance: the navigation's %s: subscription refused (%u)", name, (unsigned)code);
            },
            true);
    }
    app_->register_availability_handler(
        kKombi, kKombiInstance, [this](vsomeip::service_t, vsomeip::instance_t, bool up) { on_kombi_availability(up); },
        vsomeip::ANY_MAJOR, vsomeip::ANY_MINOR);
    app_->register_message_handler(kKombi, kKombiInstance, kShowTimeDate,
                                   [this](const std::shared_ptr<vsomeip::message> &m) { on_clock(m); });
    app_->register_subscription_status_handler(
        kKombi, kKombiInstance, kKombiGroup, kShowTimeDate,
        [](const vsomeip::service_t, const vsomeip::instance_t, const vsomeip::eventgroup_t, const vsomeip::event_t,
           const uint16_t code) {
            if (code == 0)
                log_info("guidance: the car's clock (KombiIF statusShowTimeDate) subscribed");
            else
                log_warn("guidance: the car's clock: subscription refused (%u): no arrival time", (unsigned)code);
        },
        true);
    app_->request_service(kService, kInstance, kMajor, vsomeip::ANY_MINOR);
    app_->request_service(kGuidance, kInstance, kGuidanceMajor, vsomeip::ANY_MINOR);
    app_->request_service(kKombi, kKombiInstance, kKombiMajor, vsomeip::ANY_MINOR);
    std::shared_ptr<vsomeip::application> app = app_;
    thread_ = std::thread([app] { app->start(); });
    log_info("guidance: vsomeip application %s, waiting for the navigation's route box (0x%04x.0x%04x)", kAppName,
             (unsigned)kService, (unsigned)kInstance);
    return true;
}

void GuidanceLink::stop()
{
    if (!app_)
        return;
    bool subscribed, guide_subscribed, kombi_subscribed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        subscribed = subscribed_;
        guide_subscribed = guide_subscribed_;
        kombi_subscribed = kombi_subscribed_;
    }
    if (kombi_subscribed) {
        app_->unsubscribe(kKombi, kKombiInstance, kKombiGroup);
        app_->release_event(kKombi, kKombiInstance, kShowTimeDate);
    }
    if (subscribed) {
        app_->unsubscribe(kService, kInstance, kGroup);
        app_->release_event(kService, kInstance, kEvent);
    }
    if (guide_subscribed) {
        for (const auto &f : kGuidanceFields) {
            app_->unsubscribe(kGuidance, kInstance, f.group);
            app_->release_event(kGuidance, kInstance, f.event);
        }
    }
    app_->release_service(kService, kInstance);
    app_->release_service(kGuidance, kInstance);
    app_->release_service(kKombi, kKombiInstance);
    app_->clear_all_handler();
    app_->stop();
    if (thread_.joinable())
        thread_.join();
    app_.reset();
}

void GuidanceLink::on_availability(bool up)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (up == up_)
            return;
        up_ = up;
        if (up)
            up_since_ = std::chrono::steady_clock::now();
        else
            card_.clear_box();   /* no box: nothing to hold either */
    }
    log_info("guidance: the navigation's route box %s", up ? "offered" : "gone");
    wake();
}

void GuidanceLink::on_guide_availability(bool up)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (up == guide_up_)
            return;
        guide_up_ = up;
        if (up) {
            guide_up_since_ = std::chrono::steady_clock::now();
        } else {
            card_.set_state(-1);
            card_.set_provider(-1);
            provider_.store(-1);
            arrival_.clear();
        }
    }
    log_info("guidance: the navigation's Guidance service %s", up ? "offered" : "gone");
    wake();
}

void GuidanceLink::on_kombi_availability(bool up)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (up == kombi_up_)
            return;
        kombi_up_ = up;
        if (up)
            kombi_up_since_ = std::chrono::steady_clock::now();
        else
            clock_.clear();   /* not known: the next payload shows no arrival time */
    }
    log_info("guidance: KombiIF (the car's clock) %s", up ? "offered" : "gone");
}

void GuidanceLink::on_clock(const std::shared_ptr<vsomeip::message> &msg)
{
    const std::shared_ptr<vsomeip::payload> pl = msg ? msg->get_payload() : nullptr;
    if (!pl)
        return;
    const vsomeip::byte_t *d = pl->get_data();
    const size_t n = pl->get_length();
    const int sod = show_time_date(d, n);
    bool first, changed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        first = !clock_logged_;
        clock_logged_ = true;
        const int64_t now = steady_ms();
        if (sod < 0)
            clock_.clear();   /* out of range: no sample */
        else
            clock_.set(sod, now);
        /* a payload is checked as it comes; one that came before the clock
         * was known, once it is (ArrivalShown) */
        changed = sod >= 0 && arrival_.clock(clock_.now(arrival_ms_));
        note_check();
    }
    if (first)
        log_info("guidance: the car's clock (statusShowTimeDate), %zu bytes: %s (%s)", n,
                 hex(d, n < 16 ? n : 16).c_str(), sod < 0 ? "not a time" : "read");
    if (changed)
        wake();
}

void GuidanceLink::note_check()
{
    const ArrivalCheck c = arrival_.last_check();
    if (c == noted_check_)
        return;
    noted_check_ = c;
    switch (c) {
    case ArrivalCheck::Matches:
        log_info("guidance: the arrival time agrees with the car's clock and the time left (%+d s)", arrival_.diff_s());
        break;
    case ArrivalCheck::Corrected:
        log_info("guidance: the arrival time is %+d s off the car's clock and the time left, a time zone's: the card "
                 "shows the car's clock plus the time left",
                 arrival_.diff_s());
        break;
    case ArrivalCheck::Mismatch:
        log_info("guidance: the arrival time is %+d s off the car's clock and the time left: none shown",
                 arrival_.diff_s());
        break;
    case ArrivalCheck::NoClock:
        log_info("guidance: the car's clock not known: no arrival time shown");
        break;
    case ArrivalCheck::None:
        break;
    }
}

void GuidanceLink::on_guiding(const std::shared_ptr<vsomeip::message> &msg, bool provider)
{
    const std::shared_ptr<vsomeip::payload> pl = msg ? msg->get_payload() : nullptr;
    const int v = pl ? u32_payload(pl->get_data(), pl->get_length()) : -1;
    if (v < 0)
        return;
    int was, now, before;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        was = card_.guiding();
        before = provider ? card_.provider() : card_.state();
        if (provider)
            card_.set_provider(v);
        else
            card_.set_state(v);
        now = card_.guiding();
        arrival_.guiding(was, now);
        if (provider) {
            arrival_.provider(before, v);
            provider_.store(v);
        }
    }
    if (v == before)
        return;
    log_info("guidance: the navigation's %s %d", provider ? "guidingProvider" : "guidanceState", v);
    if (now != was)
        log_info("guidance: the navigation %s", now == 1 ? "guides" : now == 0 ? "does not guide" : "guiding not known");
    wake();
}

void GuidanceLink::on_destination(const std::shared_ptr<vsomeip::message> &msg)
{
    const std::shared_ptr<vsomeip::payload> pl = msg ? msg->get_payload() : nullptr;
    if (!pl)
        return;
    const vsomeip::byte_t *d = pl->get_data();
    const size_t n = pl->get_length();
    const size_t fixed = n < kArrivalFixedBytes ? n : kArrivalFixedBytes;
    const std::string bytes(reinterpret_cast<const char *>(d), fixed);
    const auto now = std::chrono::steady_clock::now();
    bool log_it, changed;
    std::string arrival;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        arrival_ms_ = steady_ms();
        changed = arrival_.set(d, n, clock_.now(arrival_ms_));
        note_check();
        arrival = arrival_.time();
        const auto since = now - destination_logged_at_;
        log_it = bytes != logged_destination_ &&
                 (logged_destination_.empty() || since >= kDestinationLogEvery || (changed && since >= kDestinationLogMin));
        if (log_it) {
            logged_destination_ = bytes;
            destination_logged_at_ = now;
        }
    }
    if (log_it)
        log_info("guidance: finalDestinationInfo, %zu bytes, the first %zu: %s (arrival %s)", n, fixed, hex(d, fixed).c_str(),
                 arrival.empty() ? "none" : arrival.c_str());
    if (changed)
        wake();
}

void GuidanceLink::on_message(const std::shared_ptr<vsomeip::message> &msg)
{
    const std::shared_ptr<vsomeip::payload> pl = msg ? msg->get_payload() : nullptr;
    if (!pl)
        return;
    std::vector<RouteBoxEvent> events;
    if (!parse_route_box(pl->get_data(), pl->get_length(), kClusterRouteBox, &events))
        return;   /* about other screens only */
    Maneuver m;
    const bool whole = route_box_maneuver(events, &m);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        notifications_++;
        if (!events.empty()) {
            const RouteBoxEvent &e = events.front();
            const uint32_t key = (e.kind & 0xFFFF) << 16 | (e.direction & 0xFFFF);
            if (!event_known(e.kind, e.direction) && !logged_events_.count(key) &&
                logged_events_.size() + new_events_.size() < kMaxLogged)
                new_events_.insert(key);
            if (e.kind != kRouteBoxEmpty && !unit_known(e.unit) && !logged_units_.count(e.unit) &&
                logged_units_.size() + new_units_.size() < kMaxLogged)
                new_units_.insert(e.unit);
        }
        /* the list mid-rebuild: the box keeps what it had */
        if (whole)
            card_.set_box(m, steady_ms());
    }
    wake();
}

bool GuidanceLink::take(Maneuver *m)
{
    if (!app_)
        return false;
    char buf[64];
    while (read(wake_[0], buf, sizeof buf) > 0) {
    }
    bool subscribe = false, guide_subscribe = false, kombi_subscribe = false, changed = false, first = false;
    std::set<uint32_t> events, units;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        if (up_ && !subscribed_ && now - up_since_ >= std::chrono::milliseconds(kSettleMs)) {
            subscribed_ = true;
            subscribe = true;
        }
        if (guide_up_ && !guide_subscribed_ && now - guide_up_since_ >= std::chrono::milliseconds(kSettleMs)) {
            guide_subscribed_ = true;
            guide_subscribe = true;
        }
        if (kombi_up_ && !kombi_subscribed_ && now - kombi_up_since_ >= std::chrono::milliseconds(kSettleMs)) {
            kombi_subscribed_ = true;
            kombi_subscribe = true;
        }
        if (notifications_ && !first_logged_) {
            first_logged_ = true;
            first = true;
        }
        events.swap(new_events_);
        units.swap(new_units_);
        logged_events_.insert(events.begin(), events.end());
        logged_units_.insert(units.begin(), units.end());
        /* each pass, as a hold's time runs out too (guided_card.h) */
        Maneuver shown = card_.shown(steady_ms());
        if (shown.kind != Maneuver::None && card_.guiding() != 0) {
            shown.arrival = arrival_.time();
            shown.remaining = arrival_.left();
        }
        if (shown != published_) {
            published_ = shown;
            *m = shown;
            changed = true;
        }
    }
    if (subscribe) {
        /* outside the lock: vsomeip may call the handlers from here */
        app_->request_event(kService, kInstance, kEvent, std::set<vsomeip::eventgroup_t>{kGroup},
                            vsomeip::event_type_e::ET_UNKNOWN, vsomeip::reliability_type_e::RT_UNKNOWN);
        app_->subscribe(kService, kInstance, kGroup, kMajor);
        log_info("guidance: asking for the route box, its service offered %lld s ago",
                 (long long)(kSettleMs / 1000));
    }
    if (guide_subscribe) {
        for (const auto &f : kGuidanceFields) {
            app_->request_event(kGuidance, kInstance, f.event, std::set<vsomeip::eventgroup_t>{f.group},
                                vsomeip::event_type_e::ET_UNKNOWN, vsomeip::reliability_type_e::RT_UNKNOWN);
            app_->subscribe(kGuidance, kInstance, f.group, kGuidanceMajor);
        }
        log_info("guidance: asking for whether the navigation guides and its arrival time, its Guidance service "
                 "offered %lld s ago",
                 (long long)(kSettleMs / 1000));
    }
    if (kombi_subscribe) {
        app_->request_event(kKombi, kKombiInstance, kShowTimeDate, std::set<vsomeip::eventgroup_t>{kKombiGroup},
                            vsomeip::event_type_e::ET_UNKNOWN, vsomeip::reliability_type_e::RT_UNKNOWN);
        app_->subscribe(kKombi, kKombiInstance, kKombiGroup, kKombiMajor);
        log_info("guidance: asking for the car's clock, KombiIF offered %lld s ago", (long long)(kSettleMs / 1000));
    }
    if (first)
        log_info("guidance: the first route box for the cluster came");
    for (uint32_t k : events)
        log_info("guidance: route box event kind %u, direction %u, not known yet: a plain mark on the card",
                 (unsigned)(k >> 16), (unsigned)(k & 0xFFFF));
    for (uint32_t u : units)
        log_info("guidance: route box distance unit %u not known yet: the number alone", (unsigned)u);
    return changed;
}

}  // namespace woc
