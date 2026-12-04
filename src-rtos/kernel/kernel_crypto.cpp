#include "kernel/kernel_crypto.h"

#include <cstring>

#include "board/board.h"
#include "mbedtls/ccm.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "tls/mbedtls_port.h"

struct KernelTlsSession {
    bool               in_use      = false;
    bool               is_dtls     = false;
    bool               handshaked  = false;
    KernelSocket       sock        = KERNEL_INVALID_SOCKET;
    KernelTlsCallbacks cb{};
    void*              user_ctx    = nullptr;
    KernelTimerId      dtls_timer  = 0;

    mbedtls_ssl_context      ssl{};
    mbedtls_ssl_config       conf{};
    mbedtls_entropy_context  entropy{};
    mbedtls_ctr_drbg_context ctr_drbg{};

    // Single-record inbound ciphertext + decrypted plaintext scratch (in CCMRAM, off stack).
    uint8_t  rx_buf[1280]{};
    uint8_t  plain_buf[1024]{};
    uint32_t rx_len = 0;
    uint32_t rx_pos = 0;

    // DTLS timer state (mbedtls_ssl_set_timer_cb).
    uint32_t timer_start_ms = 0;
    uint32_t timer_int_ms   = 0;
    uint32_t timer_fin_ms   = 0;
};

namespace kernel {

namespace {

const KernelNetApi*  g_net  = nullptr;
const KernelLoopApi* g_loop = nullptr;
const KernelSysApi*  g_sys  = nullptr;

// Static RNG context for kernel.crypto.rng().
mbedtls_entropy_context  g_rng_entropy{};
mbedtls_ctr_drbg_context g_rng_drbg{};
bool                     g_rng_init = false;

// One concurrent TLS/DTLS session fits inside the 20 KiB CCMRAM mbedTLS pool.
CCMRAM_BSS KernelTlsSession g_session{};

bool ensure_rng() noexcept
{
    if (g_rng_init) return true;
    if (!cogitor::tls::tls_port_init()) return false;
    mbedtls_entropy_init(&g_rng_entropy);
    mbedtls_ctr_drbg_init(&g_rng_drbg);
    static const uint8_t kPers[] = "stm32-kernel-rng";
    if (mbedtls_ctr_drbg_seed(&g_rng_drbg, mbedtls_entropy_func, &g_rng_entropy,
                              kPers, sizeof(kPers) - 1) != 0) {
        return false;
    }
    g_rng_init = true;
    return true;
}

int c_rng(uint8_t* out, uint32_t len)
{
    if (!out) return 0;
    if (len == 0) return 1;
    if (!ensure_rng()) return 0;
    return mbedtls_ctr_drbg_random(&g_rng_drbg, out, len) == 0 ? 1 : 0;
}

int c_sha256(const uint8_t* data, uint32_t len, uint8_t out32[32])
{
    if (!out32 || (len > 0 && !data)) return 0;
    return mbedtls_sha256(data, len, out32, 0) == 0 ? 1 : 0;
}

int c_hmac_sha256(const uint8_t* key, uint32_t key_len,
                  const uint8_t* data, uint32_t len, uint8_t out32[32])
{
    if (!out32 || (key_len > 0 && !key) || (len > 0 && !data)) return 0;
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info) return 0;
    return mbedtls_md_hmac(info, key, key_len, data, len, out32) == 0 ? 1 : 0;
}

int c_aes_ccm_encrypt(const uint8_t key16[16],
                      const uint8_t* iv, uint32_t iv_len,
                      const uint8_t* aad, uint32_t aad_len,
                      const uint8_t* plain, uint32_t len,
                      uint8_t* cipher, uint8_t* tag, uint32_t tag_len)
{
    if (!key16 || !iv || !tag) return 0;
    mbedtls_ccm_context ccm;
    mbedtls_ccm_init(&ccm);
    int rc = mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, key16, 128);
    if (rc == 0) {
        rc = mbedtls_ccm_encrypt_and_tag(&ccm, len, iv, iv_len, aad, aad_len,
                                         plain, cipher, tag, tag_len);
    }
    mbedtls_ccm_free(&ccm);
    return rc == 0 ? 1 : 0;
}

