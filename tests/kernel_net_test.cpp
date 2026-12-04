#include "doctest.h"

#include <cstring>
#include <string>
#include <vector>

#include "kernel/net_ipd.h"
#include "kernel/net_mux.h"

namespace {

class MockNetDriver final : public kernel::NetDriver {
public:
    bool        up         = true;
    std::string ip_addr    = "192.168.1.21";
    uint32_t    speed      = 460800;
    uint8_t     limit      = 5;
    uint16_t    srv_port   = 0;

    struct Sent { uint8_t id; std::string data; };
    std::vector<Sent>    sent;
    std::vector<uint8_t> opened;
    std::vector<uint8_t> closed;

    bool        is_up() const noexcept override { return up; }
    const char* ip() const noexcept override { return ip_addr.c_str(); }
    uint32_t    link_speed() const noexcept override { return speed; }
    uint8_t     max_sockets() const noexcept override { return limit; }

    bool start_server(uint16_t port) noexcept override { srv_port = port; return true; }
    void stop_server() noexcept override { srv_port = 0; }
    bool open_client(uint8_t id, KernelSockProto, const char*, uint16_t) noexcept override
    {
        opened.push_back(id);
        return true;
    }
    int32_t send(uint8_t id, const uint8_t* data, uint32_t len) noexcept override
    {
        sent.push_back({id, std::string(reinterpret_cast<const char*>(data), len)});
        return static_cast<int32_t>(len);
    }
    void close(uint8_t id) noexcept override { closed.push_back(id); }
};

} // namespace

