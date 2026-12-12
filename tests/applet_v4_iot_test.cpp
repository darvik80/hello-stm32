/**
 * @file applet_v4_iot_test.cpp
 * @brief End-to-end host tests for ABI 4 `coap`, `mqtt`, and `iot` applets
 *        running cooperatively on kernel::EventLoop + NetMux + ModuleLoader.
 */

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "doctest.h"

#include "coap/coap_api.h"
#include "coap/coap_codec.h"
#include "coap/coap_types.h"
#include "kernel/event_loop.h"
#include "kernel/kernel_api.h"
#include "kernel/module_loader.h"
#include "kernel/net_mux.h"
#include "mqtt/mqtt_api.h"
#include "mqtt/mqtt_codec.h"
#include "mqtt/mqtt_types.h"

extern const AppletModule kHostCoapModule;
extern const AppletModule kHostMqttModule;
extern const AppletModule kHostIotModule;
extern const AppletModule kHostHttpModule;
extern const AppletModule kHostSiteModule;

namespace {

struct FakePacket {
    uint8_t              conn_id;
    std::vector<uint8_t> data;
};

class MockNetDriver final : public kernel::NetDriver {
public:
    bool        up = true;
    uint8_t     last_open_id = 0xFF;
    KernelSockProto last_proto = KERNEL_PROTO_TCP;
    std::string last_host;
    uint16_t    last_port = 0;
    std::vector<FakePacket> sent;

    bool        is_up() const noexcept override { return up; }
    const char* ip() const noexcept override { return "192.168.1.21"; }
    uint32_t    link_speed() const noexcept override { return 460800; }
    uint8_t     max_sockets() const noexcept override { return 5; }

    bool start_server(uint16_t) noexcept override { return true; }
    void stop_server() noexcept override {}

    bool open_client(uint8_t id, KernelSockProto proto,
                     const char* host, uint16_t port) noexcept override
    {
        last_open_id = id;
        last_proto   = proto;
        last_host    = host ? host : "";
        last_port    = port;
        return true;
    }

    int32_t send(uint8_t id, const uint8_t* data, uint32_t len) noexcept override
    {
        sent.push_back({id, std::vector<uint8_t>(data, data + len)});
        return static_cast<int32_t>(len);
    }

    void close(uint8_t) noexcept override {}
};

// Minimal fake host assembling KernelApi for coap + mqtt + iot tests.
struct IotTestHost {
    static IotTestHost* active;

    uint32_t             now = 1000;
    int                  led = 0;
    int                  dtls = 0;
    kernel::EventLoop    loop;
    MockNetDriver        drv;
    kernel::NetMux       mux{&drv};
    kernel::ModuleLoader loader;

    KernelSysApi    sys_api{};
    KernelLoopApi   loop_api{};
    KernelLogApi    log_api{};
    KernelHwApi     hw_api{};
    KernelConfigApi cfg_api{};
    KernelFsApi     fs_api{};
    KernelNetApi    net_api{};
    KernelCryptoApi crypto_api{};
    KernelAppletApi app_api{};
    KernelNetCtlApi netctl_api{};
    KernelNetCtlStatus netctl{};
    KernelApi       root_api{};

    KernelLogSink   sink = nullptr;
    void*           sink_ctx = nullptr;

    // In-memory /flash for cfg/iot.json reads and writes.
    std::map<std::string, std::string> files;
    std::string     fs_open_path;
    std::string     fs_write_path;
    std::string     fs_write_buf;

