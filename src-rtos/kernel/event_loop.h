#ifndef KERNEL_EVENT_LOOP_H
#define KERNEL_EVENT_LOOP_H

/**
 * @file event_loop.h
 * @brief Heap-free cooperative event loop for the microkernel and applets.
 *
 * Manages software timers, a thread-safe deferred callback queue (`post`), and a
 * lightweight pub/sub event bus (`on_event` / `emit`). Runs inside a single RTOS
 * worker process (`TProcApp`) without creating per-applet threads.
 *
 * Platform-independent: takes optional lock/unlock and wake callbacks so the exact
 * same implementation runs on STM32 (under scmRTOS) and in host unit tests.
 */

#include <cstdint>

#include "kernel/kernel_api.h"

namespace kernel {

class EventLoop {
public:
    static constexpr uint8_t  kMaxTimers    = 16;
    static constexpr uint8_t  kMaxPosts     = 32;
    static constexpr uint8_t  kMaxListeners = 12;
    static constexpr uint32_t kWaitForever  = 0xFFFFFFFFu;

    struct Hooks {
        uint32_t (*now_ms)(void* ctx) = nullptr;
        void     (*lock)(void* ctx)   = nullptr;   ///< Protects the post ring (ISR/task safe).
        void     (*unlock)(void* ctx) = nullptr;
        void     (*wake)(void* ctx)   = nullptr;   ///< Wakes the loop thread after post().
        void*    ctx                  = nullptr;
    };

    EventLoop() noexcept = default;
    explicit EventLoop(const Hooks& hooks) noexcept;

    void set_hooks(const Hooks& hooks) noexcept { hooks_ = hooks; }

    /** @brief Schedule a one-shot or periodic timer. Returns >0 id, or 0 if full. */
    KernelTimerId timer_add(uint32_t delay_ms, bool repeat, KernelCallback cb, void* ctx) noexcept;

    /** @brief Cancel an active timer (safe during its own callback). */
    void timer_cancel(KernelTimerId id) noexcept;

    /** @brief Enqueue a deferred callback. Safe from other tasks / ISRs when lock hook is set. */
    bool post(KernelCallback cb, void* ctx) noexcept;

    /** @brief Subscribe to a kernel event. Returns >0 id, or 0 if full. */
    KernelEventSubId on_event(KernelEvent evt, KernelEventFn cb, void* ctx) noexcept;

    /** @brief Remove a listener registered by on_event(). */
    void off_event(KernelEventSubId id) noexcept;

    /** @brief Dispatch a kernel event synchronously to all matching subscribers. */
    void emit(KernelEvent evt, const void* arg) noexcept;

    /**
     * @brief Run all queued posts and due timers at timestamp @p now_ms.
     * @return Milliseconds until the next scheduled timer, or kWaitForever if none,
     *         or 0 if new posts arrived while stepping and another pass is needed immediately.
     */
    uint32_t step(uint32_t now_ms) noexcept;

    /** @brief Convenience overload that queries hooks_.now_ms. */
    uint32_t step() noexcept;

    uint32_t active_timers() const noexcept;
    uint32_t pending_posts() const noexcept;

private:
    struct TimerSlot {
        KernelTimerId  id        = 0;
        uint32_t       due_ms    = 0;
        uint32_t       period_ms = 0;
        bool           active    = false;
        bool           repeat    = false;
        KernelCallback cb        = nullptr;
        void*          ctx       = nullptr;
    };

    struct PostItem {
        KernelCallback cb  = nullptr;
        void*          ctx = nullptr;
    };

    struct ListenerSlot {
        KernelEventSubId id     = 0;
        KernelEvent      evt    = KERNEL_EVT_NET_UP;
        bool             active = false;
        KernelEventFn    cb     = nullptr;
        void*            ctx    = nullptr;
    };

    bool pop_post(PostItem& out) noexcept;
    uint32_t next_wait_ms(uint32_t now_ms) const noexcept;

    Hooks        hooks_{};
    TimerSlot    timers_[kMaxTimers]{};
    PostItem     posts_[kMaxPosts]{};
    uint8_t      post_head_  = 0;
    uint8_t      post_tail_  = 0;
    uint8_t      post_count_ = 0;
    ListenerSlot listeners_[kMaxListeners]{};
    int32_t      next_id_    = 1;
};

} // namespace kernel

#endif
