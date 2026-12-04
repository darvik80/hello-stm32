#include "kernel/event_loop.h"

namespace kernel {

namespace {

inline bool time_reached(uint32_t now_ms, uint32_t due_ms) noexcept
{
    return static_cast<int32_t>(now_ms - due_ms) >= 0;
}

} // namespace

EventLoop::EventLoop(const Hooks& hooks) noexcept
    : hooks_(hooks)
{
}

KernelTimerId EventLoop::timer_add(uint32_t delay_ms, bool repeat,
                                   KernelCallback cb, void* ctx) noexcept
{
    if (!cb) return 0;
    const uint32_t now = hooks_.now_ms ? hooks_.now_ms(hooks_.ctx) : 0u;

    for (uint8_t i = 0; i < kMaxTimers; ++i) {
        if (!timers_[i].active) {
            KernelTimerId id = next_id_++;
            if (next_id_ <= 0) next_id_ = 1;
            timers_[i].id        = id;
            timers_[i].due_ms    = now + delay_ms;
            timers_[i].period_ms = delay_ms;
            timers_[i].active    = true;
            timers_[i].repeat    = repeat;
            timers_[i].cb        = cb;
            timers_[i].ctx       = ctx;
            if (hooks_.wake) hooks_.wake(hooks_.ctx);
            return id;
        }
    }
    return 0;
}

void EventLoop::timer_cancel(KernelTimerId id) noexcept
{
    if (id <= 0) return;
    for (uint8_t i = 0; i < kMaxTimers; ++i) {
        if (timers_[i].active && timers_[i].id == id) {
            timers_[i].active = false;
            timers_[i].cb     = nullptr;
            timers_[i].ctx    = nullptr;
            return;
        }
    }
}

bool EventLoop::post(KernelCallback cb, void* ctx) noexcept
{
    if (!cb) return false;
    if (hooks_.lock) hooks_.lock(hooks_.ctx);

    bool ok = false;
    if (post_count_ < kMaxPosts) {
        posts_[post_tail_].cb  = cb;
        posts_[post_tail_].ctx = ctx;
        post_tail_ = static_cast<uint8_t>((post_tail_ + 1u) % kMaxPosts);
        ++post_count_;
        ok = true;
    }

    if (hooks_.unlock) hooks_.unlock(hooks_.ctx);
    if (ok && hooks_.wake) hooks_.wake(hooks_.ctx);
    return ok;
}

bool EventLoop::pop_post(PostItem& out) noexcept
{
    if (hooks_.lock) hooks_.lock(hooks_.ctx);

    bool ok = false;
    if (post_count_ > 0) {
        out = posts_[post_head_];
        post_head_ = static_cast<uint8_t>((post_head_ + 1u) % kMaxPosts);
        --post_count_;
        ok = true;
    }

    if (hooks_.unlock) hooks_.unlock(hooks_.ctx);
    return ok;
}

KernelEventSubId EventLoop::on_event(KernelEvent evt, KernelEventFn cb, void* ctx) noexcept
{
    if (!cb) return 0;
    for (uint8_t i = 0; i < kMaxListeners; ++i) {
        if (!listeners_[i].active) {
            KernelEventSubId id = next_id_++;
            if (next_id_ <= 0) next_id_ = 1;
            listeners_[i].id     = id;
            listeners_[i].evt    = evt;
            listeners_[i].active = true;
            listeners_[i].cb     = cb;
            listeners_[i].ctx    = ctx;
            return id;
        }
    }
    return 0;
}

void EventLoop::off_event(KernelEventSubId id) noexcept
{
    if (id <= 0) return;
    for (uint8_t i = 0; i < kMaxListeners; ++i) {
        if (listeners_[i].active && listeners_[i].id == id) {
            listeners_[i].active = false;
            listeners_[i].cb     = nullptr;
            listeners_[i].ctx    = nullptr;
            return;
        }
    }
}

void EventLoop::emit(KernelEvent evt, const void* arg) noexcept
{
    for (uint8_t i = 0; i < kMaxListeners; ++i) {
        if (listeners_[i].active && listeners_[i].evt == evt) {
            const KernelEventFn cb = listeners_[i].cb;
            void* const ctx = listeners_[i].ctx;
            if (cb) cb(evt, arg, ctx);
        }
    }
}

uint32_t EventLoop::step() noexcept
{
    const uint32_t now = hooks_.now_ms ? hooks_.now_ms(hooks_.ctx) : 0u;
    return step(now);
}

uint32_t EventLoop::step(uint32_t now_ms) noexcept
{
    // 1. Drain up to kMaxPosts queued callbacks (bounded so a self-posting callback
    //    cannot starve timers).
    PostItem item{};
    for (uint8_t n = 0; n < kMaxPosts && pop_post(item); ++n) {
        item.cb(item.ctx);
    }

    // 2. Fire all due timers. Snapshot id so a callback cancelling or reusing its slot
    //    is handled safely.
    for (uint8_t i = 0; i < kMaxTimers; ++i) {
        TimerSlot& t = timers_[i];
        if (!t.active || !time_reached(now_ms, t.due_ms)) continue;

        const KernelTimerId  id  = t.id;
        const KernelCallback cb  = t.cb;
        void* const          ctx = t.ctx;

        if (t.repeat) {
            // Advance from now_ms when period is 0 or heavily overdue to avoid storming.
            const uint32_t step_ms = t.period_ms;
            if (step_ms == 0u || static_cast<int32_t>(now_ms - (t.due_ms + step_ms)) >= 0) {
                t.due_ms = now_ms + step_ms;
            } else {
                t.due_ms += step_ms;
            }
        } else {
            t.active = false;
            t.cb     = nullptr;
            t.ctx    = nullptr;
        }

        if (cb) cb(ctx);

        // If callback cancelled this repeating timer, leave it inactive (already cleared).
        (void)id;
    }

    if (pending_posts() > 0) return 0u;
    return next_wait_ms(now_ms);
}

uint32_t EventLoop::next_wait_ms(uint32_t now_ms) const noexcept
{
    uint32_t best = kWaitForever;
    for (uint8_t i = 0; i < kMaxTimers; ++i) {
        if (!timers_[i].active) continue;
        if (time_reached(now_ms, timers_[i].due_ms)) return 0u;
        const uint32_t rem = timers_[i].due_ms - now_ms;
        if (rem < best) best = rem;
    }
    return best;
}

uint32_t EventLoop::active_timers() const noexcept
{
    uint32_t n = 0;
    for (uint8_t i = 0; i < kMaxTimers; ++i) {
        if (timers_[i].active) ++n;
    }
    return n;
}

uint32_t EventLoop::pending_posts() const noexcept
{
    if (hooks_.lock) hooks_.lock(hooks_.ctx);
    const uint32_t n = post_count_;
    if (hooks_.unlock) hooks_.unlock(hooks_.ctx);
    return n;
}

} // namespace kernel
