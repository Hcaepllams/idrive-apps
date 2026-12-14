/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 IterioDev */
#include "dcsm27_port.h"

#include <algorithm>

#include "log.h"
#include "settings.h"

namespace crs {

namespace {

const int64_t kRestoreDelayMs = 300;
const int64_t kRestoreWindowMs = 20000;
const int64_t kRestoreRetryDelayMs = 2000;
const unsigned kMaxSafeExpandRetries = 3;
const int64_t kFocusHoldMs = 3000;
const int64_t kClearDebounceMs = 2000;
const int64_t kFocusReleaseRetryMs = 20;

unsigned long long u(uint64_t v) { return (unsigned long long)v; }

bool dynamic_widget(const TargetSpec &t)
{
    return t.slot == kWidgetCategory && !t.static_focus && dynamic_widget_content(t.content);
}

}  // namespace

bool Dcsm27Port::offer(Content &c)
{
    std::string why;
    if (!wire_->offer(c.spec, &why)) {
        log_error("dcsm: offer of content %llu in category %llu refused: %s", u(c.spec.content), u(c.spec.slot),
                  why.c_str());
        answers_.push_back(Answer{c.spec.scene_id, true, "offer: " + why});
        return false;
    }
    log_info("dcsm: content %llu offered in category %llu (scene 0x%llx)", u(c.spec.content), u(c.spec.slot),
             u(c.spec.scene_id));
    c.phase = Phase::Offered;
    answers_.push_back(Answer{c.spec.scene_id, false, ""});
    return true;
}

Dcsm27Port::Content *Dcsm27Port::offered(uint64_t content)
{
    auto it = contents_.find(content);
    return it == contents_.end() || it->second.phase == Phase::Stopping ? nullptr : &it->second;
}

void Dcsm27Port::reset_layout_if_idle()
{
    for (const auto &kv : contents_)
        if (kv.second.spec.slot == kWidgetCategory)
            return;
    has_layout_ = false;
    selected_before_layout_ = 0;
    cleared_before_layout_ = false;
}

void Dcsm27Port::request(const TargetSpec &t)
{
    auto it = contents_.find(t.content);
    if (it != contents_.end() && it->second.phase == Phase::Stopping) {
        /* The library refuses the offer until the stop is accepted (the
         * slot manager waits for confirmed() first, at most kConfirmMs). */
        answers_.push_back(Answer{t.scene_id, true, "offer: its last stop is not accepted yet"});
        return;
    }
    Content &c = contents_[t.content];
    c = Content();
    c.spec = t;
    if (!offer(c)) {
        contents_.erase(t.content);
        reset_layout_if_idle();
    } else if (remembering_ && t.static_focus) {
        cancel_widget_actions();
    }
}

void Dcsm27Port::set_remember(uint64_t content, bool remember)
{
    Content *c = offered(content);
    if (!remembering_ || !c || !dynamic_widget(c->spec) || c->remember == remember)
        return;
    c->remember = remember;
    c->restore_pending = remember && has_layout_ && memory_.selection(layout_) == content &&
                         (c->phase == Phase::Offered || !c->shown_in_layout);
    if (remember) {
        if (c->phase == Phase::Shown && c->shown_in_layout)
            record_selection(content);
    } else {
        cancel_content_timers(*c);
        c->released_directly = false;
        c->safe_expand_retries = 0;
        if (selected_before_layout_ == content)
            selected_before_layout_ = 0;
        if (focus_content_ == content)
            queue_focus_release();
    }
}

void Dcsm27Port::release(const TargetSpec &t)
{
    auto it = contents_.find(t.content);
    if (it == contents_.end()) {
        stopped_.push_back(t.scene_id);   /* never offered, or refused: nothing to wait for */
        return;
    }
    Content &c = it->second;
    if (c.phase == Phase::Stopping)
        return;
    if (selected_before_layout_ == t.content)
        selected_before_layout_ = 0;
    if (focus_content_ == t.content)
        end_focus();
    cancel_content_timers(c);
    c.hidden = c.released_after_hide = c.released_directly = false;
    c.safe_expand_retries = 0;
    std::string why;
    if (!wire_->stop_offer(t.content, &why)) {
        log_error("dcsm: stop of content %llu refused: %s", u(t.content), why.c_str());
        stopped_.push_back(t.scene_id);
        contents_.erase(it);
        reset_layout_if_idle();
        return;
    }
    log_info("dcsm: content %llu: offer stopping", u(t.content));
    c.phase = Phase::Stopping;
}

void Dcsm27Port::take_over(const TargetSpec &, uint64_t)
{
    /* No counterpart on iDrive 8, and no slot table that would name a
     * holder to take over from: never called. */
}

void Dcsm27Port::on_availability(bool up, int64_t now_ms)
{
    log_info("dcsm: DCSM provider %s", up ? "available" : "not available");
    up_ = up;
    end_focus();
    for (const auto &kv : contents_)
        stopped_.push_back(kv.second.spec.scene_id);
    contents_.clear();   /* gone with the framework; nothing to stop */
    answers_.clear();
    reset_layout_if_idle();
    if (manager_)
        manager_->on_availability(up, now_ms);
}

void Dcsm27Port::dispatch(int64_t now_ms)
{
    std::vector<uint64_t> stopped;
    stopped.swap(stopped_);
    if (on_stopped)
        for (uint64_t scene : stopped)
            on_stopped(scene);
    std::vector<Answer> answers;
    answers.swap(answers_);
    for (const Answer &a : answers) {
        if (!manager_)
            continue;
        if (a.refused)
            manager_->on_refused(a.scene, Refusal::Transient, a.why, now_ms);
        else
            manager_->on_parked(a.scene, now_ms);
    }
    if (up_ && (remembering_ || focus_release_pending_))
        dispatch_widget_memory(now_ms);
}

int64_t Dcsm27Port::wake_in_ms(int64_t now_ms) const
{
    if (focus_release_pending_ && !focus_timeout_at_)
        return 0;
    int64_t next = focus_timeout_at_;
    auto include = [&next](int64_t at) {
        if (at && (!next || at < next))
            next = at;
    };
    for (const auto &kv : contents_) {
        const Content &c = kv.second;
        if (!focus_content_)
            include(c.restore_at);
        include(c.pending_clear_at);
    }
    return next ? std::max<int64_t>(0, next - now_ms) : -1;
}

bool Dcsm27Port::confirmed(const TargetSpec &t) const
{
    auto it = contents_.find(t.content);
    return it == contents_.end() || it->second.phase != Phase::Stopping;
}

bool Dcsm27Port::stopping() const
{
    for (const auto &kv : contents_)
        if (kv.second.phase == Phase::Stopping)
            return true;
    return false;
}

bool Dcsm27Port::holds(uint64_t scene_id) const
{
    for (const auto &kv : contents_)
        if (kv.second.spec.scene_id == scene_id)
            return true;
    return false;
}

void Dcsm27Port::on_size(uint64_t content, const ContentArea &a, int64_t now_ms)
{
    auto it = contents_.find(content);
    if (it == contents_.end())
        return;
    Content &c = it->second;
    ContentArea &was = c.area;
    const bool safe_expanded = a.has_safe && was.has_safe && (a.safe.w > was.safe.w || a.safe.h > was.safe.h);
    bool changed = false;
    if (a.has_render && (!was.has_render || a.render_w != was.render_w || a.render_h != was.render_h)) {
        was.has_render = true;
        was.render_w = a.render_w;
        was.render_h = a.render_h;
        changed = true;
        if (a.render_w != c.spec.width || a.render_h != c.spec.height)
            log_warn("dcsm: content %llu: the cluster's canvas is %ux%u, target %s's scene %ux%u", u(content),
                      a.render_w, a.render_h, c.spec.name.c_str(), c.spec.width, c.spec.height);
    }
    auto same = [](const Rect &x, const Rect &y) { return x.x == y.x && x.y == y.y && x.w == y.w && x.h == y.h; };
    if (a.has_rect && (!was.has_rect || !same(a.rect, was.rect))) {
        was.has_rect = true;
        was.rect = a.rect;
        changed = true;
    }
    if (a.has_safe && (!was.has_safe || !same(a.safe, was.safe))) {
        was.has_safe = true;
        was.safe = a.safe;
        changed = true;
    }
    if (a.has_layout && (!was.has_layout || a.layout != was.layout)) {
        was.has_layout = true;
        was.layout = a.layout;
        changed = true;
    }
    /* The cluster repeats it many times per change (VERIFIED on the car):
     * logged when it changes. */
    if (changed)
        log_info("dcsm: content %llu: canvas %ux%u, rect %ux%u@%d,%d, safe %ux%u@%d,%d, layout %u", u(content),
                 was.render_w, was.render_h, was.rect.w, was.rect.h, was.rect.x, was.rect.y, was.safe.w, was.safe.h,
                 was.safe.x, was.safe.y, was.layout);
    if (a.has_layout)
        on_layout(content, a.layout, now_ms);
    if (safe_expanded && c.safe_in_layout && can_retry_restore(c) && c.safe_expand_retries < kMaxSafeExpandRetries) {
        ++c.safe_expand_retries;
        if (focus_content_ == content && !focus_release_pending_) {
            queue_focus_release();
            safe_focus_restart_ = true;
        }
        arm_restore(c, now_ms);
        c.restore_retry = false;
        c.restore_at = now_ms + kRestoreDelayMs;
    }
    if (safe_expanded && c.safe_in_layout && c.released_after_hide && !focus_content_ &&
        c.overlay_restore == OverlayRestore::Attempted && !c.restore_at && can_restore(c)) {
        /* A longer overlay outlasted the first request. Consume its only fallback. */
        c.released_after_hide = false;
        arm_overlay_restore(c, now_ms);
    }
    if (a.has_safe)
        c.safe_in_layout = has_layout_;
}

void Dcsm27Port::on_layout(uint64_t content, uint32_t layout, int64_t now_ms)
{
    if (!remembering_ || !up_)
        return;
    Content *reporter = offered(content);
    if (!reporter || reporter->spec.slot != kWidgetCategory)
        return;
    if (!has_layout_ || layout_ != layout)
        begin_layout(layout, now_ms);
}

/* A new widget layout gets its own selection and restore window. */
void Dcsm27Port::begin_layout(uint32_t layout, int64_t now_ms)
{
    const bool first_layout = !has_layout_;
    cancel_widget_actions();
    layout_ = layout;
    has_layout_ = true;
    if (selected_before_layout_) {
        memory_.remember(layout_, selected_before_layout_);
        selected_before_layout_ = 0;
    } else if (cleared_before_layout_) {
        memory_.forget(layout_);
        cleared_before_layout_ = false;
    }
    const uint64_t pick = memory_.selection(layout_);
    for (auto &kv : contents_) {
        Content &c = kv.second;
        c.safe_in_layout = false;
        c.safe_expand_retries = 0;
        c.restore_pending = c.remember && kv.first == pick;
        if (first_layout) {
            c.shown_in_layout = c.phase == Phase::Shown ||
                                (c.shown_in_layout && (c.hidden || c.released_after_hide));
            if (c.phase == Phase::Shown)
                c.restore_pending = false;
        } else {
            c.shown_in_layout = c.hidden = c.released_after_hide = c.released_directly = false;
        }
    }
    arm_layout_restore(now_ms);
}

void Dcsm27Port::arm_layout_restore(int64_t now_ms)
{
    if (Content *c = offered(memory_.selection(layout_)))
        arm_restore(*c, now_ms);
}

void Dcsm27Port::arm_restore(Content &c, int64_t now_ms)
{
    /* Only the overlay path can recall a widget released after a hide. */
    if (c.shown_in_layout && c.released_after_hide)
        return;
    if (c.restore_pending && remembering_ && !c.pending_clear_at && selection_is_parked(c)) {
        c.restore_pending = false;
        c.restore_at = now_ms + kRestoreDelayMs;
        /* A widget already shown in this layout gets one restore, without retries. */
        if (!c.shown_in_layout)
            c.restore_until = now_ms + kRestoreWindowMs;
    }
}

void Dcsm27Port::arm_overlay_restore(Content &c, int64_t now_ms)
{
    c.restore_pending = c.restore_retry = false;
    c.overlay_restore = OverlayRestore::Pending;
    c.restore_at = now_ms + kRestoreDelayMs;
}

void Dcsm27Port::record_selection(uint64_t content)
{
    if (has_layout_)
        memory_.remember(layout_, content);
    else {
        selected_before_layout_ = content;
        cleared_before_layout_ = false;
    }
}

void Dcsm27Port::on_ready_requested(uint64_t content, int64_t)
{
    if (!offered(content))
        return;
    std::string why;
    if (wire_->ready(content, &why))
        log_info("dcsm: content %llu ready", u(content));
    else
        log_error("dcsm: content %llu: markContentReady: %s", u(content), why.c_str());
}

void Dcsm27Port::on_show(uint64_t content, int64_t now_ms)
{
    Content *c = offered(content);
    if (!c)
        return;
    const bool late_restore_show = focus_release_timed_out_ && focus_content_ == content && can_restore(*c);
    log_info("dcsm: content %llu shown", u(content));
    c->phase = Phase::Shown;
    c->shown_in_layout = true;
    c->hidden = c->released_after_hide = c->released_directly = false;
    c->pending_clear_at = 0;
    if (remembering_ && up_ && c->spec.slot == kWidgetCategory && !c->spec.static_focus) {
        if (focus_content_ == content && (!focus_release_pending_ || safe_focus_restart_ || late_restore_show) &&
            c->remember) {
            /* KOMBI needs the focus request to stay enabled while the restored widget is shown. */
            focus_release_pending_ = focus_release_timed_out_ = safe_focus_restart_ = false;
            focus_timeout_at_ = 0;
            cancel_pending_timers();
        } else {
            cancel_widget_actions();
        }
        if (c->remember) {
            record_selection(content);
        } else if (dynamic_widget_content(content)) {
            selected_before_layout_ = 0;
            if (has_layout_)
                memory_.forget(layout_);
            else
                cleared_before_layout_ = true;
        }
    }
    if (manager_)
        manager_->on_shown(c->spec.scene_id, now_ms);
}

void Dcsm27Port::on_hide(uint64_t content, int64_t now_ms)
{
    Content *c = offered(content);
    if (!c)
        return;
    log_info("dcsm: content %llu hidden", u(content));
    c->hidden = true;
    c->released_after_hide = c->released_directly = false;
    c->pending_clear_at = 0;
    park(*c, now_ms);
}

void Dcsm27Port::on_release(uint64_t content, int64_t now_ms)
{
    Content *c = offered(content);
    if (!c)
        return;
    log_info("dcsm: content %llu released by the cluster, still offered", u(content));
    if (c->hidden) {
        /* The cluster releases a widget that stays covered by a system overlay. */
        c->released_after_hide = true;
        c->hidden = false;
        park(*c, now_ms);
        /* Parking can stop the offer. Dispatch drains any queued unfocus before recall. */
        c = offered(content);
        if (c && c->shown_in_layout && !c->restore_at && can_restore(*c))
            arm_overlay_restore(*c, now_ms);
        return;
    }
    if (c->phase == Phase::Shown) {
        if (selected_before_layout_ == content)
            selected_before_layout_ = 0;
        c->released_directly = has_layout_ && c->shown_in_layout && c->remember;
    } else if (focus_content_ == content) {
        c->restore_retry = can_retry_restore(*c) && now_ms < c->restore_until;
    }
    park(*c, now_ms);
    /* Parking can synchronously stop and erase the offer. */
    const auto it = contents_.find(content);
    if (it != contents_.end())
        arm_clear(it->second, now_ms);
}

void Dcsm27Port::park(Content &c, int64_t now_ms)
{
    const bool was_shown = c.phase == Phase::Shown;
    c.phase = Phase::Offered;
    if (c.overlay_restore == OverlayRestore::Pending) {
        c.overlay_restore = OverlayRestore::None;
        c.restore_at = 0;
    }
    if (focus_content_ == c.spec.content)
        queue_focus_release();
    if (was_shown)
        arm_restore(c, now_ms);
    if (manager_)
        manager_->on_parked(c.spec.scene_id, now_ms);
}

void Dcsm27Port::on_stop_accepted(uint64_t content, int64_t now_ms)
{
    auto it = contents_.find(content);
    if (it == contents_.end())
        return;
    Content &c = it->second;
    log_info("dcsm: content %llu: offer stopped", u(content));
    const uint64_t scene = c.spec.scene_id;
    const bool asked = c.phase == Phase::Stopping;
    const bool was_static = c.spec.static_focus;
    if (selected_before_layout_ == content)
        selected_before_layout_ = 0;
    if (focus_content_ == content)
        reset_focus();   /* Focus requests go with the offer. */
    stopped_.push_back(scene);
    contents_.erase(it);
    reset_layout_if_idle();
    if (was_static && has_layout_) {
        Content *pick = offered(memory_.selection(layout_));
        if (pick && can_retry_restore(*pick)) {
            pick->restore_pending = true;
            arm_restore(*pick, now_ms);
        }
    }
    /* Only a stop we asked for is accepted (RAMSES 27's DcsmComponent);
     * should another come, the offer is gone all the same. */
    if (!asked && manager_)
        manager_->on_lost(scene, "offer stopped", now_ms);
}

bool Dcsm27Port::static_focus_active() const
{
    for (const auto &kv : contents_)
        if (kv.second.spec.static_focus)
            return true;
    return false;
}

bool Dcsm27Port::selection_is_parked(const Content &c) const
{
    return c.remember && c.phase == Phase::Offered && memory_.selection(layout_) == c.spec.content &&
           !(c.shown_in_layout && c.hidden) && !static_focus_active();
}

bool Dcsm27Port::can_restore(const Content &c) const
{
    return remembering_ && up_ && has_layout_ && !c.pending_clear_at && selection_is_parked(c);
}

bool Dcsm27Port::can_retry_restore(const Content &c) const
{
    return !c.shown_in_layout && can_restore(c);
}

void Dcsm27Port::arm_clear(Content &c, int64_t now_ms)
{
    if (remembering_ && has_layout_ && c.released_directly && c.not_focused &&
        !c.pending_clear_at && selection_is_parked(c))
        c.pending_clear_at = now_ms + kClearDebounceMs;
}

void Dcsm27Port::cancel_content_timers(Content &c)
{
    c.restore_pending = c.restore_retry = c.not_focused = false;
    c.overlay_restore = OverlayRestore::None;
    c.restore_at = c.restore_until = c.pending_clear_at = 0;
}

void Dcsm27Port::cancel_pending_timers()
{
    for (auto &kv : contents_)
        cancel_content_timers(kv.second);
}

void Dcsm27Port::queue_focus_release()
{
    focus_release_timed_out_ = safe_focus_restart_ = false;
    if (focus_content_ && !focus_release_pending_) {
        focus_release_pending_ = true;
        focus_timeout_at_ = 0;
    }
}

void Dcsm27Port::cancel_widget_actions()
{
    queue_focus_release();
    cancel_pending_timers();
}

void Dcsm27Port::on_focus_status(uint64_t content, WidgetFocusStatus status, int64_t)
{
    if (!remembering_ || !up_ || !has_layout_ || memory_.selection(layout_) != content)
        return;
    Content *c = offered(content);
    if (!c || !c->remember)
        return;
    if (status != WidgetFocusStatus::NotFocused) {
        c->not_focused = false;
        c->pending_clear_at = 0;
    } else if (c->phase == Phase::Shown && !static_focus_active()) {
        /* At shutdown, KOMBI can report NotFocused after parking the widget. */
        c->not_focused = true;
    }
}

bool Dcsm27Port::release_focus()
{
    std::string why;
    return wire_->focus(focus_content_, false, &why);
}

void Dcsm27Port::reset_focus()
{
    focus_content_ = 0;
    focus_release_pending_ = focus_release_timed_out_ = safe_focus_restart_ = false;
    focus_timeout_at_ = 0;
}

void Dcsm27Port::end_focus()
{
    if (focus_content_) {
        release_focus();
        reset_focus();
    }
}

void Dcsm27Port::stop_remembering(int64_t now_ms)
{
    remembering_ = false;
    cleared_before_layout_ = false;
    cancel_widget_actions();
    for (auto &kv : contents_) {
        Content &c = kv.second;
        c.hidden = c.released_after_hide = c.released_directly = false;
        c.safe_expand_retries = 0;
    }
    dispatch_widget_memory(now_ms);
}

void Dcsm27Port::dispatch_widget_memory(int64_t now_ms)
{
    if (focus_content_ && (focus_release_pending_ || focus_timeout_at_) && now_ms >= focus_timeout_at_) {
        Content *c = offered(focus_content_);
        if (!focus_release_pending_ && c)
            c->restore_retry = can_retry_restore(*c) && now_ms < c->restore_until;
        if (release_focus()) {
            const int64_t retry_at = now_ms + kRestoreRetryDelayMs;
            if (c && c->restore_retry) {
                c->restore_retry = can_retry_restore(*c) && retry_at < c->restore_until;
                if (c->restore_retry)
                    c->restore_at = retry_at;
            }
            reset_focus();
        } else {
            if (!focus_release_pending_)
                focus_release_timed_out_ = true;
            focus_release_pending_ = true;
            focus_timeout_at_ = now_ms + kFocusReleaseRetryMs;
        }
    }
    if (!remembering_)
        return;
    for (auto &kv : contents_) {
        Content &c = kv.second;
        arm_restore(c, now_ms);
        if (c.pending_clear_at && now_ms >= c.pending_clear_at) {
            c.pending_clear_at = 0;
            c.not_focused = false;
            if (selection_is_parked(c))
                memory_.forget(layout_);
        }
        if (!focus_content_ && c.restore_at && now_ms >= c.restore_at) {
            c.restore_at = 0;
            const bool can_request = c.restore_retry ? can_retry_restore(c) && now_ms < c.restore_until :
                                                        can_restore(c);
            if (c.overlay_restore == OverlayRestore::Pending)
                c.overlay_restore = can_request ? OverlayRestore::Attempted : OverlayRestore::None;
            c.restore_retry = false;
            std::string why;
            if (can_request && wire_->focus(kv.first, true, &why)) {
                focus_content_ = kv.first;
                focus_release_pending_ = false;
                focus_timeout_at_ = now_ms + kFocusHoldMs;
            }
        }
    }
}

}  // namespace crs