TEST_SUITE("kernel_net") {

TEST_CASE("NetMux enforces driver max_sockets limit and separates outbound from inbound slots")
{
    MockNetDriver drv;
    drv.limit = 5;
    kernel::NetMux mux(&drv);
    KernelNetApi api{};
    kernel::NetMux::bind_api(&mux, api);

    CHECK(api.is_up() == 1);
    CHECK(api.max_sockets() == 5);
    CHECK(std::strcmp(api.ip(), "192.168.1.21") == 0);

    // Listen on port 80 does not consume a data link slot.
    KernelSocket accepted = KERNEL_INVALID_SOCKET;
    std::string  rx_client;
    bool         client_closed = false;

    struct ClientCtx {
        std::string* rx;
        bool*        closed;
    } cctx{&rx_client, &client_closed};

    struct ServerCtx {
        KernelNetApi* api;
        KernelSocket* accepted;
        ClientCtx*    cctx;
    } sctx{&api, &accepted, &cctx};

    KernelNetCallbacks srv_cb{};
    srv_cb.on_accept = [](KernelSocket, KernelSocket client, void* raw) {
        auto* sc = static_cast<ServerCtx*>(raw);
        *sc->accepted = client;
        KernelNetCallbacks ccb{};
        ccb.on_recv = [](KernelSocket, const uint8_t* d, uint32_t n, void* r) {
            static_cast<ClientCtx*>(r)->rx->append(reinterpret_cast<const char*>(d), n);
        };
        ccb.on_close = [](KernelSocket, int, void* r) {
            *static_cast<ClientCtx*>(r)->closed = true;
        };
        sc->api->set_callbacks(client, &ccb, sc->cctx);
    };

    const KernelSocket listener = api.listen(80, &srv_cb, &sctx);
    REQUIRE(listener >= 0);
    CHECK(drv.srv_port == 80);
    CHECK(mux.active_sockets() == 0);

    // Outbound connect allocates from top slot down (id 4, then 3).
    std::string udp_rx;
    KernelNetCallbacks udp_cb{};
    udp_cb.on_recv = [](KernelSocket, const uint8_t* d, uint32_t n, void* r) {
        static_cast<std::string*>(r)->append(reinterpret_cast<const char*>(d), n);
    };
    const KernelSocket s_udp = api.connect(KERNEL_PROTO_UDP, "iot.cogitor.dev", 5684, &udp_cb, &udp_rx);
    CHECK(s_udp == 4);

    // Driver echoes "4,CONNECT" -> ignored because slot 4 is already outbound open.
    mux.on_driver_accept(4);
    CHECK(accepted == KERNEL_INVALID_SOCKET);

    // Inbound HTTP client arrives on link 0.
    mux.on_driver_accept(0);
    CHECK(accepted == 0);
    CHECK(mux.active_sockets() == 2);

    const char req[] = "GET / HTTP/1.1\r\n\r\n";
    mux.on_driver_recv(0, reinterpret_cast<const uint8_t*>(req), sizeof(req) - 1);
    CHECK(rx_client == req);

    // UDP datagram arrives on link 4 -> delivered to udp_cb without touching HTTP.
    const uint8_t pkt[] = {0x40, 0x01, 0x12, 0x34};
    mux.on_driver_recv(4, pkt, sizeof pkt);
    CHECK(udp_rx.size() == 4);

    // Reply on HTTP client 0.
    const char resp[] = "HTTP/1.1 200 OK\r\n\r\n";
    CHECK(api.send(0, reinterpret_cast<const uint8_t*>(resp), sizeof(resp) - 1) == sizeof(resp) - 1);
    REQUIRE(drv.sent.size() == 1);
    CHECK(drv.sent[0].id == 0);

    // Fill remaining 3 slots (3, 2, 1), then next connect must fail (limit = 5).
    CHECK(api.connect(KERNEL_PROTO_TCP, "a", 1, &udp_cb, &udp_rx) == 3);
    CHECK(api.connect(KERNEL_PROTO_TCP, "b", 2, &udp_cb, &udp_rx) == 2);
    CHECK(api.connect(KERNEL_PROTO_TCP, "c", 3, &udp_cb, &udp_rx) == 1);
    CHECK(api.connect(KERNEL_PROTO_TCP, "d", 4, &udp_cb, &udp_rx) == KERNEL_INVALID_SOCKET);

    // Remote closes HTTP client 0.
    mux.on_driver_close(0, 0);
    CHECK(client_closed);
    CHECK(mux.active_sockets() == 4);

    // Close listener.
    api.close(listener);
    CHECK(drv.srv_port == 0);
}

TEST_CASE("NetIpdParser demultiplexes lines, CONNECT, CLOSED, prompts and raw +IPD bytes")
{
    struct Events {
        std::vector<std::string> lines;
        std::vector<uint8_t>     connects;
        std::vector<uint8_t>     closes;
        int                      prompts = 0;
        std::vector<std::pair<uint8_t, std::string>> payloads;
    } ev;

    kernel::NetIpdParser::Sink sink{};
    sink.ctx = &ev;
    sink.on_line = [](const char* l, size_t n, void* c) {
        static_cast<Events*>(c)->lines.emplace_back(l, n);
    };
    sink.on_prompt = [](void* c) { ++static_cast<Events*>(c)->prompts; };
    sink.on_connect = [](uint8_t id, void* c) { static_cast<Events*>(c)->connects.push_back(id); };
    sink.on_close = [](uint8_t id, void* c) { static_cast<Events*>(c)->closes.push_back(id); };
    sink.on_recv = [](uint8_t id, const uint8_t* d, uint32_t n, void* c) {
        static_cast<Events*>(c)->payloads.push_back({id, std::string(reinterpret_cast<const char*>(d), n)});
    };

    kernel::NetIpdParser parser(sink);

    // Feed mixed stream including raw binary bytes (0x00, 0x0A) inside +IPD.
    std::string stream =
        "OK\r\n"
        "0,CONNECT\r\n"
        "\r\n+IPD,0,12:GET / HTTP/1"
        "+IPD,4,5:";
    stream.push_back('\x00');
    stream.push_back('\x0A');
    stream.push_back('\xFF');
    stream.push_back('A');
    stream.push_back('B');
    stream += ">0,CLOSED\r\n";

    // Feed byte-by-byte to stress state transitions.
    for (char ch : stream) {
        const uint8_t b = static_cast<uint8_t>(ch);
        parser.feed(&b, 1);
    }

    REQUIRE(ev.lines.size() == 1);
    CHECK(ev.lines[0] == "OK");
    REQUIRE(ev.connects.size() == 1);
    CHECK(ev.connects[0] == 0);
    REQUIRE(ev.closes.size() == 1);
    CHECK(ev.closes[0] == 0);
    CHECK(ev.prompts == 1);

    // Reassemble per-socket payloads (chunked by byte-by-byte flush).
    std::string s0, s4;
    for (const auto& p : ev.payloads) {
        if (p.first == 0) s0 += p.second;
        if (p.first == 4) s4 += p.second;
    }
    CHECK(s0 == "GET / HTTP/1");
    CHECK(s4.size() == 5);
    CHECK(static_cast<uint8_t>(s4[0]) == 0x00);
    CHECK(static_cast<uint8_t>(s4[1]) == 0x0A);
    CHECK(static_cast<uint8_t>(s4[2]) == 0xFF);
}

} // namespace
