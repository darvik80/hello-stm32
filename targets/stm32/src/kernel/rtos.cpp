#include "kernel/rtos.h"

#include "stm32f4xx.h"

extern "C" {
void rtos_start_first(uint32_t* stack_top, void (*trampoline)(void*, void*),
                      void* fn, void* arg);
}

namespace {

struct Tcb {
    uint32_t* sp          = nullptr;
    uint32_t* stack_base  = nullptr;
    uint32_t  stack_words = 0;
    uint32_t  sleep_ticks = 0;
    bool      active      = false;
    bool      timed_out   = false;
    kernel::rtos::ThreadFn fn  = nullptr;
    void*                  arg = nullptr;
};

Tcb               g_tcb[kernel::rtos::kMaxThreads]{};
volatile uint32_t g_ready_mask      = 0;
volatile uint8_t  g_cur_prio        = kernel::rtos::kIdlePrio;
volatile uint32_t g_ticks_ms        = 0;
volatile uint32_t g_cpu_total_ticks = 0;
volatile uint32_t g_cpu_idle_ticks  = 0;
volatile uint16_t g_cpu_permille    = 0;
bool              g_started         = false;

alignas(8) uint32_t g_idle_stack[64]; // 256 bytes for idle thread

inline void trigger_pendsv() noexcept
{
    SCB->ICSR = SCB_ICSR_PENDSVSET_Msk;
}

inline uint8_t highest_ready() noexcept
{
    const uint32_t m = g_ready_mask;
    return m ? static_cast<uint8_t>(__builtin_ctz(m)) : kernel::rtos::kIdlePrio;
}

void thread_trampoline(void* fn_raw, void* arg)
{
    auto fn = reinterpret_cast<kernel::rtos::ThreadFn>(fn_raw);
    if (fn) fn(arg);
    // If a thread function ever returns, park it cleanly.
    kernel::rtos::stop_thread(g_cur_prio);
    for (;;) __WFI();
}

void idle_entry(void*)
{
    for (;;) {
        __WFI();
    }
}

void schedule_if_needed() noexcept
{
    if (!g_started) return;
    if (highest_ready() != g_cur_prio) {
        trigger_pendsv();
    }
}

} // namespace

extern "C" uint32_t* rtos_context_switch(uint32_t* cur_sp)
{
    g_tcb[g_cur_prio].sp = cur_sp;
    const uint8_t next = highest_ready();
    g_cur_prio = next;
    return g_tcb[next].sp;
}

extern "C" void SysTick_Handler()
{
    ++g_ticks_ms;

    // CPU load accounting (1 s window, 0.1% resolution).
    ++g_cpu_total_ticks;
    if (g_cur_prio == kernel::rtos::kIdlePrio) {
        ++g_cpu_idle_ticks;
    }
    if (g_cpu_total_ticks >= 1000u) {
        const uint32_t busy = g_cpu_total_ticks - g_cpu_idle_ticks;
        g_cpu_permille = static_cast<uint16_t>(
            (busy * 1000u + g_cpu_total_ticks / 2u) / g_cpu_total_ticks);
        g_cpu_total_ticks = 0;
        g_cpu_idle_ticks  = 0;
    }

    // Wake sleeping threads whose timeout expired.
    for (uint8_t i = 0; i < kernel::rtos::kIdlePrio; ++i) {
        Tcb& t = g_tcb[i];
        if (t.active && t.sleep_ticks > 0) {
            if (--t.sleep_ticks == 0) {
                t.timed_out = true;
                g_ready_mask |= (1u << i);
            }
        }
    }

    schedule_if_needed();
}

