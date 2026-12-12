#ifndef KERNEL_RTOS_H
#define KERNEL_RTOS_H

/**
 * @file rtos.h
 * @brief Minimal preemptive Cortex-M4F RTOS kernel for hello_rtos.
 *
 * Replaces third_party/scmrtos with a lean, self-contained priority bitmap
 * scheduler (up to 8 threads, O(1) dispatch via CLZ/CTZ, lazy FPU context
 * switch in PendSV), Event, Mutex, sleep_ms, stack watermark, and CPU load.
 */

#include <cstddef>
#include <cstdint>

namespace kernel::rtos {

constexpr uint8_t  kMaxThreads   = 8;           ///< Priorities 0..6 user, 7 = idle.
constexpr uint8_t  kIdlePrio     = kMaxThreads - 1;
constexpr uint32_t kStackPattern = 0x5A5A5A5Au;

using ThreadFn = void (*)(void*);

/// RAII critical section (disables IRQs via PRIMASK, restores on exit).
class CritSection {
public:
    CritSection() noexcept;
    ~CritSection() noexcept;
    CritSection(const CritSection&) = delete;
    CritSection& operator=(const CritSection&) = delete;
private:
    uint32_t primask_;
};

/// Binary event flag with optional timeout wait and ISR-safe signal.
class Event {
public:
    void signal() noexcept;
    void signal_isr() noexcept;
    void clear() noexcept { CritSection cs; signaled_ = false; }
    /// Wait until signaled or @p timeout_ms elapses (0 = wait forever).
    /// Returns true if signaled, false on timeout.
    bool wait(uint32_t timeout_ms = 0) noexcept;

private:
    volatile bool     signaled_  = false;
    volatile uint32_t wait_mask_ = 0;
};

/// Non-recursive mutex with priority-ordered wakeup.
class Mutex {
public:
    void lock() noexcept;
    void unlock() noexcept;

private:
    volatile uint8_t  owner_     = 0xFF;
    volatile uint32_t wait_mask_ = 0;
};

class MutexGuard {
public:
    explicit MutexGuard(Mutex& m) noexcept : m_(m) { m_.lock(); }
    ~MutexGuard() noexcept { m_.unlock(); }
    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;
private:
    Mutex& m_;
};

/// Register a thread at priority @p prio (0 = highest, < kIdlePrio).
/// @p stack_buf must be 8-byte aligned; @p stack_bytes >= 256.
bool create_thread(uint8_t prio, ThreadFn fn, void* arg,
                   uint32_t* stack_buf, size_t stack_bytes) noexcept;

/// Stop/remove a thread at @p prio (cannot stop idle).
void stop_thread(uint8_t prio) noexcept;

/// Start the scheduler (never returns).
[[noreturn]] void start() noexcept;

/// Sleep current thread for @p ms milliseconds.
void sleep_ms(uint32_t ms) noexcept;

/// Monotonic millisecond tick counter.
uint32_t ticks_ms() noexcept;

/// CPU busy ratio in permille (0..1000), updated every 1000 ms.
uint16_t cpu_permille() noexcept;

/// Unused stack bytes for thread @p prio (high-water mark).
uint32_t stack_unused_bytes(uint8_t prio) noexcept;

/// Sum of unused stack bytes across all active user threads.
uint32_t total_stack_unused_bytes() noexcept;

} // namespace kernel::rtos

#endif // KERNEL_RTOS_H
