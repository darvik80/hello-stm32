#ifndef MQTT_MQTT_CLIENT_H
#define MQTT_MQTT_CLIENT_H

#include <cstddef>
#include <cstdint>

#include "byte_stream.h"
#include "mqtt/mqtt_codec.h"
#include "mqtt/mqtt_frame.h"
#include "mqtt/mqtt_types.h"

/**
 * @brief MQTT 5.0 client over a ByteStream, shaped after the HiveMQ MQTT client.
 *
 * The public surface follows HiveMQ's blocking Mqtt5Client: connect, publish,
 * subscribe, unsubscribe, disconnect, and a single publish callback for everything
 * the server sends (HiveMQ's publishes(...)). The difference is the execution
 * model: there is no background thread. The owner process drives the client by
 * calling poll() - that call reads the link, answers keep-alive, and runs the
 * publish callback. publish(), subscribe() and unsubscribe() also pump the link
 * while they wait for their acknowledgement, so inbound traffic is never starved.
 *
 * Session state is one connection's worth and lives in this object: packet
 * identifiers, the one outstanding acknowledged request, keep-alive timing and
 * the topic aliases. Nothing is allocated; the buffers below are the whole budget
 * (about 1.6 KB, see mqtt_types.h for the individual limits).
 *
 * Restrictions this client sets for itself:
 *   - QoS 0 and QoS 1 only; QoS 2 in either direction closes the connection.
 *   - One unacknowledged QoS 1 PUBLISH at a time (the Receive Maximum toward the
 *     server is 1 in practice; the server may send up to kMqttReceiveMaximum).
 *   - No enhanced authentication, no session resumption, no subscription identifiers.
 *
 * Not thread-safe. Call every method from the process that owns the link.
 */
class MqttClient {
public:
    /**
     * @param stream   Link the packets travel over.
     * @param now_ms   Millisecond clock; wraps are handled.
     */
    MqttClient(ByteStream& stream, uint32_t (*now_ms)()) noexcept;

    /** @brief Handler for every PUBLISH from the server. Replaces any previous one. */
    void set_publish_callback(Mqtt5PublishCallback cb) noexcept { on_publish_ = cb; }

    /**
     * @brief Function run between link reads while connect/publish/subscribe wait
     *        for an acknowledgement (every kMqttIdleSliceMs at most).
     *
     * The owner uses it to keep other work on the same link responsive, e.g. the
     * HTTP server sharing the ESP-AT UART. It runs with no read in progress, so it
     * may use the link itself; it must not call MqttClient methods.
     */
    void set_idle_callback(void (*cb)()) noexcept { on_idle_ = cb; }

    /**
     * @brief Open the link and perform the CONNECT / CONNACK exchange.
     *
     * Any existing connection is closed first. A reason code of 0x80 or more in the
     * CONNACK is returned as status Rejected; the link is closed in that case.
     */
    Mqtt5ConnAck connect(etl::string_view host, uint16_t port, const Mqtt5Connect& c,
                         uint32_t timeout_ms = kMqttAckTimeoutMs);

    /**
     * @brief Publish one message.
     *
     * QoS 0 returns once the bytes are written. QoS 1 waits for the PUBACK; on
     * timeout the same packet is sent once more with DUP set, and if that also
     * times out the connection is closed.
     */
    Mqtt5PublishResult publish(const Mqtt5Publish& msg);

    /** @brief Subscribe to one to kMqttSubscribeMax filters; one reason code per filter. */
    Mqtt5SubAck subscribe(const Mqtt5Subscribe& s);

    /** @brief Unsubscribe from one to kMqttSubscribeMax filters. */
    Mqtt5SubAck unsubscribe(const Mqtt5Unsubscribe& s);

    /**
     * @brief Read and dispatch what arrives within @p timeout_ms, and keep the
     *        connection alive. Returns Ok when nothing failed, including when
     *        nothing arrived; ConnectionLost or ProtocolError when the session ended.
     */
    MqttStatus poll(uint32_t timeout_ms);

    /** @brief Send DISCONNECT with @p reason and close the link. */
    MqttStatus disconnect(Mqtt5Reason reason = Mqtt5Reason::Success);

