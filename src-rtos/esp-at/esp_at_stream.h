#ifndef ESP_AT_STREAM_H
#define ESP_AT_STREAM_H

#include <cstddef>
#include <cstdint>

#include "byte_stream.h"
#include "esp_at_driver.h"
#include "web_transport.h"

/**
 * @brief ByteStream for the MQTT client, served by EspAtDriver on connection 4.
 *
 * Holds no UART state: open/write post requests to the driver and wait for them,
 * read takes what the driver demultiplexed and waits for more on the MQTT event.
 * Each call runs in the MQTT process, so its waits never hold up the HTTP process.
 */
class EspAtMqttStream final : public ByteStream {
public:
    EspAtMqttStream(EspAtDriver& driver, bool use_tls) noexcept;

    bool open(etl::string_view host, uint16_t port, uint32_t timeout_ms) override;
    void close() override;
    int  read(uint8_t* dst, size_t cap, uint32_t timeout_ms) override;
    bool write(const uint8_t* head, size_t head_len,
               const uint8_t* tail, size_t tail_len) override;

private:
    EspAtDriver& driver_;
    bool         use_tls_;
    bool         open_ = false;
};

/**
 * @brief Datagram-preserving UDP ByteStream for CoAP, served by EspAtDriver on connection 4.
 *
 * Each write() sends one UDP datagram; each read() returns one complete UDP datagram.
 */
class EspAtUdpStream final : public ByteStream {
public:
    explicit EspAtUdpStream(EspAtDriver& driver) noexcept;

    bool open(etl::string_view host, uint16_t port, uint32_t timeout_ms) override;
    void close() override;
    int  read(uint8_t* dst, size_t cap, uint32_t timeout_ms) override;
    bool write(const uint8_t* head, size_t head_len,
               const uint8_t* tail, size_t tail_len) override;

private:
    EspAtDriver& driver_;
    bool         open_ = false;
};

/**
 * @brief WebTransport for the HTTP server, served by EspAtDriver on connections 0..3.
 *
 * bringup() is the driver's WiFi + CIPSERVER sequence; receive() waits for a
 * request, respond() sends the reply through the driver. Runs in the HTTP process.
 */
class EspAtHttpTransport final : public WebTransport {
public:
    explicit EspAtHttpTransport(EspAtDriver& driver) noexcept;

    bool open(const char* ssid, const char* pass, int port,
              char* ip, uint16_t ip_cap) override;
    bool receive(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info) override;
    int  read_body(int conn_id, uint8_t* dst, size_t cap, uint32_t timeout_ms) override;
    bool respond(int conn_id, const char* status, const char* ctype,
                 const char* content_encoding, const char* body, uint32_t len) override;
    bool respond_stream(int conn_id, const char* status, const char* ctype,
                        const char* content_encoding, uint32_t len, BodyReader& body) override;
    uint32_t link_speed() const override { return driver_.baud(); }

private:
    EspAtDriver& driver_;
    uint8_t      stream_buf_[1024];   ///< One body chunk between the reader and CIPSEND.
};

#endif // ESP_AT_STREAM_H
