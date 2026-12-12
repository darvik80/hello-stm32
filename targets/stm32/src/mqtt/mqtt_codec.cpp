#include "mqtt/mqtt_codec.h"

#include <cstring>

//------------------------------------------------------------------------------
// MqttWriter
//------------------------------------------------------------------------------

bool MqttWriter::reserve(size_t n) noexcept
{
    if (!ok_ || n > cap_ - n_) {
        ok_ = false;
        return false;
    }
    return true;
}

void MqttWriter::u8(uint8_t v) noexcept
{
    if (!reserve(1)) return;
    buf_[n_++] = v;
}

void MqttWriter::u16(uint16_t v) noexcept
{
    if (!reserve(2)) return;
    buf_[n_++] = static_cast<uint8_t>(v >> 8);
    buf_[n_++] = static_cast<uint8_t>(v);
}

void MqttWriter::u32(uint32_t v) noexcept
{
    if (!reserve(4)) return;
    buf_[n_++] = static_cast<uint8_t>(v >> 24);
    buf_[n_++] = static_cast<uint8_t>(v >> 16);
    buf_[n_++] = static_cast<uint8_t>(v >> 8);
    buf_[n_++] = static_cast<uint8_t>(v);
}

void MqttWriter::vbi(uint32_t v) noexcept
{
    const size_t n = MqttCodec::vbi_size(v);
    if (!reserve(n)) return;
    for (size_t i = 0; i < n; ++i) {
        uint8_t b = static_cast<uint8_t>(v % 128u);
        v /= 128u;
        if (i + 1 < n) b |= 0x80u;
        buf_[n_++] = b;
    }
}

void MqttWriter::bytes(const uint8_t* p, size_t n) noexcept
{
    if (!reserve(n)) return;
    if (n) std::memcpy(buf_ + n_, p, n);
    n_ += n;
}

