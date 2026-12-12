#ifndef MQTT_MQTT_CODEC_H
#define MQTT_MQTT_CODEC_H

#include <cstddef>
#include <cstdint>

#include "etl/span.h"
#include "etl/string_view.h"
#include "mqtt/mqtt_types.h"

/**
 * @brief Bounded cursor for writing MQTT wire data into a caller buffer.
 *
 * Sticky failure: once a write does not fit, ok() stays false and later writes are
 * ignored, so an encoder can run straight through and check once at the end.
 */
class MqttWriter {
public:
    MqttWriter(uint8_t* buf, size_t cap) noexcept : buf_(buf), cap_(cap) {}

    void u8(uint8_t v) noexcept;
    void u16(uint16_t v) noexcept;
    void u32(uint32_t v) noexcept;
    /** @brief Variable Byte Integer, minimal form (MQTT 5.0 section 1.5.5). */
    void vbi(uint32_t v) noexcept;
    void bytes(const uint8_t* p, size_t n) noexcept;
    /** @brief Two-byte length followed by UTF-8 text. Validation is the caller's job. */
    void str(etl::string_view s) noexcept;
    /** @brief Two-byte length followed by binary data. */
    void bin(etl::span<const uint8_t> d) noexcept;

    size_t size() const noexcept { return n_; }
    bool   ok()   const noexcept { return ok_; }

private:
    bool reserve(size_t n) noexcept;

    uint8_t* buf_;
    size_t   cap_;
    size_t   n_  = 0;
    bool     ok_ = true;
};

/**
 * @brief Bounded cursor for reading MQTT wire data. Every read reports failure
 * instead of running past the end, so a truncated packet cannot read stray memory.
 */
class MqttReader {
public:
    MqttReader(const uint8_t* p, size_t n) noexcept : p_(p), n_(n) {}

    bool u8(uint8_t& v) noexcept;
    bool u16(uint16_t& v) noexcept;
    bool u32(uint32_t& v) noexcept;
    /** @brief Variable Byte Integer; rejects a non-minimal encoding. */
    bool vbi(uint32_t& v) noexcept;
    /** @brief Two-byte length followed by a view of the text. */
    bool str(etl::string_view& v) noexcept;
    /** @brief Two-byte length followed by a view of the bytes. */
    bool bin(etl::span<const uint8_t>& v) noexcept;
    /** @brief The next @p n bytes as a view. */
    bool take(size_t n, etl::span<const uint8_t>& v) noexcept;
    bool skip(size_t n) noexcept;

    size_t          remaining() const noexcept { return n_ - pos_; }
    const uint8_t*  cursor()    const noexcept { return p_ + pos_; }

private:
    const uint8_t* p_;
    size_t         n_;
    size_t         pos_ = 0;
};

/**
 * @brief Decoded property set of a packet (MQTT 5.0 section 2.2.2).
 *
 * Only the properties this client acts on are kept; every other known property is
 * parsed for its length and dropped. The seen-mask lets the decoder reject a
 * property that must not repeat.
 */
struct MqttProperties {
    uint64_t seen                 = 0;        ///< Bit n set when property id n appeared.
    uint32_t session_expiry_s     = 0;
    uint16_t receive_maximum      = 65535;    ///< Spec default when absent.
    uint32_t maximum_packet_size  = 0;        ///< 0 = not sent: no limit besides the protocol.
    uint16_t topic_alias_maximum  = 0;
    uint16_t topic_alias          = 0;
    uint16_t server_keep_alive    = 0;
    uint8_t  maximum_qos          = 2;        ///< Spec default when absent.
    uint8_t  retain_available     = 1;        ///< Spec default when absent.
    uint8_t  payload_format       = 0;

    bool has(uint8_t id) const noexcept { return (seen >> id) & 1u; }
};

/// Fields of a CONNACK.
struct MqttConnAck {
    bool         session_present = false;
    Mqtt5Reason  reason          = Mqtt5Reason::Success;
    MqttProperties props;
};

/// Fields of a received PUBLISH. The topic and payload point into the packet body.
struct MqttIncomingPublish {
    Mqtt5Publish msg;              ///< topic is empty when the server used an alias.
    uint16_t     packet_id   = 0;  ///< Meaningful when msg.qos != AtMostOnce.
    uint16_t     topic_alias = 0;  ///< 0 = none.
    bool         dup         = false;
};

/// Fields of an outgoing PUBLISH head. The payload follows the head on the wire.
struct MqttPublishHead {
    etl::string_view topic;        ///< Sent only when send_topic is true.
    bool             send_topic = true;
    uint16_t         topic_alias = 0;   ///< 0 = no alias.
    Mqtt5Qos         qos         = Mqtt5Qos::AtMostOnce;
    bool             retain      = false;
    bool             dup         = false;
    uint16_t         packet_id   = 0;
    bool             payload_is_utf8 = false;
};

