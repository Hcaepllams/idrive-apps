/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu, sergey-olefir */
#include "loss_guard.h"

#include <algorithm>

#include "log.h"

namespace crs {

void LossGuard::gone(const std::vector<Suspect> &suspects, const std::vector<std::string> &candidates,
                     int64_t now_ms)
{
    if (gone_ms_ >= 0)
        return;
    gone_ms_ = now_ms;
    candidates_ = candidates;
    suspects_.clear();
    if (on())
        for (const Suspect &s : suspects)
            if (s.after_ms >= 0 && s.after_ms <= cfg_.window_ms)
                suspects_.push_back(s);
}

LossGuard::Verdict LossGuard::back(int64_t away_ms)
{
    Verdict v;
    if (gone_ms_ < 0)
        return v;
    const int64_t gone_ms = gone_ms_;
    gone_ms_ = -1;
    std::vector<Suspect> suspects;
    suspects.swap(suspects_);
    std::vector<std::string> candidates;
    candidates.swap(candidates_);
    if (!on())
        return v;
    if (away_ms >= cfg_.ignition_ms) {
        v.ignition = true;
        v.released = ignition("the display service was away " + std::to_string(away_ms / 1000) + " s");
        return v;
    }
    v.suspected = !suspects.empty();
    if (!candidates.empty()) {
        /* One at a time: only the candidates changed. */
        std::vector<Suspect> in;
        for (const Suspect &s : suspects)
            if (std::find(candidates.begin(), candidates.end(), s.app) != candidates.end())
                in.push_back(s);
        if (in.empty() && !suspects.empty())
            log_info("loss guard: the display service went away while the apps came back one at a time, no "
                     "candidate in the window: no strike");
        suspects.swap(in);
        if (suspects.size() > 1 && ++ambiguous_ >= 2) {
            /* The second in a row: the one whose event came last before the
             * loss, of those at once the one let in latest, so the loop
             * ends. */
            ambiguous_ = 0;
            const Suspect *pick = nullptr;
            for (const std::string &app : candidates)
                for (const Suspect &s : suspects)
                    if (s.app == app && (!pick || s.after_ms < pick->after_ms))
                        pick = &s;
            log_warn("loss guard: the display service went away a second time in a row with more than one "
                     "candidate in the window: %s, %lld ms after its event, struck",
                     pick->app.c_str(), (long long)pick->after_ms);
            strike(*pick, gone_ms, away_ms, &v);
            return v;
        }
        if (suspects.size() <= 1)
            ambiguous_ = 0;
    } else {
        ambiguous_ = 0;
    }
    if (suspects.size() > 1) {
        std::string who;
        for (const Suspect &s : suspects)
            who += (who.empty() ? "" : ", ") + s.app + " " + std::to_string(s.after_ms) + " ms after " + s.what;
        log_warn("loss guard: the display service went away with more than one app in the window (%s), back after "
                 "%lld ms: no strike; the apps are let back one at a time",
                 who.c_str(), (long long)away_ms);
        return v;
    }
    if (suspects.size() == 1)
        strike(suspects[0], gone_ms, away_ms, &v);
    return v;
}

std::vector<std::string> LossGuard::ignition(const std::string &why)
{
    std::vector<std::string> released;
    std::string ended;
    for (const auto &kv : apps_)
        if (kv.second.quarantined) {
            released.push_back(kv.first);
            ended += (ended.empty() ? "" : ", ") + kv.first;
        }
    if (!apps_.empty()) {
        log_info("loss guard: %s, an ignition cycle: every strike forgotten%s%s", why.c_str(),
                 ended.empty() ? "" : ", quarantine ended for ", ended.c_str());
        gen_++;
    }
    apps_.clear();
    ambiguous_ = 0;
    return released;
}

void LossGuard::strike(const Suspect &s, int64_t at_ms, int64_t away_ms, Verdict *v)
{
    App &a = apps_[s.app];
    if (a.quarantined)
        return;
    while (!a.strikes.empty() && at_ms - a.strikes.front().at_ms > cfg_.span_ms)
        a.strikes.pop_front();
    Strike k;
    k.at_ms = at_ms;
    k.after_ms = s.after_ms;
    k.away_ms = away_ms;
    k.what = s.what;
    a.strikes.push_back(k);
    gen_++;
    log_warn("loss guard: strike %zu of %d against %s: the display service went away %lld ms after %s, back after "
             "%lld ms",
             a.strikes.size(), cfg_.strikes, s.app.c_str(), (long long)s.after_ms, s.what.c_str(),
             (long long)away_ms);
    if ((int)a.strikes.size() < cfg_.strikes)
        return;
    std::string why = "the display service went away";
    for (size_t i = 0; i < a.strikes.size(); i++) {
        const Strike &x = a.strikes[i];
        why += (i == 0 ? " " : i + 1 == a.strikes.size() ? " and " : ", ") + std::to_string(x.after_ms) +
               " ms after " + x.what;
    }
    why += " within " + std::to_string((a.strikes.back().at_ms - a.strikes.front().at_ms) / 1000) + " s";
    a.quarantined = true;
    a.why = why;
    v->quarantined.push_back(s.app);
    log_warn("loss guard: %s quarantined until the next ignition cycle: %s; its layers removed, the other apps keep "
             "drawing",
             s.app.c_str(), why.c_str());
}

void LossGuard::expire(int64_t now_ms)
{
    for (auto it = apps_.begin(); it != apps_.end();) {
        App &a = it->second;
        const size_t n = a.strikes.size();
        if (!a.quarantined)
            while (!a.strikes.empty() && now_ms - a.strikes.front().at_ms > cfg_.span_ms)
                a.strikes.pop_front();
        if (a.strikes.size() != n)
            gen_++;
        if (!a.quarantined && a.strikes.empty())
            it = apps_.erase(it);
        else
            ++it;
    }
}

int LossGuard::strikes(const std::string &app, int64_t now_ms) const
{
    auto it = apps_.find(app);
    int n = 0;
    if (it != apps_.end())
        for (const Strike &k : it->second.strikes)
            n += now_ms - k.at_ms <= cfg_.span_ms;
    return n;
}

bool LossGuard::quarantined(const std::string &app) const
{
    auto it = apps_.find(app);
    return it != apps_.end() && it->second.quarantined;
}

std::string LossGuard::why(const std::string &app) const
{
    auto it = apps_.find(app);
    return it != apps_.end() && it->second.quarantined ? it->second.why : std::string();
}

std::string LossGuard::status_text() const
{
    std::string s;
    for (const auto &kv : apps_) {
        const App &a = kv.second;
        if (a.quarantined) {
            s += "loss guard: " + kv.first + " quarantined until the next ignition cycle: " + a.why + "\n";
            continue;
        }
        if (!a.strikes.empty())
            s += "loss guard: " + kv.first + ": " + std::to_string(a.strikes.size()) + " strike" +
                 (a.strikes.size() == 1 ? "" : "s") + " of " + std::to_string(cfg_.strikes) + ", the last " +
                 std::to_string(a.strikes.back().after_ms) + " ms after " + a.strikes.back().what + "\n";
    }
    return s;
}

}  // namespace crs