void MqttWriter::str(etl::string_view s) noexcept
{
    if (s.size() > 0xFFFFu) {
        ok_ = false;
        return;
    }
    u16(static_cast<uint16_t>(s.size()));
    bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

void MqttWriter::bin(etl::span<const uint8_t> d) noexcept
{
    if (d.size() > 0xFFFFu) {
        ok_ = false;
        return;
    }
    u16(static_cast<uint16_t>(d.size()));
    bytes(d.data(), d.size());
}

//------------------------------------------------------------------------------
// MqttReader
//------------------------------------------------------------------------------

bool MqttReader::u8(uint8_t& v) noexcept
{
    if (remaining() < 1) return false;
    v = p_[pos_++];
    return true;
}

bool MqttReader::u16(uint16_t& v) noexcept
{
    if (remaining() < 2) return false;
    v = static_cast<uint16_t>((p_[pos_] << 8) | p_[pos_ + 1]);
    pos_ += 2;
    return true;
}

bool MqttReader::u32(uint32_t& v) noexcept
{
    if (remaining() < 4) return false;
    v = (static_cast<uint32_t>(p_[pos_]) << 24) | (static_cast<uint32_t>(p_[pos_ + 1]) << 16)
      | (static_cast<uint32_t>(p_[pos_ + 2]) << 8) | static_cast<uint32_t>(p_[pos_ + 3]);
    pos_ += 4;
    return true;
}

bool MqttReader::vbi(uint32_t& v) noexcept
{
    uint32_t value = 0;
    uint32_t mult  = 1;
    size_t   used  = 0;
    for (;;) {
        if (used == 4 || used >= remaining()) return false;
        const uint8_t b = p_[pos_ + used];
        ++used;
        value += static_cast<uint32_t>(b & 0x7Fu) * mult;
        mult <<= 7;
        if ((b & 0x80u) == 0) break;
    }
    // MQTT 5.0 section 1.5.5: the encoding must use the minimum number of bytes.
    if (MqttCodec::vbi_size(value) != used) return false;
    pos_ += used;
    v = value;
    return true;
}

bool MqttReader::str(etl::string_view& v) noexcept
{
    uint16_t len = 0;
    if (!u16(len) || remaining() < len) return false;
    v = etl::string_view(reinterpret_cast<const char*>(p_ + pos_), len);
    pos_ += len;
    return true;
}

bool MqttReader::bin(etl::span<const uint8_t>& v) noexcept
{
    uint16_t len = 0;
    if (!u16(len)) return false;
    return take(len, v);
}

bool MqttReader::take(size_t n, etl::span<const uint8_t>& v) noexcept
{
    if (remaining() < n) return false;
    v = etl::span<const uint8_t>(p_ + pos_, n);
    pos_ += n;
    return true;
}

bool MqttReader::skip(size_t n) noexcept
{
    if (remaining() < n) return false;
    pos_ += n;
    return true;
}

//------------------------------------------------------------------------------
// Strings and integers
//------------------------------------------------------------------------------

namespace {

/// Fixed property bytes CONNECT carries: Receive Maximum (3), Topic Alias Maximum (3),
/// Maximum Packet Size (5), Request Problem Information (2).
constexpr uint32_t kConnectPropsLen = 3 + 3 + 5 + 2;

/// Fixed header of the packet types this client sends without flags of their own.
constexpr uint8_t kFirstConnect     = 0x10;
constexpr uint8_t kFirstPubAck      = 0x40;
constexpr uint8_t kFirstSubscribe   = 0x82;
constexpr uint8_t kFirstUnsubscribe = 0xA2;
constexpr uint8_t kFirstPingReq     = 0xC0;
constexpr uint8_t kFirstDisconnect  = 0xE0;

constexpr uint8_t kFlagWillRetain   = 0x20;
constexpr uint8_t kFlagPassword     = 0x40;
constexpr uint8_t kFlagUserName     = 0x80;
constexpr uint8_t kFlagWill         = 0x04;
constexpr uint8_t kFlagCleanStart   = 0x02;

} // namespace

size_t MqttCodec::vbi_size(uint32_t value) noexcept
{
    if (value < 128u)        return 1;
    if (value < 16384u)      return 2;
    if (value < 2097152u)    return 3;
    return 4;
}

bool MqttCodec::utf8_valid(etl::string_view s) noexcept
{
    const auto* p = reinterpret_cast<const uint8_t*>(s.data());
    const size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        const uint8_t c = p[i];
        if (c < 0x80u) {
            if (c == 0) return false;           // U+0000 is forbidden (section 1.5.4)
            ++i;
            continue;
        }
        // Lead byte -> sequence length and the legal range of the second byte.
        // The narrowed ranges reject overlong forms and UTF-16 surrogates.
        size_t  len = 0;
        uint8_t lo  = 0x80;
        uint8_t hi  = 0xBF;
        if (c >= 0xC2u && c <= 0xDFu)                 len = 2;
        else if (c == 0xE0u) { len = 3; lo = 0xA0; }
        else if (c >= 0xE1u && c <= 0xECu)            len = 3;
        else if (c == 0xEDu) { len = 3; hi = 0x9F; }  // no surrogates
        else if (c == 0xEEu || c == 0xEFu)            len = 3;
        else if (c == 0xF0u) { len = 4; lo = 0x90; }
        else if (c >= 0xF1u && c <= 0xF3u)            len = 4;
        else if (c == 0xF4u) { len = 4; hi = 0x8F; }  // nothing above U+10FFFF
        else return false;

        if (n - i < len) return false;
        if (p[i + 1] < lo || p[i + 1] > hi) return false;
        for (size_t k = 2; k < len; ++k) {
            if ((p[i + k] & 0xC0u) != 0x80u) return false;
        }
        i += len;
    }
    return true;
}

bool MqttCodec::topic_name_valid(etl::string_view s) noexcept
{
    if (s.empty() || !utf8_valid(s)) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+' || s[i] == '#') return false;
    }
    return true;
}

