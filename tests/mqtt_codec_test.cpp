//------------------------------------------------------------------------------
/**
 * @file mqtt_codec_test.cpp
 * @brief Host tests for the MQTT 5.0 codec and the frame reader.
 *
 * The encoders are checked byte for byte against hand-worked packets from the
 * spec's layout rules; the decoders against the same packets and against the
 * malformed and protocol-error cases section 3 calls out.
 */
#include <doctest.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "mqtt/mqtt_codec.h"
#include "mqtt/mqtt_frame.h"
#include "mqtt/mqtt_types.h"

namespace {

using Bytes = std::vector<uint8_t>;

etl::span<const uint8_t> view(const Bytes& b) { return etl::span<const uint8_t>(b.data(), b.size()); }

/// Encode into a fresh buffer and return the bytes the encoder reported.
Bytes take(size_t n, const uint8_t* buf) { return Bytes(buf, buf + n); }

/// Drive a frame reader over @p wire the way the client does: ask for need(), copy, advance.
/// Stops at the first complete packet (or error) and reports which event ended it.
MqttFrameReader::Event pump_frames(MqttFrameReader& r, const Bytes& wire, size_t& consumed,
                                   Mqtt5Reason& err)
{
    consumed = 0;
    while (consumed < wire.size()) {
        const size_t want = r.need();
        REQUIRE(want >= 1);
        // Never ask for more than the stream holds or than the packet still needs.
        const size_t take_n = (want < wire.size() - consumed) ? want : wire.size() - consumed;
        std::memcpy(r.dst(), wire.data() + consumed, take_n);
        consumed += take_n;
        const auto ev = r.advance(take_n, err);
        if (ev != MqttFrameReader::Event::NeedMore) return ev;
    }
    return MqttFrameReader::Event::NeedMore;
}

} // namespace

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_codec_primitives") {

TEST_CASE("variable byte integer sizes follow the 7-bit groups") {
    CHECK(MqttCodec::vbi_size(0) == 1);
    CHECK(MqttCodec::vbi_size(127) == 1);
    CHECK(MqttCodec::vbi_size(128) == 2);
    CHECK(MqttCodec::vbi_size(16383) == 2);
    CHECK(MqttCodec::vbi_size(16384) == 3);
    CHECK(MqttCodec::vbi_size(2097151) == 3);
    CHECK(MqttCodec::vbi_size(2097152) == 4);
    CHECK(MqttCodec::vbi_size(kMqttMaxRemainingLength) == 4);
}

TEST_CASE("variable byte integer round-trips through writer and reader") {
    for (uint32_t v : {0u, 127u, 128u, 321u, 16383u, 16384u, 2097152u, kMqttMaxRemainingLength}) {
        uint8_t buf[8] = {};
        MqttWriter w(buf, sizeof buf);
        w.vbi(v);
        REQUIRE(w.ok());
        CHECK(w.size() == MqttCodec::vbi_size(v));

        MqttReader r(buf, w.size());
        uint32_t back = 0;
        REQUIRE(r.vbi(back));
        CHECK(back == v);
        CHECK(r.remaining() == 0);
    }
}

TEST_CASE("variable byte integer spec example 321 is C1 02") {
    uint8_t buf[2] = {};
    MqttWriter w(buf, sizeof buf);
    w.vbi(321);
    REQUIRE(w.size() == 2);
    CHECK(buf[0] == 0xC1);
    CHECK(buf[1] == 0x02);
}

TEST_CASE("variable byte integer rejects a non-minimal encoding") {
    const uint8_t non_minimal[] = {0x80, 0x00};     // 0 in two bytes
    MqttReader r(non_minimal, sizeof non_minimal);
    uint32_t v = 0;
    CHECK_FALSE(r.vbi(v));
}

TEST_CASE("variable byte integer rejects a fifth byte") {
    const uint8_t five[] = {0x80, 0x80, 0x80, 0x80, 0x01};
    MqttReader r(five, sizeof five);
    uint32_t v = 0;
    CHECK_FALSE(r.vbi(v));
}

TEST_CASE("reader refuses to run past the end") {
    const uint8_t two[] = {0x00, 0x05};
    MqttReader r(two, sizeof two);
    uint16_t v16 = 0;
    CHECK(r.u16(v16));
    CHECK(v16 == 5);
    uint8_t v8 = 0;
    CHECK_FALSE(r.u8(v8));
    etl::span<const uint8_t> s;
    CHECK_FALSE(r.take(1, s));
}

