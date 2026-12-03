#ifndef ESP_AT_DRIVER_H
#define ESP_AT_DRIVER_H

#include <cstddef>
#include <cstdint>

#include <scmRTOS.h>

#include "etl/string_view.h"
#include "esp_at_ipd.h"
#include "esp_uart.h"
#include "web_transport.h"

/**
 * @brief Sole owner of the ESP32-C3 AT link (USART3), run as its own process.
 *
 * Everything that touches the UART lives here: the byte parser, the AT command
 * sequencing and the CIPSEND data stage. Clients (the HTTP server, the MQTT
 * client) never read or write the UART; they post a Request, wait for it on
 * their own event flag, and read the bytes the driver demultiplexed for them.
 *
 * The driver never blocks on a single reply. Its loop waits on the USART event
 * (or a 10 ms tick), feeds the bytes it finds, advances the active request by
 * the lines that arrived, and enforces timeouts. HTTP requests and MQTT payload
 * are queued for their own processes, which wait on separate event flags.
 *
 * Connection ids: 0..3 are HTTP, kMqttConnId (4) is the MQTT stream (CIPMUX=1).
 *
 * Threading: the driver process is the only writer of the parser and of the
 * queues. Client-side reads take a short interrupt lock (see esp_at_driver.cpp).
 */
class EspAtDriver {
public:
    static constexpr int8_t  kMqttConnId = 4;
    static constexpr uint8_t kQueueSlots = 4;
    static constexpr uint8_t kHttpSlots  = 4;
    static constexpr uint8_t kPathCap    = 64;
    static constexpr uint8_t kHostCap    = 64;
    static constexpr uint8_t kInfoCap    = 64;   ///< Stored length of each HTTP header value.
    static constexpr uint8_t kMethodCap  = 8;    ///< Stored length of the request method.
    static constexpr uint16_t kCmdCap    = 192;

    enum class Kind : uint8_t { None, Bringup, MqttOpen, Command, Send };

    /**
     * @brief One unit of work for the driver. Owned by the client; it must stay
     *        alive until `finished` is set.
     */
    struct Request {
        Kind             kind        = Kind::None;
        volatile bool    finished    = false;
        bool             ok          = false;

        char             cmd[kCmdCap] = {};   ///< Command text (Command), built text (others)
        uint32_t         timeout_ms  = 0;     ///< Reply timeout (Command)
        const char*      ok_extra    = nullptr; ///< Extra accepted reply line (Command)

        // Bringup
        const char*      ssid        = nullptr;
        const char*      pass        = nullptr;
        int              http_port   = 0;
        char*            ip          = nullptr; ///< Receives the station IP on success
        uint16_t         ip_cap      = 0;

        // MqttOpen
        char             host[kHostCap] = {};
        uint16_t         port        = 0;
        bool             tls         = false;
        bool             udp         = false;

        // Send / Command on a connection
        int              conn        = -1;
        const uint8_t*   head        = nullptr;
        size_t           head_len    = 0;
        const uint8_t*   tail        = nullptr;
        size_t           tail_len    = 0;

        OS::TEventFlag   done;               ///< Signalled when finished (may be missed; poll `finished`)
    };

    EspAtDriver(EspUart& uart, OS::TEventFlag& wake) noexcept;

    /** @brief Process body: init the UART and service the link forever. */
    [[noreturn]] void run();

    //--- Client API (blocking in the caller's process; the caller waits on its request) ---

    /** @brief WiFi join and HTTP server bring-up; fills @p ip on success. */
    bool bringup(const char* ssid, const char* pass, int http_port, char* ip, uint16_t ip_cap);

    /** @brief Open the MQTT stream (TLS or plain TCP) on connection 4. */
    bool mqtt_open(etl::string_view host, uint16_t port, bool tls, uint32_t timeout_ms);

    /** @brief Open a UDP datagram socket on connection 4 (e.g. for CoAP). */
    bool udp_open(etl::string_view host, uint16_t port, uint32_t timeout_ms);

    /** @brief Close the MQTT stream. */
    bool mqtt_close();

    /** @brief Send head then tail on the MQTT stream. */
    bool mqtt_write(const uint8_t* head, size_t head_len, const uint8_t* tail, size_t tail_len);

    /** @brief Send head then tail on an HTTP connection. */
    bool http_send(int conn_id, const uint8_t* head, size_t head_len,
                   const uint8_t* tail, size_t tail_len);