bool MqttCodec::topic_filter_valid(etl::string_view s) noexcept
{
    if (s.empty() || !utf8_valid(s)) return false;
    const size_t n = s.size();
    for (size_t i = 0; i < n; ++i) {
        const char c = s[i];
        if (c == '+') {
            const bool left_ok  = (i == 0) || (s[i - 1] == '/');
            const bool right_ok = (i + 1 == n) || (s[i + 1] == '/');
            if (!left_ok || !right_ok) return false;
        } else if (c == '#') {
            const bool left_ok = (i == 0) || (s[i - 1] == '/');
            if (!left_ok || i + 1 != n) return false;
        }
    }
    return true;
}

//------------------------------------------------------------------------------
// Framing
//------------------------------------------------------------------------------

size_t MqttCodec::frame(uint8_t* buf, size_t cap, uint8_t first, size_t remaining,
                        size_t body_in_buf) noexcept
{
    if (remaining > kMqttMaxRemainingLength || body_in_buf > remaining) return 0;
    const size_t vb   = vbi_size(static_cast<uint32_t>(remaining));
    const size_t head = 1 + vb;
    if (head + body_in_buf > cap) return 0;

    // The body was written at kHeaderReserve; slide it to where the header ends.
    std::memmove(buf + head, buf + kHeaderReserve, body_in_buf);
    buf[0] = first;
    size_t x = remaining;
    for (size_t i = 0; i < vb; ++i) {
        uint8_t b = static_cast<uint8_t>(x % 128u);
        x /= 128u;
        if (i + 1 < vb) b |= 0x80u;
        buf[1 + i] = b;
    }
    return head + body_in_buf;
}

//------------------------------------------------------------------------------
// Encoders
//------------------------------------------------------------------------------

size_t MqttCodec::connect(uint8_t* buf, size_t cap, const Mqtt5Connect& c) noexcept
{
    if (cap <= kHeaderReserve) return 0;
    if (!c.client_id.empty() && !utf8_valid(c.client_id)) return 0;
    if (!c.username.empty() && !utf8_valid(c.username))   return 0;
    if (!c.password.empty() && c.username.empty())        return 0;   // MQTT-3.1.2-22
    if (c.will) {
        if (!topic_name_valid(c.will->topic))                  return 0;
        if (c.will->qos == Mqtt5Qos::ExactlyOnce)              return 0;   // QoS 2 is not supported
    }

    MqttWriter w(buf + kHeaderReserve, cap - kHeaderReserve);
    w.str(etl::string_view("MQTT", 4));
    w.u8(5);                                                      // protocol level 5

    uint8_t flags = c.clean_start ? kFlagCleanStart : 0;
    if (c.will) {
        flags |= kFlagWill;
        flags |= static_cast<uint8_t>(static_cast<uint8_t>(c.will->qos) << 3);
        if (c.will->retain) flags |= kFlagWillRetain;
    }
    if (!c.username.empty()) flags |= kFlagUserName;
    if (!c.password.empty()) flags |= kFlagPassword;
    w.u8(flags);
    w.u16(c.keep_alive_s);

    // Limits this client enforces on the server's side (see the constants in mqtt_types.h).
    w.vbi(kConnectPropsLen);
    w.u8(mqtt_prop::kReceiveMaximum);         w.u16(kMqttReceiveMaximum);
    w.u8(mqtt_prop::kTopicAliasMaximum);      w.u16(kMqttInAliasSlots);
    w.u8(mqtt_prop::kMaximumPacketSize);      w.u32(kMqttRxPacketMax);
    w.u8(mqtt_prop::kRequestProblemInformation); w.u8(0);   // no Reason String needed

    w.str(c.client_id);                       // empty = server assigns one
    if (c.will) {
        w.u8(0);                              // will properties: none
        w.str(c.will->topic);
        w.bin(c.will->payload);
    }
    if (!c.username.empty()) w.str(c.username);
    if (!c.password.empty()) w.bin(c.password);

    if (!w.ok()) return 0;
    const size_t body = w.size();
    return frame(buf, cap, kFirstConnect, body, body);
}

