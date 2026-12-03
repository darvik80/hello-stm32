//------------------------------------------------------------------------------
/**
 * @file mqtt_client_test.cpp
 * @brief Host tests for the MQTT 5.0 client over a scripted byte stream.
 *
 * The ByteStream is a fake that replays scripted server bytes and records what the
 * client writes. Time is a fake clock: a read that finds nothing advances it by the
 * requested timeout, so timeouts, keep-alive and retransmission run instantly and
 * deterministically.
 */
#include <doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "byte_stream.h"
#include "mqtt/mqtt_client.h"
#include "mqtt/mqtt_codec.h"

namespace {

using Bytes = std::vector<uint8_t>;

uint32_t g_now = 0;
uint32_t fake_now() { return g_now; }

/// Byte stream that replays a script and records every write.
class FakeStream final : public ByteStream {
public:
    bool open(etl::string_view, uint16_t, uint32_t) override
    {
        ++opens;
        return open_ok;
    }

    void close() override { ++closes; }

    int read(uint8_t* dst, size_t cap, uint32_t timeout_ms) override
    {
        if (read_fails) return -1;
        if (pos >= in.size()) {
            g_now += timeout_ms;          // nothing arrived: time passes while we wait
            return 0;
        }
        size_t n = in.size() - pos;
        if (n > cap)   n = cap;
        if (n > chunk) n = chunk;
        std::memcpy(dst, in.data() + pos, n);
        pos += n;
        return static_cast<int>(n);
    }

    bool write(const uint8_t* head, size_t head_len, const uint8_t* tail, size_t tail_len) override
    {
        if (write_fails) return false;
        out.insert(out.end(), head, head + head_len);
        if (tail_len) out.insert(out.end(), tail, tail + tail_len);
        ++writes;
        if (after_write) after_write(*this, writes);
        return true;
    }

    void push(const Bytes& b) { in.insert(in.end(), b.begin(), b.end()); }

    Bytes in;
    Bytes out;
    size_t pos        = 0;
    size_t chunk      = SIZE_MAX;   ///< Most bytes one read may return.
    bool   open_ok    = true;
    bool   read_fails = false;
    bool   write_fails = false;
    int    opens  = 0;
    int    closes = 0;
    int    writes = 0;
    std::function<void(FakeStream&, int)> after_write;   ///< Runs after each write, with its index.
};

/// Remembers every PUBLISH the client delivers, and what a nested call returned.
struct Recorder {
    MqttClient* client = nullptr;
    std::vector<std::string> topics;
    std::vector<std::string> payloads;
    int calls = 0;
    MqttStatus nested_publish = MqttStatus::Ok;
    MqttStatus nested_poll    = MqttStatus::Ok;