    IotTestHost()
    {
        active = this;
        kernel::EventLoop::Hooks lh{};
        lh.now_ms = [](void* c) { return static_cast<IotTestHost*>(c)->now; };
        lh.ctx    = this;
        loop.set_hooks(lh);

        sys_api.now_ms = []() { return active->now; };
        sys_api.metrics = [](KernelMetrics* m) {
            m->uptime_s = active->now / 1000u;
            m->cpu_permille = 123;
            m->free_ram_bytes = 90000;
            m->min_free_ram_bytes = 88000;
            m->total_ram_bytes = 131072;
            m->flash_used_bytes = 120000;
            m->flash_total_bytes = 524288;
        };

        loop_api.timer_add = [](uint32_t d, int p, KernelCallback cb, void* c) {
            return active->loop.timer_add(d, p != 0, cb, c);
        };
        loop_api.timer_cancel = [](KernelTimerId id) { active->loop.timer_cancel(id); };
        loop_api.post = [](KernelCallback cb, void* c) { return active->loop.post(cb, c) ? 1 : 0; };
        loop_api.on_event = [](KernelEvent e, KernelEventFn cb, void* c) {
            return active->loop.on_event(e, cb, c);
        };
        loop_api.off_event = [](KernelEventSubId id) { active->loop.off_event(id); };

        log_api.write = [](KernelLogLevel lv, const char* tag, const char* msg) {
            if (active->sink) active->sink(active->now, lv, tag, msg, active->sink_ctx);
        };
        log_api.set_sink = [](KernelLogSink s, KernelLogLevel, void* c) {
            active->sink = s;
            active->sink_ctx = c;
        };
        log_api.set_level = [](KernelLogLevel) {};

        hw_api.led_get = [](uint8_t) { return active->led; };
        hw_api.led_set = [](uint8_t, int on) { active->led = on ? 1 : 0; };

        cfg_api.iot_host      = []() { return "iot.test.local"; };
        cfg_api.iot_product   = []() { return "Main"; };
        cfg_api.iot_device    = []() { return "stm32"; };
        cfg_api.iot_token     = []() { return "tok_secret"; };
        cfg_api.iot_dtls      = []() { return active->dtls; };

        fs_api.mounted = [](KernelVolume) { return 1; };
        fs_api.open_read = [](KernelVolume, const char* path, uint32_t* size) {
            auto it = active->files.find(path ? path : "");
            if (it == active->files.end()) return 0;
            active->fs_open_path = it->first;
            *size = static_cast<uint32_t>(it->second.size());
            return 1;
        };
        fs_api.read_at = [](KernelVolume, uint32_t off, uint8_t* dst, uint32_t cap) {
            auto it = active->files.find(active->fs_open_path);
            if (it == active->files.end()) return -1;
            uint32_t n = 0;
            while (n < cap && off + n < it->second.size()) {
                dst[n] = static_cast<uint8_t>(it->second[off + n]);
                ++n;
            }
            return static_cast<int>(n);
        };
        fs_api.close_read = [](KernelVolume) { active->fs_open_path.clear(); };
        fs_api.write_begin = [](KernelVolume, const char* path) {
            active->fs_write_path = path ? path : "";
            active->fs_write_buf.clear();
            return 1;
        };
        fs_api.write_chunk = [](KernelVolume, const uint8_t* data, uint32_t len) {
            active->fs_write_buf.append(reinterpret_cast<const char*>(data), len);
            return 1;
        };
        fs_api.write_end = [](KernelVolume) {
            active->files[active->fs_write_path] = active->fs_write_buf;
            return 1;
        };
        fs_api.write_abort = [](KernelVolume) { active->fs_write_buf.clear(); };

        kernel::NetMux::bind_api(&mux, net_api);

        app_api.load = [](const char* n, char* e, uint32_t cap) {
            return active->loader.load(n, e, cap) ? 1 : 0;
        };
        app_api.unload = [](const char* n, char* e, uint32_t cap) {
            return active->loader.unload(n, e, cap) ? 1 : 0;
        };
        app_api.state = [](const char* n) { return active->loader.state(n); };
        app_api.get_function = [](const char* a, const char* f) {
            return active->loader.get_function(a, f);
        };
        app_api.count = []() { return active->loader.count(); };
        app_api.info  = [](uint32_t i, KernelAppletStatus* s) { return active->loader.info(i, s) ? 1 : 0; };

        netctl_api.status = [](KernelNetCtlStatus* out) {
            *out = active->netctl;
            return 1;
        };
        netctl.baud       = 2666667;
        netctl.ready      = 1;
        netctl.associated = 1;
        netctl.has_ip     = 1;
        netctl.channel    = 6;
        netctl.rssi       = -54;
        netctl.crc_errors = 3;
        netctl.oversize   = 1;
        netctl.rx_frames  = 1234;
        netctl.tx_frames  = 1200;
        std::memcpy(netctl.ssid, "lab", 4);

        root_api.abi    = KERNEL_ABI;
        root_api.sys    = &sys_api;
        root_api.loop   = &loop_api;
        root_api.log    = &log_api;
        root_api.hw     = &hw_api;
        root_api.config = &cfg_api;
        root_api.fs     = &fs_api;
        root_api.net    = &net_api;
        root_api.crypto = &crypto_api;
        root_api.applet = &app_api;
        root_api.netctl = &netctl_api;

        kernel::ModuleLoader::Config mc{};
        mc.kernel_api = &root_api;
        mc.loop       = &loop;
        mc.native_fn = [](const char* name, void*) -> const AppletModule* {
            if (std::strcmp(name, "coap") == 0) return &kHostCoapModule;
            if (std::strcmp(name, "mqtt") == 0) return &kHostMqttModule;
            if (std::strcmp(name, "iot")  == 0) return &kHostIotModule;
            if (std::strcmp(name, "http") == 0) return &kHostHttpModule;
            if (std::strcmp(name, "site") == 0) return &kHostSiteModule;
            return nullptr;
        };
        loader.configure(mc);
    }

