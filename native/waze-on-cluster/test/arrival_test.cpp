// SPDX-License-Identifier: GPL-3.0-or-later
/* Host test of the arrival time and the time left (arrival.h): a
 * finalDestinationInfo payload laid out as the interface definition says
 * gives its "HH:MM", zero-padded, with the rest of the struct after the
 * fixed part or without it; none for a payload shorter than the fixed part,
 * time.invalid set, an hour, minute or second out of range, a Bool that is
 * neither 0 nor 1, or a valid date out of range; an invalid date alone
 * changes nothing. The time left in minutes, then hours and minutes, none
 * for 0 s, more than a few days or no arrival time. What the card shows
 * kept at a route's start, before or after the payload, and dropped when
 * guidance passes between CarPlay and Android Auto, either way, or stops.
 * The car's clock from statusShowTimeDate, none for a field out of range,
 * advanced through midnight. The check against it plus the time left: the
 * payload's time within 2 min, the car's clock plus the time left off by a
 * time zone's quarter hours (whole minutes, as NavController rounds),
 * nothing for any other difference, no clock, no time left or the no-route
 * default, through midnight too; the time left only with a time. Each
 * payload judged once as it comes, its outcome kept while the clock goes on
 * (standing still); one that came before the clock judged once when the
 * first sample comes. */
#include <cstdio>
#include <string>
#include <vector>

#include "arrival.h"

using namespace woc;

static int failures;

static void ok(const char *name, bool cond)
{
    std::printf("%-4s %s\n", cond ? "ok" : "FAIL", name);
    if (!cond) failures++;
}

namespace {

/* The fixed part: a delay of 0, travelTime 1260 s, offsets included
 * (UTC+1, no daylight saving), 2026-12-05, then the time. */
std::vector<uint8_t> payload(uint8_t hour, uint8_t minute, uint8_t seconds = 0, uint8_t time_invalid = 0)
{
    return {0, 0, 0, 0,          /* delayTime */
            0, 0, 0, 1,          /* delayStatus GREEN */
            0, 0, 0x04, 0xEC,    /* travelTime 1260 */
            1, 0, 60, 0, 0,      /* timeOffset: valid, +60, 0 */
            0, 0x07, 0xEA, 12, 5,   /* date: valid, 2026-12-05 */
            time_invalid, hour, minute, seconds};
}

std::string at(const std::vector<uint8_t> &p) { return arrival_time(p.data(), p.size()); }

/* p with travelTime s */
std::vector<uint8_t> travel(std::vector<uint8_t> p, uint32_t s)
{
    p[8] = (uint8_t)(s >> 24);
    p[9] = (uint8_t)(s >> 16);
    p[10] = (uint8_t)(s >> 8);
    p[11] = (uint8_t)s;
    return p;
}

std::string left(const std::vector<uint8_t> &p) { return time_left(p.data(), p.size()); }

/* the car's time of day that agrees with payload(14, 5, 30): 14:05:30 less 1260 s */
const int NOW = 13 * 3600 + 44 * 60 + 30;

}  // namespace

