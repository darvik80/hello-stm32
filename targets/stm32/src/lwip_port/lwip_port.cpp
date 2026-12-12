#include <cstdint>

#include "kernel/rtos.h"
#include "log.h"
#include "stm32f4xx.h"

extern "C" uint32_t sys_now(void);
extern "C" unsigned int lwip_port_rand(void);
extern "C" void lwip_port_panic(const char* msg);

namespace {

uint32_t g_rand_state = 0x9E3779B9u;

void rng_enable() noexcept
{
    RCC->AHB2ENR |= RCC_AHB2ENR_RNGEN;
    if ((RNG->CR & RNG_CR_RNGEN) == 0u) {
        RNG->CR |= RNG_CR_RNGEN;
    }
}

} // namespace

extern "C" uint32_t sys_now(void)
{
    return kernel::rtos::ticks_ms();
}

extern "C" unsigned int lwip_port_rand(void)
{
    rng_enable();
    for (int i = 0; i < 4; ++i) {
        if (RNG->SR & RNG_SR_DRDY) {
            return RNG->DR;
        }
    }
    // RNG not ready (clock or entropy fault): xorshift32 keeps ISNs moving.
    g_rand_state ^= g_rand_state << 13;
    g_rand_state ^= g_rand_state >> 17;
    g_rand_state ^= g_rand_state << 5;
    return g_rand_state;
}

extern "C" void lwip_port_panic(const char* msg)
{
    LOG_CRIT("lwip", "assertion failed: %s", msg ? msg : "?");
    NVIC_SystemReset();
}
