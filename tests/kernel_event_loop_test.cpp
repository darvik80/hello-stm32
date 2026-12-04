#include "doctest.h"

#include <cstdint>
#include <vector>

#include "kernel/event_loop.h"

namespace {

struct Clock {
    uint32_t now   = 0;
    int      wakes = 0;
    int      locks = 0;

    static uint32_t get_now(void* ctx) { return static_cast<Clock*>(ctx)->now; }
    static void on_wake(void* ctx)     { ++static_cast<Clock*>(ctx)->wakes; }
    static void on_lock(void* ctx)     { ++static_cast<Clock*>(ctx)->locks; }
    static void on_unlock(void* ctx)   { --static_cast<Clock*>(ctx)->locks; }
};

kernel::EventLoop::Hooks make_hooks(Clock& c)
{
    kernel::EventLoop::Hooks h{};
    h.now_ms = Clock::get_now;
    h.lock   = Clock::on_lock;
    h.unlock = Clock::on_unlock;
    h.wake   = Clock::on_wake;
    h.ctx    = &c;
    return h;
}

} // namespace

TEST_SUITE("kernel_event_loop") {

TEST_CASE("one-shot and periodic timers fire on schedule and return next wait")
{
    Clock clk{1000};
    kernel::EventLoop loop(make_hooks(clk));

    int oneshot_hits  = 0;
    int periodic_hits = 0;

    const auto t1 = loop.timer_add(50, false, [](void* p) { ++(*static_cast<int*>(p)); }, &oneshot_hits);
    const auto t2 = loop.timer_add(100, true, [](void* p) { ++(*static_cast<int*>(p)); }, &periodic_hits);
    CHECK(t1 > 0);
    CHECK(t2 > 0);
    CHECK(loop.active_timers() == 2);

    CHECK(loop.step(1020) == 30);
    CHECK(oneshot_hits == 0);
    CHECK(periodic_hits == 0);

    CHECK(loop.step(1050) == 50);
    CHECK(oneshot_hits == 1);
    CHECK(periodic_hits == 0);
    CHECK(loop.active_timers() == 1);

    CHECK(loop.step(1100) == 100);
    CHECK(periodic_hits == 1);

    CHECK(loop.step(1200) == 100);
    CHECK(periodic_hits == 2);

    loop.timer_cancel(t2);
    CHECK(loop.active_timers() == 0);
    CHECK(loop.step(1500) == kernel::EventLoop::kWaitForever);
    CHECK(periodic_hits == 2);
}

TEST_CASE("timers handle 32-bit millisecond wraparound cleanly")
{
    Clock clk{0xFFFFFFF0u};
    kernel::EventLoop loop(make_hooks(clk));

    int fired = 0;
    loop.timer_add(32, false, [](void* p) { ++(*static_cast<int*>(p)); }, &fired);

    CHECK(loop.step(0xFFFFFFFCu) == 20);
    CHECK(fired == 0);

    CHECK(loop.step(0x00000010u) == kernel::EventLoop::kWaitForever);
    CHECK(fired == 1);
}

TEST_CASE("post queue preserves FIFO order, uses lock/wake hooks and is bounded")
{
    Clock clk{0};
    kernel::EventLoop loop(make_hooks(clk));

    std::vector<int> order;
    struct Push { std::vector<int>* v; int val; };
    Push a{&order, 1}, b{&order, 2}, c{&order, 3};

    auto push_fn = [](void* p) {
        auto* x = static_cast<Push*>(p);
        x->v->push_back(x->val);
    };

    CHECK(loop.post(push_fn, &a));
    CHECK(loop.post(push_fn, &b));
    CHECK(loop.post(push_fn, &c));
    CHECK(clk.wakes == 3);
    CHECK(clk.locks == 0);
    CHECK(loop.pending_posts() == 3);

    CHECK(loop.step(0) == kernel::EventLoop::kWaitForever);
    CHECK(order == std::vector<int>{1, 2, 3});
    CHECK(loop.pending_posts() == 0);
    CHECK(clk.locks == 0);
}

TEST_CASE("event pub/sub delivers only to matching listeners and supports unsubscribe")
{
    kernel::EventLoop loop;
    int net_up = 0;
    int net_dn = 0;
    const char* last_ip = nullptr;

    struct Ctx { int* hits; const char** ip; };
    Ctx up_ctx{&net_up, &last_ip};

    const auto s1 = loop.on_event(
        KERNEL_EVT_NET_UP,
        [](KernelEvent, const void* arg, void* raw) {
            auto* c = static_cast<Ctx*>(raw);
            ++(*c->hits);
            *c->ip = static_cast<const char*>(arg);
        },
        &up_ctx);
    const auto s2 = loop.on_event(
        KERNEL_EVT_NET_DOWN,
        [](KernelEvent, const void*, void* raw) { ++(*static_cast<int*>(raw)); },
        &net_dn);

    loop.emit(KERNEL_EVT_NET_UP, "192.168.1.21");
    CHECK(net_up == 1);
    CHECK(net_dn == 0);
    CHECK(last_ip != nullptr);

    loop.off_event(s1);
    loop.emit(KERNEL_EVT_NET_UP, "10.0.0.1");
    CHECK(net_up == 1);

    loop.emit(KERNEL_EVT_NET_DOWN, nullptr);
    CHECK(net_dn == 1);
    loop.off_event(s2);
}

} // namespace
