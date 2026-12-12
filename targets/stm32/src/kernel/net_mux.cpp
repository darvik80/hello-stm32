#include "kernel/net_mux.h"

namespace kernel {

namespace {
NetMux* g_active_mux = nullptr;
} // namespace

NetMux::NetMux(NetDriver* driver) noexcept
    : driver_(driver)
{
}

uint8_t NetMux::limit() const noexcept
{
    if (!driver_) return 0;
    const uint8_t n = driver_->max_sockets();
    return n > kMaxSocketsLimit ? kMaxSocketsLimit : n;
}

bool NetMux::valid_data_sock(KernelSocket sock) const noexcept
{
    return sock >= 0 && sock < static_cast<KernelSocket>(limit()) && slots_[sock].open;
}

bool NetMux::is_up() const noexcept
{
    return driver_ && driver_->is_up();
}

const char* NetMux::ip() const noexcept
{
    return driver_ ? driver_->ip() : "";
}

uint32_t NetMux::link_speed() const noexcept
{
    return driver_ ? driver_->link_speed() : 0u;
}

uint8_t NetMux::max_sockets() const noexcept
{
    return limit();
}

KernelSocket NetMux::listen(uint16_t port, const KernelNetCallbacks* cb, void* ctx) noexcept
{
    if (!driver_ || port == 0 || !cb || listening_) return KERNEL_INVALID_SOCKET;
    if (!driver_->start_server(port)) return KERNEL_INVALID_SOCKET;

    listening_   = true;
    listen_port_ = port;
    listen_cb_   = *cb;
    listen_ctx_  = ctx;
    return kListenerHandle;
}

KernelSocket NetMux::connect(KernelSockProto proto, const char* host, uint16_t port,
                             const KernelNetCallbacks* cb, void* ctx) noexcept
{
    if (!driver_ || !host || host[0] == '\0' || port == 0 || !cb) return KERNEL_INVALID_SOCKET;

    const uint8_t max_n = limit();
    // Allocate outbound clients from the top slot down so inbound server links
    // (which the driver assigns from 0 upward) rarely collide with outbound sockets.
    for (int i = static_cast<int>(max_n) - 1; i >= 0; --i) {
        if (!slots_[i].open) {
            slots_[i].open    = true;
            slots_[i].inbound = false;
            slots_[i].proto   = proto;
            slots_[i].cb      = *cb;
            slots_[i].ctx     = ctx;
            if (!driver_->open_client(static_cast<uint8_t>(i), proto, host, port)) {
                slots_[i] = Slot{};
                return KERNEL_INVALID_SOCKET;
            }
            return static_cast<KernelSocket>(i);
        }
    }
    return KERNEL_INVALID_SOCKET;
}

bool NetMux::set_callbacks(KernelSocket sock, const KernelNetCallbacks* cb, void* ctx) noexcept
{
    if (!cb) return false;
    if (sock == kListenerHandle && listening_) {
        listen_cb_  = *cb;
        listen_ctx_ = ctx;
        return true;
    }
    if (!valid_data_sock(sock)) return false;
    slots_[sock].cb  = *cb;
    slots_[sock].ctx = ctx;
    return true;
}

int32_t NetMux::send(KernelSocket sock, const uint8_t* data, uint32_t len) noexcept
{
    if (!driver_ || !valid_data_sock(sock)) return -1;
    if (len == 0) return 0;
    if (!data) return -1;
    return driver_->send(static_cast<uint8_t>(sock), data, len);
}

void NetMux::close(KernelSocket sock) noexcept
{
    if (!driver_) return;
    if (sock == kListenerHandle) {
        if (!listening_) return;
        listening_   = false;
        listen_port_ = 0;
        listen_cb_   = KernelNetCallbacks{};
        listen_ctx_  = nullptr;
        driver_->stop_server();
        return;
    }
    if (!valid_data_sock(sock)) return;

    slots_[sock] = Slot{};
    driver_->close(static_cast<uint8_t>(sock));
}

void NetMux::on_driver_accept(uint8_t conn_id) noexcept
{
    if (conn_id >= limit()) return;

    // Outbound connect() already marked this slot open; ignore its echo "<id>,CONNECT".
    if (slots_[conn_id].open) return;

    if (!listening_) {
        if (driver_) driver_->close(conn_id);
        return;
    }

    Slot& s = slots_[conn_id];
    s.open    = true;
    s.inbound = true;
    s.proto   = KERNEL_PROTO_TCP;
    s.cb      = listen_cb_;
    s.ctx     = listen_ctx_;

    if (listen_cb_.on_accept) {
        listen_cb_.on_accept(kListenerHandle, static_cast<KernelSocket>(conn_id), listen_ctx_);
    }
}

void NetMux::on_driver_recv(uint8_t conn_id, const uint8_t* data, uint32_t len) noexcept
{
    if (conn_id >= limit() || !slots_[conn_id].open || !data || len == 0) return;
    const auto cb = slots_[conn_id].cb.on_recv;
    void* const ctx = slots_[conn_id].ctx;
    if (cb) cb(static_cast<KernelSocket>(conn_id), data, len, ctx);
}

void NetMux::on_driver_close(uint8_t conn_id, int reason) noexcept
{
    if (conn_id >= limit() || !slots_[conn_id].open) return;
    const auto cb = slots_[conn_id].cb.on_close;
    void* const ctx = slots_[conn_id].ctx;
    slots_[conn_id] = Slot{};
    if (cb) cb(static_cast<KernelSocket>(conn_id), reason, ctx);
}

uint8_t NetMux::active_sockets() const noexcept
{
    uint8_t n = 0;
    const uint8_t max_n = limit();
    for (uint8_t i = 0; i < max_n; ++i) {
        if (slots_[i].open) ++n;
    }
    return n;
}

void NetMux::bind_api(NetMux* instance, KernelNetApi& out) noexcept
{
    g_active_mux = instance;
    out.is_up         = []() -> int { return (g_active_mux && g_active_mux->is_up()) ? 1 : 0; };
    out.ip            = []() -> const char* { return g_active_mux ? g_active_mux->ip() : ""; };
    out.link_speed    = []() -> uint32_t { return g_active_mux ? g_active_mux->link_speed() : 0u; };
    out.max_sockets   = []() -> uint8_t { return g_active_mux ? g_active_mux->max_sockets() : 0u; };
    out.listen        = [](uint16_t port, const KernelNetCallbacks* cb, void* ctx) -> KernelSocket {
        return g_active_mux ? g_active_mux->listen(port, cb, ctx) : KERNEL_INVALID_SOCKET;
    };
    out.connect       = [](KernelSockProto proto, const char* host, uint16_t port,
                           const KernelNetCallbacks* cb, void* ctx) -> KernelSocket {
        return g_active_mux ? g_active_mux->connect(proto, host, port, cb, ctx) : KERNEL_INVALID_SOCKET;
    };
    out.set_callbacks = [](KernelSocket s, const KernelNetCallbacks* cb, void* ctx) -> int {
        return (g_active_mux && g_active_mux->set_callbacks(s, cb, ctx)) ? 1 : 0;
    };
    out.send          = [](KernelSocket s, const uint8_t* d, uint32_t n) -> int32_t {
        return g_active_mux ? g_active_mux->send(s, d, n) : -1;
    };
    out.close         = [](KernelSocket s) {
        if (g_active_mux) g_active_mux->close(s);
    };
}

} // namespace kernel