int c_aes_ccm_decrypt(const uint8_t key16[16],
                      const uint8_t* iv, uint32_t iv_len,
                      const uint8_t* aad, uint32_t aad_len,
                      const uint8_t* cipher, uint32_t len,
                      const uint8_t* tag, uint32_t tag_len,
                      uint8_t* plain)
{
    if (!key16 || !iv || !tag) return 0;
    mbedtls_ccm_context ccm;
    mbedtls_ccm_init(&ccm);
    int rc = mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, key16, 128);
    if (rc == 0) {
        rc = mbedtls_ccm_auth_decrypt(&ccm, len, iv, iv_len, aad, aad_len,
                                      cipher, plain, tag, tag_len);
    }
    mbedtls_ccm_free(&ccm);
    return rc == 0 ? 1 : 0;
}

//--- Event-driven TLS / DTLS BIO & timer callbacks ---

uint32_t now_ms() noexcept
{
    return (g_sys && g_sys->now_ms) ? g_sys->now_ms() : 0u;
}

void tls_drive(KernelTlsSession* s) noexcept;

void dtls_timer_fired(void* ctx)
{
    auto* s = static_cast<KernelTlsSession*>(ctx);
    if (!s || !s->in_use) return;
    s->dtls_timer = 0;
    tls_drive(s);
}

void dtls_set_delay(void* ctx, uint32_t int_ms, uint32_t fin_ms)
{
    auto* s = static_cast<KernelTlsSession*>(ctx);
    if (!s) return;
    s->timer_int_ms   = int_ms;
    s->timer_fin_ms   = fin_ms;
    s->timer_start_ms = now_ms();

    if (g_loop && g_loop->timer_cancel && s->dtls_timer > 0) {
        g_loop->timer_cancel(s->dtls_timer);
        s->dtls_timer = 0;
    }
    if (fin_ms > 0 && g_loop && g_loop->timer_add) {
        s->dtls_timer = g_loop->timer_add(fin_ms, 0, dtls_timer_fired, s);
    }
}

int dtls_get_delay(void* ctx)
{
    const auto* s = static_cast<const KernelTlsSession*>(ctx);
    if (!s || s->timer_fin_ms == 0) return -1;
    const uint32_t elapsed = now_ms() - s->timer_start_ms;
    if (elapsed >= s->timer_fin_ms) return 2;
    if (elapsed >= s->timer_int_ms) return 1;
    return 0;
}

int bio_send(void* ctx, const unsigned char* buf, size_t len)
{
    auto* s = static_cast<KernelTlsSession*>(ctx);
    if (!s || !g_net || !g_net->send) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    const int32_t n = g_net->send(s->sock, buf, static_cast<uint32_t>(len));
    return n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : static_cast<int>(n);
}

int bio_recv(void* ctx, unsigned char* buf, size_t len)
{
    auto* s = static_cast<KernelTlsSession*>(ctx);
    if (!s) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    const uint32_t avail = s->rx_len - s->rx_pos;
    if (avail == 0) return MBEDTLS_ERR_SSL_WANT_READ;
    const uint32_t take = avail < len ? avail : static_cast<uint32_t>(len);
    std::memcpy(buf, s->rx_buf + s->rx_pos, take);
    s->rx_pos += take;
    if (s->rx_pos == s->rx_len) {
        s->rx_pos = 0;
        s->rx_len = 0;
    }
    return static_cast<int>(take);
}

