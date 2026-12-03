#ifndef MQTT_MQTT_TYPES_H
#define MQTT_MQTT_TYPES_H

#include <cstddef>
#include <cstdint>

#include "etl/delegate.h"
#include "etl/span.h"
#include "etl/string_view.h"

/**
 * @brief MQTT 5.0 vocabulary shared by the codec, the frame reader and the client.
 *
 * Names mirror the HiveMQ MQTT client (Mqtt5Connect, Mqtt5Publish, Mqtt5ConnAck,
 * Mqtt5SubAck, ...), so a call site reads like its Java counterpart. The types are
 * plain values with defaults - no builders, no allocation. Limits that size the
 * static buffers sit here too, next to the spec numbers they come from.
 */

//------------------------------------------------------------------------------
// Limits. Each one is a buffer size or a value this client advertises to the server.
//------------------------------------------------------------------------------

/// Largest packet this client accepts (advertised as Maximum Packet Size and
/// used as the receive buffer). Fixed header included.
constexpr uint32_t kMqttRxPacketMax = 512;

/// Scratch for the packet head this client builds (fixed header, topic, id, properties).
/// A PUBLISH payload is never copied here; it is written straight from the caller.
constexpr size_t kMqttTxScratch = 256;

/// Longest topic name or topic filter the client stores or sends.
constexpr uint16_t kMqttTopicMax = 64;

/// Topic alias slots this client accepts from the server (advertised as Topic Alias Maximum).
constexpr uint8_t kMqttInAliasSlots = 8;

/// Topic alias slots this client fills towards the server (capped by the server's maximum).
constexpr uint8_t kMqttOutAliasSlots = 4;

/// Receive Maximum advertised in CONNECT: how many unacknowledged QoS 1 PUBLISHes
/// the server may have in flight towards this client.
constexpr uint16_t kMqttReceiveMaximum = 4;

/// Most filters one SUBSCRIBE or UNSUBSCRIBE carries; bounds the SUBACK code array.
constexpr uint8_t kMqttSubscribeMax = 4;

/// Default time to wait for CONNACK, SUBACK, UNSUBACK or PUBACK.
constexpr uint32_t kMqttAckTimeoutMs = 5000;
/// Longest single wait on the link while an acknowledgement is pending. Between
/// slices the idle callback runs, so other link users (the HTTP server) stay responsive.
constexpr uint32_t kMqttIdleSliceMs = 20;

/// Largest Remaining Length a variable byte integer can carry (MQTT 5.0 section 2.1.4).
constexpr uint32_t kMqttMaxRemainingLength = 268435455u;

//------------------------------------------------------------------------------
// Wire enumerations
//------------------------------------------------------------------------------

/// Control packet types (MQTT 5.0 section 2.1.2). The value is the high nibble of the fixed header.
enum class MqttPacketType : uint8_t {
    Connect     = 1,
    ConnAck     = 2,
    Publish     = 3,
    PubAck      = 4,
    PubRec      = 5,
    PubRel      = 6,
    PubComp     = 7,
    Subscribe   = 8,
    SubAck      = 9,
    Unsubscribe = 10,
    UnsubAck    = 11,
    PingReq     = 12,
    PingResp    = 13,
    Disconnect  = 14,
    Auth        = 15,
};

/// Quality of Service levels (MQTT 5.0 section 4.3).
enum class Mqtt5Qos : uint8_t {
    AtMostOnce  = 0,
    AtLeastOnce = 1,
    ExactlyOnce = 2,
};

/**
 * @brief Reason codes (MQTT 5.0 section 2.4).
 *
 * Only the values this client sends or inspects are named; a SUBACK may carry
 * any code, which is kept as the raw byte inside this enum.
 */