size_t MqttCodec::publish_head(uint8_t* buf, size_t cap, const MqttPublishHead& h,
                               size_t payload_len) noexcept
{
    if (cap <= kHeaderReserve) return 0;
    if (h.qos == Mqtt5Qos::ExactlyOnce) return 0;
    const bool qos1 = h.qos == Mqtt5Qos::AtLeastOnce;
    if (qos1 && h.packet_id == 0) return 0;

    if (h.send_topic) {
        if (!topic_name_valid(h.topic) || h.topic.size() > kMqttTopicMax) return 0;
    } else if (h.topic_alias == 0) {
        return 0;                              // nothing would identify the topic
    }

    MqttWriter w(buf + kHeaderReserve, cap - kHeaderReserve);
    w.str(h.send_topic ? h.topic : etl::string_view());
    if (qos1) w.u16(h.packet_id);

    const uint32_t props_len = (h.payload_is_utf8 ? 2u : 0u) + (h.topic_alias ? 3u : 0u);
    w.vbi(props_len);
    if (h.payload_is_utf8) { w.u8(mqtt_prop::kPayloadFormatIndicator); w.u8(1); }
    if (h.topic_alias)     { w.u8(mqtt_prop::kTopicAlias); w.u16(h.topic_alias); }

    if (!w.ok()) return 0;
    const size_t body = w.size();

    uint8_t first = 0x30;                       // PUBLISH
    if (h.dup)    first |= 0x08;
    first |= static_cast<uint8_t>(static_cast<uint8_t>(h.qos) << 1);
    if (h.retain) first |= 0x01;
    return frame(buf, cap, first, body + payload_len, body);
}

size_t MqttCodec::subscribe(uint8_t* buf, size_t cap, uint16_t packet_id,
                            etl::span<const Mqtt5Subscription> subs) noexcept
{
    if (cap <= kHeaderReserve || packet_id == 0 || subs.empty()) return 0;
    MqttWriter w(buf + kHeaderReserve, cap - kHeaderReserve);
    w.u16(packet_id);
    w.u8(0);                                    // no properties
    for (const Mqtt5Subscription& s : subs) {
        if (!topic_filter_valid(s.topic_filter) || s.topic_filter.size() > kMqttTopicMax) return 0;
        if (s.max_qos == Mqtt5Qos::ExactlyOnce) return 0;   // this client does not take QoS 2
        w.str(s.topic_filter);
        w.u8(static_cast<uint8_t>(s.max_qos));  // options: QoS, no-local/RAP/retain handling = 0
    }
    if (!w.ok()) return 0;
    const size_t body = w.size();
    return frame(buf, cap, kFirstSubscribe, body, body);
}

size_t MqttCodec::unsubscribe(uint8_t* buf, size_t cap, uint16_t packet_id,
                              etl::span<const Mqtt5Subscription> subs) noexcept
{
    if (cap <= kHeaderReserve || packet_id == 0 || subs.empty()) return 0;
    MqttWriter w(buf + kHeaderReserve, cap - kHeaderReserve);
    w.u16(packet_id);
    w.u8(0);
    for (const Mqtt5Subscription& s : subs) {
        if (!topic_filter_valid(s.topic_filter) || s.topic_filter.size() > kMqttTopicMax) return 0;
        w.str(s.topic_filter);
    }
    if (!w.ok()) return 0;
    const size_t body = w.size();
    return frame(buf, cap, kFirstUnsubscribe, body, body);
}

size_t MqttCodec::puback(uint8_t* buf, size_t cap, uint16_t packet_id) noexcept
{
    if (cap <= kHeaderReserve || packet_id == 0) return 0;
    MqttWriter w(buf + kHeaderReserve, cap - kHeaderReserve);
    w.u16(packet_id);                           // reason Success: nothing else on the wire
    return frame(buf, cap, kFirstPubAck, 2, 2);
}