void cleanup_session(KernelTlsSession* s) noexcept
{
    if (!s || !s->in_use) return;
    if (g_loop && g_loop->timer_cancel && s->dtls_timer > 0) {
        g_loop->timer_cancel(s->dtls_timer);
        s->dtls_timer = 0;
    }
    mbedtls_ssl_free(&s->ssl);
    mbedtls_ssl_config_free(&s->conf);
    mbedtls_ctr_drbg_free(&s->ctr_drbg);
    mbedtls_entropy_free(&s->entropy);
    s->in_use     = false;
    s->handshaked = false;
    s->sock       = KERNEL_INVALID_SOCKET;
    s->rx_len     = 0;
    s->rx_pos     = 0;
}

void tls_drive(KernelTlsSession* s) noexcept
{
    if (!s || !s->in_use) return;

    if (!s->handshaked) {
        const int rc = mbedtls_ssl_handshake(&s->ssl);
        if (rc == 0) {
            s->handshaked = true;
            if (s->cb.on_connected) s->cb.on_connected(s, s->user_ctx);
        } else if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            const auto close_cb = s->cb.on_close;
            void* const uctx = s->user_ctx;
            cleanup_session(s);
            if (close_cb) close_cb(s, rc, uctx);
            return;
        }
    }

    if (s->handshaked) {
        while (s->in_use) {
            const int n = mbedtls_ssl_read(&s->ssl, s->plain_buf, sizeof s->plain_buf);
            if (n > 0) {
                if (s->cb.on_recv) s->cb.on_recv(s, s->plain_buf, static_cast<uint32_t>(n), s->user_ctx);
            } else if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                break;
            } else {
                const auto close_cb = s->cb.on_close;
                void* const uctx = s->user_ctx;
                cleanup_session(s);
                if (close_cb) close_cb(s, n, uctx);
                break;
            }
        }
    }
}

void on_sock_recv(KernelSocket, const uint8_t* data, uint32_t len, void* ctx)
{
    auto* s = static_cast<KernelTlsSession*>(ctx);
    if (!s || !s->in_use || !data || len == 0) return;

    if (s->is_dtls) {
        // Datagram: replace buffer with the new datagram.
        const uint32_t n = len < sizeof(s->rx_buf) ? len : static_cast<uint32_t>(sizeof(s->rx_buf));
        std::memcpy(s->rx_buf, data, n);
        s->rx_pos = 0;
        s->rx_len = n;
        tls_drive(s);
    } else {
        // Stream: feed in chunks that fit rx_buf.
        uint32_t off = 0;
        while (off < len && s->in_use) {
            if (s->rx_pos > 0 && s->rx_pos < s->rx_len) {
                std::memmove(s->rx_buf, s->rx_buf + s->rx_pos, s->rx_len - s->rx_pos);
                s->rx_len -= s->rx_pos;
                s->rx_pos = 0;
            }
            const uint32_t room = static_cast<uint32_t>(sizeof(s->rx_buf)) - s->rx_len;
            if (room == 0) break;
            const uint32_t take = (len - off < room) ? (len - off) : room;
            std::memcpy(s->rx_buf + s->rx_len, data + off, take);
            s->rx_len += take;
            off += take;
            tls_drive(s);
        }
    }
}

void on_sock_close(KernelSocket, int reason, void* ctx)
{
    auto* s = static_cast<KernelTlsSession*>(ctx);
    if (!s || !s->in_use) return;
    const auto close_cb = s->cb.on_close;
    void* const uctx = s->user_ctx;
    cleanup_session(s);
    if (close_cb) close_cb(s, reason, uctx);
}

