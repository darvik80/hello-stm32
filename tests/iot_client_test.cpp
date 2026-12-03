//------------------------------------------------------------------------------
/**
 * @file iot_client_test.cpp
 * @brief Host tests for Cogitor IoT protocol v1 (topics, JSON, RPC, IotClient).
 */
#include <doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "byte_stream.h"
#include "esp-at/esp_at_ipd.h"
#include "iot/iot_client.h"
#include "iot/iot_device_info.h"
#include "iot/iot_json.h"
#include "iot/iot_log_sink.h"
#include "iot/iot_metrics.h"
#include "iot/iot_ntp.h"
#include "iot/iot_rpc.h"
#include "iot/iot_topics.h"
#include "mqtt/mqtt_codec.h"

namespace {

using namespace cogitor::iot;
using Bytes = std::vector<uint8_t>;

uint32_t g_iot_now = 1000;
uint32_t iot_now() { return g_iot_now; }

class FakeIotStream final : public ByteStream {
public:
    bool open(etl::string_view, uint16_t, uint32_t) override { return true; }
    void close() override { ++closes; }

    int read(uint8_t* dst, size_t cap, uint32_t timeout_ms) override
    {
        if (pos >= in.size()) {
            g_iot_now += timeout_ms;
            return 0;
        }
        size_t n = std::min(cap, in.size() - pos);
        std::memcpy(dst, in.data() + pos, n);
        pos += n;
        return static_cast<int>(n);
    }

    bool write(const uint8_t* head, size_t head_len, const uint8_t* tail, size_t tail_len) override
    {
        out.insert(out.end(), head, head + head_len);
        if (tail_len) out.insert(out.end(), tail, tail + tail_len);
        return true;
    }

    void push(const Bytes& b) { in.insert(in.end(), b.begin(), b.end()); }

    /// Helper: push a QoS 0 PUBLISH packet from the server.
    void push_publish(etl::string_view topic, etl::string_view payload)
    {
        uint8_t head[128];
        MqttPublishHead h;
        h.topic      = topic;
        h.send_topic = true;
        h.qos        = Mqtt5Qos::AtMostOnce;
        const size_t n = MqttCodec::publish_head(head, sizeof head, h, payload.size());
        REQUIRE(n > 0);
        in.insert(in.end(), head, head + n);
        in.insert(in.end(), payload.data(), payload.data() + payload.size());
    }

    /// True if @p needle appears anywhere in @p out starting at @p from.
    bool out_contains(const std::string& needle, size_t from = 0) const
    {
        if (from >= out.size()) return false;
        const std::string hay(reinterpret_cast<const char*>(out.data() + from), out.size() - from);
        return hay.find(needle) != std::string::npos;
    }

    Bytes  in;
    Bytes  out;
    size_t pos    = 0;
    int    closes = 0;
};

struct IotFixture {
    FakeIotStream stream;
    MqttClient    mqtt{stream, iot_now};
    IotConfig     cfg;
    IotClient     iot;

    IotFixture()
        : cfg{etl::string_view("192.168.1.10"),
              1883,
              etl::string_view("stm32"),
              etl::string_view("dev01"),
              etl::string_view("tok_secret"),
              TopicStyle::Short,
              60}
        , iot(mqtt, cfg)
    {
        g_iot_now = 1000;
    }

    void connect_ok()
    {
        // CONNACK success + SUBACK id 1 granted QoS 1
        stream.push({0x20, 0x03, 0x00, 0x00, 0x00});
        stream.push({0x90, 0x04, 0x00, 0x01, 0x00, 0x01});
        REQUIRE(iot.connect() == MqttStatus::Ok);
        REQUIRE(iot.connected());
    }

    MqttStatus pump(int steps = 4)
    {
        MqttStatus st = MqttStatus::Ok;
        for (int i = 0; i < steps; ++i) {
            st = iot.poll(0);
            if (st != MqttStatus::Ok) break;
        }
        return st;
    }
};

} // namespace