size_t MqttCodec::pingreq(uint8_t* buf, size_t cap) noexcept
{
    if (cap < 2) return 0;
    buf[0] = kFirstPingReq;
    buf[1] = 0;
    return 2;
}

size_t MqttCodec::disconnect(uint8_t* buf, size_t cap, Mqtt5Reason reason) noexcept
{
    if (cap <= kHeaderReserve) return 0;
    MqttWriter w(buf + kHeaderReserve, cap - kHeaderReserve);
    if (reason == Mqtt5Reason::Success) return frame(buf, cap, kFirstDisconnect, 0, 0);
    w.u8(static_cast<uint8_t>(reason));         // reason only; no properties
    if (!w.ok()) return 0;
    return frame(buf, cap, kFirstDisconnect, 1, 1);
}

//------------------------------------------------------------------------------
// Decoders
//------------------------------------------------------------------------------

Mqtt5Reason MqttCodec::properties(MqttReader& r, MqttProperties& p) noexcept
{
    uint32_t len = 0;
    if (!r.vbi(len) || len > r.remaining()) return Mqtt5Reason::MalformedPacket;

    MqttReader pr(r.cursor(), len);
    r.skip(len);

    while (pr.remaining() > 0) {
        uint32_t id32 = 0;
        if (!pr.vbi(id32) || id32 >= 64) return Mqtt5Reason::MalformedPacket;
        const uint8_t id = static_cast<uint8_t>(id32);

        // Everything but User Property and Subscription Identifier may appear once.
        const bool repeatable = id == mqtt_prop::kUserProperty
                             || id == mqtt_prop::kSubscriptionIdentifier;
        const uint64_t bit = uint64_t{1} << id;
        if (!repeatable && (p.seen & bit)) return Mqtt5Reason::ProtocolError;
        p.seen |= bit;

        switch (id) {
        case mqtt_prop::kPayloadFormatIndicator: {
            uint8_t v = 0;
            if (!pr.u8(v)) return Mqtt5Reason::MalformedPacket;
            if (v > 1)     return Mqtt5Reason::PayloadFormatInvalid;
            p.payload_format = v;
            break;
        }
        case mqtt_prop::kMessageExpiryInterval:
        case mqtt_prop::kSessionExpiryInterval:
        case mqtt_prop::kWillDelayInterval: {
            uint32_t v = 0;
            if (!pr.u32(v)) return Mqtt5Reason::MalformedPacket;
            if (id == mqtt_prop::kSessionExpiryInterval) p.session_expiry_s = v;
            break;
        }
        case mqtt_prop::kContentType:
        case mqtt_prop::kResponseTopic:
        case mqtt_prop::kAssignedClientIdentifier:
        case mqtt_prop::kAuthenticationMethod:
        case mqtt_prop::kResponseInformation:
        case mqtt_prop::kServerReference:
        case mqtt_prop::kReasonString: {
            etl::string_view s;
            if (!pr.str(s)) return Mqtt5Reason::MalformedPacket;
            if (!utf8_valid(s)) return Mqtt5Reason::MalformedPacket;
            break;
        }
        case mqtt_prop::kCorrelationData:
        case mqtt_prop::kAuthenticationData: {
            etl::span<const uint8_t> d;
            if (!pr.bin(d)) return Mqtt5Reason::MalformedPacket;
            break;
        }
        case mqtt_prop::kSubscriptionIdentifier: {
            uint32_t v = 0;
            if (!pr.vbi(v)) return Mqtt5Reason::MalformedPacket;
            if (v == 0)     return Mqtt5Reason::ProtocolError;   // 1..268435455 only
            break;
        }
        case mqtt_prop::kServerKeepAlive: {
            if (!pr.u16(p.server_keep_alive)) return Mqtt5Reason::MalformedPacket;
            break;
        }
        case mqtt_prop::kReceiveMaximum: {
            if (!pr.u16(p.receive_maximum)) return Mqtt5Reason::MalformedPacket;
            if (p.receive_maximum == 0)     return Mqtt5Reason::ProtocolError;
            break;
        }
        case mqtt_prop::kTopicAliasMaximum: {
            if (!pr.u16(p.topic_alias_maximum)) return Mqtt5Reason::MalformedPacket;
            break;
        }
        case mqtt_prop::kTopicAlias: {
            if (!pr.u16(p.topic_alias)) return Mqtt5Reason::MalformedPacket;
            if (p.topic_alias == 0)     return Mqtt5Reason::ProtocolError;
            break;
        }
        case mqtt_prop::kMaximumQoS: {
            uint8_t v = 0;
            if (!pr.u8(v)) return Mqtt5Reason::MalformedPacket;
            if (v > 1)     return Mqtt5Reason::ProtocolError;   // a server sends 0 or 1 here
            p.maximum_qos = v;
            break;
        }
        case mqtt_prop::kRetainAvailable: {
            uint8_t v = 0;
            if (!pr.u8(v)) return Mqtt5Reason::MalformedPacket;
            if (v > 1)     return Mqtt5Reason::ProtocolError;
            p.retain_available = v;
            break;
        }
        case mqtt_prop::kMaximumPacketSize: {
            if (!pr.u32(p.maximum_packet_size)) return Mqtt5Reason::MalformedPacket;
            if (p.maximum_packet_size == 0)     return Mqtt5Reason::ProtocolError;
            break;
        }
        case mqtt_prop::kUserProperty: {
            etl::string_view k;
            etl::string_view v;
            if (!pr.str(k) || !pr.str(v))    return Mqtt5Reason::MalformedPacket;
            if (!utf8_valid(k) || !utf8_valid(v)) return Mqtt5Reason::MalformedPacket;
            break;
        }
        case mqtt_prop::kRequestProblemInformation:
        case mqtt_prop::kRequestResponseInformation:
        case mqtt_prop::kWildcardSubscriptionAvailable:
        case mqtt_prop::kSubscriptionIdentifierAvailable:
        case mqtt_prop::kSharedSubscriptionAvailable: {
            uint8_t v = 0;
            if (!pr.u8(v)) return Mqtt5Reason::MalformedPacket;
            break;
        }
        default:
            return Mqtt5Reason::MalformedPacket;   // unknown identifier
        }
    }
    return Mqtt5Reason::Success;
}

