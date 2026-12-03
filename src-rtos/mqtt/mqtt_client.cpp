#include "mqtt/mqtt_client.h"

#include <cstring>

// Keep-alive is measured from the last packet this client wrote. The server allows
// 1.5x the interval before it drops the link (MQTT 5.0 section 3.1.2.10), so a
// PINGREQ at 1x leaves margin for latency.

MqttClient::MqttClient(ByteStream& stream, uint32_t (*now_ms)()) noexcept
    : stream_(stream), now_ms_(now_ms), frames_(rx_, sizeof rx_)
{
}

//------------------------------------------------------------------------------
// Link helpers
//------------------------------------------------------------------------------

bool MqttClient::send(const uint8_t* head, size_t head_len, const uint8_t* tail, size_t tail_len)
{
    if (!stream_.write(head, head_len, tail, tail_len)) {
        close();
        return false;
    }
    last_tx_ms_ = now();
    return true;
}

void MqttClient::close() noexcept
{
    stream_.close();
    open_             = false;
    connected_        = false;
    ping_outstanding_ = false;
    pending_.kind     = Await::None;
    frames_.reset();
}

void MqttClient::reset_session() noexcept
{
    connected_        = false;
    keep_alive_ms_    = 0;
    server_max_packet_ = 0xFFFFFFFFu;
    server_max_qos_   = 2;
    server_alias_max_ = 0;
    ping_outstanding_ = false;
    pending_          = Pending{};
    out_alias_count_  = 0;
    for (Alias& a : in_alias_)  a.len = 0;
    for (Alias& a : out_alias_) a.len = 0;
    frames_.reset();
}

MqttStatus MqttClient::fail(Mqtt5Reason reason)
{
    if (open_) {
        const size_t n = MqttCodec::disconnect(ack_, sizeof ack_, reason);
        if (n) stream_.write(ack_, n, nullptr, 0);   // best effort; the link is going down anyway
    }
    close();
    return MqttStatus::ProtocolError;
}

uint16_t MqttClient::next_packet_id() noexcept
{
    next_id_ = (next_id_ == 0xFFFFu) ? 1 : static_cast<uint16_t>(next_id_ + 1);   // 0 is never an id
    return next_id_;
}

uint8_t MqttClient::find_out_alias(etl::string_view topic) const noexcept
{
    for (uint8_t i = 0; i < out_alias_count_; ++i) {
        const Alias& a = out_alias_[i];
        if (a.len == topic.size() && std::memcmp(a.topic, topic.data(), a.len) == 0)
            return static_cast<uint8_t>(i + 1);
    }
    return 0;
}

//------------------------------------------------------------------------------
// Receive path
//------------------------------------------------------------------------------

MqttStatus MqttClient::pump(uint32_t timeout_ms)
{
    if (!open_) return MqttStatus::NotConnected;

    const uint32_t t = now();
    uint32_t wait = timeout_ms;

    if (connected_ && keep_alive_ms_ > 0) {
        if (ping_outstanding_) {
            if (t - ping_sent_ms_ >= keep_alive_ms_) {    // server did not answer PINGREQ in time
                close();
                return MqttStatus::Timeout;
            }
            const uint32_t left = keep_alive_ms_ - (t - ping_sent_ms_);
            if (left < wait) wait = left;
        } else if (t - last_tx_ms_ >= keep_alive_ms_) {
            const size_t n = MqttCodec::pingreq(ack_, sizeof ack_);
            if (!send(ack_, n, nullptr, 0)) return MqttStatus::ConnectionLost;
            ping_outstanding_ = true;
            ping_sent_ms_     = t;
            if (keep_alive_ms_ < wait) wait = keep_alive_ms_;
        } else {
            const uint32_t left = keep_alive_ms_ - (t - last_tx_ms_);
            if (left < wait) wait = left;
        }
    }

    const int n = stream_.read(frames_.dst(), frames_.need(), wait);
    if (n == 0) return MqttStatus::Ok;                    // nothing arrived in time
    if (n < 0) {
        close();
        return MqttStatus::ConnectionLost;
    }

    Mqtt5Reason err = Mqtt5Reason::Success;
    switch (frames_.advance(static_cast<size_t>(n), err)) {
    case MqttFrameReader::Event::NeedMore:
        return MqttStatus::Ok;
    case MqttFrameReader::Event::Error:
        return fail(err);
    case MqttFrameReader::Event::Packet: {
        const MqttStatus st = dispatch();
        if (open_) frames_.reset();                     // a failed packet already reset the reader
        return st;
    }
    }
    return MqttStatus::Ok;
}

