#ifndef COAP_COAP_TYPES_H
#define COAP_COAP_TYPES_H

#include <cstddef>
#include <cstdint>

#include "etl/string_view.h"

/// RFC 7252 CoAP message type (2-bit T field).
enum class CoapType : uint8_t {
    Confirmable     = 0,
    NonConfirmable  = 1,
    Acknowledgement = 2,
    Reset           = 3,
};

/// Construct a CoAP code byte from class (0..7) and detail (0..31), e.g. 2.05 -> 0x45.
constexpr uint8_t coap_code(uint8_t cls, uint8_t detail) noexcept
{
    return static_cast<uint8_t>((cls << 5) | (detail & 0x1Fu));
}

constexpr uint8_t coap_code_class(uint8_t code) noexcept { return static_cast<uint8_t>(code >> 5); }
constexpr uint8_t coap_code_detail(uint8_t code) noexcept { return static_cast<uint8_t>(code & 0x1Fu); }

namespace CoapCode {
constexpr uint8_t Empty               = coap_code(0, 0);
constexpr uint8_t Get                 = coap_code(0, 1);
constexpr uint8_t Post                = coap_code(0, 2);
constexpr uint8_t Put                 = coap_code(0, 3);
constexpr uint8_t Delete              = coap_code(0, 4);

constexpr uint8_t Created             = coap_code(2, 1);
constexpr uint8_t Deleted             = coap_code(2, 2);
constexpr uint8_t Valid               = coap_code(2, 3);
constexpr uint8_t Changed             = coap_code(2, 4);
constexpr uint8_t Content             = coap_code(2, 5);
constexpr uint8_t Continue            = coap_code(2, 31); // RFC 7959 Block1

constexpr uint8_t BadRequest          = coap_code(4, 0);
constexpr uint8_t Unauthorized        = coap_code(4, 1);
constexpr uint8_t NotFound            = coap_code(4, 4);
constexpr uint8_t MethodNotAllowed    = coap_code(4, 5);
constexpr uint8_t RequestEntityIncomplete = coap_code(4, 8);
constexpr uint8_t RequestEntityTooLarge   = coap_code(4, 13);

constexpr uint8_t InternalServerError = coap_code(5, 0);
} // namespace CoapCode

namespace CoapOption {
constexpr uint16_t Observe       = 6;
constexpr uint16_t UriPath       = 11;
constexpr uint16_t ContentFormat = 12;
constexpr uint16_t UriQuery      = 15;
constexpr uint16_t Accept        = 17;
constexpr uint16_t Block2        = 23; // RFC 7959
constexpr uint16_t Block1        = 27; // RFC 7959
constexpr uint16_t Size1         = 60; // RFC 7959
} // namespace CoapOption

/// RFC 7959 Block1 / Block2 option value: NUM (20 bits) | M (1 bit) | SZX (3 bits).
struct CoapBlockOption {
    uint32_t num  = 0;
    bool     more = false;
    uint8_t  szx  = 4; ///< 0..6 -> block size 16..1024 bytes (16 << szx)

    constexpr uint16_t block_size() const noexcept
    {
        return static_cast<uint16_t>(16u << (szx <= 6u ? szx : 6u));
    }

    constexpr uint32_t encode() const noexcept
    {
        return ((num & 0xFFFFFu) << 4) | (more ? 0x08u : 0u) | (szx & 0x07u);
    }

    static constexpr CoapBlockOption decode(uint32_t raw) noexcept
    {
        return {raw >> 4, (raw & 0x08u) != 0, static_cast<uint8_t>(raw & 0x07u)};
    }
};

namespace CoapContentFormat {
constexpr uint16_t TextPlain       = 0;
constexpr uint16_t ApplicationJson = 50;
constexpr uint16_t ApplicationCbor = 60;
} // namespace CoapContentFormat

enum class CoapStatus : uint8_t {
    Ok = 0,
    Timeout,
    NotConnected,
    ProtocolError,
    BufferTooSmall,
    IoError,
    ServerError,
};

constexpr size_t kCoapMaxTokenLen = 8;

/// Decoded CoAP message (views point into the caller's receive buffer).
struct CoapMessage {
    CoapType         type           = CoapType::Confirmable;
    uint8_t          code           = CoapCode::Empty;
    uint16_t         message_id     = 0;
    uint8_t          token[kCoapMaxTokenLen]{};
    uint8_t          token_len      = 0;
    bool             has_observe    = false;
    uint32_t         observe        = 0;
    int32_t          content_format = -1;
    bool             has_block2     = false;
    CoapBlockOption  block2{};
    bool             has_block1     = false;
    CoapBlockOption  block1{};
    etl::string_view payload;
};

/// Outbound CoAP request description for CoapCodec::encode().
struct CoapRequest {
    CoapType         type           = CoapType::Confirmable;
    uint8_t          code           = CoapCode::Get;
    uint16_t         message_id     = 0;
    const uint8_t*   token          = nullptr;
    uint8_t          token_len      = 0;
    etl::string_view path;              ///< e.g. "/v1/t" (split on '/')
    etl::string_view query;             ///< e.g. "token=abc" (split on '&')
    int32_t          observe        = -1; ///< >= 0 adds Observe option (0=register, 1=deregister)
    int32_t          content_format = -1; ///< >= 0 adds Content-Format option (e.g. 50=JSON)
    bool             has_block2     = false;
    CoapBlockOption  block2{};
    bool             has_block1     = false;
    CoapBlockOption  block1{};
    int32_t          size1          = -1; ///< >= 0 adds Size1 option (total payload length)
    etl::string_view payload;
};

#endif // COAP_COAP_TYPES_H