    ~IotTestHost()
    {
        loader.unload_all();
        active = nullptr;
    }

    void advance_ms(uint32_t ms)
    {
        now += ms;
        loop.step(now);
    }
};

IotTestHost* IotTestHost::active = nullptr;

/// Build a CoAP response packet (ACK or CON) with given mid, token, code, optional observe, payload.
std::vector<uint8_t> make_coap_pkt(CoapType type, uint8_t code, uint16_t mid,
                                   const uint8_t* tok, uint8_t tlen,
                                   int32_t obs, const std::string& payload)
{
    std::vector<uint8_t> out;
    out.push_back(static_cast<uint8_t>((1u << 6) | (static_cast<uint8_t>(type) << 4) | (tlen & 0x0Fu)));
    out.push_back(code);
    out.push_back(static_cast<uint8_t>(mid >> 8));
    out.push_back(static_cast<uint8_t>(mid & 0xFFu));
    for (uint8_t i = 0; i < tlen; ++i) out.push_back(tok[i]);
    if (obs >= 0) {
        // Option 6 (Observe)
        if (obs == 0) {
            out.push_back(static_cast<uint8_t>((6u << 4) | 0u));
        } else {
            out.push_back(static_cast<uint8_t>((6u << 4) | 1u));
            out.push_back(static_cast<uint8_t>(obs & 0xFFu));
        }
    }
    if (!payload.empty()) {
        out.push_back(0xFFu);
        out.insert(out.end(), payload.begin(), payload.end());
    }
    return out;
}

} // namespace

TEST_SUITE("applet_v4_iot") {

TEST_CASE("coap.app CON request, retransmission, and Observe notification") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("coap", err, sizeof err));
    auto* coap = static_cast<const CoapApiV1*>(h.loader.get_function("coap", COAP_API_V1_NAME));
    REQUIRE(coap != nullptr);

    bool conn_fired = false;
    CoapConnectConfig cfg{};
    cfg.host         = "10.0.0.1";
    cfg.port         = 5683;
    cfg.use_dtls     = 0;
    cfg.on_connected = [](void* c) { *static_cast<bool*>(c) = true; };
    cfg.ctx          = &conn_fired;

    REQUIRE(coap->connect(&cfg) == 1);
    CHECK(conn_fired);
    CHECK(coap->connected() == 1);

    // 1. Send CON GET; verify retransmission fires after 2000 ms, then ACK resolves callback.
    uint8_t resp_code = 0;
    std::string resp_body;
    struct RespCtx { uint8_t* code; std::string* body; } rctx{&resp_code, &resp_body};
    REQUIRE(coap->request(COAP_M_GET, 1, "/v1/a", "token=x", COAP_FMT_NONE, nullptr, 0,
                          [](uint8_t c, const uint8_t* p, uint32_t n, void* ctx) {
                              auto* rc = static_cast<RespCtx*>(ctx);
                              *rc->code = c;
                              if (p && n) rc->body->assign(reinterpret_cast<const char*>(p), n);
                          },
                          &rctx) == 1);
    REQUIRE(h.drv.sent.size() == 1);

    // Advance 2000ms -> CON retransmitted.
    h.advance_ms(2000);
    CHECK(h.drv.sent.size() == 2);

    // Decode the request MID & token and inject a 2.05 Content ACK.
    CoapMessage req{};
    REQUIRE(CoapCodec::decode(h.drv.sent[0].data.data(), h.drv.sent[0].data.size(), req) == CoapStatus::Ok);
    auto ack = make_coap_pkt(CoapType::Acknowledgement, CoapCode::Content,
                             req.message_id, req.token, req.token_len, -1, "{\"ok\":1}");
    h.mux.on_driver_recv(h.drv.last_open_id, ack.data(), static_cast<uint32_t>(ack.size()));
    CHECK(resp_code == CoapCode::Content);
    CHECK(resp_body == "{\"ok\":1}");

    // 2. Register Observe and inject CON notification -> verify automatic empty ACK!
    std::string obs_payload;
    uint32_t obs_seq = 0;
    struct ObsCtx { std::string* p; uint32_t* s; } octx{&obs_payload, &obs_seq};
    REQUIRE(coap->observe("/v1/r/cmd", "token=x",
                          [](const char*, uint8_t, uint32_t seq, const uint8_t* p, uint32_t n, void* ctx) {
                              auto* oc = static_cast<ObsCtx*>(ctx);
                              *oc->s = seq;
                              if (p && n) oc->p->assign(reinterpret_cast<const char*>(p), n);
                          },
                          &octx) == 1);
    REQUIRE(h.drv.sent.size() == 3);
    CoapMessage obs_req{};
    REQUIRE(CoapCodec::decode(h.drv.sent[2].data.data(), h.drv.sent[2].data.size(), obs_req) == CoapStatus::Ok);
    CHECK(obs_req.has_observe);
    CHECK(obs_req.observe == 0);

    // Server ACK for observe registration.
    auto obs_ack = make_coap_pkt(CoapType::Acknowledgement, CoapCode::Content,
                                 obs_req.message_id, obs_req.token, obs_req.token_len, 0, "");
    h.mux.on_driver_recv(h.drv.last_open_id, obs_ack.data(), static_cast<uint32_t>(obs_ack.size()));

    // Server pushes a CON notification (seq=2).
    const size_t before_notif = h.drv.sent.size();
    auto notif = make_coap_pkt(CoapType::Confirmable, CoapCode::Content,
                               0x55AAu, obs_req.token, obs_req.token_len, 2, "{\"cmd\":1}");
    h.mux.on_driver_recv(h.drv.last_open_id, notif.data(), static_cast<uint32_t>(notif.size()));
    CHECK(obs_seq == 2);
    CHECK(obs_payload == "{\"cmd\":1}");
    // Empty ACK should have been sent automatically!
    REQUIRE(h.drv.sent.size() == before_notif + 1);
    CoapMessage empty_ack{};
    REQUIRE(CoapCodec::decode(h.drv.sent.back().data.data(), h.drv.sent.back().data.size(), empty_ack) == CoapStatus::Ok);
    CHECK(empty_ack.type == CoapType::Acknowledgement);
    CHECK(empty_ack.code == CoapCode::Empty);
    CHECK(empty_ack.message_id == 0x55AAu);
}

