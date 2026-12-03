#include "doctest.h"

#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "coap/coap_client.h"
#include "coap/coap_codec.h"
#include "esp-at/esp_at_ipd.h"
#include "iot/iot_coap_client.h"

namespace {

using Bytes = std::vector<uint8_t>;

uint32_t g_fake_now = 1000;
uint32_t fake_clock() { return g_fake_now; }

/// Datagram-oriented fake ByteStream for CoAP unit tests.
class FakeDatagramStream final : public ByteStream {
public:
    bool open_ok = true;
    bool opened  = false;
    std::string opened_host;
    uint16_t    opened_port = 0;

    std::deque<Bytes> tx;
    std::deque<Bytes> rx;

    /// Optional auto-responder invoked on every write().
    using AutoResponder = void (*)(const Bytes& req, FakeDatagramStream& s, void* ctx);
    AutoResponder responder     = nullptr;
    void*         responder_ctx = nullptr;

    bool open(etl::string_view host, uint16_t port, uint32_t) override
    {
        opened_host.assign(host.data(), host.size());
        opened_port = port;
        opened      = open_ok;
        return open_ok;
    }

    void close() override { opened = false; }

    int read(uint8_t* dst, size_t cap, uint32_t timeout_ms) override
    {
        if (!opened) return -1;
        if (rx.empty()) {
            g_fake_now += timeout_ms;
            return 0;
        }
        const Bytes d = rx.front();
        rx.pop_front();
        const size_t n = (d.size() < cap) ? d.size() : cap;
        if (n > 0) std::memcpy(dst, d.data(), n);
        return static_cast<int>(n);
    }

    bool write(const uint8_t* head, size_t head_len,
               const uint8_t* tail, size_t tail_len) override
    {
        if (!opened) return false;
        Bytes pkt;
        pkt.reserve(head_len + tail_len);
        if (head_len) pkt.insert(pkt.end(), head, head + head_len);
        if (tail_len) pkt.insert(pkt.end(), tail, tail + tail_len);
        tx.push_back(pkt);
        if (responder) responder(pkt, *this, responder_ctx);
        return true;
    }

    void push_rx(const uint8_t* data, size_t len)
    {
        rx.emplace_back(data, data + len);
    }
};

Bytes make_response(CoapType type, uint8_t code, uint16_t mid,
                    const uint8_t* tok, uint8_t tok_len,
                    etl::string_view payload = {}, int32_t observe = -1)
{
    CoapRequest r;
    r.type           = type;
    r.code           = code;
    r.message_id     = mid;
    r.token          = tok;
    r.token_len      = tok_len;
    r.observe        = observe;
    r.content_format = payload.empty() ? -1 : static_cast<int32_t>(CoapContentFormat::ApplicationJson);
    r.payload        = payload;

    uint8_t buf[kCoapPacketMax];
    const size_t n = CoapCodec::encode(r, buf, sizeof buf);
    REQUIRE(n > 0);
    return Bytes(buf, buf + n);
}

} // namespace