/**
 * @brief MQTT 5.0 packet encoder and decoder - pure functions over byte buffers.
 *
 * No OS, no UART, no heap: the same code runs on the board and in the host tests.
 * Encoders write a whole packet into a caller buffer and return its length, or 0
 * when it does not fit or breaks the spec. Decoders take a packet body (the bytes
 * after the fixed header and Remaining Length) and return the reason to send back
 * on failure, or Mqtt5Reason::Success.
 */
class MqttCodec {
public:
    //--------------------------------------------------------------------------
    // Strings and integers
    //--------------------------------------------------------------------------

    /** @brief Bytes a Variable Byte Integer of @p value occupies (1..4). */
    static size_t vbi_size(uint32_t value) noexcept;

    /** @brief Well-formed UTF-8 that contains no U+0000 (MQTT 5.0 section 1.5.4). */
    static bool utf8_valid(etl::string_view s) noexcept;

    /** @brief Non-empty UTF-8 topic name without wildcards (section 4.7.1). */
    static bool topic_name_valid(etl::string_view s) noexcept;

    /** @brief Topic filter: '+' fills a whole level, '#' is last and fills its level (section 4.7.1). */
    static bool topic_filter_valid(etl::string_view s) noexcept;

    //--------------------------------------------------------------------------
    // Encoders. Each returns the packet length in @p buf, or 0 on failure.
    //--------------------------------------------------------------------------

    /** @brief CONNECT with the client limits this client advertises. */
    static size_t connect(uint8_t* buf, size_t cap, const Mqtt5Connect& c) noexcept;

    /**
     * @brief PUBLISH head: fixed header, topic, packet id, properties.
     *
     * @param payload_len  Length of the payload the caller writes right after the
     *                     returned head. It is folded into Remaining Length but not
     *                     copied, so the head alone is returned.
     * @return Head length in @p buf, or 0.
     */
    static size_t publish_head(uint8_t* buf, size_t cap, const MqttPublishHead& h,
                               size_t payload_len) noexcept;

    /** @brief SUBSCRIBE with one QoS option per filter. */
    static size_t subscribe(uint8_t* buf, size_t cap, uint16_t packet_id,
                            etl::span<const Mqtt5Subscription> subs) noexcept;

    /** @brief UNSUBSCRIBE with one filter per entry. */
    static size_t unsubscribe(uint8_t* buf, size_t cap, uint16_t packet_id,
                              etl::span<const Mqtt5Subscription> subs) noexcept;

    /** @brief PUBACK acknowledging a QoS 1 PUBLISH with Success. */
    static size_t puback(uint8_t* buf, size_t cap, uint16_t packet_id) noexcept;

    static size_t pingreq(uint8_t* buf, size_t cap) noexcept;

    /** @brief DISCONNECT. A Success reason is sent in the shortest form. */
    static size_t disconnect(uint8_t* buf, size_t cap, Mqtt5Reason reason) noexcept;

    //--------------------------------------------------------------------------
    // Decoders. Return Success, or the reason code to send on failure.
    //--------------------------------------------------------------------------

    /** @brief Decode the property block at the reader's position. Exposed for reuse and tests. */
    static Mqtt5Reason properties(MqttReader& r, MqttProperties& out) noexcept;

    static Mqtt5Reason connack(etl::span<const uint8_t> body, MqttConnAck& out) noexcept;

    /** @param flags  Low nibble of the fixed header (DUP, QoS, RETAIN). */
    static Mqtt5Reason publish(uint8_t flags, etl::span<const uint8_t> body,
                               MqttIncomingPublish& out) noexcept;

    /** @brief PUBACK: packet id, optional reason code. */
    static Mqtt5Reason puback(etl::span<const uint8_t> body, uint16_t& packet_id,
                              Mqtt5Reason& reason) noexcept;

    /**
     * @brief SUBACK or UNSUBACK: packet id, properties, one reason code per filter.
     * @param codes      Receives the reason codes, at most @p cap of them.
     * @param count      Number of codes stored.
     */
    static Mqtt5Reason suback(etl::span<const uint8_t> body, uint16_t& packet_id,
                              Mqtt5Reason* codes, uint8_t cap, uint8_t& count) noexcept;

    /** @brief DISCONNECT from the server: optional reason code and properties. */
    static Mqtt5Reason disconnect(etl::span<const uint8_t> body, Mqtt5Reason& reason) noexcept;

    /** @brief Frame a body: write the fixed header in front of it. Exposed for the frame reader's tests. */
    static size_t frame(uint8_t* buf, size_t cap, uint8_t first, size_t remaining,
                        size_t body_in_buf) noexcept;

    /// Where encoders start writing so the fixed header can be prepended afterwards.
    static constexpr size_t kHeaderReserve = 5;
};

#endif // MQTT_MQTT_CODEC_H