    /** @brief true between a successful CONNACK and the next close. */
    bool connected() const noexcept { return connected_; }

private:
    /// Which acknowledgement the single outstanding request is waiting for.
    enum class Await : uint8_t { None, ConnAck, PubAck, SubAck, UnsubAck };

    struct Pending {
        Await       kind            = Await::None;
        uint16_t    id              = 0;
        bool        done            = false;
        Mqtt5Reason reason          = Mqtt5Reason::Success;   ///< CONNACK or PUBACK reason.
        bool        session_present = false;
        uint8_t     expected        = 0;                      ///< Filters sent (SUBACK/UNSUBACK).
        uint8_t     count           = 0;                      ///< Codes received.
        Mqtt5Reason codes[kMqttSubscribeMax] = {};
    };

    /// Topic alias slot. len == 0 means the slot is unused.
    struct Alias {
        uint8_t len = 0;
        char    topic[kMqttTopicMax];
    };

    uint32_t now() const noexcept { return now_ms_(); }

    /// Write one packet (head then optional tail) and stamp the transmit time. Closes on failure.
    bool send(const uint8_t* head, size_t head_len, const uint8_t* tail, size_t tail_len);

    /// Close the link and forget the outstanding request. Idempotent.
    void close() noexcept;

    /// Forget everything tied to a connection before a new one starts.
    void reset_session() noexcept;

    /// Best-effort DISCONNECT carrying @p reason, then close. Returns ProtocolError.
    MqttStatus fail(Mqtt5Reason reason);

    /// Read at most once from the link, run keep-alive, dispatch one whole packet if complete.
    MqttStatus pump(uint32_t timeout_ms);

    /// Wait until the outstanding request is acknowledged, the link fails or the time is up.
    MqttStatus await(uint32_t timeout_ms);

    MqttStatus dispatch();
    MqttStatus on_publish(uint8_t flags, etl::span<const uint8_t> body);
    MqttStatus on_puback(etl::span<const uint8_t> body);
    MqttStatus on_suback(etl::span<const uint8_t> body, Await kind);
    MqttStatus on_connack(etl::span<const uint8_t> body);

    /// Shared body of subscribe() and unsubscribe().
    Mqtt5SubAck request_list(Await kind, etl::span<const Mqtt5Subscription> subs);

    uint16_t next_packet_id() noexcept;
    uint8_t  find_out_alias(etl::string_view topic) const noexcept;

    ByteStream&           stream_;
    uint32_t           (*now_ms_)();
    Mqtt5PublishCallback  on_publish_;
    void                (*on_idle_)() = nullptr;

    bool     open_               = false;   ///< Stream is open (CONNACK may still be pending).
    bool     connected_          = false;   ///< CONNACK accepted.
    bool     in_callback_        = false;   ///< Inside the publish handler: re-entry is refused.

    // Negotiated with the server at CONNACK.
    uint32_t keep_alive_ms_      = 0;       ///< 0 = keep-alive disabled.
    uint16_t requested_keep_alive_s_ = 0;
    uint32_t server_max_packet_  = 0xFFFFFFFFu;
    uint8_t  server_max_qos_     = 2;
    uint16_t server_alias_max_   = 0;

    // Keep-alive timing.
    uint32_t last_tx_ms_         = 0;
    bool     ping_outstanding_   = false;
    uint32_t ping_sent_ms_       = 0;

    uint16_t next_id_            = 0;
    Pending  pending_;

    // Storage. rx_ holds one whole inbound packet; tx_ the head of one outbound packet
    // (a PUBLISH payload is written from the caller's memory, not copied here); ack_
    // the small replies (PUBACK, PINGREQ, DISCONNECT) so they never clobber tx_.
    uint8_t      rx_[kMqttRxPacketMax];
    MqttFrameReader frames_;
    uint8_t      tx_[kMqttTxScratch];
    uint8_t      ack_[8];

    Alias        in_alias_[kMqttInAliasSlots];    ///< Server -> client aliases.
    Alias        out_alias_[kMqttOutAliasSlots];  ///< Client -> server aliases.
    uint8_t      out_alias_count_ = 0;
};

#endif // MQTT_MQTT_CLIENT_H