TEST_CASE("mqtt.app CONNECT -> CONNACK -> SUBSCRIBE/PUBLISH & incoming QoS 1 PUBACK") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("mqtt", err, sizeof err));
    auto* mqtt = static_cast<const MqttApiV1*>(h.loader.get_function("mqtt", MQTT_API_V1_NAME));
    REQUIRE(mqtt != nullptr);

    bool connected = false;
    std::string rx_topic, rx_body;
    struct Ctx { bool* conn; std::string* t; std::string* b; } mctx{&connected, &rx_topic, &rx_body};

    MqttConnectConfig cfg{};
    cfg.host         = "broker.local";
    cfg.port         = 1883;
    cfg.client_id    = "Main.stm32";
    cfg.username     = "Main.stm32";
    cfg.password     = "tok";
    cfg.keep_alive_s = 30;
    cfg.on_connected = [](void* c) { *static_cast<Ctx*>(c)->conn = true; };
    cfg.on_message   = [](const char* t, const uint8_t* p, uint32_t n, void* c) {
        auto* ctx = static_cast<Ctx*>(c);
        *ctx->t = t;
        ctx->b->assign(reinterpret_cast<const char*>(p), n);
    };
    cfg.ctx = &mctx;

    REQUIRE(mqtt->connect(&cfg) == 1);
    REQUIRE(h.drv.sent.size() == 1);
    CHECK((h.drv.sent[0].data[0] >> 4) == static_cast<uint8_t>(MqttPacketType::Connect));

    // Inject MQTT 5.0 CONNACK (Success, 0 properties).
    const uint8_t connack[] = {0x20, 0x03, 0x00, 0x00, 0x00};
    h.mux.on_driver_recv(h.drv.last_open_id, connack, sizeof connack);
    CHECK(connected);
    CHECK(mqtt->connected() == 1);

    // Subscribe + Publish.
    REQUIRE(mqtt->subscribe("r/cmd/+", 1) == 1);
    const char* msg = "{\"t\":1}";
    REQUIRE(mqtt->publish("t", reinterpret_cast<const uint8_t*>(msg), 7, 0, 0) == 1);

    // Inject incoming QoS 1 PUBLISH on "r/cmd/99" -> verify on_message AND automatic PUBACK!
    const size_t before_pub = h.drv.sent.size();
    uint8_t pub[64];
    MqttPublishHead ph{};
    ph.topic     = "r/cmd/99";
    ph.qos       = Mqtt5Qos::AtLeastOnce;
    ph.packet_id = 42;
    const char* body = "{\"method\":\"led\"}";
    const size_t blen = std::strlen(body);
    const size_t hlen = MqttCodec::publish_head(pub, sizeof pub, ph, blen);
    REQUIRE(hlen > 0);
    std::memcpy(pub + hlen, body, blen);
    h.mux.on_driver_recv(h.drv.last_open_id, pub, static_cast<uint32_t>(hlen + blen));

    CHECK(rx_topic == "r/cmd/99");
    CHECK(rx_body == "{\"method\":\"led\"}");
    REQUIRE(h.drv.sent.size() == before_pub + 1);
    CHECK((h.drv.sent.back().data[0] >> 4) == static_cast<uint8_t>(MqttPacketType::PubAck));
}

