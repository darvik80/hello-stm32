#include "tls/dtls_psk_stream.h"

#include <cstring>

#include "mbedtls/error.h"
#include "mbedtls/sha256.h"

#include "log.h"
#include "tls/mbedtls_port.h"

namespace cogitor::tls {

namespace {

constexpr uint32_t kHandshakePollMs = 1000;    ///< recv slice during the handshake
constexpr char     kPersonal[]      = "cogitor-coaps";

} // namespace

DtlsPskStream::DtlsPskStream(ByteStream& transport,
                             etl::string_view product_id,
                             etl::string_view device_id,
                             etl::string_view access_token,
                             NowFn now_ms) noexcept
    : transport_(transport),
      now_ms_(now_ms),
      access_token_(access_token)
{
    identity_.assign(product_id.data(), product_id.size());
    identity_.append(".");
    identity_.append(device_id.data(), device_id.size());

    mbedtls_ssl_init(&ssl_);
    mbedtls_ssl_config_init(&conf_);
    mbedtls_ctr_drbg_init(&drbg_);
    mbedtls_entropy_init(&entropy_);
}

//------------------------------------------------------------------------------
// mbedTLS callbacks. ctx is always the DtlsPskStream that installed them.
//------------------------------------------------------------------------------

int DtlsPskStream::send_cb(void* ctx, const unsigned char* buf, size_t len)
{
    auto* self = static_cast<DtlsPskStream*>(ctx);
    if (!self->transport_.write(buf, len, nullptr, 0)) {
        return MBEDTLS_ERR_SSL_CONN_EOF;
    }
    return static_cast<int>(len);
}

int DtlsPskStream::recv_cb(void* ctx, unsigned char* buf, size_t len)
{
    return recv_timeout_cb(ctx, buf, len, kHandshakePollMs);
}

int DtlsPskStream::recv_timeout_cb(void* ctx, unsigned char* buf, size_t len, uint32_t timeout_ms)
{
    auto* self = static_cast<DtlsPskStream*>(ctx);
    const int n = self->transport_.read(buf, len, timeout_ms);
    if (n > 0) {
        return n;
    }
    if (n == 0) {
        return MBEDTLS_ERR_SSL_TIMEOUT;
    }
    return MBEDTLS_ERR_SSL_CONN_EOF;
}

void DtlsPskStream::timer_set(void* ctx, uint32_t int_ms, uint32_t fin_ms)
{
    auto* self = static_cast<DtlsPskStream*>(ctx);
    if (fin_ms == 0u) {
        self->timer_.armed = false;
        return;
    }
    const uint32_t now = self->now_ms_();
    self->timer_.int_at = now + int_ms;
    self->timer_.fin_at = now + fin_ms;
    self->timer_.armed  = true;
}

int DtlsPskStream::timer_get(void* ctx)
{
    auto* self = static_cast<DtlsPskStream*>(ctx);
    if (!self->timer_.armed) {
        return -1;
    }
    const uint32_t now = self->now_ms_();
    if (static_cast<int32_t>(now - self->timer_.fin_at) >= 0) {
        return 2;
    }
    if (static_cast<int32_t>(now - self->timer_.int_at) >= 0) {
        return 1;
    }
    return 0;
}

//------------------------------------------------------------------------------
// Setup
//------------------------------------------------------------------------------

bool DtlsPskStream::derive_psk() noexcept
{
    // PSK = lowercase hex SHA-256(access token), as stored by the platform.
    static constexpr char kHex[] = "0123456789abcdef";

    unsigned char digest[32];
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    const bool ok =
        mbedtls_sha256_starts(&sha, 0) == 0 &&
        mbedtls_sha256_update(&sha, reinterpret_cast<const unsigned char*>(access_token_.data()),
                              access_token_.size()) == 0 &&
        mbedtls_sha256_finish(&sha, digest) == 0;
    mbedtls_sha256_free(&sha);
    if (!ok) {
        return false;
    }

    for (size_t i = 0; i < sizeof(digest); ++i) {
        psk_[2u * i]      = static_cast<uint8_t>(kHex[digest[i] >> 4]);
        psk_[2u * i + 1u] = static_cast<uint8_t>(kHex[digest[i] & 0x0Fu]);
    }
    return true;
}

bool DtlsPskStream::ensure_ready() noexcept
{
    if (ready_) {
        return true;
    }
    if (!tls_port_init() || !derive_psk()) {
        return false;
    }

    if (mbedtls_ctr_drbg_seed(&drbg_, mbedtls_entropy_func, &entropy_,
                              reinterpret_cast<const unsigned char*>(kPersonal),
                              sizeof(kPersonal) - 1u) != 0) {
        return false;
    }

    if (mbedtls_ssl_config_defaults(&conf_, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return false;
    }
    mbedtls_ssl_conf_rng(&conf_, mbedtls_ctr_drbg_random, &drbg_);
    if (mbedtls_ssl_conf_psk(&conf_, psk_, sizeof(psk_),
                             reinterpret_cast<const unsigned char*>(identity_.data()),
                             identity_.size()) != 0) {
        return false;
    }
    mbedtls_ssl_conf_read_timeout(&conf_, kHandshakePollMs);

    ready_ = true;
    return true;
}

//------------------------------------------------------------------------------
// Handshake and lifecycle
//------------------------------------------------------------------------------

bool DtlsPskStream::handshake(uint32_t timeout_ms) noexcept
{
    const uint32_t start = now_ms_();
    int ret = 0;
    do {
        ret = mbedtls_ssl_handshake(&ssl_);
    } while ((ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) &&
             static_cast<uint32_t>(now_ms_() - start) < timeout_ms);

    if (ret != 0) {
        LOG_WARN("dtls", "handshake failed (ret=-0x%04X)", static_cast<unsigned>(-ret));
        return false;
    }
    return true;
}

bool DtlsPskStream::open(etl::string_view host, uint16_t port, uint32_t timeout_ms)
{
    close();
    if (!ensure_ready()) {
        return false;
    }
    if (!transport_.open(host, port, timeout_ms)) {
        return false;
    }

    if (mbedtls_ssl_setup(&ssl_, &conf_) != 0) {
        transport_.close();
        return false;
    }
    ssl_active_ = true;
    mbedtls_ssl_set_bio(&ssl_, this, send_cb, recv_cb, recv_timeout_cb);
    mbedtls_ssl_set_timer_cb(&ssl_, this, timer_set, timer_get);
    timer_.armed = false;

    // Flight retransmission is scheduled by mbedTLS through timer_set/timer_get.
    mbedtls_ssl_conf_read_timeout(&conf_, kHandshakePollMs);
    if (!handshake(timeout_ms)) {
        drop();
        return false;
    }
    open_ = true;
    LOG_INFO("dtls", "handshake ok (TLS_PSK_WITH_AES_128_CCM_8)");
    return true;
}

void DtlsPskStream::drop() noexcept
{
    open_ = false;
    if (ssl_active_) {
        mbedtls_ssl_free(&ssl_);
        ssl_active_ = false;
    }
    transport_.close();
}

void DtlsPskStream::close()
{
    if (open_) {
        (void)mbedtls_ssl_close_notify(&ssl_);
    }
    drop();
}

//------------------------------------------------------------------------------
// Application data
//------------------------------------------------------------------------------

int DtlsPskStream::read(uint8_t* dst, size_t cap, uint32_t timeout_ms)
{
    if (!open_) {
        return -1;
    }

    // mbedTLS treats a zero read timeout as "block forever"; never pass 0.
    mbedtls_ssl_conf_read_timeout(&conf_, timeout_ms != 0u ? timeout_ms : 1u);
    const int ret = mbedtls_ssl_read(&ssl_, dst, cap);
    if (ret > 0) {
        return ret;
    }
    if (ret == MBEDTLS_ERR_SSL_TIMEOUT || ret == MBEDTLS_ERR_SSL_WANT_READ) {
        return 0;
    }

    LOG_WARN("dtls", "read failed (ret=-0x%04X), closing", static_cast<unsigned>(-ret));
    drop();
    return -1;
}

bool DtlsPskStream::write(const uint8_t* head, size_t head_len,
                          const uint8_t* tail, size_t tail_len)
{
    if (!open_) {
        return false;
    }
    const size_t total = head_len + tail_len;
    if (total == 0u || total > kMaxPlaintext) {
        return false;
    }

    // One datagram in, one DTLS record out: copy the segments contiguously.
    if (head_len != 0u) {
        std::memcpy(scratch_, head, head_len);
    }
    if (tail_len != 0u) {
        std::memcpy(scratch_ + head_len, tail, tail_len);
    }

    size_t off = 0;
    unsigned stalls = 0;
    while (off < total) {
        const int ret = mbedtls_ssl_write(&ssl_, scratch_ + off, total - off);
        if (ret > 0) {
            off += static_cast<size_t>(ret);
            stalls = 0;
            continue;
        }
        if (ret == MBEDTLS_ERR_SSL_WANT_WRITE && ++stalls < 8u) {
            continue;
        }
        LOG_WARN("dtls", "write failed (ret=-0x%04X), closing", static_cast<unsigned>(-ret));
        drop();
        return false;
    }
    return true;
}

} // namespace cogitor::tls
