#ifndef KERNEL_NET_MUX_H
#define KERNEL_NET_MUX_H

/**
 * @file net_mux.h
 * @brief Protocol-agnostic, event-driven socket multiplexer implementing KernelNetApi.
 *
 * Bridges any concrete network driver (lwIP, W5500, host mock) to applets. The
 * driver's maximum concurrent socket count is hidden in NetDriver::max_sockets()
 * and enforced here.
 *
 * No protocol logic (HTTP, CoAP, MQTT) lives here: inbound bytes are delivered verbatim
 * to each socket's `on_recv` callback.
 */

#include <cstdint>

#include "kernel/kernel_api.h"

namespace kernel {

/** @brief Low-level network adapter implemented by a hardware driver (e.g. lwIP). */
class NetDriver {
public:
    virtual ~NetDriver() = default;

    virtual bool        is_up() const noexcept = 0;
    virtual const char* ip() const noexcept = 0;
    virtual uint32_t    link_speed() const noexcept = 0;
    virtual uint8_t     max_sockets() const noexcept = 0;

    virtual bool    start_server(uint16_t port) noexcept = 0;
    virtual void    stop_server() noexcept = 0;
    virtual bool    open_client(uint8_t id, KernelSockProto proto,
                                const char* host, uint16_t port) noexcept = 0;
    virtual int32_t send(uint8_t id, const uint8_t* data, uint32_t len) noexcept = 0;
    virtual void    close(uint8_t id) noexcept = 0;

    // Optional control surface; drivers without a peer link keep the defaults.
    virtual bool ctl_status(KernelNetCtlStatus&) noexcept { return false; }
    virtual bool ctl_wifi_connect() noexcept { return false; }
    virtual bool ctl_wifi_disconnect() noexcept { return false; }
    virtual bool ctl_ota_begin(uint32_t, const uint8_t[32]) noexcept { return false; }
    virtual bool ctl_ota_write(const uint8_t*, uint32_t) noexcept { return false; }
    virtual bool ctl_ota_end() noexcept { return false; }
    virtual void ctl_ota_abort() noexcept {}
};

class NetMux {
public:
    static constexpr uint8_t      kMaxSocketsLimit = 8;
    static constexpr KernelSocket kListenerHandle  = 100;

    NetMux() noexcept = default;
    explicit NetMux(NetDriver* driver) noexcept;

    void set_driver(NetDriver* driver) noexcept { driver_ = driver; }

    //--- KernelNetApi operations ---

    bool         is_up() const noexcept;
    const char*  ip() const noexcept;
    uint32_t     link_speed() const noexcept;
    uint8_t      max_sockets() const noexcept;

    KernelSocket listen(uint16_t port, const KernelNetCallbacks* cb, void* ctx) noexcept;
    KernelSocket connect(KernelSockProto proto, const char* host, uint16_t port,
                         const KernelNetCallbacks* cb, void* ctx) noexcept;
    bool         set_callbacks(KernelSocket sock, const KernelNetCallbacks* cb, void* ctx) noexcept;
    int32_t      send(KernelSocket sock, const uint8_t* data, uint32_t len) noexcept;
    void         close(KernelSocket sock) noexcept;

    //--- Inbound notifications from the NetDriver (run on the event loop thread) ---

    void on_driver_accept(uint8_t conn_id) noexcept;
    void on_driver_recv(uint8_t conn_id, const uint8_t* data, uint32_t len) noexcept;
    void on_driver_close(uint8_t conn_id, int reason) noexcept;

    /** @brief Number of currently active data sockets (excluding listener). */
    uint8_t active_sockets() const noexcept;

    /** @brief Fill a C KernelNetApi vtable bound to a singleton/active NetMux instance. */
    static void bind_api(NetMux* instance, KernelNetApi& out) noexcept;

private:
    struct Slot {
        bool               open = false;
        bool               inbound = false;
        KernelSockProto    proto = KERNEL_PROTO_TCP;
        KernelNetCallbacks cb{};
        void*              ctx = nullptr;
    };

    uint8_t limit() const noexcept;
    bool    valid_data_sock(KernelSocket sock) const noexcept;

    NetDriver*         driver_ = nullptr;
    Slot               slots_[kMaxSocketsLimit]{};
    bool               listening_ = false;
    uint16_t           listen_port_ = 0;
    KernelNetCallbacks listen_cb_{};
    void*              listen_ctx_ = nullptr;
};

} // namespace kernel

#endif
