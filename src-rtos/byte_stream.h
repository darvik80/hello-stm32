#ifndef BYTE_STREAM_H
#define BYTE_STREAM_H

#include <cstddef>
#include <cstdint>

#include "etl/string_view.h"

/**
 * @brief Byte-oriented TCP-like link the MQTT client runs on.
 *
 * Sibling of WebTransport: WebTransport carries request/response pairs, this
 * carries an undivided byte stream, so the MQTT codec can frame packets itself.
 * The adapter owns everything below that line - AT commands on ESP-AT today, a
 * socket of a future TCP/IP stack tomorrow. Nothing above this interface knows
 * which one is in use.
 */
class ByteStream {
public:
    virtual ~ByteStream() = default;

    /**
     * @brief Open a TCP connection to @p host:@p port.
     * @return true when the connection is established.
     */
    virtual bool open(etl::string_view host, uint16_t port, uint32_t timeout_ms) = 0;

    /** @brief Close the connection. Idempotent. */
    virtual void close() = 0;

    /**
     * @brief Read up to @p cap bytes, waiting at most @p timeout_ms for the first one.
     *
     * Returns as soon as any byte is available; it does not wait to fill @p cap.
     *
     * @return Bytes stored (>0), 0 when the timeout elapsed with nothing received,
     *         or -1 when the connection was closed or failed.
     */
    virtual int read(uint8_t* dst, size_t cap, uint32_t timeout_ms) = 0;

    /**
     * @brief Write @p head followed by @p tail as one unit.
     *
     * The two segments let a PUBLISH go out without copying its payload into a
     * scratch buffer first. @p tail may be empty (tail_len == 0).
     *
     * @return true when every byte was accepted by the link.
     */
    virtual bool write(const uint8_t* head, size_t head_len,
                       const uint8_t* tail, size_t tail_len) = 0;
};

#endif // BYTE_STREAM_H
