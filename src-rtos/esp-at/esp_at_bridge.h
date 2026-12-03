#ifndef ESP_AT_BRIDGE_H
#define ESP_AT_BRIDGE_H

#include <cstdint>

#include <scmRTOS.h>

#include "esp_uart.h"
#include "esp_at.h"
#include "driver/pin.h"
#include "web_transport.h"

/**
 * @brief ESP-AT adapter: maps WebTransport onto the ESP32-C3 over USART3.
 *
 * Owns the UART transport, the AT line assembler and the request/response
 * framing, so every ESP-AT detail (AT+CWJAP, +IPD, AT+CIPSEND, send chunking)
 * stays on this side of the bridge. The HTTP server sees only WebTransport.
 */
class EspAtBridge final : public WebTransport {
public:
    /**
     * @param[in] uart      AT transport (USART3).
     * @param[in] rx_event  Byte-available event, signaled by the USART3 RX ISR.
     */
    EspAtBridge(EspUart& uart, OS::TEventFlag& rx_event);

    bool open(const char* ssid, const char* pass, int port,
              char* ip, uint16_t ip_cap) override;
    bool receive(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info) override;
    bool respond(int conn_id, const char* status, const char* ctype,
                 const char* body, uint32_t len) override;
    uint32_t link_speed() const override { return uart_.baud(); }

private:
    /** @brief Fetch one received byte, blocking at most one scheduler tick. */
    bool poll_byte(char& c);

    /**
     * @brief Queue a GET request seen while an AT command was in flight.
     *
     * The module reports every connection's data as an unsolicited +IPD line.
     * A page load opens several connections at once, so a request can arrive
     * while AT+CIPSEND is waiting for its prompt or SEND OK; those bytes are
     * consumed by the send path and would otherwise be lost.
     *
     * @param[in] line  Completed line from the receive stream.
     */
    void queue_request(EspAt::Line line);

    /** @brief Take the oldest queued request, if any. */
    bool take_queued_request(int& conn_id, char* path, uint16_t path_cap);

    /** @brief Send an AT command and wait for its terminal OK/ERROR. */
    bool at_transaction(const char* cmd, uint32_t timeout_ms);

    /** @brief Probe the link with "AT" a few times at the current line rate. */
    bool probe_link();

    /**
     * @brief Try to move both ends to @p baud via the volatile AT+UART_CUR.
     *
     * Nothing is persisted: a module reset returns to 115200. On failure the
     * module and UART are restored to the rate the link had before the attempt.
     *
     * @param[in] baud  Target rate in bit/s.
     * @return true when the link answers at @p baud afterwards.
     */
    bool try_baud(uint32_t baud);

    /** @brief Send an AT command and capture the first line starting with @p prefix. */
    bool at_query(const char* cmd, uint32_t timeout_ms, const char* prefix,
                  char* out, uint16_t out_cap);

    /** @brief Send one payload over an open connection via AT+CIPSEND. */
    bool cip_send(int id, uint16_t total, const char* a, uint16_t alen,
                  const char* b, uint16_t blen);

    /** @brief Wrap @p body in an HTTP/1.1 response and stream it in chunks. */
    bool serve_http(int id, const char* status, const char* ctype,
                    const char* body, uint32_t blen);

    /** @brief Drive the AT-link indicator on PD15 (no physical LED here). */
    void set_link_led(bool on);

    EspUart&        uart_;
    OS::TEventFlag& rx_event_;
    EspAt           codec_;        // long-lived assembler for the receive stream
    Pin             link_led_{Pin::Port::D, 15};   // AT link state (no LED here)
    bool            inited_ = false;

    // Requests that arrived during a send, in arrival order. Sized for the
    // connections one page load opens (document, status, images, favicon).
    static constexpr uint8_t kPendingSlots = 6;
    struct Pending {
        int      conn_id;
        char     path[64];
    };
    Pending pending_[kPendingSlots];
    uint8_t pending_head_ = 0;   ///< Written by the receiver path.
    uint8_t pending_tail_ = 0;   ///< Read by receive().
};

#endif