MqttStatus MqttClient::await(uint32_t timeout_ms)
{
    const uint32_t start = now();
    for (;;) {
        if (pending_.done) return MqttStatus::Ok;
        if (!open_)        return MqttStatus::ConnectionLost;
        const uint32_t elapsed = now() - start;
        if (elapsed >= timeout_ms) return MqttStatus::Timeout;
        const uint32_t left  = timeout_ms - elapsed;
        const uint32_t slice = (left < kMqttIdleSliceMs) ? left : kMqttIdleSliceMs;
        const MqttStatus st = pump(slice);
        if (st != MqttStatus::Ok) return st;
        if (on_idle_ && !pending_.done && open_) on_idle_();
    }
}

MqttStatus MqttClient::dispatch()
{
    const MqttPacketType type = frames_.type();
    const uint8_t        flags = frames_.flags();
    const etl::span<const uint8_t> body = frames_.body();

    // The first packet from the server must be CONNACK (MQTT-3.2.0-1). Nothing else
    // is meaningful before the session exists, so it is a protocol error.
    if (!connected_ && type != MqttPacketType::ConnAck) return fail(Mqtt5Reason::ProtocolError);

    switch (type) {
    case MqttPacketType::Publish:
        return on_publish(flags, body);

    case MqttPacketType::PubAck:
        if (flags != 0) return fail(Mqtt5Reason::MalformedPacket);
        return on_puback(body);

    case MqttPacketType::PingResp:
        if (flags != 0 || body.size() != 0) return fail(Mqtt5Reason::MalformedPacket);
        ping_outstanding_ = false;
        return MqttStatus::Ok;

    case MqttPacketType::SubAck:
        if (flags != 0) return fail(Mqtt5Reason::MalformedPacket);
        return on_suback(body, Await::SubAck);

    case MqttPacketType::UnsubAck:
        if (flags != 0) return fail(Mqtt5Reason::MalformedPacket);
        return on_suback(body, Await::UnsubAck);

    case MqttPacketType::ConnAck:
        if (flags != 0) return fail(Mqtt5Reason::MalformedPacket);
        return on_connack(body);

    case MqttPacketType::Disconnect: {
        // The server is closing. Nothing to answer; the caller learns it from the status.
        close();
        return MqttStatus::ConnectionLost;
    }

    default:
        // PUBREC/PUBREL/PUBCOMP (no QoS 2 here), SUBSCRIBE/CONNECT/PINGREQ from the
        // server, AUTH (never negotiated), or a type that does not exist.
        return fail(Mqtt5Reason::ProtocolError);
    }
}

MqttStatus MqttClient::on_publish(uint8_t flags, etl::span<const uint8_t> body)
{
    MqttIncomingPublish in;
    const Mqtt5Reason e = MqttCodec::publish(flags, body, in);
    if (e != Mqtt5Reason::Success) return fail(e);
    if (in.msg.qos == Mqtt5Qos::ExactlyOnce) return fail(Mqtt5Reason::QoSNotSupported);

    if (in.topic_alias != 0) {
        if (in.topic_alias > kMqttInAliasSlots) return fail(Mqtt5Reason::TopicAliasInvalid);
        Alias& slot = in_alias_[in.topic_alias - 1];
        if (!in.msg.topic.empty()) {                  // define or redefine the alias
            if (in.msg.topic.size() > kMqttTopicMax) return fail(Mqtt5Reason::ImplementationSpecificError);
            std::memcpy(slot.topic, in.msg.topic.data(), in.msg.topic.size());
            slot.len = static_cast<uint8_t>(in.msg.topic.size());
        } else {                                      // use an existing alias
            if (slot.len == 0) return fail(Mqtt5Reason::TopicAliasInvalid);
            in.msg.topic = etl::string_view(slot.topic, slot.len);
        }
    } else if (in.msg.topic.empty()) {
        return fail(Mqtt5Reason::ProtocolError);      // an empty topic needs an alias
    }

    if (on_publish_.is_valid()) {
        in_callback_ = true;
        on_publish_(in.msg);
        in_callback_ = false;
    }

    if (in.msg.qos == Mqtt5Qos::AtLeastOnce) {
        const size_t n = MqttCodec::puback(ack_, sizeof ack_, in.packet_id);
        if (n == 0 || !send(ack_, n, nullptr, 0)) return MqttStatus::ConnectionLost;
    }
    return MqttStatus::Ok;
}

MqttStatus MqttClient::on_puback(etl::span<const uint8_t> body)
{
    uint16_t id = 0;
    Mqtt5Reason reason = Mqtt5Reason::Success;
    const Mqtt5Reason e = MqttCodec::puback(body, id, reason);
    if (e != Mqtt5Reason::Success) return fail(e);

    // An acknowledgement for an id we are not waiting on (a late answer to a
    // retransmitted PUBLISH, for instance) is harmless and ignored.
    if (pending_.kind == Await::PubAck && pending_.id == id) {
        pending_.reason = reason;
        pending_.done   = true;
    }
    return MqttStatus::Ok;
}

