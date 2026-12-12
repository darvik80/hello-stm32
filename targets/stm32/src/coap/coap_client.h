#ifndef COAP_COAP_CLIENT_H
#define COAP_COAP_CLIENT_H

#include <cstddef>
#include <cstdint>

#include "byte_stream.h"
#include "coap/coap_types.h"
#include "etl/delegate.h"
#include "etl/string_view.h"

/// Max single CoAP datagram size (header + options + payload).
constexpr size_t kCoapPacketMax = 640;

/// Default RFC 7959 Block1 size exponent: 4 -> 256 bytes per block.
constexpr uint8_t kCoapBlockSzx  = 4;
constexpr size_t  kCoapBlockSize = 16u << kCoapBlockSzx;

/// Default CON request timeout (ms).
constexpr uint32_t kCoapDefaultTimeoutMs = 5000;

using CoapNotifyCallback = etl::delegate<void(const CoapMessage&)>;

/**
 * @brief Compact zero-allocation CoAP (RFC 7252 + RFC 7641 Observe) client over ByteStream.
 *
 * Expects @p stream to preserve UDP datagram boundaries (one write() = one datagram,
 * one read() = one datagram). Hardware-free; unit-tested on the host.
 */
class CoapClient {
public:
    using ClockFn = uint32_t (*)();

    CoapClient(ByteStream& stream, ClockFn now_ms) noexcept;

    bool open(etl::string_view host, uint16_t port, uint32_t timeout_ms);
    void close() noexcept;
    bool connected() const noexcept { return open_; }

    /// Set callback for asynchronous Observe notifications (and any unsolicited messages).
    void set_notify_callback(CoapNotifyCallback cb) noexcept { on_notify_ = cb; }

    /// Send a CoAP request. For Confirmable, waits for a matching response (stored in @p out_resp
    /// if non-null; its payload view remains valid until the next receive).
    CoapStatus request(CoapType type,
                       uint8_t code,
                       etl::string_view path,
                       etl::string_view query,
                       int32_t content_format,
                       etl::string_view payload,
                       CoapMessage* out_resp = nullptr,
                       uint32_t timeout_ms   = kCoapDefaultTimeoutMs);

    /// Register an RFC 7641 Observe subscription (`GET` with `Observe: 0`).
    /// Writes the 4-byte token into @p out_token so the caller can match notifications.
    CoapStatus observe(etl::string_view path,
                       etl::string_view query,
                       uint32_t& out_token,
                       CoapMessage* out_resp = nullptr,
                       uint32_t timeout_ms   = kCoapDefaultTimeoutMs);

    /// Pump incoming UDP datagrams for up to @p timeout_ms, ACKing CON notifications.
    CoapStatus poll(uint32_t timeout_ms);

private:
    CoapStatus exchange(const CoapRequest& req, CoapMessage* out_resp, uint32_t timeout_ms);
    CoapStatus request_block1(uint8_t code,
                              etl::string_view path,
                              etl::string_view query,
                              int32_t content_format,
                              etl::string_view payload,
                              CoapMessage* out_resp,
                              uint32_t timeout_ms);
    uint16_t next_mid() noexcept { return ++mid_; }
    uint32_t next_token() noexcept { return ++tok_; }
    void     send_ack(uint16_t message_id) noexcept;
    void     handle_unsolicited(const CoapMessage& msg);

    ByteStream&        stream_;
    ClockFn            now_ms_;
    CoapNotifyCallback on_notify_;
    bool               open_ = false;
    uint16_t           mid_  = 1;
    uint32_t           tok_  = 1;

    uint8_t            tx_buf_[kCoapPacketMax]{};
    uint8_t            rx_buf_[kCoapPacketMax]{};
};

#endif // COAP_COAP_CLIENT_H
