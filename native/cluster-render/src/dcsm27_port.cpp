/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 IterioDev */
#include "dcsm27_port.h"

#include <algorithm>

#include "log.h"
#include "settings.h"

namespace crs {

namespace {

const int64_t kRestoreDelayMs = 300;
const int64_t kForgetDelayMs = 2000;
const int64_t kFocusReleaseRetryMs = 20;

unsigned long long u(uint64_t v) { return (unsigned long long)v; }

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

Dcsm27Port::Content *Dcsm27Port::pick()
{
    return has_layout_ ? offered(memory_.selection(layout_)) : nullptr;
}

/* The last static-focus pop-up ending restores the pick it interrupted,
 * unless the driver deselected it. */
void Dcsm27Port::drop(std::map<uint64_t, Content>::iterator it)
{
    const bool was_static = it->second.spec.static_focus;
    stopped_.push_back(it->second.spec.scene_id);
    contents_.erase(it);
    reset_layout_if_idle();
    if (!was_static || !popup_interrupted_ || static_focus_active())
        return;
    popup_interrupted_ = false;
    Content *p = pick();
    if (p && !p->forget_at)
        p->restore_pending = true;
}

void Dcsm27Port::reset_layout_if_idle()
{
    for (const auto &kv : contents_)
        if (kv.second.spec.slot == kWidgetCategory)
            return;
    has_layout_ = false;
    selected_before_layout_ = 0;
    cleared_before_layout_ = false;
    popup_interrupted_ = false;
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
        if (Content *p = pick())
            popup_interrupted_ = popup_interrupted_ || p->phase == Phase::Shown || p->hidden || p->restore_at ||
                                 p->restore_pending || focus_content_ == p->spec.content;
        queue_focus_release();
    }
}

void Dcsm27Port::set_remember(uint64_t content, bool remember)
{
    Content *c = offered(content);
    if (!remembering_ || !c || c->spec.slot != kWidgetCategory || c->spec.static_focus ||
        !dynamic_widget_content(content) || c->remember == remember)
        return;
    c->remember = remember;
    if (!remember) {
        settle_forget(*c);
        cancel_content_timers(*c);
        if (selected_before_layout_ == content)
            selected_before_layout_ = 0;
        if (focus_content_ == content)
            queue_focus_release();
    } else if (c->phase == Phase::Shown && c->shown_in_layout) {
        record_selection(content);
    } else if (c == pick()) {
        c->restore_pending = true;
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
    settle_forget(c);
    cancel_content_timers(c);
    std::string why;
    if (!wire_->stop_offer(t.content, &why)) {
        log_error("dcsm: stop of content %llu refused: %s", u(t.content), why.c_str());
        drop(it);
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
    for (auto &kv : contents_) {
        settle_forget(kv.second);
        stopped_.push_back(kv.second.spec.scene_id);
    }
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
    if (focus_release_pending_ && focus_retry_at_ <= now_ms)
        return 0;
    int64_t next = focus_release_pending_ ? focus_retry_at_ : 0;
    auto include = [&next](int64_t at) {
        if (at && (!next || at < next))
            next = at;
    };
    for (const auto &kv : contents_) {
        const Content &c = kv.second;
        if (!focus_content_)
            include(c.restore_at);
        include(c.forget_at);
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

/* A new widget layout restores its own pick: the first one after idle (a
 * new offer, a wake) unless the pick is already shown, a later one once
 * the cluster parks the widget of the old layout. */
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
    for (auto &kv : contents_)
        kv.second.shown_in_layout = first_layout && kv.second.phase == Phase::Shown;
    Content *p = pick();
    if (p && !p->shown_in_layout)
        arm_restore(*p, now_ms);
}

void Dcsm27Port::arm_restore(Content &c, int64_t now_ms)
{
    if (static_focus_active()) {
        popup_interrupted_ = true;
    } else if (c.phase == Phase::Offered) {
        c.restore_pending = false;
        c.restore_at = now_ms + kRestoreDelayMs;
    } else {
        c.restore_pending = true;
    }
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
    log_info("dcsm: content %llu shown", u(content));
    c->phase = Phase::Shown;
    c->shown_in_layout = true;
    c->hidden = false;
    if (remembering_ && up_ && c->spec.slot == kWidgetCategory && !c->spec.static_focus) {
        /* KOMBI drops a restored widget whose request is disabled once it shows. */
        if (focus_content_ != content)
            queue_focus_release();
        cancel_pending_timers();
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

/* The request stays: suppression by the cluster hides the widget whatever
 * is requested and shows the top request again when it ends. */
void Dcsm27Port::on_hide(uint64_t content, int64_t now_ms)
{
    Content *c = offered(content);
    if (!c)
        return;
    log_info("dcsm: content %llu hidden", u(content));
    c->hidden = true;
    park(*c, now_ms);
}

/* From Shown: the driver's choice, a My Mode or layout change or power-down;
 * a NotFocused before it forgets the pick. While hidden: the cluster gave up
 * on it under a system overlay, so the pick is requested again. */
void Dcsm27Port::on_release(uint64_t content, int64_t now_ms)
{
    Content *c = offered(content);
    if (!c)
        return;
    log_info("dcsm: content %llu released by the cluster, still offered", u(content));
    const bool was_shown = c->phase == Phase::Shown, was_hidden = c->hidden;
    c->hidden = false;
    if (was_shown && selected_before_layout_ == content)
        selected_before_layout_ = 0;
    if ((was_shown || was_hidden) && focus_content_ == content)
        queue_focus_release();
    park(*c, now_ms);
    /* Parking can synchronously stop and erase the offer. */
    c = offered(content);
    if (c && was_shown && c->not_focused)
        c->forget_at = now_ms + kForgetDelayMs;
    else if (c && was_hidden && c == pick())
        arm_restore(*c, now_ms);
}

void Dcsm27Port::park(Content &c, int64_t now_ms)
{
    c.phase = Phase::Offered;
    if (c.restore_pending)
        arm_restore(c, now_ms);
    if (manager_)
        manager_->on_parked(c.spec.scene_id, now_ms);
}

void Dcsm27Port::on_stop_accepted(uint64_t content, int64_t now_ms)
{
    auto it = contents_.find(content);
    if (it == contents_.end())
        return;
    log_info("dcsm: content %llu: offer stopped", u(content));
    const uint64_t scene = it->second.spec.scene_id;
    const bool asked = it->second.phase == Phase::Stopping;
    if (selected_before_layout_ == content)
        selected_before_layout_ = 0;
    if (focus_content_ == content)
        reset_focus();   /* Focus requests go with the offer. */
    drop(it);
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

bool Dcsm27Port::can_restore(const Content &c)
{
    return c.remember && c.phase == Phase::Offered && &c == pick() && !c.forget_at && !static_focus_active();
}

/* The driver already chose another widget; the delay only waits for a
 * layout change, which an ending offer or service can no longer bring. */
void Dcsm27Port::settle_forget(Content &c)
{
    if (c.forget_at) {
        c.forget_at = 0;
        memory_.forget(layout_);
    }
}

void Dcsm27Port::cancel_content_timers(Content &c)
{
    c.restore_pending = c.not_focused = false;
    c.restore_at = c.forget_at = 0;
}

void Dcsm27Port::cancel_pending_timers()
{
    for (auto &kv : contents_)
        cancel_content_timers(kv.second);
}

void Dcsm27Port::queue_focus_release()
{
    if (focus_content_ && !focus_release_pending_) {
        focus_release_pending_ = true;
        focus_retry_at_ = 0;
    }
}

void Dcsm27Port::cancel_widget_actions()
{
    queue_focus_release();
    cancel_pending_timers();
}

void Dcsm27Port::on_focus_status(uint64_t content, WidgetFocusStatus status, int64_t)
{
    if (!remembering_ || !up_)
        return;
    Content *c = pick();
    if (!c || c->spec.content != content || !c->remember)
        return;
    if (status != WidgetFocusStatus::NotFocused) {
        c->not_focused = false;
        c->forget_at = 0;
    } else if (c->phase == Phase::Shown && c->shown_in_layout && !static_focus_active()) {
        /* At power-down KOMBI reports NotFocused after it released the widget. */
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
    focus_release_pending_ = false;
    focus_retry_at_ = 0;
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
    for (auto &kv : contents_)
        settle_forget(kv.second);
    remembering_ = false;
    cancel_widget_actions();
    dispatch_widget_memory(now_ms);
}

/* A refused enable is not retried: the next trigger asks again. */
void Dcsm27Port::dispatch_widget_memory(int64_t now_ms)
{
    if (focus_release_pending_ && now_ms >= focus_retry_at_) {
        if (release_focus())
            reset_focus();
        else
            focus_retry_at_ = now_ms + kFocusReleaseRetryMs;
    }
    if (!remembering_)
        return;
    for (auto &kv : contents_) {
        Content &c = kv.second;
        if (c.restore_pending && c.phase == Phase::Offered)
            arm_restore(c, now_ms);
        if (c.forget_at && now_ms >= c.forget_at) {
            c.not_focused = false;
            settle_forget(c);
        }
        if (!focus_content_ && c.restore_at && now_ms >= c.restore_at) {
            c.restore_at = 0;
            std::string why;
            if (can_restore(c) && wire_->focus(kv.first, true, &why))
                focus_content_ = kv.first;
        }
    }
}

}  // namespace crs
