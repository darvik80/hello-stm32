//******************************************************************************
//*
//*     mbedTLS platform glue for STM32F407.
//*
//*       - mbedtls_hardware_poll(): entropy from the on-chip RNG (48 MHz PLL48CLK,
//*         configured by board_init()). Runs once per process start, then DRBG.
//*       - tls_port_init(): hands mbedTLS a static buffer for every calloc/free.
//*         No heap exists on this MCU; the pool is sized for one DTLS session.
//*
//******************************************************************************

#include <cstddef>
#include <cstdint>

#include "stm32f4xx.h"

#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/memory_buffer_alloc.h"

#include "board/board.h"
#include "tls/mbedtls_port.h"

namespace {

// One DTLS client session: ssl buffers (2 x 1 KiB), handshake state, CCM
// contexts and the flight list. Measured with the platform config; 20 KiB leaves
// headroom for retransmission flights.
CCMRAM_BSS alignas(8) uint8_t g_tls_pool[20u * 1024u];
bool               g_pool_ready = false;
bool               g_rng_ready  = false;

void rng_enable() noexcept
{
    RCC->AHB2ENR |= RCC_AHB2ENR_RNGEN;
    RNG->CR |= RNG_CR_RNGEN;
    g_rng_ready = true;
}

} // namespace

extern "C" int mbedtls_hardware_poll(void* /*data*/, unsigned char* output,
                                     size_t len, size_t* olen)
{
    if (!g_rng_ready) {
        rng_enable();
    }

    size_t produced = 0;
    uint32_t spins = 0;
    while (produced < len) {
        if (++spins > 100000u) {
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }

        const uint32_t sr = RNG->SR;
        if (sr & (RNG_SR_SECS | RNG_SR_CECS)) {
            // Seed or clock error: restart the generator and retry.
            RNG->CR &= ~RNG_CR_RNGEN;
            RNG->CR |= RNG_CR_RNGEN;
            continue;
        }
        if (!(sr & RNG_SR_DRDY)) {
            continue;
        }

        const uint32_t word = RNG->DR;
        for (uint32_t i = 0; i < 4u && produced < len; ++i) {
            output[produced++] = static_cast<unsigned char>(word >> (8u * i));
        }
    }

    *olen = produced;
    return 0;
}

namespace cogitor::tls {

bool tls_port_init() noexcept
{
    if (!g_pool_ready) {
        mbedtls_memory_buffer_alloc_init(g_tls_pool, sizeof(g_tls_pool));
        g_pool_ready = true;
    }
    return g_pool_ready;
}

uint32_t tls_pool_total_bytes() noexcept
{
    return static_cast<uint32_t>(sizeof(g_tls_pool));
}

} // namespace cogitor::tls