//------------------------------------------------------------------------------
TEST_SUITE("iot_topics") {

TEST_CASE("short and full topic builders match protocol v1") {
    const IotTopics s("prod", "dev1", TopicStyle::Short);
    CHECK(s.status_publish() == "v1/me/s");
    CHECK(s.telemetry_publish() == "v1/me/t");
    CHECK(s.attributes_report() == "v1/me/a");
    CHECK(s.rpc_response() == "v1/me/r/res");
    CHECK(s.downstream_subscribe() == "v1/me/#");

    const IotTopics f("prod", "dev1", TopicStyle::Full);
    CHECK(f.status_publish() == "iot/v1/prod/dev1/up/status");
    CHECK(f.telemetry_publish() == "iot/v1/prod/dev1/up/telemetry/data");
    CHECK(f.attributes_report() == "iot/v1/prod/dev1/up/attributes/report");
    CHECK(f.rpc_response() == "iot/v1/prod/dev1/up/rpc/response");
    CHECK(f.downstream_subscribe() == "iot/v1/prod/dev1/down/#");
}

TEST_CASE("classifiers distinguish uplink from downstream") {
    CHECK(IotTopics::is_uplink("v1/me/t"));
    CHECK(IotTopics::is_uplink("v1/me/a"));
    CHECK(IotTopics::is_uplink("iot/v1/p/d/up/telemetry/data"));
    CHECK_FALSE(IotTopics::is_uplink("v1/me/r/req"));
    CHECK_FALSE(IotTopics::is_uplink("v1/me/a/upd"));

    CHECK(IotTopics::is_rpc_request("v1/me/r/req"));
    CHECK(IotTopics::is_rpc_request("iot/v1/p/d/down/rpc/request"));
    CHECK(IotTopics::is_attribute_update("v1/me/a/upd"));
    CHECK(IotTopics::is_attribute_response("v1/me/a/res"));
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("iot_json") {

TEST_CASE("JsonWriter formats objects, arrays, ints, bools and escapes strings") {
    char buf[128];
    JsonWriter w(buf, sizeof buf);
    w.begin_object();
    w.kv_str("msg", "a\"b\\c\n");
    w.kv_int("n", -42);
    w.kv_bool("ok", true);
    w.key("arr");
    w.begin_array();
    w.value_int(1);
    w.value_null();
    w.end_array();
    w.end_object();

    CHECK(w.ok());
    CHECK(w.view() == R"({"msg":"a\"b\\c\n","n":-42,"ok":true,"arr":[1,null]})");
}

TEST_CASE("JsonWriter sets sticky error on overflow") {
    char buf[8];
    JsonWriter w(buf, sizeof buf);
    w.begin_object();
    w.kv_str("longkey", "longvalue");
    w.end_object();
    CHECK_FALSE(w.ok());
}

TEST_CASE("flat JSON reader extracts strings, ints, bools and nested raw objects") {
    const etl::string_view j =
        R"({"id":"req-7","method":"set_led","params":{"pin":12,"on":true},"extra":-5})";

    etl::string_view s;
    CHECK(json_get_string(j, "id", s));
    CHECK(s == "req-7");
    CHECK(json_get_string(j, "method", s));
    CHECK(s == "set_led");

    etl::string_view params;
    CHECK(json_find_raw(j, "params", params));
    CHECK(params == R"({"pin":12,"on":true})");

    int64_t pin = 0;
    bool on = false;
    CHECK(json_get_int(params, "pin", pin));
    CHECK(pin == 12);
    CHECK(json_get_bool(params, "on", on));
    CHECK(on);

    int64_t extra = 0;
    CHECK(json_get_int(j, "extra", extra));
    CHECK(extra == -5);
    CHECK_FALSE(json_get_int(j, "missing", extra));
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("iot_client") {

TEST_CASE("connect sends Cogitor auth, LWT and subscribes downstream") {
    IotFixture f;
    f.connect_ok();

    CHECK(f.stream.out_contains("stm32.dev01"));
    CHECK(f.stream.out_contains("tok_secret"));
    CHECK(f.stream.out_contains("v1/me/s"));
    CHECK(f.stream.out_contains(R"({"online":false,"ts":0,"reason":"lwt"})"));
    CHECK(f.stream.out_contains("v1/me/#"));
}

TEST_CASE("publish_telemetry and request_attributes use protocol v1 topics") {
    IotFixture f;
    f.connect_ok();
    const size_t base = f.stream.out.size();

    CHECK(f.iot.publish_telemetry(R"({"temp":23})", Mqtt5Qos::AtMostOnce) == MqttStatus::Ok);
    CHECK(f.stream.out_contains("v1/me/t", base));
    CHECK(f.stream.out_contains(R"({"temp":23})", base));

    const size_t before_req = f.stream.out.size();
    CHECK(f.iot.request_attributes(false, true, Mqtt5Qos::AtMostOnce) == MqttStatus::Ok);
    CHECK(f.stream.out_contains("v1/me/a/req", before_req));
    CHECK(f.stream.out_contains(R"({"id":"1","desired":["*"]})", before_req));
}

TEST_CASE("built-in rpc-list responds with registered method schemas") {
    IotFixture f;
    static constexpr RpcParamDef kLedParams[] = {
        rpc_int("pin"),
        rpc_bool("on", false, true),
    };
    auto dummy = [](IotClient&, etl::string_view, const RpcParams&, void*) {};
    REQUIRE(f.iot.rpc().add("set_led", kLedParams, dummy, nullptr, "Toggle LED"));

    f.connect_ok();
    const size_t base = f.stream.out.size();

    // Server sends rpc-list request; client answers with QoS 1, so queue PUBACK for id 2.
    f.stream.push_publish("v1/me/r/req", R"({"id":"42","method":"rpc-list","params":{}})");
    f.stream.push({0x40, 0x02, 0x00, 0x02}); // PUBACK for rpc_response (packet id 2)

    CHECK(f.pump() == MqttStatus::Ok);
    CHECK(f.stream.out_contains("v1/me/r/res", base));
    CHECK(f.stream.out_contains(R"("id":"42")", base));
    CHECK(f.stream.out_contains(R"("code":0)", base));
    CHECK(f.stream.out_contains(R"("method":"set_led")", base));
    CHECK(f.stream.out_contains(R"("default":true)", base));
}

TEST_CASE("registered RPC handler parses params and responds; unknown returns 404") {
    IotFixture f;

    struct LedCtx { int pin = -1; bool on = false; } ctx;
    auto on_led = [](IotClient& iot, etl::string_view req_id, const RpcParams& p, void* raw) {
        auto* c = static_cast<LedCtx*>(raw);
        c->pin  = p.get_int("pin", -1);
        c->on   = p.get_bool("on", false);
        iot.respond_rpc(req_id, 0, "ok", R"({"applied":true})", Mqtt5Qos::AtMostOnce);
    };
    REQUIRE(f.iot.rpc().add("set_led", on_led, &ctx));

    f.connect_ok();
    const size_t base = f.stream.out.size();

    f.stream.push_publish("v1/me/r/req", R"({"id":"7","method":"set_led","params":{"pin":12,"on":true}})");
    CHECK(f.pump() == MqttStatus::Ok);
    CHECK(ctx.pin == 12);
    CHECK(ctx.on == true);
    CHECK(f.stream.out_contains(R"({"id":"7","code":0,"message":"ok","data":{"applied":true}})", base));

    const size_t before_404 = f.stream.out.size();
    f.stream.push_publish("v1/me/r/req", R"({"id":"8","method":"nope","params":{}})");
    f.stream.push({0x40, 0x02, 0x00, 0x02}); // PUBACK for 404 QoS 1 response
    CHECK(f.pump() == MqttStatus::Ok);
    CHECK(f.stream.out_contains(R"("code":404)", before_404));
    CHECK(f.stream.out_contains(R"("message":"unknown method")", before_404));
}

TEST_CASE("attribute update callback fires and uplink echo is ignored") {
    IotFixture f;
    struct Rec {
        std::string last;
        void on_upd(etl::string_view p) { last.assign(p.data(), p.size()); }
    } rec;
    f.iot.set_attribute_update_callback(
        AttributeUpdateCallback::create<Rec, &Rec::on_upd>(rec));

    f.connect_ok();
    // Echoed uplink on v1/me/t must be ignored.
    f.stream.push_publish("v1/me/t", R"({"temp":1})");
    CHECK(f.pump() == MqttStatus::Ok);
    CHECK(rec.last.empty());

    // Downstream attribute update must fire the callback.
    f.stream.push_publish("v1/me/a/upd", R"({"desired":{"blink_ms":250}})");
    CHECK(f.pump() == MqttStatus::Ok);
    CHECK(rec.last == R"({"desired":{"blink_ms":250}})");
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("esp_at_ipd") {

TEST_CASE("binary +IPD payload with NUL, CRLF and literal +IPD is preserved") {
    EspAtIpdParser p;
    const uint8_t payload[] = {0x20, 0x00, '\r', '\n', '+', 'I', 'P', 'D', ',', '1', ':'};
    const std::string wire =
        "\r\n+IPD,11:" + std::string(reinterpret_cast<const char*>(payload), sizeof payload) +
        "OK\r\n";

    for (unsigned char ch : wire) p.feed(ch);

    REQUIRE(p.payload_available() == sizeof payload);
    uint8_t out[32]{};
    CHECK(p.read_payload(out, sizeof out) == sizeof payload);
    CHECK(std::memcmp(out, payload, sizeof payload) == 0);
    CHECK(p.has_line());
    CHECK(p.take_line() == "OK");
}

TEST_CASE("mux +IPD,<id>,<len>:, prompt '>' and CLOSED are detected") {
    EspAtIpdParser p;
    const std::string wire = ">+IPD,0,3:abcCLOSED\r\n";
    for (unsigned char ch : wire) p.feed(ch);

    CHECK(p.prompt_seen());
    CHECK(p.closed_seen());
    uint8_t out[8]{};
    CHECK(p.read_payload(out, sizeof out) == 3);
    CHECK(std::memcmp(out, "abc", 3) == 0);
}

TEST_CASE("mux demux separates HTTP conn 0 from MQTT conn 4") {
    EspAtIpdParser p;
    p.set_stream_conn_id(4);

    struct HttpCap {
        int conn = -1;
        std::string line;
    } cap;
    p.set_http_sink(
        [](int id, const HttpHead& h, void* ctx) {
            auto* c = static_cast<HttpCap*>(ctx);
            c->conn = id;
            c->line.assign(h.first_line.data(), h.first_line.size());
        },
        &cap);

    const char raw[] =
        "+IPD,0,25:GET /api/led HTTP/1.1\r\n\r\n"
        "0,CLOSED\r\n"
        "+IPD,4,3:\x20\x00\x01"
        "4,CLOSED\r\n";
    for (size_t i = 0; i < sizeof(raw) - 1; ++i) {
        p.feed(static_cast<uint8_t>(raw[i]));
    }

    CHECK(cap.conn == 0);
    CHECK(cap.line == "GET /api/led HTTP/1.1");
    CHECK(p.closed_seen());
    uint8_t out[8]{};
    REQUIRE(p.read_payload(out, sizeof out) == 3);
    CHECK(out[0] == 0x20);
    CHECK(out[1] == 0x00);
    CHECK(out[2] == 0x01);
}

TEST_CASE("HTTP frame delivers Host, X-Forwarded-Host and X-Real-IP headers") {
    EspAtIpdParser p;
    p.set_stream_conn_id(4);

    struct HttpCap {
        int calls = 0;
        std::string first, host, fwd, ip;
    } cap;
    p.set_http_sink(
        [](int, const HttpHead& h, void* ctx) {
            auto* c = static_cast<HttpCap*>(ctx);
            ++c->calls;
            c->first.assign(h.first_line.data(), h.first_line.size());
            c->host.assign(h.host.data(), h.host.size());
            c->fwd.assign(h.forwarded_host.data(), h.forwarded_host.size());
            c->ip.assign(h.real_ip.data(), h.real_ip.size());
        },
        &cap);

    const std::string req =
        "GET /ip HTTP/1.1\r\n"
        "host:   stm32.local\r\n"
        "X-Forwarded-Host: public.example.com\r\n"
        "x-real-ip:203.0.113.7\r\n"
        "User-Agent: test\r\n"
        "\r\n";
    const std::string frame = "+IPD,0," + std::to_string(req.size()) + ":" + req;
    for (char c : frame) p.feed(static_cast<uint8_t>(c));

    CHECK(cap.calls == 1);
    CHECK(cap.first == "GET /ip HTTP/1.1");
    CHECK(cap.host == "stm32.local");
    CHECK(cap.fwd == "public.example.com");
    CHECK(cap.ip == "203.0.113.7");
}

TEST_CASE("absent proxy headers stay empty and bare LF line endings are accepted") {
    EspAtIpdParser p;
    p.set_stream_conn_id(4);

    struct HttpCap {
        int calls = 0;
        std::string first, host, fwd, ip;
    } cap;
    p.set_http_sink(
        [](int, const HttpHead& h, void* ctx) {
            auto* c = static_cast<HttpCap*>(ctx);
            ++c->calls;
            c->first.assign(h.first_line.data(), h.first_line.size());
            c->host.assign(h.host.data(), h.host.size());
            c->fwd.assign(h.forwarded_host.data(), h.forwarded_host.size());
            c->ip.assign(h.real_ip.data(), h.real_ip.size());
        },
        &cap);

    // LF-only line endings; no proxy headers; body bytes after the blank line are ignored.
    const std::string req = "GET /a HTTP/1.1\nHost: a.example\nX-Real-IP:\n\nX-Real-IP: 1.2.3.4\n";
    const std::string frame = "+IPD,2," + std::to_string(req.size()) + ":" + req;
    for (char c : frame) p.feed(static_cast<uint8_t>(c));

    CHECK(cap.calls == 1);
    CHECK(cap.first == "GET /a HTTP/1.1");
    CHECK(cap.host == "a.example");
    CHECK(cap.fwd.empty());
    CHECK(cap.ip.empty());
}

} // TEST_SUITE

//------------------------------------------------------------------------------
TEST_SUITE("iot_device_info_and_metrics") {

static bool g_reboot_called = false;
static void fake_reboot() { g_reboot_called = true; }

TEST_CASE("publish_device_info_and_request_desired reports static attrs and requests desired") {
    IotFixture f;
    f.connect_ok();
    const size_t base = f.stream.out.size();

    // Queue PUBACKs for packet id 2 (attributes report) and id 3 (attributes request).
    f.stream.push({0x40, 0x02, 0x00, 0x02});
    f.stream.push({0x40, 0x02, 0x00, 0x03});

    DeviceInfoData info;
    CHECK(publish_device_info_and_request_desired(f.iot, info) == MqttStatus::Ok);
    CHECK(f.stream.out_contains("v1/me/a", base));
    CHECK(f.stream.out_contains(R"("model":"STM32F407VET6")", base));
    CHECK(f.stream.out_contains(R"("productId":"stm32")", base));
    CHECK(f.stream.out_contains(R"("deviceId":"dev01")", base));
    CHECK(f.stream.out_contains("v1/me/a/req", base));
    CHECK(f.stream.out_contains(R"("desired":["*"])", base));
}

TEST_CASE("reboot RPC responds and invokes reboot callback") {
    IotFixture f;
    g_reboot_called = false;
    REQUIRE(register_reboot_rpc(f.iot, fake_reboot));
    f.connect_ok();
    const size_t base = f.stream.out.size();

    f.stream.push_publish("v1/me/r/req", R"({"id":"99","method":"reboot","params":{}})");
    f.stream.push({0x40, 0x02, 0x00, 0x02}); // PUBACK for reboot response
    CHECK(f.pump() == MqttStatus::Ok);
    CHECK(g_reboot_called);
    CHECK(f.stream.out_contains(R"("id":"99")", base));
    CHECK(f.stream.out_contains(R"("message":"rebooting")", base));
}

TEST_CASE("IotMetrics formats and publishes telemetry on interval") {
    IotFixture f;
    f.connect_ok();
    const size_t base = f.stream.out.size();

    IotMetrics metrics(30000u);
    MetricsSnapshot snap;
    snap.uptime_s       = 120;
    snap.cpu_permille   = 53;   // 5.3 %
    snap.free_ram_bytes = 98304;
    snap.wifi_connected = true;
    snap.wifi_ip        = "192.168.1.42";

    f.stream.push({0x40, 0x02, 0x00, 0x02}); // PUBACK for first telemetry
    CHECK(metrics.maybe_publish(f.iot, 1000u, snap) == MqttStatus::Ok);
    CHECK(f.stream.out_contains("v1/me/t", base));
    CHECK(f.stream.out_contains(R"("uptimeSeconds":120)", base));
    CHECK(f.stream.out_contains(R"("cpuUsagePercent":5.3)", base));
    CHECK(f.stream.out_contains(R"("freeHeap":98304)", base));
    CHECK(f.stream.out_contains(R"("wifiIp":"192.168.1.42")", base));

    // Before 30s elapses, nothing new is sent.
    const size_t after_first = f.stream.out.size();
    CHECK(metrics.maybe_publish(f.iot, 15000u, snap) == MqttStatus::Ok);
    CHECK(f.stream.out.size() == after_first);
}

TEST_CASE("IotLogSink is disabled by default and batches JSON array to v1/me/l when enabled") {
    IotFixture f;
    f.connect_ok();
    const size_t base = f.stream.out.size();

    IotLogSink sink;
    CHECK_FALSE(sink.enabled());
    sink.push(100, LogLevel::Info, "app", "ignored while disabled");
    CHECK(sink.pending() == 0);
    CHECK(sink.flush(f.iot) == 0);

    sink.set_enabled(true);
    sink.push(1234, LogLevel::Info, "iot", "connected");
    sink.push(1500, LogLevel::Warn, "http", "send failed");
    CHECK(sink.pending() == 2);

    CHECK(sink.flush(f.iot) == 2);
    CHECK(sink.pending() == 0);
    CHECK(f.stream.out_contains("v1/me/l", base));
    CHECK(f.stream.out_contains(R"({"ts":1234,"level":"INFO","module":"iot","message":"connected"})", base));
    CHECK(f.stream.out_contains(R"({"ts":1500,"level":"WARN","module":"http","message":"send failed"})", base));
}

TEST_CASE("IotNtp sends v1/me/n/req, parses v1/me/n/res and computes epoch offset") {
    IotFixture f;
    f.connect_ok();

    IotNtp ntp(600000u);
    CHECK_FALSE(ntp.synced());

    struct Ctx { IotNtp* ntp; uint32_t recv_ms; bool ok = false; } ctx{&ntp, 1100u, false};
    static Ctx* s_ctx = nullptr;
    s_ctx = &ctx;
    struct Cb {
        static void on_ntp(const NtpResponse& res) {
            s_ctx->ok = s_ctx->ntp->on_response(res, s_ctx->recv_ms);
        }
    };
    f.iot.set_ntp_response_callback(NtpResponseCallback::create<Cb::on_ntp>());

    const size_t base = f.stream.out.size();
    f.stream.push(Bytes{0x40, 0x02, 0x00, 0x02});   // PUBACK for packet id 2
    CHECK(ntp.request_now(f.iot, 1000u) == MqttStatus::Ok);
    CHECK(f.stream.out_contains("v1/me/n/req", base));
    CHECK(f.stream.out_contains(R"("deviceSendTime":1000)", base));

    // Server responds with id="1", RTT = 1100 - 1000 = 100 ms, serverSendTime = 1796270000000.
    // Expected server_now = 1796270000050, offset = 1796270000050 - 1100 = 1796269998950.
    f.stream.push_publish(
        "v1/me/n/res",
        R"({"id":"1","deviceSendTime":1000,"serverRecvTime":1796269999990,"serverSendTime":1796270000000})");
    CHECK(f.pump() == MqttStatus::Ok);
    CHECK(ctx.ok);
    CHECK(ntp.synced());
    CHECK(ntp.last_rtt_ms() == 100);
    CHECK(ntp.offset_ms() == 1796269998950LL);
    CHECK(ntp.epoch_ms(2000u) == 1796270000950LL);
}

} // TEST_SUITE