    void on_publish(const Mqtt5Publish& m)
    {
        ++calls;
        topics.emplace_back(m.topic.data(), m.topic.size());
        payloads.emplace_back(m.payload.size() ? reinterpret_cast<const char*>(m.payload.data()) : "",
                              m.payload.size());
        if (client) {
            Mqtt5Publish nested;
            nested.topic   = etl::string_view("z");
            nested_publish = client->publish(nested).status;
            nested_poll    = client->poll(0);
        }
    }
};

Mqtt5PublishCallback make_callback(Recorder& r)
{
    return Mqtt5PublishCallback::create<Recorder, &Recorder::on_publish>(r);
}

/// CONNACK, success, no properties.
Bytes connack_ok() { return {0x20, 0x03, 0x00, 0x00, 0x00}; }

/// CONNACK, success, Server Keep Alive = @p seconds.
Bytes connack_server_keep_alive(uint8_t seconds) { return {0x20, 0x06, 0x00, 0x00, 0x03, 0x13, 0x00, seconds}; }

/// Count occurrences of the two-byte sequence @p a @p b in @p v.
size_t count_pair(const Bytes& v, uint8_t a, uint8_t b)
{
    size_t n = 0;
    for (size_t i = 0; i + 1 < v.size(); ++i)
        if (v[i] == a && v[i + 1] == b) ++n;
    return n;
}

/// Count PINGREQs written at or after offset @p from.
size_t pings_from(const Bytes& out, size_t from)
{
    return count_pair(Bytes(out.begin() + static_cast<long>(from), out.end()), 0xC0, 0x00);
}

/// True when @p v ends with @p tail.
bool ends_with(const Bytes& v, const Bytes& tail)
{
    if (tail.size() > v.size()) return false;
    return std::equal(tail.begin(), tail.end(), v.end() - static_cast<long>(tail.size()));
}

Mqtt5Connect basic_connect(uint16_t keep_alive_s = 60)
{
    Mqtt5Connect c;
    c.client_id     = etl::string_view("c");
    c.keep_alive_s  = keep_alive_s;
    return c;
}

/// Run poll() until it returns something other than Ok, or @p max calls pass.
MqttStatus poll_n(MqttClient& c, int max, uint32_t timeout_ms)
{
    MqttStatus st = MqttStatus::Ok;
    for (int i = 0; i < max; ++i) {
        st = c.poll(timeout_ms);
        if (st != MqttStatus::Ok) break;
    }
    return st;
}

struct Fixture {
    FakeStream s;
    MqttClient client{s, fake_now};

    Fixture()
    {
        g_now = 1000;
        s.push(connack_ok());
    }

    /// Connect and remember where the CONNECT bytes end, so later checks can ignore them.
    void connect(uint16_t keep_alive_s = 60)
    {
        const Mqtt5ConnAck r = client.connect(etl::string_view("broker"), 1883, basic_connect(keep_alive_s));
        REQUIRE(r.status == MqttStatus::Ok);
        base = s.out.size();
    }

    size_t base = 0;   ///< Offset in s.out just after CONNECT.
};

} // namespace

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_client_connect") {

TEST_CASE("CONNECT is written, CONNACK success marks the client connected") {
    Fixture f;
    const Mqtt5ConnAck r = f.client.connect(etl::string_view("broker"), 1883, basic_connect());
    CHECK(r.status == MqttStatus::Ok);
    CHECK(r.reason == Mqtt5Reason::Success);
    CHECK_FALSE(r.session_present);
    CHECK(f.client.connected());
    CHECK(f.s.opens == 1);
    REQUIRE(f.s.out.size() > 2);
    CHECK(f.s.out[0] == 0x10);                       // CONNECT
}

TEST_CASE("CONNACK with a reason of 0x80 or more is a rejection and closes the link") {
    Fixture f;
    f.s.in = {0x20, 0x03, 0x00, 0x85, 0x00};          // Client Identifier not valid
    const Mqtt5ConnAck r = f.client.connect(etl::string_view("broker"), 1883, basic_connect());
    CHECK(r.status == MqttStatus::Rejected);
    CHECK(r.reason == Mqtt5Reason::ClientIdentifierNotValid);
    CHECK_FALSE(f.client.connected());
    CHECK(f.s.closes >= 1);
}

TEST_CASE("no CONNACK within the timeout is a Timeout") {
    Fixture f;
    f.s.in.clear();
    const uint32_t before = g_now;
    const Mqtt5ConnAck r = f.client.connect(etl::string_view("broker"), 1883, basic_connect(), 3000);
    CHECK(r.status == MqttStatus::Timeout);
    CHECK(g_now - before >= 3000);
    CHECK_FALSE(f.client.connected());
}

TEST_CASE("a failing open is a ConnectionLost and nothing is written") {
    Fixture f;
    f.s.open_ok = false;
    const Mqtt5ConnAck r = f.client.connect(etl::string_view("broker"), 1883, basic_connect());
    CHECK(r.status == MqttStatus::ConnectionLost);
    CHECK(f.s.out.empty());
}