TEST_CASE("iot.app over coap.app: full connect, telemetry, RPC (led + app), and NTP") {
    IotTestHost h;
    h.dtls = 0;

    // coap.app running -> iot.app attaches to it.
    char err[64] = {};
    REQUIRE(h.loader.load("coap", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    CHECK(h.loader.state("coap") == KERNEL_APP_RUNNING);
    CHECK(h.loader.state("iot") == KERNEL_APP_RUNNING);

    // Trigger async connect timer (50ms).
    h.advance_ms(60);
    REQUIRE(!h.drv.sent.empty());

    // Helper: ACK every CON request the client sends; capture Observe tokens for /v1/r/cmd.
    uint8_t rpc_tok[4]{};
    bool got_rpc_obs = false;
    size_t acked = 0;

    auto ack_all_pending = [&]() {
        while (acked < h.drv.sent.size()) {
            const auto& pkt = h.drv.sent[acked++];
            CoapMessage m{};
            if (CoapCodec::decode(pkt.data.data(), pkt.data.size(), m) != CoapStatus::Ok) continue;
            if (m.type != CoapType::Confirmable) continue;
            if (m.has_observe && m.observe == 0 && !got_rpc_obs) {
                // Second observe is /v1/r/cmd; inspect raw bytes for "cmd".
                std::string raw(reinterpret_cast<const char*>(pkt.data.data()), pkt.data.size());
                if (raw.find("cmd") != std::string::npos && m.token_len == 4) {
                    std::memcpy(rpc_tok, m.token, 4);
                    got_rpc_obs = true;
                }
            }
            auto ack = make_coap_pkt(CoapType::Acknowledgement, CoapCode::Changed,
                                     m.message_id, m.token, m.token_len,
                                     m.has_observe ? 0 : -1, "");
            h.mux.on_driver_recv(h.drv.last_open_id, ack.data(), static_cast<uint32_t>(ack.size()));
        }
    };

    ack_all_pending();
    REQUIRE(got_rpc_obs);

    // Push an RPC "led" (on=true) over /v1/r/cmd Observe notification!
    const std::string rpc_led = "{\"id\":\"77\",\"method\":\"led\",\"params\":{\"on\":true}}";
    auto notif = make_coap_pkt(CoapType::Confirmable, CoapCode::Content,
                               0x1234u, rpc_tok, 4, 1, rpc_led);
    h.mux.on_driver_recv(h.drv.last_open_id, notif.data(), static_cast<uint32_t>(notif.size()));
    CHECK(h.led == 1);

    // Verify RPC reply was sent to /v1/r/res with "id":"77" and {"led":true}.
    bool saw_led_reply = false;
    for (size_t i = acked; i < h.drv.sent.size(); ++i) {
        std::string raw(reinterpret_cast<const char*>(h.drv.sent[i].data.data()),
                        h.drv.sent[i].data.size());
        if (raw.find("\"id\":\"77\"") != std::string::npos && raw.find("\"led\":true") != std::string::npos) {
            saw_led_reply = true;
        }
    }
    CHECK(saw_led_reply);
    ack_all_pending();

    // Push an RPC "app" (start site -> auto-loads http + site!).
    const std::string rpc_app = "{\"id\":\"78\",\"method\":\"app\",\"params\":{\"action\":\"start\",\"name\":\"site\"}}";
    auto notif2 = make_coap_pkt(CoapType::Confirmable, CoapCode::Content,
                                0x1235u, rpc_tok, 4, 2, rpc_app);
    h.mux.on_driver_recv(h.drv.last_open_id, notif2.data(), static_cast<uint32_t>(notif2.size()));
    CHECK(h.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(h.loader.state("site") == KERNEL_APP_RUNNING);
}

TEST_CASE("iot.app over mqtt.app: connects, subscribes, and serves led RPC") {
    IotTestHost h;

    // Only mqtt.app running -> iot.app attaches to it.
    char err[64] = {};
    REQUIRE(h.loader.load("mqtt", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    CHECK(h.loader.state("coap") == KERNEL_APP_STOPPED);
    CHECK(h.loader.state("mqtt") == KERNEL_APP_RUNNING);

    h.advance_ms(60);
    REQUIRE(h.drv.sent.size() == 1);
    CHECK((h.drv.sent[0].data[0] >> 4) == static_cast<uint8_t>(MqttPacketType::Connect));

    // Inject CONNACK -> iot subscribes & publishes device info + telemetry.
    const uint8_t connack[] = {0x20, 0x03, 0x00, 0x00, 0x00};
    h.mux.on_driver_recv(h.drv.last_open_id, connack, sizeof connack);
    CHECK(h.drv.sent.size() >= 5);

    // Telemetry now carries Wi-Fi radio and netlink health from the C3 snapshot.
    auto find_json = [&](const char* marker, std::string& out) {
        for (const auto& p : h.drv.sent) {
            const std::string raw(reinterpret_cast<const char*>(p.data.data()), p.data.size());
            const size_t at = raw.find(marker);
            if (at == std::string::npos) continue;
            const size_t end = raw.rfind('}');
            if (end == std::string::npos || end <= at) continue;
            out = raw.substr(at, end - at + 1);
            return true;
        }
        return false;
    };
    std::string core_t;
    REQUIRE(find_json("{\"uptimeSeconds\"", core_t));
    CHECK(core_t.find("\"wifiRssiDbm\":-54") != std::string::npos);
    CHECK(core_t.size() < 256);
    std::string link_t;
    REQUIRE(find_json("{\"linkReady\"", link_t));
    CHECK(link_t.find("\"linkReady\":true") != std::string::npos);
    CHECK(link_t.find("\"linkBaud\":2666667") != std::string::npos);
    CHECK(link_t.find("\"linkCrcErrors\":3") != std::string::npos);
    CHECK(link_t.find("\"linkOversize\":1") != std::string::npos);
    CHECK(link_t.find("\"wifiChannel\":6") != std::string::npos);
    CHECK(link_t.find("\"wifiSsid\":\"lab\"") != std::string::npos);
    CHECK(link_t.size() < 256);

    // Inject MQTT RPC on v1/me/r/req -> led on!
    uint8_t pub[128];
    MqttPublishHead ph{};
    ph.topic = "v1/me/r/req";
    ph.qos   = Mqtt5Qos::AtMostOnce;
    const char* body = "{\"id\":\"55\",\"method\":\"led\",\"params\":{\"on\":true}}";
    const size_t blen = std::strlen(body);
    const size_t hlen = MqttCodec::publish_head(pub, sizeof pub, ph, blen);
    std::memcpy(pub + hlen, body, blen);
    h.mux.on_driver_recv(h.drv.last_open_id, pub, static_cast<uint32_t>(hlen + blen));
    CHECK(h.led == 1);
}

// Transport is chosen at run time: whichever transport applet runs, iot.app uses it.

TEST_CASE("iot.app with no transport running starts coap.app") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("iot", err, sizeof err));
    CHECK(h.loader.state("coap") == KERNEL_APP_RUNNING);
    CHECK(h.loader.state("mqtt") == KERNEL_APP_STOPPED);
}

TEST_CASE("when both transports run, iot.app prefers coap.app") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("mqtt", err, sizeof err));
    REQUIRE(h.loader.load("coap", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);
    REQUIRE(!h.drv.sent.empty());
    CHECK(h.drv.last_proto == KERNEL_PROTO_UDP);
}

TEST_CASE("stopping coap.app switches iot.app to mqtt.app") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("coap", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);
    REQUIRE(h.drv.last_proto == KERNEL_PROTO_UDP);

    REQUIRE(h.loader.unload("coap", err, sizeof err));
    h.advance_ms(60);

    CHECK(h.loader.state("coap") == KERNEL_APP_STOPPED);
    CHECK(h.loader.state("mqtt") == KERNEL_APP_RUNNING);
    CHECK(h.drv.last_proto == KERNEL_PROTO_TCP);
    REQUIRE(!h.drv.sent.empty());
    CHECK((h.drv.sent.back().data[0] >> 4) == static_cast<uint8_t>(MqttPacketType::Connect));
}

TEST_CASE("stopping mqtt.app switches iot.app to coap.app") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("mqtt", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);
    REQUIRE(h.drv.last_proto == KERNEL_PROTO_TCP);

    REQUIRE(h.loader.unload("mqtt", err, sizeof err));
    h.advance_ms(60);

    CHECK(h.loader.state("mqtt") == KERNEL_APP_STOPPED);
    CHECK(h.loader.state("coap") == KERNEL_APP_RUNNING);
    CHECK(h.drv.last_proto == KERNEL_PROTO_UDP);
    REQUIRE(!h.drv.sent.empty());
    // CoAP version bits (01) in the first byte of the newest datagram.
    CHECK((h.drv.sent.back().data[0] >> 6) == 1);
}