    /** @brief Close an HTTP connection. */
    bool http_close(int conn_id);

    //--- Shared buffers (non-blocking; wait helpers bound their own wait) ---

    /** @brief Copy buffered MQTT payload into @p dst; 0 when none is buffered. */
    size_t mqtt_read(uint8_t* dst, size_t cap);

    /** @brief Pop one complete UDP datagram into @p dst; 0 when none is buffered. */
    size_t udp_read(uint8_t* dst, size_t cap);

    /** @brief true once the MQTT connection was closed by the peer or the link. */
    bool mqtt_closed() const noexcept { return mqtt_closed_; }

    /** @brief Wait up to one slice for MQTT data or close; returns true if data or close is pending. */
    bool mqtt_wait(uint32_t timeout_ms);

    /**
     * @brief Wait up to @p timeout_ms for an HTTP request; fills @p conn_id, @p path and,
     *        when @p info is non-null, the method, proxy headers, upload token,
     *        Content-Length and whether the body is held for http_read_body().
     */
    bool http_pop(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info,
                  uint32_t timeout_ms);

    /**
     * @brief Read the next body bytes of the accepted request on @p conn_id.
     *
     * Waits up to @p timeout_ms for at least one byte when the body is not complete.
     * @return bytes copied (> 0); 0 when the body is complete; -1 on timeout or when
     *         no body is held for @p conn_id.
     */
    int http_read_body(int conn_id, uint8_t* dst, size_t cap, uint32_t timeout_ms);

    /** @brief true after a successful bringup(). */
    bool ready() const noexcept { return ready_; }

    /** @brief Station IP text after a successful bringup(). */
    const char* ip() const noexcept { return ip_; }

    /** @brief Current UART line rate. */
    uint32_t baud() const noexcept { return uart_.baud(); }

private:
    enum class Phase : uint8_t { Idle, Reply, Retry, Prompt, SendOk };

    static void on_http_head(int conn_id, const HttpHead& head, void* ctx);

    void service(uint32_t now);
    void drain(uint32_t now);
    void on_line(etl::string_view line, uint32_t now);
    void on_prompt(uint32_t now);
    void check_deadline(uint32_t now);
    void start_next(uint32_t now);
    void issue_step(uint32_t now);
    void step_done(bool ok, uint32_t now);
    void retry_later(uint32_t delay_ms, uint32_t now);
    void finish(bool ok);
    void prepare_step();
    void write_cmd(const char* text);
    bool queue_http(int conn_id, const HttpHead& head);
    void capture_ip(etl::string_view line) noexcept;

    bool submit(Request& r);
    bool await(Request& r);

    EspUart&        uart_;
    OS::TEventFlag& wake_;
    OS::TEventFlag  mqtt_ev_;
    OS::TEventFlag  http_ev_;
    OS::TEventFlag  body_ev_;
    EspAtIpdParser  parser_;

    Request*        queue_[kQueueSlots] = {};
    uint8_t         q_head_ = 0;
    uint8_t         q_tail_ = 0;

    Request*        active_   = nullptr;
    Phase           phase_    = Phase::Idle;
    uint8_t         step_         = 0;
    uint8_t         tries_        = 0;
    uint8_t         baud_idx_     = 0;
    uint32_t        target_baud_  = 0;
    uint32_t        prev_baud_    = 0;
    uint32_t        deadline_     = 0;
    uint32_t        step_timeout_ = 0;
    const char*     ok_extra_     = nullptr;

    volatile bool   mqtt_closed_ = false;
    volatile bool   ready_       = false;
    char            ip_[24]      = "0.0.0.0";

    struct HttpPending {
        int      conn_id = -1;
        char     method[kMethodCap] = {};
        char     path[kPathCap] = {};
        char     forwarded_host[kInfoCap] = {};
        char     real_ip[kInfoCap]        = {};
        char     upload_token[kInfoCap]   = {};
        uint32_t content_length = 0;
        bool     body_accepted  = false;
    };
    HttpPending     http_q_[kHttpSlots] = {};
    uint8_t         http_head_ = 0;
    uint8_t         http_tail_ = 0;

    // One request object per client operation; each client uses its own.
    Request         req_bringup_;
    Request         req_open_;
    Request         req_close_;
    Request         req_mqtt_send_;
    Request         req_http_send_;
    Request         req_http_close_;
};

#endif // ESP_AT_DRIVER_H
