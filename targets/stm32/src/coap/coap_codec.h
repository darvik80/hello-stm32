#ifndef COAP_COAP_CODEC_H
#define COAP_COAP_CODEC_H

#include <cstddef>
#include <cstdint>

#include "coap/coap_types.h"

/**
 * @brief Zero-allocation RFC 7252 CoAP packet encoder and decoder.
 *
 * Hardware-free and OS-free; unit-tested on the host.
 */
class CoapCodec {
public:
    /// Encode a CoAP request into @p out. Returns encoded byte count, or 0 on overflow/error.
    static size_t encode(const CoapRequest& req, uint8_t* out, size_t cap) noexcept;

    /// Encode a 4-byte empty ACK for @p message_id. Returns 4, or 0 if cap < 4.
    static size_t encode_ack(uint16_t message_id, uint8_t* out, size_t cap) noexcept;

    /// Decode a raw CoAP datagram into @p out (out.payload points into @p data).
    static CoapStatus decode(const uint8_t* data, size_t len, CoapMessage& out) noexcept;
};

#endif // COAP_COAP_CODEC_H
