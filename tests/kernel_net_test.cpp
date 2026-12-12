#include "doctest.h"

#include <cstring>
#include <string>
#include <vector>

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

TEST_CASE("NetDriver netctl surface reports unsupported by default")
{
    MockNetDriver drv;
    KernelNetCtlStatus st{};
    const uint8_t sha[32]{};
    const uint8_t byte = 0;

    CHECK_FALSE(drv.ctl_status(st));
    CHECK_FALSE(drv.ctl_wifi_connect());
    CHECK_FALSE(drv.ctl_wifi_disconnect());
    CHECK_FALSE(drv.ctl_ota_begin(1, sha));
    CHECK_FALSE(drv.ctl_ota_write(&byte, 1));
    CHECK_FALSE(drv.ctl_ota_end());
    drv.ctl_ota_abort();
}

} // namespace
