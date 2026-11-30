/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu, sergey-olefir */
#include "loss_guard.h"

#include "log.h"

namespace crs {

void LossGuard::gone(const std::vector<Suspect> &suspects, const std::string &turn, int64_t now_ms)
{
    if (gone_ms_ >= 0)
        return;
    gone_ms_ = now_ms;
    turn_ = turn;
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
    std::string turn;
    turn.swap(turn_);
    if (!on())
        return v;
    if (away_ms >= cfg_.ignition_ms) {
        v.ignition = true;
        std::string ended;
        for (const auto &kv : apps_)
            if (kv.second.quarantined) {
                v.released.push_back(kv.first);
                ended += (ended.empty() ? "" : ", ") + kv.first;
            }
        if (!apps_.empty())
            log_info("loss guard: the display service was away %lld s, an ignition cycle: every strike "
                     "forgotten%s%s",
                     (long long)(away_ms / 1000), ended.empty() ? "" : ", quarantine ended for ", ended.c_str());
        if (!apps_.empty())
            gen_++;
        apps_.clear();
        return v;
    }
    v.suspected = !suspects.empty();
    if (!turn.empty()) {
        /* One at a time: the app let in last is the only change since the
         * others had been up longer than the window. */
        for (const Suspect &s : suspects)
            if (s.app == turn) {
                strike(s, gone_ms, away_ms, &v);
                return v;
            }
        if (!suspects.empty())
            log_info("loss guard: the display service went away while %s was let in, %s not in the window: no "
                     "strike",
                     turn.c_str(), turn.c_str());
        return v;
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