TEST_CASE("restarting iot.app picks the transport that is running") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("coap", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);

    // coap stopped while iot runs: iot moves to mqtt.
    REQUIRE(h.loader.unload("coap", err, sizeof err));
    h.advance_ms(60);
    REQUIRE(h.loader.state("mqtt") == KERNEL_APP_RUNNING);

    // Restart iot: coap is still stopped, so mqtt is the one picked.
    REQUIRE(h.loader.unload("iot", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);
    CHECK(h.loader.state("coap") == KERNEL_APP_STOPPED);
    CHECK(h.loader.state("mqtt") == KERNEL_APP_RUNNING);
    CHECK(h.drv.last_proto == KERNEL_PROTO_TCP);
}

TEST_CASE("stop of a transport applet returns use transport.set") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("mqtt", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);
    const uint8_t connack[] = {0x20, 0x03, 0x00, 0x00, 0x00};
    h.mux.on_driver_recv(h.drv.last_open_id, connack, sizeof connack);

    const size_t before = h.drv.sent.size();
    const char* body = "{\"id\":\"90\",\"method\":\"applet\",\"params\":{\"action\":\"stop\",\"name\":\"mqtt\"}}";
    uint8_t pub[192];
    MqttPublishHead ph{};
    ph.topic = "v1/me/r/req";
    ph.qos   = Mqtt5Qos::AtMostOnce;
    const size_t blen = std::strlen(body);
    const size_t hlen = MqttCodec::publish_head(pub, sizeof pub, ph, blen);
    std::memcpy(pub + hlen, body, blen);
    h.mux.on_driver_recv(h.drv.last_open_id, pub, static_cast<uint32_t>(hlen + blen));

    std::string reply;
    for (size_t i = before; i < h.drv.sent.size(); ++i) {
        reply.append(reinterpret_cast<const char*>(h.drv.sent[i].data.data()),
                     h.drv.sent[i].data.size());
    }
    CHECK(reply.find("use transport.set") != std::string::npos);
    CHECK(h.loader.state("mqtt") == KERNEL_APP_RUNNING);
}