MqttStatus MqttClient::on_suback(etl::span<const uint8_t> body, Await kind)
{
    uint16_t id    = 0;
    uint8_t  count = 0;
    Mqtt5Reason* codes = pending_.codes;
    const Mqtt5Reason e = MqttCodec::suback(body, id, codes, kMqttSubscribeMax, count);
    if (e != Mqtt5Reason::Success) return fail(e);

    if (pending_.kind != kind || pending_.id != id) return MqttStatus::Ok;
    if (count != pending_.expected) return fail(Mqtt5Reason::ProtocolError);
    pending_.count = count;
    pending_.done  = true;
    return MqttStatus::Ok;
}

MqttStatus MqttClient::on_connack(etl::span<const uint8_t> body)
{
    if (pending_.kind != Await::ConnAck) return fail(Mqtt5Reason::ProtocolError);

    MqttConnAck ack;
    const Mqtt5Reason e = MqttCodec::connack(body, ack);
    if (e != Mqtt5Reason::Success) return fail(e);

    pending_.reason          = ack.reason;
    pending_.session_present = ack.session_present;
    pending_.done            = true;

    if (ack.reason == Mqtt5Reason::Success) {
        connected_ = true;
        // The server may choose its own keep-alive; it then overrides ours (section 3.2.2.3.14).
        const uint16_t ka_s = ack.props.has(mqtt_prop::kServerKeepAlive)
                                ? ack.props.server_keep_alive
                                : requested_keep_alive_s_;
        keep_alive_ms_     = static_cast<uint32_t>(ka_s) * 1000u;
        server_max_packet_ = ack.props.has(mqtt_prop::kMaximumPacketSize)
                               ? ack.props.maximum_packet_size
                               : 0xFFFFFFFFu;
        server_max_qos_    = ack.props.maximum_qos;
        server_alias_max_  = ack.props.topic_alias_maximum;
        ping_outstanding_  = false;
    }
    return MqttStatus::Ok;
}

//------------------------------------------------------------------------------
// Public API
//------------------------------------------------------------------------------

Mqtt5ConnAck MqttClient::connect(etl::string_view host, uint16_t port, const Mqtt5Connect& c,
                                 uint32_t timeout_ms)
{
    Mqtt5ConnAck r;
    if (in_callback_) { r.status = MqttStatus::Busy; return r; }

    const size_t n = MqttCodec::connect(tx_, sizeof tx_, c);
    if (n == 0) { r.status = MqttStatus::InvalidArgument; return r; }

    if (open_) close();
    reset_session();
    requested_keep_alive_s_ = c.keep_alive_s;

    if (!stream_.open(host, port, timeout_ms)) { r.status = MqttStatus::ConnectionLost; return r; }
    open_ = true;
    last_tx_ms_ = now();

    if (!send(tx_, n, nullptr, 0)) { r.status = MqttStatus::ConnectionLost; return r; }

    pending_      = Pending{};
    pending_.kind = Await::ConnAck;
    const MqttStatus st = await(timeout_ms);
    if (st != MqttStatus::Ok) {
        close();
        r.status = st;
        return r;
    }

    r.reason          = pending_.reason;
    r.session_present = pending_.session_present;
    pending_.kind     = Await::None;

    if (pending_.reason != Mqtt5Reason::Success) {
        r.status = MqttStatus::Rejected;
        close();
        return r;
    }
    if (c.clean_start && r.session_present) {          // MQTT-3.2.2-4: must be 0 after a clean start
        r.status = fail(Mqtt5Reason::ProtocolError);
        return r;
    }
    r.status = MqttStatus::Ok;
    return r;
}

MqttStatus MqttClient::poll(uint32_t timeout_ms)
{
    if (in_callback_) return MqttStatus::Busy;
    return pump(timeout_ms);
}