TEST_CASE("a packet other than CONNACK before CONNACK is a protocol error") {
    Fixture f;
    f.s.in = {0xD0, 0x00};                            // PINGRESP first
    const Mqtt5ConnAck r = f.client.connect(etl::string_view("broker"), 1883, basic_connect());
    CHECK(r.status == MqttStatus::ProtocolError);
    CHECK_FALSE(f.client.connected());
}

TEST_CASE("the server's Server Keep Alive overrides the requested one") {
    Fixture f;
    f.s.in = connack_server_keep_alive(10);
    f.client.connect(etl::string_view("broker"), 1883, basic_connect(60));
    const size_t base = f.s.out.size();
    // With a 10 s keep-alive the client must ping after 10 s of silence, long before 60 s.
    poll_n(f.client, 2, 10000);
    CHECK(pings_from(f.s.out, base) == 1);
}

TEST_CASE("CONNACK maximum QoS and topic alias maximum are remembered") {
    Fixture f;
    f.s.in = {0x20, 0x05, 0x00, 0x00, 0x02, 0x24, 0x00};   // Maximum QoS 0
    f.client.connect(etl::string_view("broker"), 1883, basic_connect());
    Mqtt5Publish m;
    m.topic   = etl::string_view("a/b");
    m.qos     = Mqtt5Qos::AtLeastOnce;
    m.payload = etl::span<const uint8_t>();
    const Mqtt5PublishResult r = f.client.publish(m);
    CHECK(r.status == MqttStatus::Rejected);
    CHECK(r.reason == Mqtt5Reason::QoSNotSupported);
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_client_publish") {

TEST_CASE("QoS 0 publish is written and returns at once") {
    Fixture f;
    f.connect();
    const size_t before = f.s.out.size();

    const uint8_t body[] = {1, 2, 3};
    Mqtt5Publish m;
    m.topic   = etl::string_view("a/b");
    m.payload = etl::span<const uint8_t>(body, 3);
    const Mqtt5PublishResult r = f.client.publish(m);
    CHECK(r.status == MqttStatus::Ok);

    const Bytes want = {0x30, 0x09, 0x00, 0x03, 'a', '/', 'b', 0x00, 0x01, 0x02, 0x03};
    CHECK(Bytes(f.s.out.begin() + static_cast<long>(before), f.s.out.end()) == want);
}

TEST_CASE("QoS 1 publish waits for PUBACK with the packet id") {
    Fixture f;
    f.connect();
    f.s.push({0x40, 0x02, 0x00, 0x01});               // PUBACK for id 1

    const uint8_t body[] = {'x'};
    Mqtt5Publish m;
    m.topic   = etl::string_view("t");
    m.qos     = Mqtt5Qos::AtLeastOnce;
    m.payload = etl::span<const uint8_t>(body, 1);
    const Mqtt5PublishResult r = f.client.publish(m);
    CHECK(r.status == MqttStatus::Ok);
    CHECK(r.reason == Mqtt5Reason::Success);

    // PUBLISH QoS 1, topic "t", packet id 1, payload 'x' (remaining 7).
    const Bytes want = {0x32, 0x07, 0x00, 0x01, 't', 0x00, 0x01, 0x00, 'x'};
    CHECK(ends_with(f.s.out, want));
}

TEST_CASE("a PUBACK for another id is ignored while waiting") {
    Fixture f;
    f.connect();
    f.s.push({0x40, 0x02, 0x00, 0x4D});               // PUBACK for id 77
    f.s.push({0x40, 0x02, 0x00, 0x01});               // then the right one

    const uint8_t body[] = {'x'};
    Mqtt5Publish m;
    m.topic   = etl::string_view("t");
    m.qos     = Mqtt5Qos::AtLeastOnce;
    m.payload = etl::span<const uint8_t>(body, 1);
    CHECK(f.client.publish(m).status == MqttStatus::Ok);
}

TEST_CASE("PUBACK with a failure reason is reported as Rejected") {
    Fixture f;
    f.connect();
    f.s.push({0x40, 0x03, 0x00, 0x01, 0x97});         // Quota exceeded

    Mqtt5Publish m;
    m.topic = etl::string_view("t");
    m.qos   = Mqtt5Qos::AtLeastOnce;
    const Mqtt5PublishResult r = f.client.publish(m);
    CHECK(r.status == MqttStatus::Rejected);
    CHECK(r.reason == Mqtt5Reason::QuotaExceeded);
}

TEST_CASE("unacknowledged QoS 1 is retransmitted once with DUP, then the link is closed") {
    Fixture f;
    f.connect();
    const size_t before = f.s.out.size();

    Mqtt5Publish m;
    m.topic = etl::string_view("t");
    m.qos   = Mqtt5Qos::AtLeastOnce;
    const Mqtt5PublishResult r = f.client.publish(m);
    CHECK(r.status == MqttStatus::Timeout);
    CHECK_FALSE(f.client.connected());
    CHECK(f.s.closes >= 1);

    // Two identical PUBLISH packets; only the DUP bit (0x08) differs.
    const Bytes out(f.s.out.begin() + static_cast<long>(before), f.s.out.end());
    REQUIRE(out.size() % 2 == 0);
    const size_t len = out.size() / 2;
    CHECK(out[0] == 0x32);
    CHECK(out[len] == 0x3A);
    CHECK(Bytes(out.begin() + 1, out.begin() + static_cast<long>(len))
       == Bytes(out.begin() + static_cast<long>(len) + 1, out.end()));
}

TEST_CASE("the idle callback runs in short slices while a PUBACK is awaited") {
    Fixture f;
    f.connect();
    static int idle_calls = 0;
    idle_calls = 0;
    f.client.set_idle_callback([] { ++idle_calls; });

    Mqtt5Publish m;
    m.topic = etl::string_view("t");
    m.qos   = Mqtt5Qos::AtLeastOnce;
    const Mqtt5PublishResult r = f.client.publish(m);
    CHECK(r.status == MqttStatus::Timeout);
    // 2 x 5000 ms of waiting in slices of at most kMqttIdleSliceMs (20 ms).
    CHECK(idle_calls >= 2 * 5000 / static_cast<int>(kMqttIdleSliceMs) - 2);
    f.client.set_idle_callback(nullptr);
}

TEST_CASE("a PUBACK that arrives after the retransmission still completes the publish") {
    Fixture f;
    f.connect();
    f.s.writes = 0;                                  // count from the PUBLISH on
    // The first write is the original PUBLISH. The second (the DUP copy) is answered.
    f.s.after_write = [](FakeStream& s, int index) {
        if (index == 2) s.push({0x40, 0x02, 0x00, 0x01});
    };

    Mqtt5Publish m;
    m.topic = etl::string_view("t");
    m.qos   = Mqtt5Qos::AtLeastOnce;
    const Mqtt5PublishResult r = f.client.publish(m);
    CHECK(r.status == MqttStatus::Ok);
    CHECK(f.client.connected());
}

TEST_CASE("a second topic is sent with an alias, the next time only the alias") {
    Fixture f;
    f.s.in = {0x20, 0x06, 0x00, 0x00, 0x03, 0x22, 0x00, 0x04};   // Topic Alias Maximum 4
    f.client.connect(etl::string_view("broker"), 1883, basic_connect());
    const size_t before = f.s.out.size();

    const uint8_t x[] = {'x'};
    const uint8_t y[] = {'y'};
    Mqtt5Publish m;
    m.topic   = etl::string_view("a/b");
    m.payload = etl::span<const uint8_t>(x, 1);
    CHECK(f.client.publish(m).status == MqttStatus::Ok);
    m.payload = etl::span<const uint8_t>(y, 1);
    CHECK(f.client.publish(m).status == MqttStatus::Ok);

    // First: topic "a/b" plus alias 1. Second: empty topic, alias 1.
    const Bytes want = {0x30, 0x0A, 0x00, 0x03, 'a', '/', 'b', 0x03, 0x23, 0x00, 0x01, 'x',
                        0x30, 0x07, 0x00, 0x00, 0x03, 0x23, 0x00, 0x01, 'y'};
    CHECK(Bytes(f.s.out.begin() + static_cast<long>(before), f.s.out.end()) == want);
}

TEST_CASE("publish refuses wildcards and QoS 2 without sending anything") {
    Fixture f;
    f.connect();
    const size_t before = f.s.out.size();
    Mqtt5Publish m;
    m.topic = etl::string_view("a/+");
    CHECK(f.client.publish(m).status == MqttStatus::InvalidArgument);

    m.topic = etl::string_view("a");
    m.qos   = Mqtt5Qos::ExactlyOnce;
    CHECK(f.client.publish(m).status == MqttStatus::InvalidArgument);
    CHECK(f.s.out.size() == before);
}

TEST_CASE("a publish larger than the server's Maximum Packet Size is refused locally") {
    Fixture f;
    f.s.in = {0x20, 0x08, 0x00, 0x00, 0x05, 0x27, 0x00, 0x00, 0x00, 0x14};   // Maximum Packet Size 20
    f.client.connect(etl::string_view("broker"), 1883, basic_connect());
    const size_t before = f.s.out.size();

    const uint8_t body[30] = {};
    Mqtt5Publish m;
    m.topic   = etl::string_view("a/b");
    m.payload = etl::span<const uint8_t>(body, sizeof body);
    CHECK(f.client.publish(m).status == MqttStatus::PacketTooLarge);
    CHECK(f.s.out.size() == before);
    CHECK(f.client.connected());
}

TEST_CASE("publish before connect is NotConnected") {
    Fixture f;
    Mqtt5Publish m;
    m.topic = etl::string_view("a");
    CHECK(f.client.publish(m).status == MqttStatus::NotConnected);
}

TEST_CASE("a write failure during publish is ConnectionLost") {
    Fixture f;
    f.connect();
    f.s.write_fails = true;
    Mqtt5Publish m;
    m.topic = etl::string_view("a");
    CHECK(f.client.publish(m).status == MqttStatus::ConnectionLost);
    CHECK_FALSE(f.client.connected());
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_client_receive") {

TEST_CASE("inbound QoS 0 PUBLISH is delivered without an acknowledgement") {
    Fixture f;
    f.connect();
    Recorder rec;
    f.client.set_publish_callback(make_callback(rec));
    const size_t before = f.s.out.size();

    f.s.push({0x30, 0x06, 0x00, 0x01, 'z', 0x00, 'h', 'i'});
    poll_n(f.client, 4, 0);
    REQUIRE(rec.calls == 1);
    CHECK(rec.topics[0] == "z");
    CHECK(rec.payloads[0] == "hi");
    CHECK(f.s.out.size() == before);
}

TEST_CASE("inbound QoS 1 PUBLISH is acknowledged with PUBACK after delivery") {
    Fixture f;
    f.connect();
    Recorder rec;
    f.client.set_publish_callback(make_callback(rec));

    f.s.push({0x32, 0x07, 0x00, 0x01, 't', 0x00, 0x09, 0x00, 'x'});   // packet id 9
    poll_n(f.client, 4, 0);
    REQUIRE(rec.calls == 1);
    CHECK(rec.payloads[0] == "x");
    CHECK(ends_with(f.s.out, {0x40, 0x02, 0x00, 0x09}));
}

TEST_CASE("inbound topic aliases define and then reuse a topic") {
    Fixture f;
    f.connect();
    Recorder rec;
    f.client.set_publish_callback(make_callback(rec));

    // Defines alias 1 = "a/b".
    f.s.push({0x30, 0x0A, 0x00, 0x03, 'a', '/', 'b', 0x03, 0x23, 0x00, 0x01, '1'});
    // Uses alias 1 with an empty topic.
    f.s.push({0x30, 0x07, 0x00, 0x00, 0x03, 0x23, 0x00, 0x01, '2'});
    poll_n(f.client, 8, 0);
    REQUIRE(rec.calls == 2);
    CHECK(rec.topics[0] == "a/b");
    CHECK(rec.topics[1] == "a/b");
    CHECK(rec.payloads[1] == "2");
    CHECK(f.client.connected());
}

TEST_CASE("an empty topic with an unknown alias is a protocol error") {
    Fixture f;
    f.connect();
    Recorder rec;
    f.client.set_publish_callback(make_callback(rec));

    f.s.push({0x30, 0x06, 0x00, 0x00, 0x03, 0x23, 0x00, 0x02});
    const MqttStatus st = poll_n(f.client, 4, 0);
    CHECK(st == MqttStatus::ProtocolError);
    CHECK(rec.calls == 0);
    CHECK(ends_with(f.s.out, {0xE0, 0x01, 0x94}));    // DISCONNECT: Topic Alias Invalid
    CHECK_FALSE(f.client.connected());
}

TEST_CASE("inbound QoS 2 closes the link with QoS Not Supported") {
    Fixture f;
    f.connect();
    f.s.push({0x34, 0x06, 0x00, 0x01, 'a', 0x00, 0x01, 0x00});
    const MqttStatus st = poll_n(f.client, 4, 0);
    CHECK(st == MqttStatus::ProtocolError);
    CHECK(ends_with(f.s.out, {0xE0, 0x01, 0x9B}));
}

TEST_CASE("an inbound packet above the Maximum Packet Size closes the link with Packet Too Large") {
    Fixture f;
    f.connect();
    f.s.push({0x30, 0xD8, 0x04});                    // Remaining Length 600
    const MqttStatus st = poll_n(f.client, 4, 0);
    CHECK(st == MqttStatus::ProtocolError);
    CHECK(ends_with(f.s.out, {0xE0, 0x01, 0x95}));
}

TEST_CASE("a server packet that must never arrive is a protocol error") {
    Fixture f;
    f.connect();
    f.s.push({0xC0, 0x00});                          // PINGREQ from the server
    CHECK(poll_n(f.client, 4, 0) == MqttStatus::ProtocolError);
    CHECK(ends_with(f.s.out, {0xE0, 0x01, 0x82}));
}

TEST_CASE("a DISCONNECT from the server ends the session") {
    Fixture f;
    f.connect();
    f.s.push({0xE0, 0x00});
    CHECK(poll_n(f.client, 4, 0) == MqttStatus::ConnectionLost);
    CHECK_FALSE(f.client.connected());
}

TEST_CASE("packets split across reads are reassembled") {
    Fixture f;
    f.connect();
    Recorder rec;
    f.client.set_publish_callback(make_callback(rec));
    f.s.chunk = 1;                                   // one byte per read
    f.s.push({0x30, 0x06, 0x00, 0x01, 'z', 0x00, 'h', 'i'});
    poll_n(f.client, 16, 0);
    REQUIRE(rec.calls == 1);
    CHECK(rec.payloads[0] == "hi");
}

TEST_CASE("a delivered message may not re-enter publish or poll") {
    Fixture f;
    f.connect();
    Recorder rec;
    rec.client = &f.client;
    f.client.set_publish_callback(make_callback(rec));
    f.s.push({0x30, 0x06, 0x00, 0x01, 'z', 0x00, 'h', 'i'});
    poll_n(f.client, 4, 0);
    REQUIRE(rec.calls == 1);
    CHECK(rec.nested_publish == MqttStatus::Busy);
    CHECK(rec.nested_poll == MqttStatus::Busy);
    CHECK(f.client.connected());
}

TEST_CASE("a PUBLISH arriving while publish waits for PUBACK is delivered and the PUBACK still matches") {
    Fixture f;
    f.connect();
    Recorder rec;
    f.client.set_publish_callback(make_callback(rec));
    // Inbound QoS 1 (id 3) first, then our own acknowledgement (id 1).
    f.s.push({0x32, 0x07, 0x00, 0x01, 't', 0x00, 0x03, 0x00, 'x'});
    f.s.push({0x40, 0x02, 0x00, 0x01});

    const size_t before = f.s.out.size();
    Mqtt5Publish m;
    m.topic   = etl::string_view("t");
    m.qos     = Mqtt5Qos::AtLeastOnce;
    m.payload = etl::span<const uint8_t>();
    CHECK(f.client.publish(m).status == MqttStatus::Ok);
    CHECK(rec.calls == 1);

    // Our PUBLISH (id 1) is intact, followed by the PUBACK for the inbound id 3.
    Bytes want = {0x32, 0x06, 0x00, 0x01, 't', 0x00, 0x01, 0x00,
                  0x40, 0x02, 0x00, 0x03};
    CHECK(Bytes(f.s.out.begin() + static_cast<long>(before), f.s.out.end()) == want);
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_client_keepalive") {

TEST_CASE("PINGREQ goes out after one keep-alive interval of silence") {
    Fixture f;
    f.connect(2);                                    // CONNACK at t=1000, last write at 1000
    // Each poll of an empty link waits 1 s. The ping is due at t=3000, the third poll.
    poll_n(f.client, 2, 1000);
    CHECK(pings_from(f.s.out, f.base) == 0);
    poll_n(f.client, 1, 1000);
    CHECK(pings_from(f.s.out, f.base) == 1);
    CHECK(f.client.connected());
}

TEST_CASE("a PINGRESP keeps the session alive across several intervals") {
    Fixture f;
    f.connect(2);
    const uint32_t start = g_now;
    bool answered = false;
    while (g_now - start < 10000 && f.client.connected()) {
        f.client.poll(500);
        if (!answered && pings_from(f.s.out, f.base) > 0) {
            f.s.push({0xD0, 0x00});                  // answer the PINGREQ
            answered = true;
        }
        if (answered && pings_from(f.s.out, f.base) > 1) break;
    }
    CHECK(f.client.connected());
    CHECK(pings_from(f.s.out, f.base) >= 2);
}

TEST_CASE("no PINGRESP within the keep-alive interval closes the link") {
    Fixture f;
    f.connect(2);
    const uint32_t start = g_now;
    MqttStatus st = MqttStatus::Ok;
    while (g_now - start < 20000 && f.client.connected()) {
        st = f.client.poll(500);
        if (st != MqttStatus::Ok) break;
    }
    CHECK_FALSE(f.client.connected());
    CHECK(st == MqttStatus::Timeout);
}

TEST_CASE("any traffic the client sends resets the keep-alive clock") {
    Fixture f;
    f.connect(2);
    // Publish at 1.5 s; the next PINGREQ is then due at 3.5 s rather than at 2 s.
    poll_n(f.client, 1, 1500);
    const uint8_t body[] = {'x'};
    Mqtt5Publish m;
    m.topic   = etl::string_view("a");
    m.payload = etl::span<const uint8_t>(body, 1);
    REQUIRE(f.client.publish(m).status == MqttStatus::Ok);
    const size_t before = f.s.out.size();
    poll_n(f.client, 1, 1000);                       // now at 2.5 s: no ping yet
    CHECK(count_pair(Bytes(f.s.out.begin() + static_cast<long>(before), f.s.out.end()), 0xC0, 0x00) == 0);
}

TEST_CASE("keep-alive set to 0 never pings") {
    Fixture f;
    f.connect(0);
    const size_t before = f.s.out.size();
    poll_n(f.client, 3, 60000);
    CHECK(count_pair(Bytes(f.s.out.begin() + static_cast<long>(before), f.s.out.end()), 0xC0, 0x00) == 0);
    CHECK(f.client.connected());
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_client_subscribe") {

TEST_CASE("SUBSCRIBE returns the SUBACK reason code for the filter") {
    Fixture f;
    f.connect();
    f.s.push({0x90, 0x04, 0x00, 0x01, 0x00, 0x01});  // id 1, granted QoS 1

    const Mqtt5Subscription subs[] = {{etl::string_view("a/#"), Mqtt5Qos::AtLeastOnce}};
    const Mqtt5SubAck r = f.client.subscribe(Mqtt5Subscribe{etl::span<const Mqtt5Subscription>(subs, 1)});
    CHECK(r.status == MqttStatus::Ok);
    REQUIRE(r.count == 1);
    CHECK(r.codes[0] == Mqtt5Reason::GrantedQoS1);
    CHECK(ends_with(f.s.out, {0x82, 0x09, 0x00, 0x01, 0x00, 0x00, 0x03, 'a', '/', '#', 0x01}));
}

TEST_CASE("SUBACK with a different number of codes than filters is a protocol error") {
    Fixture f;
    f.connect();
    f.s.push({0x90, 0x05, 0x00, 0x01, 0x00, 0x01, 0x01});   // two codes for one filter

    const Mqtt5Subscription subs[] = {{etl::string_view("a"), Mqtt5Qos::AtMostOnce}};
    const Mqtt5SubAck r = f.client.subscribe(Mqtt5Subscribe{etl::span<const Mqtt5Subscription>(subs, 1)});
    CHECK(r.status == MqttStatus::ProtocolError);
    CHECK_FALSE(f.client.connected());
}

TEST_CASE("a failing filter code is returned as a code, not as a status") {
    Fixture f;
    f.connect();
    f.s.push({0x90, 0x04, 0x00, 0x01, 0x00, 0x8F});   // Topic Filter Invalid

    const Mqtt5Subscription subs[] = {{etl::string_view("a"), Mqtt5Qos::AtMostOnce}};
    const Mqtt5SubAck r = f.client.subscribe(Mqtt5Subscribe{etl::span<const Mqtt5Subscription>(subs, 1)});
    CHECK(r.status == MqttStatus::Ok);
    REQUIRE(r.count == 1);
    CHECK(r.codes[0] == Mqtt5Reason::TopicFilterInvalid);
}

TEST_CASE("UNSUBSCRIBE waits for UNSUBACK") {
    Fixture f;
    f.connect();
    f.s.push({0xB0, 0x04, 0x00, 0x01, 0x00, 0x00});   // UNSUBACK id 1, success

    const Mqtt5Subscription subs[] = {{etl::string_view("a/#"), Mqtt5Qos::AtMostOnce}};
    const Mqtt5SubAck r = f.client.unsubscribe(Mqtt5Unsubscribe{etl::span<const Mqtt5Subscription>(subs, 1)});
    CHECK(r.status == MqttStatus::Ok);
    REQUIRE(r.count == 1);
    CHECK(r.codes[0] == Mqtt5Reason::Success);
}

TEST_CASE("subscribe with no filters or too many is refused locally") {
    Fixture f;
    f.connect();
    CHECK(f.client.subscribe(Mqtt5Subscribe{}).status == MqttStatus::InvalidArgument);

    Mqtt5Subscription many[kMqttSubscribeMax + 1];
    for (auto& s : many) s.topic_filter = etl::string_view("a");
    CHECK(f.client.subscribe(Mqtt5Subscribe{etl::span<const Mqtt5Subscription>(many, kMqttSubscribeMax + 1)}).status
          == MqttStatus::InvalidArgument);
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("mqtt_client_disconnect") {

TEST_CASE("disconnect sends DISCONNECT and closes the link") {
    Fixture f;
    f.connect();
    CHECK(f.client.disconnect() == MqttStatus::Ok);
    CHECK(ends_with(f.s.out, {0xE0, 0x00}));
    CHECK_FALSE(f.client.connected());
    CHECK(f.s.closes >= 1);
}

TEST_CASE("disconnect when not connected is NotConnected") {
    Fixture f;
    CHECK(f.client.disconnect() == MqttStatus::NotConnected);
}

} // TEST_SUITE