enum class Mqtt5Reason : uint8_t {
    Success                         = 0x00,  ///< Also: Normal disconnection, GRANTED QoS 0, PUBACK ok.
    GrantedQoS1                     = 0x01,
    GrantedQoS2                     = 0x02,
    NoMatchingSubscribers           = 0x10,
    UnspecifiedError                = 0x80,
    MalformedPacket                 = 0x81,
    ProtocolError                   = 0x82,
    ImplementationSpecificError     = 0x83,
    UnsupportedProtocolVersion      = 0x84,
    ClientIdentifierNotValid        = 0x85,
    BadUserNameOrPassword           = 0x86,
    NotAuthorized                   = 0x87,
    ServerUnavailable               = 0x88,
    ServerBusy                      = 0x89,
    Banned                          = 0x8A,
    ServerShuttingDown              = 0x8B,
    BadAuthenticationMethod         = 0x8C,
    KeepAliveTimeout                = 0x8D,
    SessionTakenOver                = 0x8E,
    TopicFilterInvalid              = 0x8F,
    TopicNameInvalid                = 0x90,
    PacketIdentifierInUse           = 0x91,
    PacketIdentifierNotFound        = 0x92,
    ReceiveMaximumExceeded          = 0x93,
    TopicAliasInvalid               = 0x94,
    PacketTooLarge                  = 0x95,
    MessageRateTooHigh              = 0x96,
    QuotaExceeded                   = 0x97,
    AdministrativeAction            = 0x98,
    PayloadFormatInvalid            = 0x99,
    RetainNotSupported              = 0x9A,
    QoSNotSupported                 = 0x9B,
    UseAnotherServer                = 0x9C,
    ServerMoved                     = 0x9D,
    SharedSubscriptionNotSupported  = 0x9E,
    ConnectionRateExceeded          = 0x9F,
    MaximumConnectTime              = 0xA0,
    SubscriptionIdentifiersNotSupported = 0xA1,
    WildcardSubscriptionsNotSupported   = 0xA2,
};

/// Property identifiers (MQTT 5.0 section 2.2.2.2). All are below 64, so a
/// property set can be tracked in one 64-bit mask.
namespace mqtt_prop {
constexpr uint8_t kPayloadFormatIndicator          = 0x01;
constexpr uint8_t kMessageExpiryInterval           = 0x02;
constexpr uint8_t kContentType                     = 0x03;
constexpr uint8_t kResponseTopic                   = 0x08;
constexpr uint8_t kCorrelationData                 = 0x09;
constexpr uint8_t kSubscriptionIdentifier          = 0x0B;
constexpr uint8_t kSessionExpiryInterval           = 0x11;
constexpr uint8_t kAssignedClientIdentifier        = 0x12;
constexpr uint8_t kServerKeepAlive                 = 0x13;
constexpr uint8_t kAuthenticationMethod            = 0x15;
constexpr uint8_t kAuthenticationData              = 0x16;
constexpr uint8_t kRequestProblemInformation       = 0x17;
constexpr uint8_t kWillDelayInterval               = 0x18;
constexpr uint8_t kRequestResponseInformation      = 0x19;
constexpr uint8_t kResponseInformation             = 0x1A;
constexpr uint8_t kServerReference                 = 0x1C;
constexpr uint8_t kReasonString                    = 0x1F;
constexpr uint8_t kReceiveMaximum                  = 0x21;
constexpr uint8_t kTopicAliasMaximum               = 0x22;
constexpr uint8_t kTopicAlias                      = 0x23;
constexpr uint8_t kMaximumQoS                      = 0x24;
constexpr uint8_t kRetainAvailable                 = 0x25;
constexpr uint8_t kUserProperty                    = 0x26;
constexpr uint8_t kMaximumPacketSize               = 0x27;
constexpr uint8_t kWildcardSubscriptionAvailable   = 0x28;
constexpr uint8_t kSubscriptionIdentifierAvailable = 0x29;
constexpr uint8_t kSharedSubscriptionAvailable     = 0x2A;
} // namespace mqtt_prop

//------------------------------------------------------------------------------
// Client-side values (HiveMQ names)
//------------------------------------------------------------------------------