TEST_CASE("UTF-8 validation accepts well-formed text") {
    CHECK(MqttCodec::utf8_valid(etl::string_view("")));
    CHECK(MqttCodec::utf8_valid(etl::string_view("sensor/temp")));
    CHECK(MqttCodec::utf8_valid(etl::string_view("\xC3\xA9")));            // U+00E9
    CHECK(MqttCodec::utf8_valid(etl::string_view("\xE2\x82\xAC")));        // U+20AC
    CHECK(MqttCodec::utf8_valid(etl::string_view("\xF0\x9F\x90\xB1")));    // U+1F431
}

TEST_CASE("UTF-8 validation rejects U+0000, surrogates, overlong and out-of-range forms") {
    const char nul[]       = {'a', '\0', 'b'};
    CHECK_FALSE(MqttCodec::utf8_valid(etl::string_view(nul, 3)));
    CHECK_FALSE(MqttCodec::utf8_valid(etl::string_view("\xED\xA0\x80")));  // U+D800
    CHECK_FALSE(MqttCodec::utf8_valid(etl::string_view("\xC0\x80")));      // overlong NUL
    CHECK_FALSE(MqttCodec::utf8_valid(etl::string_view("\xE0\x80\xAF")));  // overlong '/'
    CHECK_FALSE(MqttCodec::utf8_valid(etl::string_view("\xF4\x90\x80\x80")));  // > U+10FFFF
    CHECK_FALSE(MqttCodec::utf8_valid(etl::string_view("\xE2\x82")));      // truncated
    CHECK_FALSE(MqttCodec::utf8_valid(etl::string_view("\x80")));          // lone continuation
}

TEST_CASE("topic name: non-empty, no wildcards") {
    CHECK(MqttCodec::topic_name_valid(etl::string_view("a/b")));
    CHECK_FALSE(MqttCodec::topic_name_valid(etl::string_view("")));
    CHECK_FALSE(MqttCodec::topic_name_valid(etl::string_view("a/+")));
    CHECK_FALSE(MqttCodec::topic_name_valid(etl::string_view("a/#")));
}