Mqtt5Reason MqttCodec::connack(etl::span<const uint8_t> body, MqttConnAck& out) noexcept
{
    MqttReader r(body.data(), body.size());
    uint8_t flags = 0;
    uint8_t rc    = 0;
    if (!r.u8(flags) || !r.u8(rc))  return Mqtt5Reason::MalformedPacket;
    if (flags & 0xFEu)              return Mqtt5Reason::MalformedPacket;   // reserved bits
    out.session_present = (flags & 0x01u) != 0;
    out.reason          = static_cast<Mqtt5Reason>(rc);

    const Mqtt5Reason e = properties(r, out.props);
    if (e != Mqtt5Reason::Success) return e;
    if (r.remaining() != 0)        return Mqtt5Reason::MalformedPacket;
    return Mqtt5Reason::Success;
}

Mqtt5Reason MqttCodec::publish(uint8_t flags, etl::span<const uint8_t> body,
                               MqttIncomingPublish& out) noexcept
{
    const uint8_t qos_bits = (flags >> 1) & 0x03u;
    if (qos_bits == 3) return Mqtt5Reason::MalformedPacket;    // MQTT-3.3.1-4

    out.dup                 = (flags & 0x08u) != 0;
    out.msg.retain          = (flags & 0x01u) != 0;
    out.msg.qos             = static_cast<Mqtt5Qos>(qos_bits);

    MqttReader r(body.data(), body.size());
    etl::string_view topic;
    if (!r.str(topic))  return Mqtt5Reason::MalformedPacket;
    // An empty topic is legal only together with a Topic Alias; the client checks that.
    if (!topic.empty() && !topic_name_valid(topic)) return Mqtt5Reason::TopicNameInvalid;
    out.msg.topic = topic;

    out.packet_id = 0;
    if (out.msg.qos != Mqtt5Qos::AtMostOnce) {
        if (!r.u16(out.packet_id))     return Mqtt5Reason::MalformedPacket;
        if (out.packet_id == 0)        return Mqtt5Reason::ProtocolError;
    }

    MqttProperties p;
    const Mqtt5Reason e = properties(r, p);
    if (e != Mqtt5Reason::Success) return e;

    out.topic_alias            = p.topic_alias;
    out.msg.payload_is_utf8    = p.payload_format == 1;
    out.msg.payload            = etl::span<const uint8_t>(r.cursor(), r.remaining());
    return Mqtt5Reason::Success;
}

