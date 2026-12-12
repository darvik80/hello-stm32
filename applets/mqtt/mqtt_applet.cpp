/**
 * @file mqtt_applet.cpp
 * @brief ABI 4 MQTT 5.0 protocol library applet exporting "mqtt.v1".
 *
 * Pure event-driven MQTT 5.0 client running over KernelNetApi (TCP), optional
 * KernelCryptoApi (TLS 1.2), and KernelLoopApi (keep-alive PINGREQ timer).
 * Zero IoT or application-specific logic.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "kernel/kernel_api.h"
#include "mqtt/mqtt_api.h"
#include "mqtt/mqtt_codec.h"
#include "mqtt/mqtt_frame.h"
#include "mqtt/mqtt_types.h"

namespace {

constexpr size_t   kRxBufCap       = 1024;
constexpr size_t   kTxBufCap       = 384;
constexpr uint16_t kDefaultKeepS   = 60;

// Must match the Topic Alias Maximum sent in CONNECT (mqtt_codec.cpp: kMqttInAliasSlots).
constexpr uint8_t  kInAliasSlots    = 8;
constexpr size_t   kInAliasTopicCap = 64;

struct InAlias {
    char    topic[kInAliasTopicCap];
    uint8_t len;
};

const KernelApi* g_k = nullptr;

struct MqttState {
    KernelSocket      sock         = KERNEL_INVALID_SOCKET;
    KernelTlsSession* tls          = nullptr;
    bool              tcp_up       = false;
    bool              connected    = false;   // CONNACK received
    bool              use_tls      = false;
    bool              ping_pending = false;

    uint16_t          keep_alive_s = kDefaultKeepS;
    uint16_t          next_pid     = 1;
    KernelTimerId     ka_timer     = 0;

    char              client_id[64]{};
    char              username[64]{};
    char              password[112]{};

    void (*on_connected)(void* ctx)                                               = nullptr;
    void (*on_disconnected)(int reason, void* ctx)                                = nullptr;
    void (*on_message)(const char* topic, const uint8_t* payload, uint32_t len, void* ctx) = nullptr;
    void*             user_ctx = nullptr;

    uint8_t           rx_buf[kRxBufCap]{};
    uint8_t           tx_buf[kTxBufCap]{};

    // Server -> client topic aliases (MQTT 5). The server may define an alias on one
    // PUBLISH and later send the alias alone; the table is cleared on every CONNECT.
    InAlias           in_alias[kInAliasSlots];
};

MqttState       g_s{};
MqttFrameReader g_reader{};

void copy_str(char* dst, size_t cap, const char* src) noexcept
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; ++i; }
    dst[i] = '\0';
}

uint16_t next_packet_id() noexcept
{
    const uint16_t pid = g_s.next_pid++;
    if (g_s.next_pid == 0) g_s.next_pid = 1;
    return pid;
}

void cancel_ka_timer() noexcept
{
    if (g_s.ka_timer > 0 && g_k && g_k->loop && g_k->loop->timer_cancel) {
        g_k->loop->timer_cancel(g_s.ka_timer);
    }
    g_s.ka_timer = 0;
}

bool send_raw(const uint8_t* data, uint32_t len) noexcept
{
    if (!g_s.tcp_up || !g_k || len == 0) return false;
    if (g_s.use_tls) {
        if (!g_s.tls || !g_k->crypto || !g_k->crypto->tls_send) return false;
        return g_k->crypto->tls_send(g_s.tls, data, len) == static_cast<int32_t>(len);
    }
    if (g_s.sock == KERNEL_INVALID_SOCKET || !g_k->net || !g_k->net->send) return false;
    return g_k->net->send(g_s.sock, data, len) == static_cast<int32_t>(len);
}

void teardown(bool notify, int reason) noexcept
{
    cancel_ka_timer();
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
    const bool was_up = g_s.tcp_up || g_s.connected;
    g_s.tcp_up       = false;
    g_s.connected    = false;
    g_s.ping_pending = false;
    g_reader.reset();

    if (notify && was_up && g_s.on_disconnected) {
        g_s.on_disconnected(reason, g_s.user_ctx);
    }
}

void on_keepalive_tick(void*) noexcept
{
    if (!g_s.connected) return;
    if (g_s.ping_pending) {
        teardown(true, -2);
        return;
    }
    const size_t n = MqttCodec::pingreq(g_s.tx_buf, sizeof g_s.tx_buf);
    if (n > 0 && send_raw(g_s.tx_buf, static_cast<uint32_t>(n))) {
        g_s.ping_pending = true;
    } else {
        teardown(true, -3);
    }
}

void start_ka_timer() noexcept
{
    cancel_ka_timer();
    if (g_s.keep_alive_s == 0 || !g_k || !g_k->loop || !g_k->loop->timer_add) return;
    const uint32_t period_ms = static_cast<uint32_t>(g_s.keep_alive_s) * 500u;
    g_s.ka_timer = g_k->loop->timer_add(period_ms, 1, on_keepalive_tick, nullptr);
}

bool send_connect_packet() noexcept
{
    std::memset(g_s.in_alias, 0, sizeof g_s.in_alias);
    Mqtt5Connect c{};
    c.client_id      = etl::string_view(g_s.client_id);
    c.username       = etl::string_view(g_s.username);
    c.password       = etl::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(g_s.password), std::strlen(g_s.password));
    c.keep_alive_s   = g_s.keep_alive_s;
    c.clean_start    = true;
    const size_t n = MqttCodec::connect(g_s.tx_buf, sizeof g_s.tx_buf, c);
    return n > 0 && send_raw(g_s.tx_buf, static_cast<uint32_t>(n));
}

void handle_packet() noexcept
{
    const MqttPacketType type = g_reader.type();
    const uint8_t flags = g_reader.flags();
    const etl::span<const uint8_t> body = g_reader.body();

    switch (type) {
    case MqttPacketType::ConnAck: {
        MqttConnAck ack{};
        if (MqttCodec::connack(body, ack) != Mqtt5Reason::Success ||
            ack.reason != Mqtt5Reason::Success) {
            teardown(true, static_cast<int>(ack.reason));
            return;
        }
        if (ack.props.has(0x13u) && ack.props.server_keep_alive > 0) {
            g_s.keep_alive_s = ack.props.server_keep_alive;
        }
        g_s.connected = true;
        start_ka_timer();
        if (g_s.on_connected) g_s.on_connected(g_s.user_ctx);
        break;
    }

    case MqttPacketType::Publish: {
        MqttIncomingPublish inc{};
        if (MqttCodec::publish(flags, body, inc) != Mqtt5Reason::Success) {
            teardown(true, -4);
            return;
        }
        // Resolve the topic first. A non-empty topic with an alias defines it; an empty
        // topic means "use the alias" (the server dropped the string on a repeat use).
        char   topic[96];
        size_t tlen = 0;
        if (inc.topic_alias != 0) {
            if (inc.topic_alias > kInAliasSlots) { teardown(true, -5); return; }
            InAlias& slot = g_s.in_alias[inc.topic_alias - 1];
            if (!inc.msg.topic.empty()) {
                if (inc.msg.topic.size() > kInAliasTopicCap) { teardown(true, -5); return; }
                std::memcpy(slot.topic, inc.msg.topic.data(), inc.msg.topic.size());
                slot.len = static_cast<uint8_t>(inc.msg.topic.size());
            } else if (slot.len == 0) {
                teardown(true, -5);           // alias used before it was defined
                return;
            }
            tlen = slot.len;
            std::memcpy(topic, slot.topic, tlen);
        } else if (!inc.msg.topic.empty()) {
            tlen = inc.msg.topic.size() < sizeof(topic) - 1
                       ? inc.msg.topic.size() : sizeof(topic) - 1;
            std::memcpy(topic, inc.msg.topic.data(), tlen);
        } else {
            teardown(true, -4);               // empty topic without an alias
            return;
        }
        topic[tlen] = '\0';

        if (inc.msg.qos == Mqtt5Qos::AtLeastOnce) {
            const size_t n = MqttCodec::puback(g_s.tx_buf, sizeof g_s.tx_buf, inc.packet_id);
            if (n > 0) send_raw(g_s.tx_buf, static_cast<uint32_t>(n));
        }
        if (g_s.on_message) {
            g_s.on_message(topic, inc.msg.payload.data(),
                           static_cast<uint32_t>(inc.msg.payload.size()), g_s.user_ctx);
        }
        break;
    }

    case MqttPacketType::PingResp:
        g_s.ping_pending = false;
        break;

    case MqttPacketType::PubAck:
    case MqttPacketType::SubAck:
    case MqttPacketType::UnsubAck:
        break;

    case MqttPacketType::Disconnect: {
        Mqtt5Reason r = Mqtt5Reason::Success;
        MqttCodec::disconnect(body, r);
        teardown(true, static_cast<int>(r));
        break;
    }

    default:
        break;
    }
}

void feed_bytes(const uint8_t* data, uint32_t len) noexcept
{
    uint32_t off = 0;
    while (off < len && g_s.tcp_up) {
        const size_t need = g_reader.need();
        const size_t take = (len - off < need) ? (len - off) : need;
        std::memcpy(g_reader.dst(), data + off, take);
        off += static_cast<uint32_t>(take);

        Mqtt5Reason err = Mqtt5Reason::Success;
        const MqttFrameReader::Event ev = g_reader.advance(take, err);
        if (ev == MqttFrameReader::Event::Packet) {
            handle_packet();
            g_reader.reset();
        } else if (ev == MqttFrameReader::Event::Error) {
            teardown(true, static_cast<int>(err));
            return;
        }
    }
}

void on_tcp_recv(KernelSocket, const uint8_t* data, uint32_t len, void*) noexcept
{
    feed_bytes(data, len);
}

void on_tcp_close(KernelSocket, int reason, void*) noexcept
{
    g_s.sock = KERNEL_INVALID_SOCKET;
    teardown(true, reason);
}

void on_tls_connected(KernelTlsSession*, void*) noexcept
{
    g_s.tcp_up = true;
    if (!send_connect_packet()) {
        teardown(true, -5);
    }
}

void on_tls_recv(KernelTlsSession*, const uint8_t* plain, uint32_t len, void*) noexcept
{
    feed_bytes(plain, len);
}

void on_tls_close(KernelTlsSession*, int reason, void*) noexcept
{
    g_s.tls = nullptr;
    teardown(true, reason);
}

//--- Exported MqttApiV1 implementation ---

int api_connect(const MqttConnectConfig* cfg) noexcept
{
    if (!g_k || !g_k->net || !cfg || !cfg->host || cfg->host[0] == '\0' || cfg->port == 0) {
        return 0;
    }
    teardown(false, 0);

    g_s.on_connected    = cfg->on_connected;
    g_s.on_disconnected = cfg->on_disconnected;
    g_s.on_message      = cfg->on_message;
    g_s.user_ctx        = cfg->ctx;
    g_s.use_tls         = cfg->use_tls != 0;
    g_s.keep_alive_s    = cfg->keep_alive_s ? cfg->keep_alive_s : kDefaultKeepS;
    copy_str(g_s.client_id, sizeof g_s.client_id, cfg->client_id);
    copy_str(g_s.username, sizeof g_s.username, cfg->username);
    copy_str(g_s.password, sizeof g_s.password, cfg->password);

    KernelNetCallbacks ncb{};
    ncb.on_recv  = on_tcp_recv;
    ncb.on_close = on_tcp_close;
    g_s.sock = g_k->net->connect(KERNEL_PROTO_TCP, cfg->host, cfg->port, &ncb, nullptr);
    if (g_s.sock == KERNEL_INVALID_SOCKET) return 0;

    if (g_s.use_tls) {
        if (!g_k->crypto || !g_k->crypto->tls_wrap) {
            teardown(false, 0);
            return 0;
        }
        KernelTlsConfig tcfg{};
        tcfg.is_dtls      = 0;
        tcfg.psk_identity = cfg->psk_identity;
        tcfg.psk_key      = cfg->psk_key;
        tcfg.psk_key_len  = cfg->psk_key_len;
        tcfg.server_name  = cfg->host;

        KernelTlsCallbacks tcb{};
        tcb.on_connected = on_tls_connected;
        tcb.on_recv      = on_tls_recv;
        tcb.on_close     = on_tls_close;

        g_s.tls = g_k->crypto->tls_wrap(g_s.sock, &tcfg, &tcb, nullptr);
        if (!g_s.tls) {
            teardown(false, 0);
            return 0;
        }
        return 1;
    }

    g_s.tcp_up = true;
    if (!send_connect_packet()) {
        teardown(false, 0);
        return 0;
    }
    return 1;
}

void api_disconnect() noexcept
{
    if (g_s.connected) {
        const size_t n = MqttCodec::disconnect(g_s.tx_buf, sizeof g_s.tx_buf, Mqtt5Reason::Success);
        if (n > 0) send_raw(g_s.tx_buf, static_cast<uint32_t>(n));
    }
    teardown(false, 0);
}

int api_connected() noexcept
{
    return g_s.connected ? 1 : 0;
}

int api_publish(const char* topic, const uint8_t* payload, uint32_t len,
                uint8_t qos, int retain) noexcept
{
    if (!g_s.connected || !topic || topic[0] == '\0') return 0;
    MqttPublishHead h{};
    h.topic           = etl::string_view(topic);
    h.send_topic      = true;
    h.qos             = (qos == 0) ? Mqtt5Qos::AtMostOnce : Mqtt5Qos::AtLeastOnce;
    h.retain          = retain != 0;
    h.packet_id       = (qos == 0) ? 0u : next_packet_id();
    h.payload_is_utf8 = true;

    const size_t hlen = MqttCodec::publish_head(g_s.tx_buf, sizeof g_s.tx_buf, h, len);
    if (hlen == 0) return 0;
    if (!send_raw(g_s.tx_buf, static_cast<uint32_t>(hlen))) return 0;
    if (len > 0 && payload && !send_raw(payload, len)) return 0;
    return 1;
}

int api_subscribe(const char* topic_filter, uint8_t qos) noexcept
{
    if (!g_s.connected || !topic_filter || topic_filter[0] == '\0') return 0;
    Mqtt5Subscription sub{};
    sub.topic_filter = etl::string_view(topic_filter);
    sub.max_qos      = (qos == 0) ? Mqtt5Qos::AtMostOnce : Mqtt5Qos::AtLeastOnce;
    const Mqtt5Subscription arr[1] = {sub};
    const size_t n = MqttCodec::subscribe(g_s.tx_buf, sizeof g_s.tx_buf, next_packet_id(), arr);
    return (n > 0 && send_raw(g_s.tx_buf, static_cast<uint32_t>(n))) ? 1 : 0;
}

const MqttApiV1 g_mqtt_v1 = {
    1u,
    api_connect,
    api_disconnect,
    api_connected,
    api_publish,
    api_subscribe,
};

//--- AppletModule lifecycle ---

int mqtt_init(const KernelApi* kernel) noexcept
{
    g_k      = kernel;
    g_s      = MqttState{};
    g_reader = MqttFrameReader(g_s.rx_buf, sizeof g_s.rx_buf);
    return 0;
}

void mqtt_deinit() noexcept
{
    api_disconnect();
    g_k = nullptr;
}

void* mqtt_get_function(const char* name) noexcept
{
    if (name && std::strcmp(name, MQTT_API_V1_NAME) == 0) {
        return const_cast<MqttApiV1*>(&g_mqtt_v1);
    }
    return nullptr;
}

} // namespace

#ifndef APPLET_MODULE_SYMBOL
#define APPLET_MODULE_SYMBOL applet_info
#endif

extern const AppletModule APPLET_MODULE_SYMBOL;
__attribute__((used, section(".applet_info")))
const AppletModule APPLET_MODULE_SYMBOL = {
    KERNEL_ABI,
    "mqtt",
    KERNEL_VERSION(1, 0, 0),
    nullptr,
    0u,
    mqtt_init,
    mqtt_deinit,
    mqtt_get_function,
};