Mqtt5PublishResult MqttClient::publish(const Mqtt5Publish& m)
{
    Mqtt5PublishResult r;
    if (in_callback_ || pending_.kind != Await::None) { r.status = MqttStatus::Busy; return r; }
    if (!connected_)                                  { r.status = MqttStatus::NotConnected; return r; }
    if (m.qos == Mqtt5Qos::ExactlyOnce)               { r.status = MqttStatus::InvalidArgument; return r; }
    if (m.qos == Mqtt5Qos::AtLeastOnce && server_max_qos_ < 1) {
        r.status = MqttStatus::Rejected;
        r.reason = Mqtt5Reason::QoSNotSupported;
        return r;
    }
    if (!MqttCodec::topic_name_valid(m.topic) || m.topic.size() > kMqttTopicMax) {
        r.status = MqttStatus::InvalidArgument;
        return r;
    }

    // Topic alias towards the server: the first use sends the topic with its alias,
    // later uses send the alias alone.
    uint16_t alias      = 0;
    bool     send_topic = true;
    const uint16_t alias_limit = server_alias_max_ < kMqttOutAliasSlots ? server_alias_max_
                                                                        : kMqttOutAliasSlots;
    if (const uint8_t hit = find_out_alias(m.topic)) {
        alias      = hit;
        send_topic = false;
    } else if (out_alias_count_ < alias_limit) {
        alias = static_cast<uint16_t>(++out_alias_count_);
        Alias& slot = out_alias_[alias - 1];
        std::memcpy(slot.topic, m.topic.data(), m.topic.size());
        slot.len = static_cast<uint8_t>(m.topic.size());
    }

    MqttPublishHead h;
    h.topic            = m.topic;
    h.send_topic       = send_topic;
    h.topic_alias      = alias;
    h.qos              = m.qos;
    h.retain           = m.retain;
    h.payload_is_utf8  = m.payload_is_utf8;
    if (m.qos == Mqtt5Qos::AtLeastOnce) h.packet_id = next_packet_id();

    const size_t head = MqttCodec::publish_head(tx_, sizeof tx_, h, m.payload.size());
    if (head == 0) { r.status = MqttStatus::InvalidArgument; return r; }
    if (static_cast<uint64_t>(head) + m.payload.size() > server_max_packet_) {
        r.status = MqttStatus::PacketTooLarge;
        return r;
    }

    if (!send(tx_, head, m.payload.data(), m.payload.size())) {
        r.status = MqttStatus::ConnectionLost;
        return r;
    }
    if (m.qos == Mqtt5Qos::AtMostOnce) return r;

    pending_      = Pending{};
    pending_.kind = Await::PubAck;
    pending_.id   = h.packet_id;

    MqttStatus st = await(kMqttAckTimeoutMs);
    if (st == MqttStatus::Timeout && open_) {
        // One retransmission of the same packet identifier, flagged DUP (section 4.4).
        tx_[0] |= 0x08;
        if (send(tx_, head, m.payload.data(), m.payload.size())) {
            st = await(kMqttAckTimeoutMs);
        } else {
            st = MqttStatus::ConnectionLost;
        }
    }
    pending_.kind = Await::None;

    if (st == MqttStatus::Timeout && open_) close();   // second silence: give up on the link
    if (st != MqttStatus::Ok) {
        r.status = st;
        return r;
    }
    r.reason = pending_.reason;
    r.status = (r.reason >= Mqtt5Reason::UnspecifiedError) ? MqttStatus::Rejected : MqttStatus::Ok;
    return r;
}

Mqtt5SubAck MqttClient::request_list(Await kind, etl::span<const Mqtt5Subscription> subs)
{
    Mqtt5SubAck r;
    if (in_callback_ || pending_.kind != Await::None) { r.status = MqttStatus::Busy; return r; }
    if (!connected_)                                  { r.status = MqttStatus::NotConnected; return r; }
    if (subs.empty() || subs.size() > kMqttSubscribeMax) {
        r.status = MqttStatus::InvalidArgument;
        return r;
    }

    const uint16_t id = next_packet_id();
    const size_t n = (kind == Await::SubAck)
        ? MqttCodec::subscribe(tx_, sizeof tx_, id, subs)
        : MqttCodec::unsubscribe(tx_, sizeof tx_, id, subs);
    if (n == 0) { r.status = MqttStatus::InvalidArgument; return r; }
    if (!send(tx_, n, nullptr, 0)) { r.status = MqttStatus::ConnectionLost; return r; }

    pending_          = Pending{};
    pending_.kind     = kind;
    pending_.id       = id;
    pending_.expected = static_cast<uint8_t>(subs.size());

    const MqttStatus st = await(kMqttAckTimeoutMs);
    pending_.kind = Await::None;
    if (st != MqttStatus::Ok) {
        r.status = st;
        return r;
    }
    r.count = pending_.count;
    for (uint8_t i = 0; i < r.count; ++i) r.codes[i] = pending_.codes[i];
    return r;
}

Mqtt5SubAck MqttClient::subscribe(const Mqtt5Subscribe& s)
{
    return request_list(Await::SubAck, s.subscriptions);
}

Mqtt5SubAck MqttClient::unsubscribe(const Mqtt5Unsubscribe& s)
{
    return request_list(Await::UnsubAck, s.subscriptions);
}

MqttStatus MqttClient::disconnect(Mqtt5Reason reason)
{
    if (in_callback_) return MqttStatus::Busy;
    if (!open_)       return MqttStatus::NotConnected;
    const size_t n = MqttCodec::disconnect(ack_, sizeof ack_, reason);
    if (n) stream_.write(ack_, n, nullptr, 0);       // the link closes either way
    close();
    return MqttStatus::Ok;
}
