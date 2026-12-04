#ifndef KERNEL_NET_IPD_H
#define KERNEL_NET_IPD_H

/**
 * @file net_ipd.h
 * @brief Protocol-agnostic ESP-AT byte-stream parser (lines, CONNECT, CLOSED, +IPD).
 *
 * Replaces protocol-coupled HTTP parsing in the UART layer: every `+IPD,<id>,<len>:<data>`
 * payload is delivered as raw chunks to `on_recv(id, data, len)`, regardless of whether the
 * socket carries HTTP, CoAP, MQTT or DTLS.
 */

#include <cstddef>
#include <cstdint>

namespace kernel {

class NetIpdParser {
public:
    static constexpr size_t kLineCap  = 192;
    static constexpr size_t kChunkCap = 256;

    struct Sink {
        void (*on_line)(const char* line, size_t len, void* ctx)                   = nullptr;
        void (*on_prompt)(void* ctx)                                               = nullptr;
        void (*on_connect)(uint8_t conn_id, void* ctx)                             = nullptr;
        void (*on_close)(uint8_t conn_id, void* ctx)                               = nullptr;
        void (*on_recv)(uint8_t conn_id, const uint8_t* data, uint32_t len, void* ctx) = nullptr;
        void (*on_ipd_end)(uint8_t conn_id, void* ctx)                             = nullptr;
        void* ctx = nullptr;
    };

    NetIpdParser() noexcept = default;
    explicit NetIpdParser(const Sink& sink) noexcept : sink_(sink) {}

    void set_sink(const Sink& sink) noexcept { sink_ = sink; }
    void reset() noexcept;

    /** @brief Feed raw bytes received from ESP-AT UART. */
    void feed(const uint8_t* data, size_t len) noexcept;

private:
    enum class State : uint8_t { Line, IpdHeader, IpdPayload };

    void feed_byte(uint8_t b) noexcept;
    void flush_chunk() noexcept;
    void dispatch_line() noexcept;

    Sink     sink_{};
    State    state_ = State::Line;

    char     line_[kLineCap]{};
    size_t   line_len_ = 0;

    char     ipd_hdr_[24]{};
    size_t   ipd_hdr_len_ = 0;

    uint8_t  ipd_conn_ = 0;
    uint32_t ipd_rem_  = 0;
    uint8_t  chunk_[kChunkCap]{};
    size_t   chunk_len_ = 0;
};

} // namespace kernel

#endif
