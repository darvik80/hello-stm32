#ifndef TLS_MBEDTLS_PORT_H
#define TLS_MBEDTLS_PORT_H

namespace cogitor::tls {

/**
 * @brief Prepare the mbedTLS platform layer (static allocation pool).
 *
 * Idempotent. Must run before the first mbedTLS call that allocates. Entropy
 * comes from mbedtls_hardware_poll() (RNG peripheral), no setup needed here.
 * @return true when the allocator is ready.
 */
bool tls_port_init() noexcept;

} // namespace cogitor::tls

#endif // TLS_MBEDTLS_PORT_H
