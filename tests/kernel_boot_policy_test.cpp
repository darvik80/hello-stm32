#include "doctest.h"

#include "kernel/boot_policy.h"

using namespace kernel::boot_policy;

TEST_SUITE("kernel_boot_policy") {

TEST_CASE("garbage in backup SRAM is treated as an empty record")
{
    Record r{0xDEADBEEFu, 7u, 1u};
    CHECK_FALSE(on_boot(r));          // invalid magic: normal boot, counter starts over
    CHECK(r.magic == kMagic);
    CHECK(r.unhealthy_boots == 1u);
    CHECK(r.safe_mode == 0u);
}

TEST_CASE("three unhealthy boots are tolerated, the fourth enters safe mode")
{
    Record r{};
    CHECK_FALSE(on_boot(r));
    CHECK_FALSE(on_boot(r));
    CHECK_FALSE(on_boot(r));
    CHECK(on_boot(r));
    CHECK(r.safe_mode == 1u);
}

TEST_CASE("safe mode is sticky: failed safe boots never fall back to normal")
{
    Record r{};
    for (int i = 0; i < 4; ++i) on_boot(r);
    for (int i = 0; i < 5; ++i) {
        CHECK(on_boot(r));
        on_healthy(r);                // even a healthy safe boot does not exit
    }
    CHECK(r.safe_mode == 1u);
}

TEST_CASE("a healthy run clears the unhealthy counter")
{
    Record r{};
    on_boot(r);
    on_boot(r);
    on_healthy(r);
    CHECK_FALSE(on_boot(r));
    CHECK(r.unhealthy_boots == 1u);
    CHECK_FALSE(on_boot(r));      // counter is 2 here: the budget starts over
    CHECK_FALSE(on_boot(r));      // counter is 3
    CHECK(on_boot(r));            // 4th unhealthy boot in a row -> safe mode
}

TEST_CASE("safe mode is left only by an explicit set_safe_mode(false)")
{
    Record r{};
    set_safe_mode(r, true);
    CHECK(on_boot(r));
    set_safe_mode(r, false);
    CHECK(r.unhealthy_boots == 0u);
    CHECK_FALSE(on_boot(r));
    CHECK(r.safe_mode == 0u);
}

TEST_CASE("the unhealthy counter saturates instead of wrapping")
{
    Record r{kMagic, 0xFFFFu, 0u, 0u};
    CHECK(on_boot(r));            // safe mode is entered at the threshold
    CHECK(r.unhealthy_boots == 0xFFFFu);
}

TEST_CASE("crash during uart.app load skips uart on the next boot only")
{
    Record r{};
    bool skip = true;
    CHECK_FALSE(on_boot(r, &skip));
    CHECK_FALSE(skip);

    // Simulate a crash while uart.app is loading (set_uart_loading(true) never cleared).
    set_uart_loading(r, true);
    CHECK(r.uart_loading == 1u);

    // Next boot sees the flag, clears it, and skips uart once.
    CHECK_FALSE(on_boot(r, &skip));
    CHECK(skip);
    CHECK(r.uart_loading == 0u);

    // Following boot (after user fixes uart.app via HTTP store and reboots) tries uart again.
    CHECK_FALSE(on_boot(r, &skip));
    CHECK_FALSE(skip);
}

TEST_CASE("clean uart.app load does not trigger skip on next boot")
{
    Record r{};
    bool skip = false;
    on_boot(r, &skip);
    set_uart_loading(r, true);
    set_uart_loading(r, false);
    on_boot(r, &skip);
    CHECK_FALSE(skip);
}

} // TEST_SUITE
