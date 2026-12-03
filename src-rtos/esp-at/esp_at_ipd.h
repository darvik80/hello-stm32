#ifndef ESP_AT_IPD_H
#define ESP_AT_IPD_H

#include <cstddef>
#include <cstdint>

#include "etl/string_view.h"

/**
 * @brief Binary-safe streaming demultiplexer for ESP-AT responses and `+IPD` frames.
 *
 * ESP-AT interleaves ASCII control lines (`OK`, `ERROR`, `SEND OK`, `CLOSED`, `>`)
 * with binary network payloads framed as `+IPD,<len>:<raw bytes>` (CIPMUX=0) or
 * `+IPD,<id>,<len>:<raw bytes>` (CIPMUX=1).
 *
 * When set_stream_conn_id(id) is configured (CIPMUX=1 shared with HTTP):
 *   - `+IPD,<id>,<len>:` bytes go into the binary payload ring (for MQTT).
 *   - `+IPD,<other>,<len>:` first line (e.g. `GET /... HTTP/1.1`) is delivered
 *     to the HTTP sink callback and the rest of that frame is skipped.
 *   - `<id>,CLOSED` sets closed_seen() only for the stream connection id.
 *
 * Hardware-free and zero-allocation; unit-tested on the host.
 */
class EspAtIpdParser {
public:
    static constexpr size_t kPayloadCap = 1024;
    static constexpr size_t kLineCap    = 128;

    using HttpSink = void (*)(int conn_id, etl::string_view first_line, void* ctx);

    void reset() noexcept;

    /// Restrict binary payload ring and CLOSED detection to one mux connection id (-1 = any).
    void set_stream_conn_id(int8_t id) noexcept { stream_conn_id_ = id; }

    /// Optional callback for the first line of non-stream `+IPD,<id>,<len>:` frames (HTTP).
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

private:
    enum class State : uint8_t {
        Text,      ///< Accumulating an ASCII line or matching "+IPD,"
        IpdHeader, ///< Reading "<len>:" or "<id>,<len>:"
        IpdData,   ///< Consuming ipd_rem_ binary bytes into payload ring
        HttpData,  ///< Consuming ipd_rem_ bytes of a non-stream (HTTP) frame
    };

    void push_payload(uint8_t b) noexcept;
    void finish_line() noexcept;

    State    state_          = State::Text;
    int8_t   stream_conn_id_ = -1;
    int      ipd_conn_id_    = -1;
    bool     ipd_has_comma_  = false;
    uint32_t ipd_rem_        = 0;
    uint32_t ipd_num_        = 0;
    bool     ipd_digits_     = false;

    // Payload ring buffer.
    uint8_t  ring_[kPayloadCap]{};
    size_t   head_    = 0;
    size_t   tail_    = 0;
    size_t   count_   = 0;
    uint32_t dropped_ = 0;

    // Current ASCII line being assembled, plus last completed line.
    char     cur_[kLineCap]{};
    size_t   cur_len_    = 0;
    char     line_[kLineCap]{};
    size_t   line_len_   = 0;
    bool     line_ready_ = false;

    // First-line capture for non-stream HTTP +IPD frames.
    char     http_line_[kLineCap]{};
    size_t   http_len_   = 0;
    bool     http_done_  = false;
    HttpSink http_sink_  = nullptr;
    void*    http_ctx_   = nullptr;

    bool     prompt_     = false;
    bool     closed_     = false;
};

#endif // ESP_AT_IPD_H
