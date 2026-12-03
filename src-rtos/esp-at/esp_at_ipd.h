#ifndef ESP_AT_IPD_H
#define ESP_AT_IPD_H

#include <cstddef>
#include <cstdint>

#include "etl/string_view.h"

/**
 * @brief Request line and the header values the server uses, from one HTTP `+IPD` frame.
 *
 * Views point into parser storage and are valid only for the duration of the sink call.
 * An absent header yields an empty view.
 */
struct HttpHead {
    etl::string_view first_line;          ///< Request line, e.g. "GET /api/led HTTP/1.1".
    etl::string_view forwarded_host;      ///< X-Forwarded-Host header value.
    etl::string_view real_ip;             ///< X-Real-IP header value.
    etl::string_view upload_token;        ///< X-Upload-Token header value. A secret: never log it.
    uint32_t         content_length = 0;  ///< Content-Length value; 0 when absent.
    bool             body_accepted  = false; ///< The parser keeps this request's body for read_body().
};

/**
 * @brief Binary-safe streaming demultiplexer for ESP-AT responses and `+IPD` frames.
 *
 * ESP-AT interleaves ASCII control lines (`OK`, `ERROR`, `SEND OK`, `CLOSED`, `>`)
 * with binary network payloads framed as `+IPD,<len>:<raw bytes>` (CIPMUX=0) or
 * `+IPD,<id>,<len>:<raw bytes>` (CIPMUX=1).
 *
 * When set_stream_conn_id(id) is configured (CIPMUX=1 shared with HTTP):
 *   - `+IPD,<id>,<len>:` bytes go into the binary payload ring (for MQTT).
 *   - `+IPD,<other>,<len>:` frame is parsed as an HTTP request: once the head has
 *     arrived, the request line and the X-Forwarded-Host / X-Real-IP / X-Upload-Token
 *     header values and Content-Length are delivered to the HTTP sink callback.
 *   - `<id>,CLOSED` sets closed_seen() only for the stream connection id.
 *
 * Request bodies: when a head declares Content-Length and no other body is held,
 * the body bytes that follow (in the same frame or later frames on the same
 * connection) go into a body ring read with read_body(). A head that arrives while
 * another body is still held is refused: its body is discarded and the sink sees
 * body_accepted == false, so the server answers without reading it.
 *
 * Hardware-free and zero-allocation; unit-tested on the host.
 */
class EspAtIpdParser {
public:
    static constexpr size_t kPayloadCap = 1024;
    static constexpr size_t kLineCap    = 128;
    static constexpr size_t kValueCap   = 64;     ///< Stored length of each captured header value.
    static constexpr size_t kBodyCap    = 4096;   ///< Ring for one accepted request body.

    using HttpSink = void (*)(int conn_id, const HttpHead& head, void* ctx);

    void reset() noexcept;

    /// Restrict binary payload ring and CLOSED detection to one mux connection id (-1 = any).
    void set_stream_conn_id(int8_t id) noexcept { stream_conn_id_ = id; }

    /// Preserve +IPD frame boundaries for UDP datagram protocols (e.g. CoAP).
    void set_datagram_mode(bool on) noexcept { dgram_mode_ = on; }

    /// Optional callback for each completed non-stream `+IPD,<id>,<len>:` frame (HTTP request head).
    void set_http_sink(HttpSink fn, void* ctx) noexcept
    {
        http_sink_ = fn;
        http_ctx_  = ctx;
    }

    /// Feed one raw byte from the ESP-AT UART.
    void feed(uint8_t byte) noexcept;

    /// Number of decoded payload bytes waiting to be read.
    size_t payload_available() const noexcept { return count_; }

    /// Copy up to @p cap decoded payload bytes into @p dst. Returns bytes copied.
    size_t read_payload(uint8_t* dst, size_t cap) noexcept;

    /// Number of complete datagrams waiting (only in datagram mode).
    size_t datagram_available() const noexcept { return dgram_count_; }

    /// Pop one complete UDP datagram into @p dst. Returns bytes copied (0 if none).
    size_t read_datagram(uint8_t* dst, size_t cap) noexcept;

    /// True if a complete ASCII control line is ready to be consumed.
    bool has_line() const noexcept { return line_ready_; }

    /// Consume the completed ASCII control line (trimmed of CR/LF).
    etl::string_view take_line() noexcept;

    /// True if the `>` CIPSEND prompt was seen since the last clear_prompt().
    bool prompt_seen() const noexcept { return prompt_; }
    void clear_prompt() noexcept { prompt_ = false; }

    /// True if `CLOSED` (or `<stream_conn_id>,CLOSED`) was seen as a control line.
    bool closed_seen() const noexcept { return closed_; }
    void clear_closed() noexcept { closed_ = false; }

    /// Bytes dropped because the internal payload ring was full.
    uint32_t dropped() const noexcept { return dropped_; }

    /// Body bytes waiting in the body ring.
    size_t body_available() const noexcept { return body_count_; }

