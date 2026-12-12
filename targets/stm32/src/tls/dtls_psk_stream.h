#ifndef TLS_DTLS_PSK_STREAM_H
#define TLS_DTLS_PSK_STREAM_H

#include <cstddef>
#include <cstdint>

#include "etl/string.h"
#include "etl/string_view.h"

#include "byte_stream.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ssl.h"

namespace cogitor::tls {

/**
 * @brief DTLS 1.2 client (TLS_PSK_WITH_AES_128_CCM_8) layered over a datagram ByteStream.
 *
 * Wraps a ByteStream whose write() sends one UDP datagram and whose read() returns
 * one datagram (EspAtUdpStream). Each write() becomes one DTLS record and each
 * read() returns one decrypted record, so CoAP message framing is preserved.
 *
 * Credentials follow the Cogitor IoT Platform DTLS PSK rules for devices without an
 * alink secret: identity = "<product_id>.<device_id>", key = lowercase hex SHA-256
 * of the access token (64 ASCII bytes).
 *
 * open() runs the full handshake; a failed open leaves the stream closed.
 */
class DtlsPskStream final : public ByteStream {
public:
    using NowFn = uint32_t (*)();

    DtlsPskStream(ByteStream& transport,
                  etl::string_view product_id,
                  etl::string_view device_id,
                  etl::string_view access_token,
                  NowFn now_ms) noexcept;

    bool open(etl::string_view host, uint16_t port, uint32_t timeout_ms) override;
    void close() override;
    int  read(uint8_t* dst, size_t cap, uint32_t timeout_ms) override;
    bool write(const uint8_t* head, size_t head_len,
               const uint8_t* tail, size_t tail_len) override;

private:
    static constexpr size_t kPskLen        = 64;     ///< hex SHA-256 digest, ASCII
    static constexpr size_t kMaxPlaintext  = 1024;   ///< == MBEDTLS_SSL_OUT_CONTENT_LEN

    static int  send_cb(void* ctx, const unsigned char* buf, size_t len);
    static int  recv_cb(void* ctx, unsigned char* buf, size_t len);
    static int  recv_timeout_cb(void* ctx, unsigned char* buf, size_t len, uint32_t timeout_ms);
    static void timer_set(void* ctx, uint32_t int_ms, uint32_t fin_ms);
    static int  timer_get(void* ctx);

    bool ensure_ready() noexcept;
    bool derive_psk() noexcept;
    bool handshake(uint32_t timeout_ms) noexcept;
    void drop() noexcept;

    struct Timer {
        uint32_t int_at = 0;
        uint32_t fin_at = 0;
        bool     armed  = false;
    };

    ByteStream&      transport_;
    NowFn            now_ms_;
    etl::string_view access_token_;
    etl::string<128> identity_;
    uint8_t          psk_[kPskLen] = {};
    uint8_t          scratch_[kMaxPlaintext] = {};

    mbedtls_ssl_context    ssl_;
    mbedtls_ssl_config     conf_;
    mbedtls_ctr_drbg_context drbg_;
    mbedtls_entropy_context  entropy_;
    Timer                  timer_;

    bool ready_      = false;
    bool ssl_active_ = false;
    bool open_       = false;
};

} // namespace cogitor::tls

#endif // TLS_DTLS_PSK_STREAM_H