TEST_CASE("transport.set schedules a hot-switch to the other transport") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("coap", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);

    uint8_t rpc_tok[4]{};
    bool got_tok = false;
    for (size_t i = 0; i < h.drv.sent.size(); ++i) {
        CoapMessage m{};
        if (CoapCodec::decode(h.drv.sent[i].data.data(), h.drv.sent[i].data.size(), m) != CoapStatus::Ok) continue;
        if (m.type != CoapType::Confirmable) continue;
        std::string raw(reinterpret_cast<const char*>(h.drv.sent[i].data.data()), h.drv.sent[i].data.size());
        if (m.has_observe && m.observe == 0 && raw.find("cmd") != std::string::npos && m.token_len == 4) {
            std::memcpy(rpc_tok, m.token, 4);
            got_tok = true;
        }
        auto ack = make_coap_pkt(CoapType::Acknowledgement, CoapCode::Changed,
                                 m.message_id, m.token, m.token_len,
                                 m.has_observe ? 0 : -1, "");
        h.mux.on_driver_recv(h.drv.last_open_id, ack.data(), static_cast<uint32_t>(ack.size()));
    }
    REQUIRE(got_tok);

    const std::string rpc =
        "{\"id\":\"90\",\"method\":\"applet\",\"params\":{\"action\":\"transport.set\",\"transport\":\"mqtt\"}}";
    auto notif = make_coap_pkt(CoapType::Confirmable, CoapCode::Content,
                               0x2222u, rpc_tok, 4, 1, rpc);
    h.mux.on_driver_recv(h.drv.last_open_id, notif.data(), static_cast<uint32_t>(notif.size()));

    CHECK(h.loader.state("coap") == KERNEL_APP_RUNNING);
    h.advance_ms(500);   // deferred transport.set
    CHECK(h.loader.state("coap") == KERNEL_APP_STOPPED);
    CHECK(h.loader.state("mqtt") == KERNEL_APP_RUNNING);
    h.advance_ms(60);    // connect timer armed by attach_transport
    CHECK(h.drv.last_proto == KERNEL_PROTO_TCP);
}