    /// Body bytes of the accepted request not yet read: still on the wire plus buffered.
    uint32_t body_pending() const noexcept { return body_rem_ + static_cast<uint32_t>(body_count_); }

    /// true while the body ring is full and more body bytes are still due. The driver stops
    /// moving UART bytes into the parser until read_body() makes room, so none are lost.
    bool body_full() const noexcept { return body_rem_ > 0 && body_count_ >= kBodyCap; }

    /// Copy up to @p cap buffered body bytes into @p dst. Returns bytes copied.
    size_t read_body(uint8_t* dst, size_t cap) noexcept;

    /// Connection the accepted body belongs to; -1 when none is held.
    int body_conn_id() const noexcept { return body_conn_id_; }

    /// Drop any body held for @p conn_id (accepted or refused), e.g. when its reply is sent.
    void abort_body(int conn_id) noexcept;

    /// Body bytes lost because the body ring was full.
    uint32_t body_dropped() const noexcept { return body_dropped_; }

private:
    enum class State : uint8_t {
        Text,        ///< Accumulating an ASCII line or matching "+IPD,"
        IpdHeader,   ///< Reading "<len>:" or "<id>,<len>:"
        IpdData,     ///< Consuming ipd_rem_ binary bytes into payload ring
        HttpData,    ///< Consuming ipd_rem_ bytes of a non-stream (HTTP) frame
        BodyStore,   ///< Consuming ipd_rem_ bytes of the accepted request body
        BodyDiscard, ///< Consuming ipd_rem_ bytes of a refused request body
    };

    void push_payload(uint8_t b) noexcept;
    void accept_body_byte(uint8_t b) noexcept;
    void finish_line() noexcept;

    void http_reset() noexcept;
    void http_byte(uint8_t byte) noexcept;
    void http_put(char c) noexcept;
    void http_end_line() noexcept;
    void http_deliver(bool complete) noexcept;

    State    state_           = State::Text;
    int8_t   stream_conn_id_  = -1;
    int      ipd_conn_id_     = -1;
    bool     ipd_has_comma_   = false;
    uint32_t ipd_rem_         = 0;
    uint32_t ipd_num_         = 0;
    bool     ipd_digits_      = false;

    // Payload ring buffer.
    uint8_t  ring_[kPayloadCap]{};
    size_t   head_    = 0;
    size_t   tail_    = 0;
    size_t   count_   = 0;
    uint32_t dropped_ = 0;

    // Accepted request body ring, and the body of a refused request being discarded.
    uint8_t  body_ring_[kBodyCap]{};
    size_t   body_head_    = 0;
    size_t   body_tail_    = 0;
    size_t   body_count_   = 0;
    uint32_t body_rem_     = 0;     ///< Accepted body bytes not yet received from the wire.
    int      body_conn_id_ = -1;
    uint32_t body_dropped_ = 0;
    uint32_t drop_rem_     = 0;     ///< Refused body bytes still to discard.
    int      drop_conn_id_ = -1;

    // Optional datagram framing (one entry per +IPD frame in datagram mode).
    static constexpr size_t kDgramCap = 8;
    bool     dgram_mode_            = false;
    bool     dgram_drop_            = false;
    uint16_t dgram_cur_len_         = 0;
    uint16_t dgram_lens_[kDgramCap]{};
    size_t   dgram_head_            = 0;
    size_t   dgram_tail_            = 0;
    size_t   dgram_count_           = 0;

    // Current ASCII line being assembled, plus last completed line.
    char     cur_[kLineCap]{};
    size_t   cur_len_    = 0;
    char     line_[kLineCap]{};
    size_t   line_len_   = 0;
    bool     line_ready_ = false;

    /// Capture state for one non-stream HTTP +IPD frame.
    struct HttpCapture {
        char   first[kLineCap]{};            ///< Request line.
        size_t first_len      = 0;
        bool   first_done     = false;       ///< Request line terminated.
        char   line[kLineCap]{};             ///< Header line being assembled.
        size_t line_len       = 0;
        bool   headers_done   = false;       ///< Empty line seen; later bytes are body.
        bool   last_cr        = false;       ///< Previous byte was CR (so LF is its pair).
        bool   blank_lf_pending = false;     ///< The CR of the blank line was the last byte; its LF is next.
        char   fwd[kValueCap]{};
        size_t fwd_len        = 0;
        char   ip[kValueCap]{};
        size_t ip_len         = 0;
        char   tok[kValueCap]{};
        size_t tok_len        = 0;
        uint32_t content_length = 0;
        bool   delivered      = false;       ///< Head already passed to the sink.
        bool   body_accepted  = false;       ///< Body bytes of this request go to the body ring.
    };
    HttpCapture http_{};
    HttpSink    http_sink_  = nullptr;
    void*       http_ctx_   = nullptr;

    bool     prompt_     = false;
    bool     closed_     = false;
};

#endif // ESP_AT_IPD_H
