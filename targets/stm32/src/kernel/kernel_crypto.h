#ifndef KERNEL_KERNEL_CRYPTO_H
#define KERNEL_KERNEL_CRYPTO_H

/**
 * @file kernel_crypto.h
 * @brief Microkernel Crypto API implementation (primitives + event-driven TLS/DTLS wrapper).
 *
 * Uses mbedTLS 3.6.8 with hardware RNG (STM32F407) and static CCMRAM pool.
 */

#include "kernel/kernel_api.h"

namespace kernel {

/**
 * @brief Bind the KernelCryptoApi table to mbedTLS, the active Network API, and EventLoop.
 * @param net   Network API used by tls_wrap() / dtls_wrap() (may be nullptr if only primitives are used).
 * @param loop  EventLoop API used for DTLS retransmit timers (may be nullptr if only primitives are used).
 * @param sys   Sys API providing now_ms() for DTLS timers.
 */
void bind_crypto_api(const KernelNetApi* net,
                     const KernelLoopApi* loop,
                     const KernelSysApi* sys,
                     KernelCryptoApi& out) noexcept;

} // namespace kernel

#endif
