// SPDX-License-Identifier: GPL-3.0-or-later
/* The arrival time and the time left the turn card shows (turn_card.h),
 * from the navigation's finalDestinationInfo: Guidance (SOME/IP 0xFB1A,
 * major 7, instance 0x0080), field event 0x8005 in eventgroup 0x0005, which
 * guidance_link.h receives. NavController forwards the phone's (its last
 * waypoint) as it comes: carplay makes CarPlay's arrival time UTC plus the
 * phone's time zone and daylight saving offsets, which stay 0 when the phone
 * has not sent them, and aapd makes Android Auto's the car's displayed clock
 * plus the time left.
 *
 * The payload is the bare struct in CommonAPI's big-endian serialisation
 * (route_box.h), Bool a byte, an enum a u32. Its fixed part, as the unit's
 * interface definition (de_bmw_infotainment_navigation_guiding_Guidance)
 * lays it out:
 *
 *    0 u32 delayTime        4 u32 delayStatus      8 u32 travelTime (s left)
 *   12 u8  timeOffset.valid 13 i16 timeZoneOffset 15 i16 daylightSavingOffset
 *   17 u8  date.invalid     18 u16 year           20 u8 month   21 u8 day
 *   22 u8  time.invalid     23 u8  hour           24 u8 minute  25 u8 seconds
 *
 * then the distance and more, which the card does not need. hour:minute
 * is local wall time as the phone gave it: timeOffset.valid is always 0 and
 * the offsets are never applied. travelTime is the time left in seconds.
 * Without a route: ffffffff 00000000 ffffffff 00 0000 0000 01 0000 00 00 01
 * 00 00 00.
 *
 * Since nothing in the payload says whether its hour is the car's, the card
 * checks it against the car's own clock (LocalClock, KombiIF's
 * statusShowTimeDate) plus the time left (check_arrival): it shows the
 * payload's time where the two agree, the car's clock plus the time left
 * where they differ by a time zone's whole quarter hours, and nothing
 * otherwise, or while the car's clock is not known: no arrival time rather
 * than a wrong one. */
#ifndef WOC_ARRIVAL_H
#define WOC_ARRIVAL_H

#include <stddef.h>
#include <stdint.h>

#include <cstdio>
#include <string>
#include <vector>

