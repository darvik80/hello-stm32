#ifndef ESP_AT_STREAM_H
#define ESP_AT_STREAM_H

#include <cstddef>
#include <cstdint>

#include <scmRTOS.h>

#include "byte_stream.h"
#include "esp_at_ipd.h"
#include "esp_uart.h"
#include "web_transport.h"

/**
 * @brief ByteStream (and shared HTTP WebTransport) over an ESP32-C3 AT module.
 *
 * Uses `EspAtIpdParser` so binary MQTT packets on connection id `kMqttConnId`
 * (4) and HTTP requests on connections 0..3 coexist safely on the same USART3
 * link in `AT+CIPMUX=1` mode.
 *
 * Supports plain TCP (`use_tls = false`) and TLS (`use_tls = true`, via
 * `AT+CIPSTART=4,"SSL",...` and `AT+CIPSSLCCONF=0`).
 */
class EspAtByteStream final : public ByteStream {
public:
    static constexpr int8_t kMqttConnId = 4;

    EspAtByteStream(EspUart& uart, OS::TEventFlag& rx_event, bool use_tls = false) noexcept;

    /// Standalone WiFi bring-up (CIPMUX=0, MQTT only).
    bool init_wifi(const char* ssid, const char* pass);

    /// Shared WiFi + HTTP server bring-up (CIPMUX=1, HTTP on 0..3 + MQTT on 4).
    bool open_wifi_and_http(const char* ssid, const char* pass, int http_port,
                            char* ip, uint16_t ip_cap);

    //--- ByteStream (MQTT) ---
    bool open(etl::string_view host, uint16_t port, uint32_t timeout_ms) override;
    void close() override;
    int  read(uint8_t* dst, size_t cap, uint32_t timeout_ms) override;
    bool write(const uint8_t* head, size_t head_len,
               const uint8_t* tail, size_t tail_len) override;

    //--- Shared HTTP server helpers (used by EspAtMuxWebTransport) ---
    bool http_receive(int& conn_id, char* path, uint16_t path_cap);
    bool http_respond(int conn_id, const char* status, const char* ctype,
                      const char* body, uint32_t len);
    uint32_t link_speed() const noexcept { return uart_.baud(); }

private:
    static void on_http_line(int conn_id, etl::string_view first_line, void* ctx);
    void queue_http(int conn_id, etl::string_view first_line);

    bool pump_uart(uint32_t wait_ticks);
    bool at_cmd(const char* cmd, uint32_t timeout_ms, const char* ok_extra = nullptr);
    bool at_query(const char* cmd, uint32_t timeout_ms, const char* prefix,
                  char* out, uint16_t out_cap);
    bool cip_send(int conn_id, const uint8_t* head, size_t head_len,
                  const uint8_t* tail, size_t tail_len);
    bool wait_prompt(uint32_t timeout_ms);
    bool wait_send_ok(uint32_t timeout_ms);

    EspUart&        uart_;
    OS::TEventFlag& rx_event_;
    bool            use_tls_;
    bool            mux_    = false;
    bool            inited_ = false;
    bool            open_   = false;
    EspAtIpdParser  parser_;

    static constexpr uint8_t kHttpPendingSlots = 4;
    struct HttpPending {
        int  conn_id = -1;
        char path[64]{};
    };
    HttpPending http_q_[kHttpPendingSlots];
    uint8_t     http_head_ = 0;
    uint8_t     http_tail_ = 0;
};

/**
 * @brief WebTransport adapter that shares an EspAtByteStream in CIPMUX=1 mode.
 */
class EspAtMuxWebTransport final : public WebTransport {
public:
    explicit EspAtMuxWebTransport(EspAtByteStream& stream) noexcept : stream_(stream) {}

    bool open(const char* ssid, const char* pass, int port,
              char* ip, uint16_t ip_cap) override
    {
        return stream_.open_wifi_and_http(ssid, pass, port, ip, ip_cap);
    }

    bool receive(int& conn_id, char* path, uint16_t path_cap) override
    {
        return stream_.http_receive(conn_id, path, path_cap);
    }

    bool respond(int conn_id, const char* status, const char* ctype,
                 const char* body, uint32_t len) override
    {
        return stream_.http_respond(conn_id, status, ctype, body, len);
    }

    uint32_t link_speed() const override { return stream_.link_speed(); }

private:
    EspAtByteStream& stream_;
};

#endif // ESP_AT_STREAM_H