Mqtt5Reason MqttCodec::puback(etl::span<const uint8_t> body, uint16_t& packet_id,
                              Mqtt5Reason& reason) noexcept
{
    MqttReader r(body.data(), body.size());
    if (!r.u16(packet_id))         return Mqtt5Reason::MalformedPacket;
    if (packet_id == 0)            return Mqtt5Reason::ProtocolError;

    reason = Mqtt5Reason::Success;
    if (r.remaining() == 0)        return Mqtt5Reason::Success;   // short form: Success, no properties
    uint8_t rc = 0;
    if (!r.u8(rc))                 return Mqtt5Reason::MalformedPacket;
    reason = static_cast<Mqtt5Reason>(rc);
    if (r.remaining() == 0)        return Mqtt5Reason::Success;

    MqttProperties p;
    const Mqtt5Reason e = properties(r, p);
    if (e != Mqtt5Reason::Success) return e;
    if (r.remaining() != 0)        return Mqtt5Reason::MalformedPacket;
    return Mqtt5Reason::Success;
}

Mqtt5Reason MqttCodec::suback(etl::span<const uint8_t> body, uint16_t& packet_id,
                              Mqtt5Reason* codes, uint8_t cap, uint8_t& count) noexcept
{
    count = 0;
    MqttReader r(body.data(), body.size());
    if (!r.u16(packet_id))         return Mqtt5Reason::MalformedPacket;
    if (packet_id == 0)            return Mqtt5Reason::ProtocolError;

    MqttProperties p;
    const Mqtt5Reason e = properties(r, p);
    if (e != Mqtt5Reason::Success) return e;

    while (r.remaining() > 0) {
        uint8_t rc = 0;
        if (!r.u8(rc))            return Mqtt5Reason::MalformedPacket;
        if (count >= cap)         return Mqtt5Reason::ProtocolError;   // more codes than filters sent
        codes[count++] = static_cast<Mqtt5Reason>(rc);
    }
    if (count == 0)               return Mqtt5Reason::MalformedPacket; // at least one code required
    return Mqtt5Reason::Success;
}

Mqtt5Reason MqttCodec::disconnect(etl::span<const uint8_t> body, Mqtt5Reason& reason) noexcept
{
    reason = Mqtt5Reason::Success;
    if (body.size() == 0)          return Mqtt5Reason::Success;
    MqttReader r(body.data(), body.size());
    uint8_t rc = 0;
    if (!r.u8(rc))                 return Mqtt5Reason::MalformedPacket;
    reason = static_cast<Mqtt5Reason>(rc);
    if (r.remaining() == 0)        return Mqtt5Reason::Success;

    MqttProperties p;
    const Mqtt5Reason e = properties(r, p);
    if (e != Mqtt5Reason::Success) return e;
    if (r.remaining() != 0)        return Mqtt5Reason::MalformedPacket;
    return Mqtt5Reason::Success;
}