TEST_SUITE("coap_codec") {

TEST_CASE("encode and decode POST with Uri-Path, Content-Format, Uri-Query and JSON payload") {
    const uint8_t tok[4] = {0x11, 0x22, 0x33, 0x44};
    CoapRequest req;
    req.type           = CoapType::Confirmable;
    req.code           = CoapCode::Post;
    req.message_id     = 0x1234;
    req.token          = tok;
    req.token_len      = 4;
    req.path           = "/v1/t";
    req.query          = "token=secret123";
    req.content_format = CoapContentFormat::ApplicationJson;
    req.payload        = "{\"temp\":23.4}";

    uint8_t buf[128];
    const size_t n = CoapCodec::encode(req, buf, sizeof buf);
    REQUIRE(n > 4);

    CoapMessage msg;
    REQUIRE(CoapCodec::decode(buf, n, msg) == CoapStatus::Ok);
    CHECK(msg.type == CoapType::Confirmable);
    CHECK(msg.code == CoapCode::Post);
    CHECK(msg.message_id == 0x1234);
    CHECK(msg.token_len == 4);
    CHECK(std::memcmp(msg.token, tok, 4) == 0);
    CHECK(msg.content_format == CoapContentFormat::ApplicationJson);
    CHECK(msg.payload == "{\"temp\":23.4}");
}

TEST_CASE("encode and decode Observe option and empty ACK") {
    const uint8_t tok[2] = {0xAA, 0xBB};
    CoapRequest req;
    req.type       = CoapType::Confirmable;
    req.code       = CoapCode::Get;
    req.message_id = 0x0042;
    req.token      = tok;
    req.token_len  = 2;
    req.path       = "/v1/r/cmd";
    req.observe    = 0;

    uint8_t buf[64];
    const size_t n = CoapCodec::encode(req, buf, sizeof buf);
    REQUIRE(n > 4);

    CoapMessage msg;
    REQUIRE(CoapCodec::decode(buf, n, msg) == CoapStatus::Ok);
    CHECK(msg.has_observe);
    CHECK(msg.observe == 0);
    CHECK(msg.payload.empty());

    uint8_t ack[4];
    REQUIRE(CoapCodec::encode_ack(0x0042, ack, sizeof ack) == 4);
    CoapMessage decoded_ack;
    REQUIRE(CoapCodec::decode(ack, 4, decoded_ack) == CoapStatus::Ok);
    CHECK(decoded_ack.type == CoapType::Acknowledgement);
    CHECK(decoded_ack.code == CoapCode::Empty);
    CHECK(decoded_ack.message_id == 0x0042);
}

TEST_CASE("decode rejects malformed packets") {
    CoapMessage msg;
    const uint8_t short_pkt[3] = {0x40, 0x01, 0x00};
    CHECK(CoapCodec::decode(short_pkt, 3, msg) == CoapStatus::ProtocolError);

    const uint8_t bad_ver[4] = {0x80, 0x01, 0x00, 0x01}; // version 2
    CHECK(CoapCodec::decode(bad_ver, 4, msg) == CoapStatus::ProtocolError);

    const uint8_t trailing_ff[5] = {0x40, 0x01, 0x00, 0x01, 0xFF};
    CHECK(CoapCodec::decode(trailing_ff, 5, msg) == CoapStatus::ProtocolError);
}

} // TEST_SUITE