namespace kernel::rtos {

CritSection::CritSection() noexcept : primask_(__get_PRIMASK())
{
    __disable_irq();
}

CritSection::~CritSection() noexcept
{
    __set_PRIMASK(primask_);
}

bool create_thread(uint8_t prio, ThreadFn fn, void* arg,
                   uint32_t* stack_buf, size_t stack_bytes) noexcept
{
    if (prio >= kMaxThreads || !fn || !stack_buf || stack_bytes < 128u) return false;

    const uint32_t words = static_cast<uint32_t>(stack_bytes / sizeof(uint32_t));
    for (uint32_t i = 0; i < words; ++i) {
        stack_buf[i] = kStackPattern;
    }

    // Top of stack (8-byte aligned).
    uint32_t* sp = reinterpret_cast<uint32_t*>(
        (reinterpret_cast<uintptr_t>(stack_buf + words)) & ~static_cast<uintptr_t>(7u));

    // Hardware exception frame (popped by BX LR = 0xFFFFFFFD).
    *(--sp) = 0x01000000u;                                 // xPSR (Thumb bit)
    *(--sp) = reinterpret_cast<uint32_t>(thread_trampoline); // PC
    *(--sp) = 0u;                                          // LR
    *(--sp) = 0u;                                          // R12
    *(--sp) = 0u;                                          // R3
    *(--sp) = 0u;                                          // R2
    *(--sp) = reinterpret_cast<uint32_t>(arg);             // R1
    *(--sp) = reinterpret_cast<uint32_t>(fn);              // R0

    // Software frame (popped by PendSV_Handler: LDMIA R0!, {R4-R11, LR}).
    *(--sp) = 0xFFFFFFFDu; // LR (EXC_RETURN: Thread mode, PSP, no FPU yet)
    for (int i = 0; i < 8; ++i) {
        *(--sp) = 0u;      // R11..R4
    }

    CritSection cs;
    Tcb& t        = g_tcb[prio];
    t.sp          = sp;
    t.stack_base  = stack_buf;
    t.stack_words = words;
    t.sleep_ticks = 0;
    t.active      = true;
    t.timed_out   = false;
    t.fn          = fn;
    t.arg         = arg;
    g_ready_mask |= (1u << prio);
    schedule_if_needed();
    return true;
}

void stop_thread(uint8_t prio) noexcept
{
    if (prio >= kIdlePrio) return;
    CritSection cs;
    g_tcb[prio].active      = false;
    g_tcb[prio].sleep_ticks = 0;
    g_ready_mask &= ~(1u << prio);
    schedule_if_needed();
}

[[noreturn]] void start() noexcept
{
    __disable_irq();

    // Always create the idle thread at lowest priority.
    create_thread(kIdlePrio, idle_entry, nullptr, g_idle_stack, sizeof(g_idle_stack));

    // PendSV = lowest priority (0xFF), SysTick = slightly higher (0xE0).
    NVIC_SetPriority(PendSV_IRQn, 15u);
    NVIC_SetPriority(SysTick_IRQn, 14u);

    // 1 ms SysTick (SystemCoreClock = 168 MHz on STM32F407).
    SysTick->LOAD = (168000000u / 1000u) - 1u;
    SysTick->VAL  = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk |
                    SysTick_CTRL_TICKINT_Msk |
                    SysTick_CTRL_ENABLE_Msk;

    const uint8_t first = highest_ready();
    g_cur_prio = first;
    g_started  = true;

    Tcb& t = g_tcb[first];
    uint32_t* top = reinterpret_cast<uint32_t*>(
        (reinterpret_cast<uintptr_t>(t.stack_base + t.stack_words)) & ~static_cast<uintptr_t>(7u));

    rtos_start_first(top, thread_trampoline, reinterpret_cast<void*>(t.fn), t.arg);
    for (;;) {}
}

void sleep_ms(uint32_t ms) noexcept
{
    if (ms == 0) return;
    {
        CritSection cs;
        const uint8_t cur = g_cur_prio;
        g_tcb[cur].sleep_ticks = ms;
        g_tcb[cur].timed_out   = false;
        g_ready_mask &= ~(1u << cur);
        trigger_pendsv();
    }
}

uint32_t ticks_ms() noexcept
{
    return g_ticks_ms;
}

uint16_t cpu_permille() noexcept
{
    return g_cpu_permille;
}

uint32_t stack_unused_bytes(uint8_t prio) noexcept
{
    if (prio >= kMaxThreads || !g_tcb[prio].active || !g_tcb[prio].stack_base) return 0;
    const uint32_t* p = g_tcb[prio].stack_base;
    const uint32_t  n = g_tcb[prio].stack_words;
    uint32_t unused = 0;
    while (unused < n && p[unused] == kStackPattern) {
        ++unused;
    }
    return unused * static_cast<uint32_t>(sizeof(uint32_t));
}

uint32_t total_stack_unused_bytes() noexcept
{
    uint32_t sum = 0;
    for (uint8_t i = 0; i < kIdlePrio; ++i) {
        if (g_tcb[i].active) sum += stack_unused_bytes(i);
    }
    return sum;
}

//--- Event ---

void Event::signal() noexcept
{
    CritSection cs;
    if (wait_mask_ != 0) {
        const uint32_t wake = wait_mask_;
        wait_mask_ = 0;
        for (uint8_t i = 0; i < kIdlePrio; ++i) {
            if (wake & (1u << i)) {
                g_tcb[i].sleep_ticks = 0;
                g_tcb[i].timed_out   = false;
            }
        }
        g_ready_mask |= wake;
        schedule_if_needed();
    } else {
        signaled_ = true;
    }
}

void Event::signal_isr() noexcept
{
    signal();
}

bool Event::wait(uint32_t timeout_ms) noexcept
{
    const uint8_t cur = g_cur_prio;
    {
        CritSection cs;
        if (signaled_) {
            signaled_ = false;
            return true;
        }
        wait_mask_ |= (1u << cur);
        g_tcb[cur].sleep_ticks = timeout_ms;
        g_tcb[cur].timed_out   = false;
        g_ready_mask &= ~(1u << cur);
        trigger_pendsv();
    }
    // Resumed either by signal() or by SysTick timeout.
    CritSection cs;
    wait_mask_ &= ~(1u << cur);
    return !g_tcb[cur].timed_out;
}

//--- Mutex ---

void Mutex::lock() noexcept
{
    const uint8_t cur = g_cur_prio;
    for (;;) {
        CritSection cs;
        if (owner_ == 0xFF) {
            owner_ = cur;
            return;
        }
        wait_mask_ |= (1u << cur);
        g_ready_mask &= ~(1u << cur);
        trigger_pendsv();
    }
}

void Mutex::unlock() noexcept
{
    CritSection cs;
    if (owner_ != g_cur_prio) return;
    if (wait_mask_ != 0) {
        const uint8_t next = static_cast<uint8_t>(__builtin_ctz(wait_mask_));
        wait_mask_ &= ~(1u << next);
        owner_ = next;
        g_ready_mask |= (1u << next);
        schedule_if_needed();
    } else {
        owner_ = 0xFF;
    }
}

} // namespace kernel::rtos