TEST_CASE("iot.app starts on the transport saved in cfg/iot.json") {
    IotTestHost h;
    h.files["cfg/iot.json"] =
        "{\"logsEnabled\":true,\"logLevel\":\"info\",\"transport\":\"mqtt\"}";
    char err[64] = {};
    // Booting with both transports running must not override the saved choice.
    REQUIRE(h.loader.load("coap", err, sizeof err));
    REQUIRE(h.loader.load("mqtt", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    CHECK(h.loader.state("mqtt") == KERNEL_APP_RUNNING);
    CHECK(h.loader.state("coap") == KERNEL_APP_STOPPED);
    h.advance_ms(60);
    REQUIRE(!h.drv.sent.empty());
    CHECK(h.drv.last_proto == KERNEL_PROTO_TCP);
}

TEST_CASE("transport.set saves the choice and a later iot start keeps it") {
    IotTestHost h;
    char err[64] = {};
    REQUIRE(h.loader.load("coap", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);

    uint8_t rpc_tok[4]{};
    bool got_tok = false;
    for (size_t i = 0; i < h.drv.sent.size(); ++i) {
        CoapMessage m{};
        if (CoapCodec::decode(h.drv.sent[i].data.data(), h.drv.sent[i].data.size(), m) != CoapStatus::Ok) continue;
        if (m.type != CoapType::Confirmable) continue;
        std::string raw(reinterpret_cast<const char*>(h.drv.sent[i].data.data()), h.drv.sent[i].data.size());
        if (m.has_observe && m.observe == 0 && raw.find("cmd") != std::string::npos && m.token_len == 4) {
            std::memcpy(rpc_tok, m.token, 4);
            got_tok = true;
        }
        auto ack = make_coap_pkt(CoapType::Acknowledgement, CoapCode::Changed,
                                 m.message_id, m.token, m.token_len,
                                 m.has_observe ? 0 : -1, "");
        h.mux.on_driver_recv(h.drv.last_open_id, ack.data(), static_cast<uint32_t>(ack.size()));
    }
    REQUIRE(got_tok);

    const std::string rpc =
        "{\"id\":\"91\",\"method\":\"applet\",\"params\":{\"action\":\"transport.set\",\"transport\":\"mqtt\"}}";
    auto notif = make_coap_pkt(CoapType::Confirmable, CoapCode::Content,
                               0x3333u, rpc_tok, 4, 1, rpc);
    h.mux.on_driver_recv(h.drv.last_open_id, notif.data(), static_cast<uint32_t>(notif.size()));
    h.advance_ms(500);
    REQUIRE(h.loader.state("mqtt") == KERNEL_APP_RUNNING);
    REQUIRE(h.files.count("cfg/iot.json") == 1);
    CHECK(h.files["cfg/iot.json"].find("\"transport\":\"mqtt\"") != std::string::npos);
    CHECK(h.files["cfg/iot.json"].find("\"logsEnabled\":") != std::string::npos);

    // Restart iot only: the running mqtt applet is picked from the saved config.
    REQUIRE(h.loader.unload("iot", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    CHECK(h.loader.state("mqtt") == KERNEL_APP_RUNNING);
    CHECK(h.loader.state("coap") == KERNEL_APP_STOPPED);
    h.advance_ms(60);
    CHECK(h.drv.last_proto == KERNEL_PROTO_TCP);
}

TEST_CASE("applet list with 8+ applets and rpc-list are not truncated") {
    IotTestHost h;
    for (const char* name : {"coap", "http", "iot", "mqtt", "rpc", "site", "store", "uart"}) {
        CHECK(h.loader.register_stopped(name));
    }
    char err[64] = {};
    REQUIRE(h.loader.load("mqtt", err, sizeof err));
    REQUIRE(h.loader.load("iot", err, sizeof err));
    h.advance_ms(60);
    const uint8_t connack[] = {0x20, 0x03, 0x00, 0x00, 0x00};
    h.mux.on_driver_recv(h.drv.last_open_id, connack, sizeof connack);

    auto send_rpc = [&](const char* body) -> std::string {
        const size_t before = h.drv.sent.size();
        uint8_t pub[160];
        MqttPublishHead ph{};
        ph.topic = "v1/me/r/req";
        ph.qos   = Mqtt5Qos::AtMostOnce;
        const size_t blen = std::strlen(body);
        const size_t hlen = MqttCodec::publish_head(pub, sizeof pub, ph, blen);
        std::memcpy(pub + hlen, body, blen);
        h.mux.on_driver_recv(h.drv.last_open_id, pub, static_cast<uint32_t>(hlen + blen));
        std::string reply;
        for (size_t i = before; i < h.drv.sent.size(); ++i) {
            reply.append(reinterpret_cast<const char*>(h.drv.sent[i].data.data()),
                         h.drv.sent[i].data.size());
        }
        return reply;
    };

    const std::string list_reply = send_rpc("{\"id\":\"91\",\"method\":\"applet\",\"params\":{\"action\":\"list\"}}");
    CHECK(list_reply.find("\"uart\"") != std::string::npos);
    CHECK(list_reply.find("\"kind\":\"external\"") != std::string::npos);
    CHECK(list_reply.find("\"role\":\"core\"") != std::string::npos);
    CHECK(list_reply.find("\"role\":\"transport\"") != std::string::npos);
    CHECK(list_reply.find("]}}\"") == std::string::npos);
    CHECK(list_reply.size() > 450);
    // Ends with ]}} (closing applets array, data object, and RPC envelope).
    CHECK(list_reply.rfind("]}}") == list_reply.size() - 3);

    const std::string cat_reply = send_rpc("{\"id\":\"92\",\"method\":\"rpc-list\",\"params\":{}}");
    CHECK(cat_reply.find("\"cmd\"") != std::string::npos);
    CHECK(cat_reply.rfind("]}}") == cat_reply.size() - 3);
}

} // TEST_SUITE