TEST_SUITE("iot_coap_client") {

struct MockCoapServer {
    uint8_t attr_tok[4]{};
    uint8_t rpc_tok[4]{};
    int     post_count = 0;
    int     ntp_count  = 0;
    int     rpc_res_count = 0;
    std::string last_rpc_res;

    static void on_write(const Bytes& pkt, FakeDatagramStream& s, void* ctx)
    {
        auto* self = static_cast<MockCoapServer*>(ctx);
        CoapMessage m;
        if (CoapCodec::decode(pkt.data(), pkt.size(), m) != CoapStatus::Ok) return;
        if (m.type == CoapType::Acknowledgement || m.type == CoapType::NonConfirmable) return;

        // Observe GETs: first is /v1/a/upd, second is /v1/r/cmd
        if (m.code == CoapCode::Get && m.has_observe) {
            if (self->attr_tok[0] == 0 && self->attr_tok[3] == 0) {
                std::memcpy(self->attr_tok, m.token, 4);
            } else {
                std::memcpy(self->rpc_tok, m.token, 4);
            }
            const Bytes resp = make_response(CoapType::Acknowledgement, CoapCode::Content,
                                             m.message_id, m.token, m.token_len, "{}", 0);
            s.push_rx(resp.data(), resp.size());
            return;
        }

        // Plain GET /v1/a (desired attributes)
        if (m.code == CoapCode::Get) {
            const Bytes resp = make_response(CoapType::Acknowledgement, CoapCode::Content,
                                             m.message_id, m.token, m.token_len,
                                             "{\"desired\":{\"logsEnabled\":true}}");
            s.push_rx(resp.data(), resp.size());
            return;
        }

        // POST: distinguish NTP vs RPC response vs telemetry/status
        if (m.code == CoapCode::Post) {
            ++self->post_count;
            if (m.payload.find("deviceSendTime") != etl::string_view::npos) {
                ++self->ntp_count;
                const Bytes resp = make_response(
                    CoapType::Acknowledgement, CoapCode::Content,
                    m.message_id, m.token, m.token_len,
                    "{\"deviceSendTime\":1000,\"serverRecvTime\":1700000000100,\"serverSendTime\":1700000000105}");
                s.push_rx(resp.data(), resp.size());
                return;
            }
            if (m.payload.find("\"code\"") != etl::string_view::npos) {
                ++self->rpc_res_count;
                self->last_rpc_res.assign(m.payload.data(), m.payload.size());
            }
            const Bytes resp = make_response(CoapType::Acknowledgement, CoapCode::Changed,
                                             m.message_id, m.token, m.token_len);
            s.push_rx(resp.data(), resp.size());
        }
    }
};

TEST_CASE("IotCoapClient connect, telemetry, attributes, NTP, Observe desired & RPC") {
    g_fake_now = 1000;
    FakeDatagramStream stream;
    MockCoapServer     srv;
    stream.responder     = &MockCoapServer::on_write;
    stream.responder_ctx = &srv;

    CoapClient coap(stream, fake_clock);
    cogitor::iot::IotConfig cfg;
    cfg.host         = "192.168.1.22";
    cfg.port         = 5683;
    cfg.product_id   = "Main";
    cfg.device_id    = "stm32";
    cfg.access_token = "tok123";

    cogitor::iot::IotCoapClient iot(coap, cfg);

    // Register callbacks + one RPC handler
    struct State {
        std::string attr_res;
        std::string attr_upd;
        bool        ntp_ok = false;
        int64_t     ntp_srv_send = 0;
        bool        rpc_called = false;

        void on_attr_res(etl::string_view, etl::string_view payload) {
            attr_res.assign(payload.data(), payload.size());
        }
        void on_attr_upd(etl::string_view payload) {
            attr_upd.assign(payload.data(), payload.size());
        }
        void on_ntp(const cogitor::iot::NtpResponse& r) {
            ntp_ok       = true;
            ntp_srv_send = r.server_send_time;
        }
    } st;

    iot.set_attribute_response_callback(
        cogitor::iot::AttributeResponseCallback::create<State, &State::on_attr_res>(st));
    iot.set_attribute_update_callback(
        cogitor::iot::AttributeUpdateCallback::create<State, &State::on_attr_upd>(st));
    iot.set_ntp_response_callback(
        cogitor::iot::NtpResponseCallback::create<State, &State::on_ntp>(st));

    iot.rpc().add("ping",
        [](cogitor::iot::IotClient& c, etl::string_view id, const cogitor::iot::RpcParams&, void* ctx) {
            static_cast<State*>(ctx)->rpc_called = true;
            c.respond_rpc(id, 0, "ok", "{\"pong\":true}");
        },
        &st, "ping");

    REQUIRE(iot.connect(2000) == MqttStatus::Ok);
    CHECK(iot.connected());
    CHECK(stream.opened_port == 5683);

    CHECK(iot.publish_telemetry("{\"temp\":25.0}") == MqttStatus::Ok);
    CHECK(iot.publish_logs("[{\"ts\":1,\"level\":\"INFO\",\"module\":\"app\",\"message\":\"hi\"}]") == MqttStatus::Ok);

    CHECK(iot.request_attributes(false, true) == MqttStatus::Ok);
    CHECK(st.attr_res == "{\"desired\":{\"logsEnabled\":true}}");

    CHECK(iot.request_ntp(1000) == MqttStatus::Ok);
    CHECK(st.ntp_ok);
    CHECK(st.ntp_srv_send == 1700000000105LL);

    // Push Observe desired attribute update (CON) -> poll() should ACK + invoke callback
    const Bytes attr_notif = make_response(CoapType::Confirmable, CoapCode::Content,
                                           0x5555, srv.attr_tok, 4,
                                           "{\"logLevel\":\"debug\"}", 1);
    stream.push_rx(attr_notif.data(), attr_notif.size());
    CHECK(iot.poll(100) == MqttStatus::Ok);
    CHECK(st.attr_upd == "{\"logLevel\":\"debug\"}");

    // Push Observe RPC command (CON) -> poll() should dispatch handler + POST /v1/r/res
    const Bytes rpc_notif = make_response(CoapType::Confirmable, CoapCode::Content,
                                          0x5556, srv.rpc_tok, 4,
                                          "{\"id\":\"7\",\"method\":\"ping\",\"params\":{}}", 2);
    stream.push_rx(rpc_notif.data(), rpc_notif.size());
    CHECK(iot.poll(100) == MqttStatus::Ok);
    CHECK(st.rpc_called);
    CHECK(srv.rpc_res_count == 1);
    CHECK(srv.last_rpc_res.find("\"pong\":true") != std::string::npos);

    CHECK(iot.disconnect() == MqttStatus::Ok);
    CHECK(!iot.connected());
}

TEST_CASE("EspAtIpdParser datagram mode preserves UDP frame boundaries") {
    EspAtIpdParser p;
    p.set_stream_conn_id(4);
    p.set_datagram_mode(true);

    const char raw[] = "+IPD,4,3:abc+IPD,4,4:defg";
    for (size_t i = 0; i < sizeof(raw) - 1; ++i) {
        p.feed(static_cast<uint8_t>(raw[i]));
    }

    CHECK(p.datagram_available() == 2);
    uint8_t buf[16]{};
    REQUIRE(p.read_datagram(buf, sizeof buf) == 3);
    CHECK(std::memcmp(buf, "abc", 3) == 0);
    REQUIRE(p.read_datagram(buf, sizeof buf) == 4);
    CHECK(std::memcmp(buf, "defg", 4) == 0);
    CHECK(p.datagram_available() == 0);
}

TEST_CASE("CoapCodec round-trips Block1, Block2 and Size1 options (RFC 7959)") {
    const uint8_t tok[2] = {0xAB, 0xCD};
    CoapRequest req;
    req.type           = CoapType::Confirmable;
    req.code           = CoapCode::Post;
    req.message_id     = 0x1234;
    req.token          = tok;
    req.token_len      = 2;
    req.path           = "/v1/r/res";
    req.content_format = CoapContentFormat::ApplicationJson;
    req.has_block2     = true;
    req.block2         = CoapBlockOption{3, false, 4};
    req.has_block1     = true;
    req.block1         = CoapBlockOption{2, true, 4};
    req.size1          = 700;
    req.payload        = "chunk";

    uint8_t wire[128]{};
    const size_t n = CoapCodec::encode(req, wire, sizeof wire);
    REQUIRE(n > 0);

    CoapMessage dec;
    REQUIRE(CoapCodec::decode(wire, n, dec) == CoapStatus::Ok);
    CHECK(dec.has_block2);
    CHECK(dec.block2.num == 3);
    CHECK_FALSE(dec.block2.more);
    CHECK(dec.block2.szx == 4);
    CHECK(dec.block2.block_size() == 256);

    CHECK(dec.has_block1);
    CHECK(dec.block1.num == 2);
    CHECK(dec.block1.more);
    CHECK(dec.block1.szx == 4);
    CHECK(dec.payload == "chunk");
}

TEST_CASE("CoapClient splits large CON POST into RFC 7959 Block1 chunks and handles SZX negotiation") {
    g_fake_now = 1000;
    FakeDatagramStream stream;

    struct BlockServer {
        std::string assembled;
        int         blocks = 0;
        bool        shrink_szx = false;

        static void on_write(const Bytes& pkt, FakeDatagramStream& s, void* ctx)
        {
            auto* self = static_cast<BlockServer*>(ctx);
            CoapMessage m;
            if (CoapCodec::decode(pkt.data(), pkt.size(), m) != CoapStatus::Ok) return;
            REQUIRE(m.has_block1);
            ++self->blocks;
            self->assembled.append(m.payload.data(), m.payload.size());

            CoapRequest ack;
            ack.type       = CoapType::Acknowledgement;
            ack.code       = m.block1.more ? CoapCode::Continue : CoapCode::Changed;
            ack.message_id = m.message_id;
            ack.token      = m.token;
            ack.token_len  = m.token_len;
            ack.has_block1 = true;
            ack.block1     = m.block1;
            if (self->shrink_szx && m.block1.num == 0) {
                ack.block1.szx = 3; // negotiate down to 128 bytes
            }

            uint8_t wire[64]{};
            const size_t n = CoapCodec::encode(ack, wire, sizeof wire);
            REQUIRE(n > 0);
            s.push_rx(wire, n);
        }
    };

    // 700-byte payload at default SZX=4 (256 B) -> 3 blocks (256 + 256 + 188)
    std::string big(700, '\0');
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>('a' + (i % 26));

    BlockServer srv;
    stream.responder     = &BlockServer::on_write;
    stream.responder_ctx = &srv;

    CoapClient client(stream, fake_clock);
    REQUIRE(client.open("example.com", 5684, 1000));

    CoapMessage resp;
    const CoapStatus st = client.request(CoapType::Confirmable, CoapCode::Post, "/v1/r/res", "",
                                         CoapContentFormat::ApplicationJson,
                                         etl::string_view(big.data(), big.size()), &resp, 2000);
    CHECK(st == CoapStatus::Ok);
    CHECK(resp.code == CoapCode::Changed);
    CHECK(srv.blocks == 3);
    CHECK(srv.assembled == big);

    // Now test server negotiating SZX down from 4 (256 B) to 3 (128 B):
    // 256 + 128 + 128 + 128 + 60 = 5 blocks.
    BlockServer srv2;
    srv2.shrink_szx = true;
    stream.responder_ctx = &srv2;

    const CoapStatus st2 = client.request(CoapType::Confirmable, CoapCode::Post, "/v1/r/res", "",
                                          CoapContentFormat::ApplicationJson,
                                          etl::string_view(big.data(), big.size()), &resp, 2000);
    CHECK(st2 == CoapStatus::Ok);
    CHECK(srv2.blocks == 5);
    CHECK(srv2.assembled == big);
}

} // TEST_SUITE