KernelTlsSession* c_tls_wrap(KernelSocket sock, const KernelTlsConfig* cfg,
                             const KernelTlsCallbacks* cb, void* ctx)
{
    if (!cfg || !cb || !g_net || !g_net->set_callbacks || sock == KERNEL_INVALID_SOCKET)
        return nullptr;
    if (g_session.in_use || !cogitor::tls::tls_port_init())
        return nullptr;

    KernelTlsSession* s = &g_session;
    s->in_use     = true;
    s->is_dtls    = cfg->is_dtls != 0;
    s->handshaked = false;
    s->sock       = sock;
    s->cb         = *cb;
    s->user_ctx   = ctx;
    s->dtls_timer = 0;
    s->rx_len     = 0;
    s->rx_pos     = 0;

    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);
    mbedtls_entropy_init(&s->entropy);
    mbedtls_ctr_drbg_init(&s->ctr_drbg);

    static const uint8_t kPers[] = "stm32-kernel-tls";
    if (mbedtls_ctr_drbg_seed(&s->ctr_drbg, mbedtls_entropy_func, &s->entropy,
                              kPers, sizeof(kPers) - 1) != 0) {
        cleanup_session(s);
        return nullptr;
    }

    const int transport = s->is_dtls ? MBEDTLS_SSL_TRANSPORT_DATAGRAM : MBEDTLS_SSL_TRANSPORT_STREAM;
    if (mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_CLIENT, transport,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        cleanup_session(s);
        return nullptr;
    }

    mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &s->ctr_drbg);
    if (cfg->psk_identity && cfg->psk_key && cfg->psk_key_len > 0) {
        if (mbedtls_ssl_conf_psk(&s->conf, cfg->psk_key, cfg->psk_key_len,
                                 reinterpret_cast<const unsigned char*>(cfg->psk_identity),
                                 std::strlen(cfg->psk_identity)) != 0) {
            cleanup_session(s);
            return nullptr;
        }
    }

    if (mbedtls_ssl_setup(&s->ssl, &s->conf) != 0) {
        cleanup_session(s);
        return nullptr;
    }

#if defined(MBEDTLS_SSL_SERVER_NAME_INDICATION)
    if (cfg->server_name && cfg->server_name[0] != '\0') {
        mbedtls_ssl_set_hostname(&s->ssl, cfg->server_name);
    }
#endif

    mbedtls_ssl_set_bio(&s->ssl, s, bio_send, bio_recv, nullptr);
    if (s->is_dtls) {
        mbedtls_ssl_set_timer_cb(&s->ssl, s, dtls_set_delay, dtls_get_delay);
    }

    KernelNetCallbacks net_cb{};
    net_cb.on_recv  = on_sock_recv;
    net_cb.on_close = on_sock_close;
    if (!g_net->set_callbacks(sock, &net_cb, s)) {
        cleanup_session(s);
        return nullptr;
    }

    // Kick off the ClientHello immediately.
    tls_drive(s);
    return s->in_use ? s : nullptr;
}

int32_t c_tls_send(KernelTlsSession* s, const uint8_t* data, uint32_t len)
{
    if (!s || !s->in_use || !s->handshaked || !data) return -1;
    if (len == 0) return 0;
    const int rc = mbedtls_ssl_write(&s->ssl, data, len);
    return rc < 0 ? -1 : static_cast<int32_t>(rc);
}

void c_tls_close(KernelTlsSession* s)
{
    if (!s || !s->in_use) return;
    if (s->handshaked) {
        mbedtls_ssl_close_notify(&s->ssl);
    }
    cleanup_session(s);
}

} // namespace

void bind_crypto_api(const KernelNetApi* net,
                     const KernelLoopApi* loop,
                     const KernelSysApi* sys,
                     KernelCryptoApi& out) noexcept
{
    g_net  = net;
    g_loop = loop;
    g_sys  = sys;

    out.rng             = c_rng;
    out.sha256          = c_sha256;
    out.hmac_sha256     = c_hmac_sha256;
    out.aes_ccm_encrypt = c_aes_ccm_encrypt;
    out.aes_ccm_decrypt = c_aes_ccm_decrypt;
    out.tls_wrap        = c_tls_wrap;
    out.tls_send        = c_tls_send;
    out.tls_close       = c_tls_close;
}

} // namespace kernel
