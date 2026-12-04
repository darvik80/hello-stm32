#ifndef ESP_AT_NET_DRIVER_H
#define ESP_AT_NET_DRIVER_H

/**
 * @file esp_at_net_driver.h
 * @brief Event-driven ESP-AT network adapter implementing kernel::NetDriver.
 *
 * Sole owner of USART3 (runs inside TProcEsp). Uses kernel::NetIpdParser to
 * demultiplex raw socket events (+IPD, CONNECT, CLOSED) with zero HTTP/CoAP/MQTT
 * knowledge, queuing them into a fixed-capacity ring drained by TProcApp into NetMux.
 *
 * Hardware socket limit (CIPMUX=1: 5 concurrent links 0..4) is encapsulated here.
 */

#include <cstddef>
#include <cstdint>

#include "esp-at/esp_uart.h"
#include "kernel/net_ipd.h"
#include "kernel/net_mux.h"
#include "kernel/rtos.h"

class EspAtNetDriver final : public kernel::NetDriver {
public:
    static constexpr uint8_t  kMaxSockets  = 5;     ///< ESP-AT CIPMUX=1 links 0..4.
    static constexpr uint8_t  kEventCap    = 24;    ///< Queued RX/accept/close events.
    static constexpr uint16_t kChunkCap    = 256;   ///< Matches NetIpdParser::kChunkCap.
    static constexpr uint32_t kSendChunk   = 1024;  ///< Bytes per AT+CIPSEND.

    EspAtNetDriver(EspUart& uart, kernel::rtos::Event& esp_wake, kernel::rtos::Event& app_wake) noexcept;

    /** @brief Configure Wi-Fi credentials so TProcEsp brings up the link automatically. */
    void set_wifi_creds(const char* ssid, const char* pass) noexcept
    {
        wifi_ssid_ = ssid;
        wifi_pass_ = pass;
    }

    /** @brief Optional callback posted when Wi-Fi joins and obtains an IP. */
    void set_link_cb(void (*on_up)(const char* ip, void* ctx), void* ctx) noexcept
    {
        on_up_  = on_up;
        up_ctx_ = ctx;
    }

    /** @brief Process body (TProcEsp): owns USART3 and services AT commands + RX forever. */
    [[noreturn]] void run();

    /** @brief Join Wi-Fi, bump baud to 460800, enable CIPMUX=1. Safe to call from TProcApp. */
    bool bringup(const char* ssid, const char* pass) noexcept;

    /** @brief Drain queued accept/recv/close events into @p mux (called from TProcApp). */
    void drain_events(kernel::NetMux& mux) noexcept;

    //--- kernel::NetDriver ---
    bool        is_up() const noexcept override { return up_; }
    const char* ip() const noexcept override { return ip_; }
    uint32_t    link_speed() const noexcept override { return baud_; }
    uint8_t     max_sockets() const noexcept override { return kMaxSockets; }

    bool    start_server(uint16_t port) noexcept override;
    void    stop_server() noexcept override;
    bool    open_client(uint8_t id, KernelSockProto proto,
                        const char* host, uint16_t port) noexcept override;
    int32_t send(uint8_t id, const uint8_t* data, uint32_t len) noexcept override;
    void    close(uint8_t id) noexcept override;

private:
    enum class EvKind : uint8_t { Accept, Recv, FrameEnd, Close };

    struct RxEvent {
        EvKind   kind = EvKind::Close;
        uint8_t  conn = 0;
        uint16_t len  = 0;
        uint8_t  data[kChunkCap]{};
    };

    enum class CmdKind : uint8_t { None, Bringup, AtCmd, Send };
    enum class CmdPhase : uint8_t { Idle, WaitReply, WaitPrompt, WaitSendOk };

    struct Cmd {
        CmdKind        kind        = CmdKind::None;
        volatile bool  done        = false;
        bool           ok          = false;
        char           text[192]{};
        const char*    ok_alt      = nullptr;
        uint32_t       timeout_ms  = 2000;
        const char*    ssid        = nullptr;
        const char*    pass        = nullptr;
        const uint8_t* tx_data     = nullptr;
        uint32_t       tx_len      = 0;
        uint8_t        conn        = 0;
    };

    bool run_cmd(Cmd& c) noexcept;
    void process_cmd() noexcept;
    void exec_bringup(Cmd& c) noexcept;
    bool exec_at_sync(const char* cmd, uint32_t timeout_ms,
                      const char* ok_alt = nullptr, bool capture_ip = false) noexcept;
    bool exec_send_sync(uint8_t conn, const uint8_t* data, uint32_t len) noexcept;
    void pump_uart() noexcept;

    void push_event(EvKind kind, uint8_t conn, const uint8_t* data, uint16_t len) noexcept;
    bool pop_event(RxEvent& out) noexcept;

    static void s_on_line(const char* line, size_t len, void* ctx);
    static void s_on_prompt(void* ctx);
    static void s_on_connect(uint8_t id, void* ctx);
    static void s_on_close(uint8_t id, void* ctx);
    static void s_on_recv(uint8_t id, const uint8_t* data, uint32_t len, void* ctx);
    static void s_on_ipd_end(uint8_t id, void* ctx);

    EspUart&             uart_;
    kernel::rtos::Event& esp_wake_;
    kernel::rtos::Event& app_wake_;
    kernel::NetIpdParser parser_;

    kernel::rtos::Mutex  cmd_mutex_;
    kernel::rtos::Event  cmd_done_;
    Cmd* volatile        pending_cmd_ = nullptr;

    // Synchronous reply state owned exclusively by TProcEsp during exec_*_sync().
    volatile bool        got_ok_         = false;
    volatile bool        got_err_        = false;
    volatile bool        got_prompt_     = false;
    volatile bool        got_send_ok_    = false;
    const char*          active_ok_alt_  = nullptr;
    bool                 capture_ip_     = false;
    char                 ip_scratch_[24]{};
    volatile int8_t      suppress_conn_  = -1;

    bool                 up_             = false;
    char                 ip_[24]{};
    uint32_t             baud_           = 115200;
    const char*          wifi_ssid_      = nullptr;
    const char*          wifi_pass_      = nullptr;

    void               (*on_up_)(const char*, void*) = nullptr;
    void*                up_ctx_         = nullptr;

    // SPSC ring from TProcEsp -> TProcApp.
    RxEvent              events_[kEventCap]{};
    volatile uint8_t     ev_head_        = 0;
    volatile uint8_t     ev_tail_        = 0;
    volatile uint8_t     ev_count_       = 0;

    // UDP datagram reassembly (used only by TProcApp inside drain_events()).
    static constexpr uint16_t kMaxUdpDgram = 1152;
    volatile uint8_t     udp_mask_       = 0;
    uint8_t              udp_buf_[kMaxUdpDgram]{};
    uint16_t             udp_len_        = 0;
    int8_t               udp_conn_       = -1;
};

#endif