int main()
{
    std::vector<uint8_t> p = payload(14, 5, 30);
    ok("the fixed part: its size", p.size() == kArrivalFixedBytes);
    ok("14:05:30 as 14:05", at(p) == "14:05");
    ok("zero-padded: 09:07", at(payload(9, 7)) == "09:07");
    ok("midnight and the last minute", at(payload(0, 0)) == "00:00" && at(payload(23, 59, 59)) == "23:59");
    std::vector<uint8_t> whole = p;
    const uint8_t rest[] = {0, 0, 0, 10, 0xEF, 0xBB, 0xBF, '2', '1', ',', '5', 0, 0, 0, 0, 1};   /* "21,5" km, ... */
    whole.insert(whole.end(), rest, rest + sizeof rest);
    ok("the rest of the struct after it: the same", at(whole) == "14:05");

    ok("no payload: none", arrival_time(nullptr, 0).empty());
    ok("one byte short of the fixed part: none", arrival_time(p.data(), p.size() - 1).empty());
    ok("only the travel time: none", arrival_time(p.data(), 12).empty());
    ok("time.invalid: none", at(payload(14, 5, 0, 1)).empty());
    ok("hour 24: none", at(payload(24, 0)).empty());
    ok("minute 60: none", at(payload(12, 60)).empty());
    ok("second 60: none", at(payload(12, 0, 60)).empty());
    std::vector<uint8_t> b = p;
    b[12] = 7;
    ok("timeOffset.valid neither 0 nor 1 (another layout): none", at(b).empty());
    b = p;
    b[17] = 0xFF;
    ok("date.invalid neither 0 nor 1: none", at(b).empty());
    b = p;
    b[22] = 2;
    ok("time.invalid neither 0 nor 1: none", at(b).empty());
    b = p;
    b[20] = 13;
    ok("a valid date in month 13: none", at(b).empty());
    b = p;
    b[21] = 0;
    ok("a valid date on day 0: none", at(b).empty());
    b = p;
    b[17] = 1;
    b[20] = 0;
    b[21] = 0;
    ok("an invalid date alone: the time still shown", at(b) == "14:05");
    std::vector<uint8_t> garbage(64, 0xA5);
    ok("garbage: none", at(garbage).empty());

    /* the time left, from travelTime */
    ok("time left: 1260 s as 21 min", left(p) == "21 min");
    ok("time left: whole minutes rounded, 1 min at least", left(travel(p, 749)) == "12 min" && left(travel(p, 750)) == "13 min" &&
                                                             left(travel(p, 10)) == "1 min");
    ok("time left: under an hour in minutes", left(travel(p, 59 * 60)) == "59 min");
    ok("time left: from an hour, hours and minutes", left(travel(p, 3570)) == "1 h 00" && left(travel(p, 3900)) == "1 h 05" &&
                                                         left(travel(p, 23 * 3600 + 59 * 60)) == "23 h 59");
    ok("time left: none for 0 s or more than a few days", left(travel(p, 0)).empty() &&
                                                            left(travel(p, kMaxTravelSeconds + 1)).empty() &&
                                                            left(travel(p, 0xFFFFFFFFu)).empty() &&
                                                            left(travel(p, kMaxTravelSeconds)) == "96 h 00");
    ok("time left: none without an arrival time to show", left(payload(14, 5, 0, 1)).empty() &&
                                                            time_left(p.data(), p.size() - 1).empty());

    /* the car's clock: KombiIF statusShowTimeDate */
    {
        const std::vector<uint8_t> clk = {13, 44, 30, 5, 6, 12, 0x07, 0xEA, 0};   /* 13:44:30, Sat 2026-12-05 */
        ok("clock: 13:44:30 as seconds of the day", show_time_date(clk.data(), clk.size()) == NOW);
        ok("clock: one byte short: no sample", show_time_date(clk.data(), clk.size() - 1) == -1 && show_time_date(nullptr, 0) == -1);
        std::vector<uint8_t> longer = clk;
        longer.push_back(0);
        ok("clock: one byte long: no sample", show_time_date(longer.data(), longer.size()) == -1);
        const struct {
            size_t at;
            uint8_t v;
            const char *what;
        } bad_fields[] = {{0, 255, "hour 255"}, {0, 24, "hour 24"}, {1, 60, "minute 60"}, {2, 255, "second 255"},
                          {3, 0, "day 0"}, {3, 255, "day 255"}, {4, 15, "weekday 15"}, {4, 8, "weekday 8"}, {5, 15, "month 15"}, {5, 0, "month 0"}, {8, 15, "status 15"}};
        for (const auto &b : bad_fields) {
            std::vector<uint8_t> c = clk;
            c[b.at] = b.v;
            ok((std::string("clock: ") + b.what + ": no sample").c_str(), show_time_date(c.data(), c.size()) == -1);
        }
        std::vector<uint8_t> c = clk;
        c[6] = 0xFF;
        c[7] = 0xFF;
        ok("clock: year 65535: no sample", show_time_date(c.data(), c.size()) == -1);
        LocalClock lc;
        ok("clock: not known before a sample", lc.now(1000) == -1);
        lc.set(86399, 1000);
        ok("clock: advanced by the monotonic time since, through midnight", lc.now(1000) == 86399 && lc.now(2999) == 0 &&
                                                                              lc.now(61000) == 59);
        ok("clock: read before its sample, back through midnight", lc.now(500) == 86398 && lc.now(1) == 86398 &&
                                                                    lc.now(0) == 86398 && lc.now(-1) == 86397);
        lc.set(10, 1000000);
        ok("clock: 20 min before its sample", lc.now(1000000 - 1200 * 1000) == 86400 - 1190);
        lc.clear();
        ok("clock: cleared, not known", lc.now(5000) == -1);
    }

    /* the arrival time checked against the car's clock plus the time left */
    {
        std::string t;
        int d = 0;
        ok("check: agrees (14:05:30 = 13:44:30 + 21 min): the payload's time",
           check_arrival(p.data(), p.size(), NOW, &t, &d) == ArrivalCheck::Matches && t == "14:05" && d == 0);
        ok("check: 2 min off still agrees", check_arrival(p.data(), p.size(), NOW + 120, &t, &d) == ArrivalCheck::Matches &&
                                                 t == "14:05" && d == -120);
        ok("check: 2 min 1 s off: none", check_arrival(p.data(), p.size(), NOW + 121, &t, &d) == ArrivalCheck::Mismatch &&
                                              t.empty() && d == -121);
        /* the car at 14:44:30 (UTC+1) and the phone's time in UTC: an hour off */
        ok("check: an hour off (a time zone): the car's clock plus the whole minutes left",
           check_arrival(p.data(), p.size(), NOW + 3600, &t, &d) == ArrivalCheck::Corrected && t == "15:05" && d == -3600);
        ok("check: 5 h 30 min off, 1 min more (a half-hour zone, its slack): corrected",
           check_arrival(p.data(), p.size(), NOW - 5 * 3600 - 30 * 60 + 60, &t, &d) == ArrivalCheck::Corrected &&
               t == "08:36" && d == 5 * 3600 + 30 * 60 - 60);
        ok("check: 7 min off, no quarter hours: none", check_arrival(p.data(), p.size(), NOW + 420, &t, &d) == ArrivalCheck::Mismatch &&
                                                          t.empty());
        ok("check: 37 min off (between quarters): none", check_arrival(p.data(), p.size(), NOW + 37 * 60, &t, &d) == ArrivalCheck::Mismatch &&
                                                            t.empty());
        ok("check: the car's clock not known: none", check_arrival(p.data(), p.size(), -1, &t, &d) == ArrivalCheck::NoClock && t.empty());
        ok("check: no time left (travelTime 0): none", check_arrival(travel(p, 0).data(), p.size(), NOW, &t, &d) == ArrivalCheck::None &&
                                                          t.empty());
        const std::vector<uint8_t> nr = {0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0,
                                         1, 0, 0, 0, 0, 1, 0, 0, 0};
        ok("check: the no-route default: none", check_arrival(nr.data(), nr.size(), NOW, &t, &d) == ArrivalCheck::None && t.empty());
        /* past midnight: the car at 23:50:00, 20 min left, the phone's time 00:10 */
        const std::vector<uint8_t> late = travel(payload(0, 10, 0), 1200);
        ok("check: through midnight: agrees", check_arrival(late.data(), late.size(), 23 * 3600 + 50 * 60, &t, &d) == ArrivalCheck::Matches &&
                                                   t == "00:10" && d == 0);
        ok("check: through midnight an hour off: the car's clock plus the time left, past midnight",
           check_arrival(late.data(), late.size(), 23 * 3600 + 50 * 60 - 3600, &t, &d) == ArrivalCheck::Corrected && t == "23:10" &&
               d == 3600);
        ok("check: NavController's rounding: the car's minute plus whole minutes left",
           check_arrival(travel(p, 1290).data(), p.size(), NOW + 3600 + 59, &t, &d) == ArrivalCheck::Corrected && t == "15:06");
    }

    /* what the card shows across the navigation's changes */
    {
        ArrivalShown n;
        ok("shown: a payload before the clock: neither the time nor the time left",
           n.set(p.data(), p.size(), -1) == false && n.time().empty() && n.left().empty() && n.last_check() == ArrivalCheck::NoClock);
        ok("shown: no sample yet changes nothing", !n.clock(-1) && n.time().empty());
        ok("shown: the first clock sample: that payload checked once, its time and time left",
           n.clock(NOW) && n.time() == "14:05" && n.left() == "21 min" && n.last_check() == ArrivalCheck::Matches);
        /* standing still: no new payload while the clock goes on */
        ok("shown: the clock 10 min on, the payload unchanged: the time kept", !n.clock(NOW + 600) && n.time() == "14:05" &&
                                                                                   n.left() == "21 min");
        ok("shown: and an hour on: still kept", !n.clock(NOW + 3600) && n.time() == "14:05");
        ok("shown: a new payload 7 min off the clock: neither", n.set(p.data(), p.size(), NOW + 420) && n.time().empty() &&
                                                                   n.left().empty() && n.last_check() == ArrivalCheck::Mismatch);
        ok("shown: a later clock sample does not judge it again", !n.clock(NOW) && n.time().empty());
        ok("shown: a new payload a time zone off: the corrected time with its time left",
           n.set(p.data(), p.size(), NOW + 3600) && n.time() == "15:05" && n.left() == "21 min");
        /* a payload that came 20 min before the clock was known: judged
         * against the clock's time when it came, not when the sample came */
        ArrivalShown late;
        LocalClock lc;
        const int64_t came = 5000000;
        late.set(p.data(), p.size(), lc.now(came));
        lc.set((NOW + 1200) % 86400, came + 1200 * 1000);
        ok("shown: a payload 20 min older than the first clock sample: judged as it came",
           late.clock(lc.now(came)) && late.time() == "14:05" && late.last_check() == ArrivalCheck::Matches);
        ArrivalShown a;
        ok("shown: a payload's time and time left", a.set(p.data(), p.size(), NOW) && a.time() == "14:05" && a.left() == "21 min");
        ok("shown: the same payload again changes nothing", !a.set(p.data(), p.size(), NOW));
        a.provider(0, 1);
        ok("shown: kept when a route starts after it came (provider 0 to CarPlay)", a.time() == "14:05" && a.left() == "21 min");
        a.provider(1, 2);
        ok("shown: dropped when guidance passes from CarPlay to Android Auto", a.time().empty() && a.left().empty());
        a.set(p.data(), p.size(), NOW);
        a.provider(2, 1);
        ok("shown: dropped when it passes from Android Auto to CarPlay", a.time().empty());
        ArrivalShown b;
        b.provider(-1, 0);
        b.provider(0, 2);
        b.set(p.data(), p.size(), NOW);
        ok("shown: a route's start before the payload (not known, 0, then Android Auto): the payload's time",
           b.time() == "14:05");
        b.provider(2, 2);
        ok("shown: the same provider again keeps it", b.time() == "14:05");
        b.guiding(1, 1);
        ok("shown: still guiding keeps it", b.time() == "14:05");
        b.guiding(1, 0);
        ok("shown: dropped when the navigation stops guiding", b.time().empty() && b.left().empty());
        std::vector<uint8_t> bad = payload(14, 5, 0, 1);
        b.set(p.data(), p.size(), NOW);
        ok("shown: an invalid time drops both", b.set(bad.data(), bad.size(), NOW) && b.time().empty() && b.left().empty());
    }

    std::printf("%s\n", failures ? "FAILED" : "all ok");
    return failures ? 1 : 0;
}