namespace woc {

const size_t kArrivalFixedBytes = 26;

/* The arrival time in a finalDestinationInfo payload as "HH:MM" (24-hour,
 * zero-padded), or "" when there is none to show: a payload shorter than
 * its fixed part, a Bool that is neither 0 nor 1 (laid out otherwise than
 * read here), time.invalid set, an hour, minute or second out of range, or
 * a valid date with a month or day out of range. */
inline std::string arrival_time(const uint8_t *p, size_t n)
{
    if (!p || n < kArrivalFixedBytes)
        return "";
    if (p[12] > 1 || p[17] > 1 || p[22] != 0)
        return "";
    const unsigned hour = p[23], minute = p[24], seconds = p[25];
    if (hour > 23 || minute > 59 || seconds > 59)
        return "";
    if (p[17] == 0 && (p[20] < 1 || p[20] > 12 || p[21] < 1 || p[21] > 31))
        return "";
    char out[8];
    std::snprintf(out, sizeof out, "%02u:%02u", hour, minute);
    return out;
}

/* At most this much time left reads as sane: a few days. */
const uint32_t kMaxTravelSeconds = 4 * 24 * 3600;

/* The time left to the destination (travelTime, the u32 at 8) as the card
 * shows it, in whole minutes rounded: "12 min" under an hour, "1 h 05" from
 * one; "" without an arrival time to show (arrival_time) or with a travel
 * time of 0 or more than kMaxTravelSeconds. "min" and "h" stay as they are
 * in every language: the card's font covers Latin, Greek and Cyrillic
 * only. */
inline std::string time_left(const uint8_t *p, size_t n)
{
    if (arrival_time(p, n).empty())
        return "";
    const uint32_t s = (uint32_t)p[8] << 24 | (uint32_t)p[9] << 16 | (uint32_t)p[10] << 8 | (uint32_t)p[11];
    if (s == 0 || s > kMaxTravelSeconds)
        return "";
    const unsigned minutes = (s + 30) / 60 > 0 ? (s + 30) / 60 : 1;
    char out[16];
    if (minutes < 60)
        std::snprintf(out, sizeof out, "%u min", minutes);
    else
        std::snprintf(out, sizeof out, "%u h %02u", minutes / 60, minutes % 60);
    return out;
}

/* The car's local time of day, as the cluster shows it: KombiIF (SOME/IP
 * 0xB51B, major 1, instance 1) statusShowTimeDate, field event 0x801E in
 * eventgroup 1, a bare big-endian struct of kShowTimeDateBytes:
 *
 *   0 u8 hour  1 u8 minute  2 u8 second  3 u8 day  4 u8 weekday (enum)
 *   5 u8 month  6 u16 year  8 u8 status
 *
 * (the widths as the head unit's KombiIF SOME/IP proxy deploys them; 255,
 * 15 for weekday, month and status, and 65535 for the year mean invalid).
 * The seconds of the day, or -1 for a payload of another length or with a
 * field out of range. */
const size_t kShowTimeDateBytes = 9;

inline int show_time_date(const uint8_t *p, size_t n)
{
    if (!p || n != kShowTimeDateBytes)
        return -1;
    const unsigned hour = p[0], minute = p[1], second = p[2], day = p[3], weekday = p[4], month = p[5], status = p[8];
    const unsigned year = (unsigned)p[6] << 8 | p[7];
    if (hour > 23 || minute > 59 || second > 59 || day < 1 || day > 31 || weekday > 7 || month < 1 || month > 12 ||
        year == 0xFFFF || status == 15)
        return -1;
    return (int)(hour * 3600 + minute * 60 + second);
}

/* The car's local time of day from its last statusShowTimeDate, advanced by
 * the monotonic time since (the head unit has no time zone: its localtime()
 * is UTC). */
class LocalClock {
public:
    void set(int seconds_of_day, int64_t now_ms)
    {
        sod_ = seconds_of_day;
        at_ms_ = now_ms;
    }
    void clear() { sod_ = -1; }
    /* The time of day at now_ms (a CLOCK_MONOTONIC time, before the sample
     * too), -1 while not known. */
    int now(int64_t now_ms) const
    {
        if (sod_ < 0)
            return -1;
        const int64_t d = now_ms - at_ms_, since = d >= 0 ? d / 1000 : -((999 - d) / 1000);
        return (int)(((sod_ + since) % 86400 + 86400) % 86400);
    }

private:
    int sod_ = -1;
    int64_t at_ms_ = 0;
};

/* How a payload's arrival time compares with the car's clock plus its time
 * left (check_arrival). */
enum class ArrivalCheck {
    None,        /* no valid arrival time, or no travelTime from above 0 to kMaxTravelSeconds */
    NoClock,     /* the car's clock not known */
    Matches,     /* within kArrivalSlackS: the payload's time */
    Corrected,   /* off by whole quarter hours (a time zone): the car's clock plus the time left */
    Mismatch,    /* anything else */
};

const int kArrivalSlackS = 120;

/* The arrival time the card shows for payload p at the car's local time of
 * day local_now (-1: not known), in *time ("" for none), and the difference
 * the check found in *diff_s: the payload's time minus local_now plus the
 * time left, wrapped into (-12 h, 12 h]. Matches within kArrivalSlackS:
 * the payload's HH:MM. At least 15 min off and within kArrivalSlackS of a
 * multiple of 15 min: the car's clock's minute plus the whole minutes left,
 * as NavController rounds. Otherwise none. */
inline ArrivalCheck check_arrival(const uint8_t *p, size_t n, int local_now, std::string *time, int *diff_s)
{
    time->clear();
    *diff_s = 0;
    const std::string payload = arrival_time(p, n);
    if (payload.empty() || time_left(p, n).empty())
        return ArrivalCheck::None;
    if (local_now < 0)
        return ArrivalCheck::NoClock;
    const uint32_t travel = (uint32_t)p[8] << 24 | (uint32_t)p[9] << 16 | (uint32_t)p[10] << 8 | (uint32_t)p[11];
    const int64_t expected = ((int64_t)local_now + travel) % 86400, got = (int64_t)p[23] * 3600 + p[24] * 60 + p[25];
    int64_t d = ((got - expected) % 86400 + 86400) % 86400;
    if (d > 43200)
        d -= 86400;
    *diff_s = (int)d;
    const int64_t ad = d < 0 ? -d : d;
    if (ad <= kArrivalSlackS) {
        *time = payload;
        return ArrivalCheck::Matches;
    }
    const int64_t off = ad % 900, to_quarter = off < 900 - off ? off : 900 - off;
    if (ad >= 900 && to_quarter <= kArrivalSlackS) {
        const unsigned minute = (unsigned)((local_now / 60 + travel / 60) % 1440);
        char out[8];
        std::snprintf(out, sizeof out, "%02u:%02u", minute / 60, minute % 60);
        *time = out;
        return ArrivalCheck::Corrected;
    }
    return ArrivalCheck::Mismatch;
}

/* What the card shows of the arrival (guidance_link.h): the last payload's
 * arrival time, as check_arrival lets it through, and its time left with
 * it, never without it; dropped when the navigation stops guiding or
 * guidance passes from one phone to another (guidingProvider from one
 * non-zero value to another: CarPlay to Android Auto), and kept at a
 * route's start (0 to a phone), whose payload may come just before.
 *
 * Each payload is checked once, against the car's clock as it comes, and
 * its outcome kept until the next: the navigation sends none while the car
 * stands still, and the time left then stays as it was. A payload that came
 * while the car's clock was not known is checked once the clock is, against
 * the clock's time when the payload came. */
class ArrivalShown {
public:
    /* A finalDestinationInfo payload, checked against the car's local time
     * of day local_now (-1: not known); true when what the card shows
     * changed. */
    bool set(const uint8_t *p, size_t n, int local_now)
    {
        payload_.assign(p, p + (n < kArrivalFixedBytes ? n : kArrivalFixedBytes));
        return check(local_now);
    }
    /* A sample of the car's clock: the last payload checked if it came
     * while the clock was not known, against local_now, the car's time of
     * day when that payload came; true when what the card shows changed. */
    bool clock(int local_now)
    {
        if (check_ != ArrivalCheck::NoClock || local_now < 0)
            return false;
        return check(local_now);
    }
    /* The guiding as GuidedCard::guiding() says, before and after a change. */
    void guiding(int was, int now)
    {
        if (now == 0 && was != 0)
            clear();
    }
    /* guidingProvider before and after a change (-1: not known). */
    void provider(int before, int now)
    {
        if (before > 0 && now > 0 && before != now)
            clear();
    }
    void clear()
    {
        payload_.clear();
        time_.clear();
        left_.clear();
        check_ = ArrivalCheck::None;
        diff_s_ = 0;
    }
    const std::string &time() const { return time_; }
    const std::string &left() const { return left_; }
    /* The last check and the difference it found (check_arrival). */
    ArrivalCheck last_check() const { return check_; }
    int diff_s() const { return diff_s_; }

private:
    bool check(int local_now)
    {
        std::string time;
        check_ = check_arrival(payload_.data(), payload_.size(), local_now, &time, &diff_s_);
        const std::string left = time.empty() ? std::string() : time_left(payload_.data(), payload_.size());
        const bool changed = time != time_ || left != left_;
        time_ = time;
        left_ = left;
        return changed;
    }

    std::vector<uint8_t> payload_;   /* the last payload's fixed part */
    std::string time_, left_;
    ArrivalCheck check_ = ArrivalCheck::None;
    int diff_s_ = 0;
};

}  // namespace woc

#endif