/// Outcome of a client call. Transport and protocol failures live here; a reason
/// code the server returned is carried next to it in the result structs.
enum class MqttStatus : uint8_t {
    Ok,               ///< Done; any server reason is in the result.
    NotConnected,     ///< No open session.
    Busy,             ///< Another request is still waiting, or a callback is running.
    InvalidArgument,  ///< Rejected locally before anything was sent.
    PacketTooLarge,   ///< Would exceed the server's Maximum Packet Size.
    Timeout,          ///< No answer within the timeout.
    ConnectionLost,   ///< The link closed or failed.
    ProtocolError,    ///< The server broke the spec; the session was closed.
    Rejected,         ///< The server answered with a reason code >= 0x80.
};

/// Last Will and Testament (HiveMQ: Mqtt5Will). Sent by the server if the client vanishes.
struct Mqtt5Will {
    etl::string_view            topic;
    etl::span<const uint8_t>    payload;
    Mqtt5Qos                    qos    = Mqtt5Qos::AtMostOnce;
    bool                        retain = false;
};

/// CONNECT parameters (HiveMQ: Mqtt5Connect).
struct Mqtt5Connect {
    etl::string_view            client_id;                 ///< Empty lets the server assign one.
    uint16_t                    keep_alive_s   = 60;       ///< 0 disables keep-alive.
    bool                        clean_start    = true;     ///< Session Expiry is 0; a session never outlives the connection.
    etl::string_view            username;                  ///< Empty = no user name.
    etl::span<const uint8_t>    password;                  ///< Empty = no password (needs a user name).
    const Mqtt5Will*            will           = nullptr;  ///< nullptr = no will.
};

/// CONNACK result (HiveMQ: Mqtt5ConnAck).
struct Mqtt5ConnAck {
    MqttStatus  status          = MqttStatus::NotConnected;
    Mqtt5Reason reason          = Mqtt5Reason::Success;
    bool        session_present = false;
};

/**
 * @brief A message to publish, or one received (HiveMQ: Mqtt5Publish).
 *
 * The same shape both ways, so a received message can be handed to the same code
 * that would publish it.
 */
struct Mqtt5Publish {
    etl::string_view            topic;
    etl::span<const uint8_t>    payload;
    Mqtt5Qos                    qos                = Mqtt5Qos::AtMostOnce;
    bool                        retain             = false;
    bool                        payload_is_utf8    = false;   ///< Payload Format Indicator = 1.
};

/// PUBLISH result (HiveMQ: Mqtt5PublishResult). QoS 0 returns Success once written.
struct Mqtt5PublishResult {
    MqttStatus  status = MqttStatus::Ok;
    Mqtt5Reason reason = Mqtt5Reason::Success;   ///< PUBACK reason, when QoS 1.
};

/// One topic filter with the QoS the client asks for (HiveMQ: Mqtt5Subscription).
struct Mqtt5Subscription {
    etl::string_view topic_filter;
    Mqtt5Qos         max_qos = Mqtt5Qos::AtLeastOnce;
};

/// SUBSCRIBE request (HiveMQ: Mqtt5Subscribe). The array is owned by the caller.
struct Mqtt5Subscribe {
    etl::span<const Mqtt5Subscription> subscriptions;
};

/// UNSUBSCRIBE request (HiveMQ: Mqtt5Unsubscribe). Only topic_filter is used.
struct Mqtt5Unsubscribe {
    etl::span<const Mqtt5Subscription> subscriptions;
};

/// SUBACK / UNSUBACK result: one reason code per filter, in request order.
struct Mqtt5SubAck {
    MqttStatus  status = MqttStatus::Ok;
    uint8_t     count  = 0;
    Mqtt5Reason codes[kMqttSubscribeMax] = {};
};

/// Called for every PUBLISH from the server. The views are valid only during the call.
using Mqtt5PublishCallback = etl::delegate<void(const Mqtt5Publish&)>;

#endif // MQTT_MQTT_TYPES_H