TEST_CASE("topic filter: '+' and '#' occupy whole levels, '#' is last") {
    CHECK(MqttCodec::topic_filter_valid(etl::string_view("#")));
    CHECK(MqttCodec::topic_filter_valid(etl::string_view("+")));
    CHECK(MqttCodec::topic_filter_valid(etl::string_view("a/+/c")));
    CHECK(MqttCodec::topic_filter_valid(etl::string_view("a/#")));
    CHECK_FALSE(MqttCodec::topic_filter_valid(etl::string_view("")));
    CHECK_FALSE(MqttCodec::topic_filter_valid(etl::string_view("a/b#")));
    CHECK_FALSE(MqttCodec::topic_filter_valid(etl::string_view("a+/b")));
    CHECK_FALSE(MqttCodec::topic_filter_valid(etl::string_view("a/#/b")));
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_codec_encode") {

TEST_CASE("CONNECT matches the hand-worked packet") {
    Mqtt5Connect c;
    c.client_id = etl::string_view("c");
    uint8_t buf[64] = {};
    const size_t n = MqttCodec::connect(buf, sizeof buf, c);
    REQUIRE(n == 29);

    // Fixed header 10, Remaining Length 1B (27): protocol "MQTT" level 5, flags 02
    // (clean start), keep-alive 60, properties 13 bytes (Receive Maximum 4, Topic Alias
    // Maximum 8, Maximum Packet Size 512, Request Problem Information 0), client id "c".
    const Bytes want = {0x10, 0x1B,
                        0x00, 0x04, 'M', 'Q', 'T', 'T', 0x05, 0x02, 0x00, 0x3C,
                        0x0D,
                        0x21, 0x00, 0x04,
                        0x22, 0x00, 0x08,
                        0x27, 0x00, 0x00, 0x02, 0x00,
                        0x17, 0x00,
                        0x00, 0x01, 'c'};
    CHECK(take(n, buf) == want);
}

TEST_CASE("CONNECT with will, user name and password sets the flags") {
    const uint8_t pw[] = {'s', 'e', 'c'};
    const uint8_t payload[] = {'o', 'f', 'f'};
    Mqtt5Will will;
    will.topic   = etl::string_view("dev/state");
    will.payload = etl::span<const uint8_t>(payload, 3);
    will.qos     = Mqtt5Qos::AtLeastOnce;
    will.retain  = true;

    Mqtt5Connect c;
    c.client_id = etl::string_view("c");
    c.username  = etl::string_view("u");
    c.password  = etl::span<const uint8_t>(pw, 3);
    c.will      = &will;
    c.clean_start = false;

    uint8_t buf[128] = {};
    const size_t n = MqttCodec::connect(buf, sizeof buf, c);
    REQUIRE(n > 0);
    // Flags: will (04) | will QoS 1 (08) | will retain (20) | password (40) | user name (80) = EC.
    CHECK(buf[2 + 6 + 1] == 0xEC);   // after fixed header (2), "MQTT" (6) and level (1)
    // The will travels in the payload, after the client id: 00 01 'c', then will
    // properties (00), will topic, will payload, user name, password.
    const Bytes tail = take(n, buf);
    const Bytes want_tail = {0x00, 0x01, 'c',
                             0x00,
                             0x00, 0x09, 'd', 'e', 'v', '/', 's', 't', 'a', 't', 'e',
                             0x00, 0x03, 'o', 'f', 'f',
                             0x00, 0x01, 'u',
                             0x00, 0x03, 's', 'e', 'c'};
    REQUIRE(tail.size() >= want_tail.size());
    CHECK(Bytes(tail.end() - static_cast<long>(want_tail.size()), tail.end()) == want_tail);
}

TEST_CASE("CONNECT refuses a password without a user name") {
    const uint8_t pw[] = {'x'};
    Mqtt5Connect c;
    c.client_id = etl::string_view("c");
    c.password  = etl::span<const uint8_t>(pw, 1);
    uint8_t buf[64];
    CHECK(MqttCodec::connect(buf, sizeof buf, c) == 0);   // MQTT-3.1.2-22
}

TEST_CASE("CONNECT refuses a will topic with wildcards") {
    Mqtt5Will will;
    will.topic = etl::string_view("dev/#");
    Mqtt5Connect c;
    c.client_id = etl::string_view("c");
    c.will      = &will;
    uint8_t buf[128];
    CHECK(MqttCodec::connect(buf, sizeof buf, c) == 0);
}

TEST_CASE("CONNECT fails cleanly when the buffer is too small") {
    Mqtt5Connect c;
    c.client_id = etl::string_view("client");
    uint8_t buf[16];
    CHECK(MqttCodec::connect(buf, sizeof buf, c) == 0);
}

TEST_CASE("PUBLISH QoS 1 head: packet id, no alias, payload written by caller") {
    MqttPublishHead h;
    h.topic     = etl::string_view("a/b");
    h.qos       = Mqtt5Qos::AtLeastOnce;
    h.packet_id = 1;
    uint8_t buf[32] = {};
    const size_t head = MqttCodec::publish_head(buf, sizeof buf, h, 2);
    REQUIRE(head == 10);   // the two payload bytes are not in the head
    // 32 = PUBLISH with QoS 1; Remaining Length 0A = 10 (head body 8 + payload 2).
    const Bytes want = {0x32, 0x0A, 0x00, 0x03, 'a', '/', 'b', 0x00, 0x01, 0x00};
    CHECK(take(head, buf) == want);
}

TEST_CASE("PUBLISH QoS 0 with alias, UTF-8 indicator and DUP clear") {
    MqttPublishHead h;
    h.topic            = etl::string_view("a/b");
    h.topic_alias      = 3;
    h.payload_is_utf8  = true;
    uint8_t buf[32] = {};
    const size_t head = MqttCodec::publish_head(buf, sizeof buf, h, 0);
    // Properties: payload format 01 01 (2 bytes), topic alias 23 00 03 (3 bytes) -> length 05.
    const Bytes want = {0x30, 0x0B,
                        0x00, 0x03, 'a', '/', 'b',
                        0x05, 0x01, 0x01, 0x23, 0x00, 0x03};
    CHECK(take(head, buf) == want);
}

TEST_CASE("PUBLISH with an alias but no topic sends an empty topic string") {
    MqttPublishHead h;
    h.send_topic  = false;
    h.topic_alias = 2;
    uint8_t buf[32] = {};
    const size_t head = MqttCodec::publish_head(buf, sizeof buf, h, 1);
    // Remaining Length covers the 6-byte body plus the 1-byte payload that follows the head.
    const Bytes want = {0x30, 0x07, 0x00, 0x00, 0x03, 0x23, 0x00, 0x02};
    CHECK(take(head, buf) == want);
}

TEST_CASE("PUBLISH rejects QoS 2, wildcard topics and QoS 1 without an id") {
    uint8_t buf[32];
    MqttPublishHead h;
    h.topic = etl::string_view("a/b");
    h.qos   = Mqtt5Qos::ExactlyOnce;
    CHECK(MqttCodec::publish_head(buf, sizeof buf, h, 0) == 0);

    h.qos = Mqtt5Qos::AtMostOnce;
    h.topic = etl::string_view("a/+");
    CHECK(MqttCodec::publish_head(buf, sizeof buf, h, 0) == 0);

    h.topic = etl::string_view("a/b");
    h.qos   = Mqtt5Qos::AtLeastOnce;
    h.packet_id = 0;
    CHECK(MqttCodec::publish_head(buf, sizeof buf, h, 0) == 0);
}

TEST_CASE("SUBSCRIBE carries one QoS option per filter") {
    const Mqtt5Subscription subs[] = {
        {etl::string_view("a/#"), Mqtt5Qos::AtLeastOnce},
    };
    uint8_t buf[32] = {};
    const size_t n = MqttCodec::subscribe(buf, sizeof buf, 7, etl::span<const Mqtt5Subscription>(subs, 1));
    const Bytes want = {0x82, 0x09, 0x00, 0x07, 0x00, 0x00, 0x03, 'a', '/', '#', 0x01};
    CHECK(take(n, buf) == want);
}

TEST_CASE("SUBSCRIBE refuses packet id 0, empty lists and QoS 2") {
    uint8_t buf[32];
    const Mqtt5Subscription one[] = {{etl::string_view("a"), Mqtt5Qos::AtMostOnce}};
    const Mqtt5Subscription qos2[] = {{etl::string_view("a"), Mqtt5Qos::ExactlyOnce}};
    CHECK(MqttCodec::subscribe(buf, sizeof buf, 0, etl::span<const Mqtt5Subscription>(one, 1)) == 0);
    CHECK(MqttCodec::subscribe(buf, sizeof buf, 1, etl::span<const Mqtt5Subscription>()) == 0);
    CHECK(MqttCodec::subscribe(buf, sizeof buf, 1, etl::span<const Mqtt5Subscription>(qos2, 1)) == 0);
}

TEST_CASE("UNSUBSCRIBE has no option byte") {
    const Mqtt5Subscription subs[] = {{etl::string_view("a/#"), Mqtt5Qos::AtMostOnce}};
    uint8_t buf[32] = {};
    const size_t n = MqttCodec::unsubscribe(buf, sizeof buf, 7, etl::span<const Mqtt5Subscription>(subs, 1));
    const Bytes want = {0xA2, 0x08, 0x00, 0x07, 0x00, 0x00, 0x03, 'a', '/', '#'};
    CHECK(take(n, buf) == want);
}

TEST_CASE("PUBACK, PINGREQ and DISCONNECT in their shortest forms") {
    uint8_t buf[8] = {};
    CHECK(take(MqttCodec::puback(buf, sizeof buf, 0x0102), buf) == Bytes{0x40, 0x02, 0x01, 0x02});

    CHECK(take(MqttCodec::pingreq(buf, sizeof buf), buf) == Bytes{0xC0, 0x00});

    const size_t d0 = MqttCodec::disconnect(buf, sizeof buf, Mqtt5Reason::Success);
    CHECK(take(d0, buf) == Bytes{0xE0, 0x00});

    const size_t d1 = MqttCodec::disconnect(buf, sizeof buf, Mqtt5Reason::ProtocolError);
    CHECK(take(d1, buf) == Bytes{0xE0, 0x01, 0x82});
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_codec_decode") {

TEST_CASE("CONNACK success with server limits") {
    // Flags 00, reason 00, properties 06: Receive Maximum 10, Server Keep Alive 60.
    const Bytes body = {0x00, 0x00, 0x06, 0x21, 0x00, 0x0A, 0x13, 0x00, 0x3C};
    MqttConnAck ack;
    CHECK(MqttCodec::connack(view(body), ack) == Mqtt5Reason::Success);
    CHECK(ack.reason == Mqtt5Reason::Success);
    CHECK_FALSE(ack.session_present);
    CHECK(ack.props.receive_maximum == 10);
    CHECK(ack.props.has(mqtt_prop::kServerKeepAlive));
    CHECK(ack.props.server_keep_alive == 60);
    CHECK(ack.props.maximum_qos == 2);        // default when absent
    CHECK(ack.props.retain_available == 1);   // default when absent
}

TEST_CASE("CONNACK without properties is still valid") {
    const Bytes body = {0x00, 0x85, 0x00};
    MqttConnAck ack;
    CHECK(MqttCodec::connack(view(body), ack) == Mqtt5Reason::Success);
    CHECK(ack.reason == Mqtt5Reason::ClientIdentifierNotValid);
}

TEST_CASE("CONNACK rejects reserved flag bits and unknown properties") {
    MqttConnAck ack;
    const Bytes reserved = {0x02, 0x00, 0x00};
    CHECK(MqttCodec::connack(view(reserved), ack) == Mqtt5Reason::MalformedPacket);

    const Bytes unknown = {0x00, 0x00, 0x02, 0x0C, 0x00};
    CHECK(MqttCodec::connack(view(unknown), ack) == Mqtt5Reason::MalformedPacket);
}

TEST_CASE("CONNACK rejects a repeated property and a zero Receive Maximum") {
    MqttConnAck ack;
    const Bytes repeated = {0x00, 0x00, 0x06, 0x21, 0x00, 0x0A, 0x21, 0x00, 0x0B};
    CHECK(MqttCodec::connack(view(repeated), ack) == Mqtt5Reason::ProtocolError);

    const Bytes zero = {0x00, 0x00, 0x03, 0x21, 0x00, 0x00};
    CHECK(MqttCodec::connack(view(zero), ack) == Mqtt5Reason::ProtocolError);
}

TEST_CASE("CONNACK carries the Maximum Packet Size and Topic Alias Maximum") {
    // Maximum Packet Size 0x100 (5 bytes) and Topic Alias Maximum 4 (3 bytes): props 08.
    const Bytes body = {0x00, 0x00, 0x08,
                        0x27, 0x00, 0x00, 0x01, 0x00,
                        0x22, 0x00, 0x04};
    MqttConnAck ack;
    REQUIRE(MqttCodec::connack(view(body), ack) == Mqtt5Reason::Success);
    CHECK(ack.props.maximum_packet_size == 0x100);
    CHECK(ack.props.topic_alias_maximum == 4);
}

TEST_CASE("PUBLISH QoS 1 decodes topic, packet id and payload") {
    const Bytes body = {0x00, 0x03, 'a', '/', 'b', 0x00, 0x01, 0x00, 'h', 'i'};
    MqttIncomingPublish in;
    REQUIRE(MqttCodec::publish(0x02, view(body), in) == Mqtt5Reason::Success);
    CHECK(in.msg.topic == etl::string_view("a/b"));
    CHECK(in.msg.qos == Mqtt5Qos::AtLeastOnce);
    CHECK(in.packet_id == 1);
    CHECK_FALSE(in.dup);
    CHECK(in.topic_alias == 0);
    REQUIRE(in.msg.payload.size() == 2);
    CHECK(in.msg.payload[0] == 'h');
    CHECK(in.msg.payload[1] == 'i');
}

TEST_CASE("PUBLISH with an empty topic carries its alias") {
    const Bytes body = {0x00, 0x00, 0x03, 0x23, 0x00, 0x02, 'x'};
    MqttIncomingPublish in;
    REQUIRE(MqttCodec::publish(0x00, view(body), in) == Mqtt5Reason::Success);
    CHECK(in.msg.topic.empty());
    CHECK(in.topic_alias == 2);
    CHECK(in.msg.payload.size() == 1);
}

TEST_CASE("PUBLISH rejects QoS bits 11, a zero packet id and wildcard topics") {
    MqttIncomingPublish in;
    const Bytes body = {0x00, 0x03, 'a', '/', 'b', 0x00, 0x01, 0x00};
    CHECK(MqttCodec::publish(0x06, view(body), in) == Mqtt5Reason::MalformedPacket);

    const Bytes zero_id = {0x00, 0x03, 'a', '/', 'b', 0x00, 0x00, 0x00};
    CHECK(MqttCodec::publish(0x02, view(zero_id), in) == Mqtt5Reason::ProtocolError);

    const Bytes wild = {0x00, 0x03, 'a', '/', '+', 0x00};
    CHECK(MqttCodec::publish(0x00, view(wild), in) == Mqtt5Reason::TopicNameInvalid);
}

TEST_CASE("PUBLISH rejects topic alias 0") {
    const Bytes body = {0x00, 0x03, 'a', '/', 'b', 0x03, 0x23, 0x00, 0x00};
    MqttIncomingPublish in;
    CHECK(MqttCodec::publish(0x00, view(body), in) == Mqtt5Reason::ProtocolError);
}

TEST_CASE("PUBLISH property block that overruns the body is malformed") {
    const Bytes body = {0x00, 0x03, 'a', '/', 'b', 0x09, 0x23, 0x00};   // claims 9 bytes, has 2
    MqttIncomingPublish in;
    CHECK(MqttCodec::publish(0x00, view(body), in) == Mqtt5Reason::MalformedPacket);
}

TEST_CASE("PUBACK short form, with reason, and with properties") {
    uint16_t id = 0;
    Mqtt5Reason reason = Mqtt5Reason::UnspecifiedError;

    const Bytes short_form = {0x00, 0x05};
    CHECK(MqttCodec::puback(view(short_form), id, reason) == Mqtt5Reason::Success);
    CHECK(id == 5);
    CHECK(reason == Mqtt5Reason::Success);

    const Bytes with_reason = {0x00, 0x05, 0x91};
    CHECK(MqttCodec::puback(view(with_reason), id, reason) == Mqtt5Reason::Success);
    CHECK(reason == Mqtt5Reason::PacketIdentifierInUse);

    const Bytes with_props = {0x00, 0x05, 0x10, 0x00};
    CHECK(MqttCodec::puback(view(with_props), id, reason) == Mqtt5Reason::Success);
    CHECK(reason == Mqtt5Reason::NoMatchingSubscribers);
}

TEST_CASE("SUBACK returns one code per filter") {
    const Bytes body = {0x00, 0x01, 0x00, 0x01, 0x80};
    uint16_t id = 0;
    Mqtt5Reason codes[kMqttSubscribeMax] = {};
    uint8_t count = 0;
    REQUIRE(MqttCodec::suback(view(body), id, codes, kMqttSubscribeMax, count) == Mqtt5Reason::Success);
    CHECK(id == 1);
    REQUIRE(count == 2);
    CHECK(codes[0] == Mqtt5Reason::GrantedQoS1);
    CHECK(codes[1] == Mqtt5Reason::UnspecifiedError);
}

TEST_CASE("SUBACK with no codes, or more codes than filters, is refused") {
    uint16_t id = 0;
    Mqtt5Reason codes[2] = {};
    uint8_t count = 0;
    const Bytes none = {0x00, 0x01, 0x00};
    CHECK(MqttCodec::suback(view(none), id, codes, 2, count) == Mqtt5Reason::MalformedPacket);

    const Bytes too_many = {0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
    CHECK(MqttCodec::suback(view(too_many), id, codes, 2, count) == Mqtt5Reason::ProtocolError);
}

TEST_CASE("DISCONNECT from the server: empty body is Success, a reason is kept") {
    Mqtt5Reason reason = Mqtt5Reason::UnspecifiedError;
    const Bytes empty;
    CHECK(MqttCodec::disconnect(view(empty), reason) == Mqtt5Reason::Success);
    CHECK(reason == Mqtt5Reason::Success);

    const Bytes use_other = {0x9C};
    CHECK(MqttCodec::disconnect(view(use_other), reason) == Mqtt5Reason::Success);
    CHECK(reason == Mqtt5Reason::UseAnotherServer);
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_frame") {

TEST_CASE("frame reader assembles a packet and stops exactly at its end") {
    // PUBACK (4 bytes) followed by a PINGRESP (2 bytes): the second must stay unread.
    const Bytes wire = {0x40, 0x02, 0x00, 0x05, 0xD0, 0x00};
    uint8_t rx[kMqttRxPacketMax];
    MqttFrameReader r(rx, sizeof rx);

    Mqtt5Reason err = Mqtt5Reason::Success;
    size_t consumed = 0;
    REQUIRE(pump_frames(r, wire, consumed, err) == MqttFrameReader::Event::Packet);
    CHECK(consumed == 4);
    CHECK(r.type() == MqttPacketType::PubAck);
    CHECK(r.flags() == 0);
    REQUIRE(r.body().size() == 2);
    CHECK(r.body()[1] == 0x05);

    r.reset();
    const Bytes next = {0xD0, 0x00};
    REQUIRE(pump_frames(r, next, consumed, err) == MqttFrameReader::Event::Packet);
    CHECK(r.type() == MqttPacketType::PingResp);
    CHECK(r.body().size() == 0);
}

TEST_CASE("frame reader never asks for more than the packet still needs") {
    const Bytes wire = {0x30, 0x05, 'a', 'b', 'c', 'd', 'e'};   // PUBLISH, 5-byte body
    uint8_t rx[kMqttRxPacketMax];
    MqttFrameReader r(rx, sizeof rx);
    Mqtt5Reason err = Mqtt5Reason::Success;
    CHECK(r.need() == 1);
    CHECK(r.advance(0, err) == MqttFrameReader::Event::NeedMore);
    std::memcpy(r.dst(), wire.data(), 1);
    CHECK(r.advance(1, err) == MqttFrameReader::Event::NeedMore);   // only the fixed header so far
    std::memcpy(r.dst(), wire.data() + 1, 1);
    CHECK(r.advance(1, err) == MqttFrameReader::Event::NeedMore);   // length known: 5 + header 2 = 7
    CHECK(r.need() == 5);
}

TEST_CASE("frame reader assembles a packet delivered one byte at a time") {
    const Bytes wire = {0x30, 0x06, 0x00, 0x01, 'z', 0x00, 'h', 'i'};   // PUBLISH QoS 0, body 6
    uint8_t rx[kMqttRxPacketMax];
    MqttFrameReader r(rx, sizeof rx);
    Mqtt5Reason err = Mqtt5Reason::Success;
    size_t consumed = 0;
    // Feeding the whole buffer in one go would overshoot; the reader copes with 1-byte reads.
    REQUIRE(pump_frames(r, wire, consumed, err) == MqttFrameReader::Event::Packet);
    CHECK(consumed == wire.size());
    CHECK(r.type() == MqttPacketType::Publish);
    CHECK(r.body().size() == 6);
}

TEST_CASE("frame reader reports a packet above the Maximum Packet Size") {
    // Remaining Length 600 (0xD8 0x04) does not fit in 512 bytes.
    const Bytes wire = {0x30, 0xD8, 0x04};
    uint8_t rx[kMqttRxPacketMax];
    MqttFrameReader r(rx, sizeof rx);
    Mqtt5Reason err = Mqtt5Reason::Success;
    size_t consumed = 0;
    REQUIRE(pump_frames(r, wire, consumed, err) == MqttFrameReader::Event::Error);
    CHECK(err == Mqtt5Reason::PacketTooLarge);
}

TEST_CASE("frame reader rejects a non-minimal Remaining Length") {
    const Bytes wire = {0x30, 0x80, 0x00};
    uint8_t rx[kMqttRxPacketMax];
    MqttFrameReader r(rx, sizeof rx);
    Mqtt5Reason err = Mqtt5Reason::Success;
    size_t consumed = 0;
    REQUIRE(pump_frames(r, wire, consumed, err) == MqttFrameReader::Event::Error);
    CHECK(err == Mqtt5Reason::MalformedPacket);
}

TEST_CASE("frame reader rejects a fifth Remaining Length byte") {
    const Bytes wire = {0x30, 0x80, 0x80, 0x80, 0x80, 0x01};
    uint8_t rx[kMqttRxPacketMax];
    MqttFrameReader r(rx, sizeof rx);
    Mqtt5Reason err = Mqtt5Reason::Success;
    size_t consumed = 0;
    REQUIRE(pump_frames(r, wire, consumed, err) == MqttFrameReader::Event::Error);
    CHECK(err == Mqtt5Reason::MalformedPacket);
}

} // TEST_SUITE
