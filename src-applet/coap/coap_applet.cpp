/**
 * @file coap_applet.cpp
 * @brief ABI 4 CoAP protocol library applet exporting "coap.v1".
 *
 * Pure event-driven CoAP client (RFC 7252 + RFC 7641 Observe + RFC 7959 Block1/Block2)
 * running over KernelNetApi (UDP) + optional KernelCryptoApi DTLS 1.2 PSK + KernelLoopApi.
 * Zero IoT or application-specific logic.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "coap/coap_api.h"
#include "coap/coap_codec.h"
#include "coap/coap_types.h"
#include "kernel/kernel_api.h"

namespace {

constexpr uint8_t  kQueueCap       = 6;
constexpr uint8_t  kMaxObservers   = 4;
constexpr uint16_t kMaxPayload     = 512;
constexpr uint16_t kMaxPath        = 48;
constexpr uint16_t kMaxQuery       = 96;
constexpr uint16_t kWireCap        = 768;
constexpr uint16_t kBlockSize      = 256;   // SZX = 4 (256 B blocks when payload > kBlockSize)
constexpr uint8_t  kBlockSzx       = 4;
constexpr uint32_t kAckTimeoutMs   = 2000;
constexpr uint8_t  kMaxRetransmit  = 3;

const KernelApi* g_k = nullptr;

struct PendingReq {
    bool           in_use         = false;
    bool           confirmable    = true;
    bool           is_observe     = false;
    CoapApiMethod  method         = COAP_M_GET;
    uint16_t       content_format = COAP_FMT_NONE;
    char           path[kMaxPath]{};
    char           query[kMaxQuery]{};
    uint8_t        payload[kMaxPayload]{};
    uint16_t       payload_len    = 0;
    CoapResponseFn on_resp        = nullptr;
    CoapObserveFn  on_obs         = nullptr;
    void*          ctx            = nullptr;
};

struct ObserverSlot {
    bool          in_use = false;
    uint32_t      token  = 0;
    char          path[kMaxPath]{};
    CoapObserveFn cb     = nullptr;
    void*         ctx    = nullptr;
};

struct CoapState {
    KernelSocket      sock        = KERNEL_INVALID_SOCKET;
    KernelTlsSession* tls         = nullptr;
    bool              connecting  = false;
    bool              connected   = false;
    bool              use_dtls    = false;

    void (*on_connected)(void* ctx)              = nullptr;
    void (*on_disconnected)(int reason, void* ctx) = nullptr;
    void* user_ctx = nullptr;

    uint16_t next_mid   = 1;
    uint32_t next_token = 0x1001u;

    // Circular request queue (RFC 7252 NSTART=1).
    PendingReq queue[kQueueCap]{};
    uint8_t    q_head  = 0;
    uint8_t    q_tail  = 0;
    uint8_t    q_count = 0;

    // Active in-flight CON transaction.
    bool          inflight        = false;
    PendingReq    active{};
    uint16_t      active_mid      = 0;
    uint32_t      active_tok      = 0;
    uint8_t       retries         = 0;
    uint32_t      block1_num      = 0;
    KernelTimerId retry_timer     = 0;
    uint8_t       tx_wire[kWireCap]{};
    uint16_t      tx_wire_len     = 0;

    // Block2 reassembly buffer for active GET response.
    uint8_t       rx_reasm[kMaxPayload]{};
    uint16_t      rx_reasm_len    = 0;

    ObserverSlot  observers[kMaxObservers]{};
};

CoapState g_s{};

void copy_str(char* dst, size_t cap, const char* src) noexcept
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; ++i; }
    dst[i] = '\0';
}

void encode_token(uint32_t tok, uint8_t out[4]) noexcept
{
    out[0] = static_cast<uint8_t>((tok >> 24) & 0xFFu);
    out[1] = static_cast<uint8_t>((tok >> 16) & 0xFFu);
    out[2] = static_cast<uint8_t>((tok >> 8) & 0xFFu);
    out[3] = static_cast<uint8_t>(tok & 0xFFu);
}

uint32_t decode_token(const uint8_t* tok, uint8_t len) noexcept
{
    if (len != 4u) return 0;
    return (static_cast<uint32_t>(tok[0]) << 24)
         | (static_cast<uint32_t>(tok[1]) << 16)
         | (static_cast<uint32_t>(tok[2]) << 8)
         |  static_cast<uint32_t>(tok[3]);
}

CoapCode map_method(CoapApiMethod m) noexcept
{
    switch (m) {
    case COAP_M_GET:    return CoapCode::Get;
    case COAP_M_POST:   return CoapCode::Post;
    case COAP_M_PUT:    return CoapCode::Put;
    case COAP_M_DELETE: return CoapCode::Delete;
    default:            return CoapCode::Get;
    }
}

void cancel_retry_timer() noexcept
{
    if (g_s.retry_timer > 0 && g_k && g_k->loop && g_k->loop->timer_cancel) {
        g_k->loop->timer_cancel(g_s.retry_timer);
    }
    g_s.retry_timer = 0;
}

bool send_raw(const uint8_t* data, uint32_t len) noexcept
{
    if (!g_s.connected || !g_k || len == 0) return false;
    if (g_s.use_dtls) {
        if (!g_s.tls || !g_k->crypto || !g_k->crypto->tls_send) return false;
        return g_k->crypto->tls_send(g_s.tls, data, len) == static_cast<int32_t>(len);
    }
    if (g_s.sock == KERNEL_INVALID_SOCKET || !g_k->net || !g_k->net->send) return false;
    return g_k->net->send(g_s.sock, data, len) == static_cast<int32_t>(len);
}

void pump_queue() noexcept;

void finish_active(uint8_t code, const uint8_t* payload, uint32_t len) noexcept
{
    cancel_retry_timer();
    const CoapResponseFn cb = g_s.active.on_resp;
    void* const ctx = g_s.active.ctx;
    g_s.inflight     = false;
    g_s.rx_reasm_len = 0;
    g_s.block1_num   = 0;
    g_s.tx_wire_len  = 0;

    if (cb) cb(code, payload, len, ctx);
    pump_queue();
}

void on_retry_timeout(void*) noexcept
{
    g_s.retry_timer = 0;
    if (!g_s.inflight || !g_s.connected) return;

    if (g_s.retries >= kMaxRetransmit) {
        if (g_k && g_k->log && g_k->log->log) {
            g_k->log->log(KERNEL_LOG_WARN, "coap", "CON request timeout");
        }
        finish_active(0, nullptr, 0);
        return;
    }

    ++g_s.retries;
    send_raw(g_s.tx_wire, g_s.tx_wire_len);
    const uint32_t wait_ms = kAckTimeoutMs << g_s.retries;
    if (g_k && g_k->loop && g_k->loop->timer_add) {
        g_s.retry_timer = g_k->loop->timer_add(wait_ms, 0, on_retry_timeout, nullptr);
    }
}

bool send_active_packet(uint32_t block2_req_num, bool with_block2) noexcept
{
    CoapRequest req{};
    req.type        = g_s.active.confirmable ? CoapType::Confirmable : CoapType::NonConfirmable;
    req.code        = map_method(g_s.active.method);
    req.message_id  = g_s.next_mid++;
    if (g_s.next_mid == 0) g_s.next_mid = 1;
    req.token_len   = 4;
    encode_token(g_s.active_tok, req.token);
    req.uri_path    = etl::string_view(g_s.active.path);
    req.uri_query   = etl::string_view(g_s.active.query);
    req.content_format = (g_s.active.content_format == COAP_FMT_NONE)
                             ? -1 : static_cast<int32_t>(g_s.active.content_format);
    if (g_s.active.is_observe) {
        req.observe = 0;
    }

    // Automatic Block1 for large outbound payloads.
    if (g_s.active.payload_len > kBlockSize) {
        const uint32_t off = g_s.block1_num * kBlockSize;
        const uint32_t rem = (off < g_s.active.payload_len) ? (g_s.active.payload_len - off) : 0u;
        const uint32_t take = rem > kBlockSize ? kBlockSize : rem;
        const bool more = (off + take) < g_s.active.payload_len;
        req.has_block1  = true;
        req.block1_num  = g_s.block1_num;
        req.block1_more = more;
        req.block1_szx  = kBlockSzx;
        req.payload     = etl::string_view(reinterpret_cast<const char*>(g_s.active.payload + off), take);
    } else if (g_s.active.payload_len > 0) {
        req.payload = etl::string_view(reinterpret_cast<const char*>(g_s.active.payload), g_s.active.payload_len);
    }

    if (with_block2) {
        req.has_block2  = true;
        req.block2_num  = block2_req_num;
        req.block2_more = false;
        req.block2_szx  = kBlockSzx;
    }

    const size_t n = CoapCodec::encode(req, g_s.tx_wire, sizeof g_s.tx_wire);
    if (n == 0) return false;

    g_s.active_mid  = req.message_id;
    g_s.tx_wire_len = static_cast<uint16_t>(n);
    g_s.retries     = 0;

    if (!send_raw(g_s.tx_wire, g_s.tx_wire_len)) return false;

    if (g_s.active.confirmable && g_k && g_k->loop && g_k->loop->timer_add) {
        cancel_retry_timer();
        g_s.retry_timer = g_k->loop->timer_add(kAckTimeoutMs, 0, on_retry_timeout, nullptr);
    }
    return true;
}

void pump_queue() noexcept
{
    while (!g_s.inflight && g_s.connected && g_s.q_count > 0) {
        g_s.active = g_s.queue[g_s.q_head];
        g_s.queue[g_s.q_head].in_use = false;
        g_s.q_head = static_cast<uint8_t>((g_s.q_head + 1u) % kQueueCap);
        --g_s.q_count;

        g_s.active_tok = g_s.next_token++;
        if (g_s.active_tok == 0) g_s.active_tok = 1;
        g_s.block1_num   = 0;
        g_s.rx_reasm_len = 0;

        if (g_s.active.is_observe) {
            for (auto& o : g_s.observers) {
                if (!o.in_use) {
                    o.in_use = true;
                    o.token  = g_s.active_tok;
                    copy_str(o.path, sizeof o.path, g_s.active.path);
                    o.cb     = g_s.active.on_obs;
                    o.ctx    = g_s.active.ctx;
                    break;
                }
            }
        }

        if (!g_s.active.confirmable) {
            // NON fire-and-forget: send immediately and continue draining.
            send_active_packet(0, false);
            if (g_s.active.on_resp) g_s.active.on_resp(0x40u, nullptr, 0, g_s.active.ctx);
            continue;
        }

        g_s.inflight = true;
        if (!send_active_packet(0, false)) {
            finish_active(0, nullptr, 0);
        }
    }
}

void handle_datagram(const uint8_t* data, uint32_t len) noexcept
{
    CoapMessage msg{};
    if (CoapCodec::decode(data, len, msg) != CoapStatus::Ok) return;

    // Reply with empty ACK to any incoming CON message (e.g. Observe notification or separate resp).
    if (msg.type == CoapType::Confirmable) {
        uint8_t ack[4];
        const size_t an = CoapCodec::encode_ack(msg.message_id, ack, sizeof ack);
        if (an > 0) send_raw(ack, static_cast<uint32_t>(an));
    }

    // Empty ACK (code 0.00): peer acknowledged CON and will send a separate response later.
    if (msg.type == CoapType::Acknowledgement && msg.code == CoapCode::Empty) {
        if (g_s.inflight && msg.message_id == g_s.active_mid) {
            cancel_retry_timer();
            if (g_k && g_k->loop && g_k->loop->timer_add) {
                g_s.retry_timer = g_k->loop->timer_add(8000u, 0, on_retry_timeout, nullptr);
            }
        }
        return;
    }

    const uint32_t tok = decode_token(msg.token, msg.token_len);
    const uint8_t raw_code = static_cast<uint8_t>(msg.code);
    const uint8_t* pay_ptr = reinterpret_cast<const uint8_t*>(msg.payload.data());
    const uint32_t pay_len = static_cast<uint32_t>(msg.payload.size());

    // 1. Check active in-flight CON request first.
    if (g_s.inflight && tok != 0 && tok == g_s.active_tok) {
        if (msg.type == CoapType::Reset) {
            finish_active(0, nullptr, 0);
            return;
        }

        // Block1 continuation (2.31 Continue).
        if (msg.code == CoapCode::Continue && g_s.active.payload_len > kBlockSize) {
            ++g_s.block1_num;
            if (!send_active_packet(0, false)) finish_active(0, nullptr, 0);
            return;
        }

        // Block2 reassembly.
        if (msg.has_block2) {
            const uint32_t space = kMaxPayload - g_s.rx_reasm_len;
            const uint32_t take  = pay_len < space ? pay_len : space;
            if (take > 0) {
                std::memcpy(g_s.rx_reasm + g_s.rx_reasm_len, pay_ptr, take);
                g_s.rx_reasm_len = static_cast<uint16_t>(g_s.rx_reasm_len + take);
            }
            if (msg.block2_more && g_s.rx_reasm_len < kMaxPayload) {
                if (!send_active_packet(msg.block2_num + 1u, true)) {
                    finish_active(0, nullptr, 0);
                }
                return;
            }
            finish_active(raw_code, g_s.rx_reasm, g_s.rx_reasm_len);
            return;
        }

        // Initial Observe response may ALSO carry a notification payload.
        const bool was_obs = g_s.active.is_observe;
        const CoapObserveFn obs_cb = g_s.active.on_obs;
        void* const obs_ctx = g_s.active.ctx;
        char obs_path[kMaxPath];
        if (was_obs) copy_str(obs_path, sizeof obs_path, g_s.active.path);

        finish_active(raw_code, pay_ptr, pay_len);

        if (was_obs && msg.observe >= 0 && pay_len > 0 && obs_cb) {
            obs_cb(obs_path, raw_code, static_cast<uint32_t>(msg.observe), pay_ptr, pay_len, obs_ctx);
        }
        return;
    }

    // 2. Check registered Observe subscriptions.
    if (tok != 0) {
        for (const auto& o : g_s.observers) {
            if (o.in_use && o.token == tok) {
                if (o.cb) {
                    const uint32_t seq = msg.observe >= 0 ? static_cast<uint32_t>(msg.observe) : 0u;
                    o.cb(o.path, raw_code, seq, pay_ptr, pay_len, o.ctx);
                }
                return;
            }
        }
    }
}

void teardown_transport(bool notify, int reason) noexcept
{
    cancel_retry_timer();

    if (g_s.tls && g_k && g_k->crypto && g_k->crypto->tls_close) {
        KernelTlsSession* t = g_s.tls;
        g_s.tls = nullptr;
        g_k->crypto->tls_close(t);
    }
    if (g_s.sock != KERNEL_INVALID_SOCKET && g_k && g_k->net && g_k->net->close) {
        const KernelSocket sk = g_s.sock;
        g_s.sock = KERNEL_INVALID_SOCKET;
        g_k->net->close(sk);
    }

    const bool was_up = g_s.connected || g_s.connecting;
    g_s.connecting   = false;
    g_s.connected    = false;
    g_s.inflight     = false;
    g_s.q_head = g_s.q_tail = g_s.q_count = 0;
    for (auto& q : g_s.queue) q.in_use = false;
    for (auto& o : g_s.observers) o.in_use = false;

    if (notify && was_up && g_s.on_disconnected) {
        g_s.on_disconnected(reason, g_s.user_ctx);
    }
}

void on_udp_recv(KernelSocket, const uint8_t* data, uint32_t len, void*) noexcept
{
    handle_datagram(data, len);
}

void on_udp_close(KernelSocket, int reason, void*) noexcept
{
    g_s.sock = KERNEL_INVALID_SOCKET;
    teardown_transport(true, reason);
}

void on_dtls_connected(KernelTlsSession*, void*) noexcept
{
    g_s.connecting = false;
    g_s.connected  = true;
    if (g_k && g_k->log && g_k->log->log) {
        g_k->log->log(KERNEL_LOG_INFO, "coap", "DTLS handshake ok");
    }
    if (g_s.on_connected) g_s.on_connected(g_s.user_ctx);
    pump_queue();
}

void on_dtls_recv(KernelTlsSession*, const uint8_t* plain, uint32_t len, void*) noexcept
{
    handle_datagram(plain, len);
}

void on_dtls_close(KernelTlsSession*, int reason, void*) noexcept
{
    g_s.tls = nullptr;
    teardown_transport(true, reason);
}

//--- Exported CoapApiV1 implementation ---

int api_connect(const CoapConnectConfig* cfg) noexcept
{
    if (!g_k || !g_k->net || !cfg || !cfg->host || cfg->host[0] == '\0' || cfg->port == 0) {
        return 0;
    }
    teardown_transport(false, 0);

    g_s.on_connected    = cfg->on_connected;
    g_s.on_disconnected = cfg->on_disconnected;
    g_s.user_ctx        = cfg->ctx;
    g_s.use_dtls        = cfg->use_dtls != 0;

    KernelNetCallbacks ncb{};
    ncb.on_recv  = on_udp_recv;
    ncb.on_close = on_udp_close;
    g_s.sock = g_k->net->connect(KERNEL_PROTO_UDP, cfg->host, cfg->port, &ncb, nullptr);
    if (g_s.sock == KERNEL_INVALID_SOCKET) return 0;

    if (g_s.use_dtls) {
        if (!g_k->crypto || !g_k->crypto->tls_wrap) {
            teardown_transport(false, 0);
            return 0;
        }
        KernelTlsConfig tcfg{};
        tcfg.is_dtls      = 1;
        tcfg.psk_identity = cfg->psk_identity;
        tcfg.psk_key      = cfg->psk_key;
        tcfg.psk_key_len  = cfg->psk_key_len;
        tcfg.sni          = cfg->host;

        KernelTlsCallbacks tcb{};
        tcb.on_connected = on_dtls_connected;
        tcb.on_recv      = on_dtls_recv;
        tcb.on_close     = on_dtls_close;

        g_s.connecting = true;
        g_s.tls = g_k->crypto->tls_wrap(g_s.sock, &tcfg, &tcb, nullptr);
        if (!g_s.tls) {
            teardown_transport(false, 0);
            return 0;
        }
        return 1;
    }

    g_s.connected = true;
    if (g_s.on_connected) g_s.on_connected(g_s.user_ctx);
    return 1;
}

void api_disconnect() noexcept
{
    teardown_transport(false, 0);
}

int api_connected() noexcept
{
    return g_s.connected ? 1 : 0;
}

int enqueue_common(bool is_obs, CoapApiMethod method, int confirmable,
                   const char* uri_path, const char* uri_query,
                   uint16_t content_format,
                   const uint8_t* payload, uint32_t len,
                   CoapResponseFn on_resp, CoapObserveFn on_obs, void* ctx) noexcept
{
    if (!g_s.connected || !uri_path || g_s.q_count >= kQueueCap || len > kMaxPayload) {
        return 0;
    }
    PendingReq& r = g_s.queue[g_s.q_tail];
    r.in_use         = true;
    r.confirmable    = confirmable != 0;
    r.is_observe     = is_obs;
    r.method         = method;
    r.content_format = content_format;
    copy_str(r.path, sizeof r.path, uri_path);
    copy_str(r.query, sizeof r.query, uri_query);
    r.payload_len    = static_cast<uint16_t>(len);
    if (len > 0 && payload) std::memcpy(r.payload, payload, len);
    r.on_resp        = on_resp;
    r.on_obs         = on_obs;
    r.ctx            = ctx;

    g_s.q_tail = static_cast<uint8_t>((g_s.q_tail + 1u) % kQueueCap);
    ++g_s.q_count;
    pump_queue();
    return 1;
}

int api_request(CoapApiMethod method, int confirmable,
                const char* uri_path, const char* uri_query,
                uint16_t content_format,
                const uint8_t* payload, uint32_t len,
                CoapResponseFn on_resp, void* ctx) noexcept
{
    return enqueue_common(false, method, confirmable, uri_path, uri_query,
                          content_format, payload, len, on_resp, nullptr, ctx);
}

int api_observe(const char* uri_path, const char* uri_query,
                CoapObserveFn on_notify, void* ctx) noexcept
{
    // Verify free observer slot exists.
    bool has_slot = false;
    for (const auto& o : g_s.observers) {
        if (!o.in_use) { has_slot = true; break; }
    }
    if (!has_slot) return 0;
    return enqueue_common(true, COAP_M_GET, 1, uri_path, uri_query,
                          COAP_FMT_NONE, nullptr, 0, nullptr, on_notify, ctx);
}

void api_clear_observers() noexcept
{
    for (auto& o : g_s.observers) o.in_use = false;
}

const CoapApiV1 g_coap_v1 = {
    1u,
    api_connect,
    api_disconnect,
    api_connected,
    api_request,
    api_observe,
    api_clear_observers,
};

//--- AppletModule lifecycle ---

int coap_init(const KernelApi* kernel) noexcept
{
    g_k = kernel;
    g_s = CoapState{};
    return 0;
}

void coap_deinit() noexcept
{
    teardown_transport(false, 0);
    g_k = nullptr;
}

const void* coap_get_function(const char* name) noexcept
{
    if (name && std::strcmp(name, COAP_API_V1_NAME) == 0) {
        return &g_coap_v1;
    }
    return nullptr;
}

} // namespace

#ifdef APPLET_HOST_BUILD
extern "C" const AppletModule* coap_applet_module(void)
{
    static const AppletModule mod = {
        KERNEL_ABI, "coap", 1u, nullptr, 0u,
        coap_init, coap_deinit, coap_get_function,
    };
    return &mod;
}
#else
extern "C" __attribute__((section(".applet_entry"), used))
const AppletModule applet_module = {
    KERNEL_ABI,
    "coap",
    1u,
    nullptr,
    0u,
    coap_init,
    coap_deinit,
    coap_get_function,
};
#endif
