#include "coap/coap_codec.h"

#include <cstring>

namespace {

constexpr uint8_t kCoapVersion = 1;

bool write_ext(uint16_t val, uint8_t& nibble, uint8_t* out, size_t cap, size_t& pos) noexcept
{
    if (val < 13u) {
        nibble = static_cast<uint8_t>(val);
        return true;
    }
    if (val < 269u) {
        if (pos + 1u > cap) return false;
        nibble     = 13u;
        out[pos++] = static_cast<uint8_t>(val - 13u);
        return true;
    }
    if (pos + 2u > cap) return false;
    const uint16_t v = static_cast<uint16_t>(val - 269u);
    nibble     = 14u;
    out[pos++] = static_cast<uint8_t>(v >> 8);
    out[pos++] = static_cast<uint8_t>(v & 0xFFu);
    return true;
}

bool write_option(uint16_t& prev_num, uint16_t num, const uint8_t* val, size_t val_len,
                  uint8_t* out, size_t cap, size_t& pos) noexcept
{
    if (num < prev_num || pos >= cap) return false;
    const uint16_t delta = static_cast<uint16_t>(num - prev_num);
    const size_t   hdr   = pos++;
    uint8_t        dn    = 0;
    uint8_t        ln    = 0;

    if (!write_ext(delta, dn, out, cap, pos)) return false;
    if (!write_ext(static_cast<uint16_t>(val_len), ln, out, cap, pos)) return false;
    out[hdr] = static_cast<uint8_t>((dn << 4) | (ln & 0x0Fu));

    if (pos + val_len > cap) return false;
    if (val_len > 0) {
        std::memcpy(out + pos, val, val_len);
        pos += val_len;
    }
    prev_num = num;
    return true;
}

bool write_uint_option(uint16_t& prev_num, uint16_t num, uint32_t value,
                       uint8_t* out, size_t cap, size_t& pos) noexcept
{
    uint8_t buf[4];
    size_t  n = 0;
    if (value == 0) {
        n = 0; // RFC 7252 §3.2: 0 is encoded as 0-byte uint
    } else if (value <= 0xFFu) {
        buf[0] = static_cast<uint8_t>(value);
        n      = 1;
    } else if (value <= 0xFFFFu) {
        buf[0] = static_cast<uint8_t>(value >> 8);
        buf[1] = static_cast<uint8_t>(value & 0xFFu);
        n      = 2;
    } else if (value <= 0xFFFFFFu) {
        buf[0] = static_cast<uint8_t>(value >> 16);
        buf[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
        buf[2] = static_cast<uint8_t>(value & 0xFFu);
        n      = 3;
    } else {
        buf[0] = static_cast<uint8_t>(value >> 24);
        buf[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
        buf[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
        buf[3] = static_cast<uint8_t>(value & 0xFFu);
        n      = 4;
    }
    return write_option(prev_num, num, buf, n, out, cap, pos);
}

bool write_split_options(uint16_t& prev_num, uint16_t opt_num, etl::string_view text, char sep,
                         uint8_t* out, size_t cap, size_t& pos) noexcept
{
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && text[i] == sep) ++i;
        if (i >= text.size()) break;
        const size_t start = i;
        while (i < text.size() && text[i] != sep) ++i;
        const size_t seg_len = i - start;
        if (!write_option(prev_num, opt_num,
                          reinterpret_cast<const uint8_t*>(text.data() + start), seg_len,
                          out, cap, pos)) {
            return false;
        }
    }
    return true;
}

bool read_ext(uint8_t nibble, const uint8_t* data, size_t len, size_t& pos, uint16_t& out) noexcept
{
    if (nibble < 13u) {
        out = nibble;
        return true;
    }
    if (nibble == 13u) {
        if (pos + 1u > len) return false;
        out = static_cast<uint16_t>(data[pos++] + 13u);
        return true;
    }
    if (nibble == 14u) {
        if (pos + 2u > len) return false;
        out = static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) | data[pos + 1u]) + 269u;
        pos += 2u;
        return true;
    }
    return false; // 15 is reserved (payload marker handled by caller)
}

uint32_t read_uint(const uint8_t* data, size_t len) noexcept
{
    uint32_t v = 0;
    for (size_t i = 0; i < len && i < 4u; ++i) {
        v = (v << 8) | data[i];
    }
    return v;
}

} // namespace

size_t CoapCodec::encode(const CoapRequest& req, uint8_t* out, size_t cap) noexcept
{
    if (!out || req.token_len > kCoapMaxTokenLen) return 0;
    if (4u + req.token_len > cap) return 0;

    size_t pos = 0;
    out[pos++] = static_cast<uint8_t>((kCoapVersion << 6) |
                                      ((static_cast<uint8_t>(req.type) & 0x03u) << 4) |
                                      (req.token_len & 0x0Fu));
    out[pos++] = req.code;
    out[pos++] = static_cast<uint8_t>(req.message_id >> 8);
    out[pos++] = static_cast<uint8_t>(req.message_id & 0xFFu);

    if (req.token_len > 0) {
        if (!req.token) return 0;
        std::memcpy(out + pos, req.token, req.token_len);
        pos += req.token_len;
    }

    // Options must be encoded in ascending Option Number order:
    // Observe (6) < Uri-Path (11) < Content-Format (12) < Uri-Query (15)
    // < Block2 (23) < Block1 (27) < Size1 (60)
    uint16_t prev_num = 0;

    if (req.observe >= 0) {
        if (!write_uint_option(prev_num, CoapOption::Observe,
                               static_cast<uint32_t>(req.observe), out, cap, pos)) {
            return 0;
        }
    }
    if (!req.path.empty()) {
        if (!write_split_options(prev_num, CoapOption::UriPath, req.path, '/', out, cap, pos)) {
            return 0;
        }
    }
    if (req.content_format >= 0) {
        if (!write_uint_option(prev_num, CoapOption::ContentFormat,
                               static_cast<uint32_t>(req.content_format), out, cap, pos)) {
            return 0;
        }
    }
    if (!req.query.empty()) {
        if (!write_split_options(prev_num, CoapOption::UriQuery, req.query, '&', out, cap, pos)) {
            return 0;
        }
    }
    if (req.has_block2) {
        if (!write_uint_option(prev_num, CoapOption::Block2,
                               req.block2.encode(), out, cap, pos)) {
            return 0;
        }
    }
    if (req.has_block1) {
        if (!write_uint_option(prev_num, CoapOption::Block1,
                               req.block1.encode(), out, cap, pos)) {
            return 0;
        }
    }
    if (req.size1 >= 0) {
        if (!write_uint_option(prev_num, CoapOption::Size1,
                               static_cast<uint32_t>(req.size1), out, cap, pos)) {
            return 0;
        }
    }

    if (!req.payload.empty()) {
        if (pos + 1u + req.payload.size() > cap) return 0;
        out[pos++] = 0xFFu;
        std::memcpy(out + pos, req.payload.data(), req.payload.size());
        pos += req.payload.size();
    }

    return pos;
}

size_t CoapCodec::encode_ack(uint16_t message_id, uint8_t* out, size_t cap) noexcept
{
    if (!out || cap < 4u) return 0;
    out[0] = static_cast<uint8_t>((kCoapVersion << 6) |
                                  (static_cast<uint8_t>(CoapType::Acknowledgement) << 4));
    out[1] = CoapCode::Empty;
    out[2] = static_cast<uint8_t>(message_id >> 8);
    out[3] = static_cast<uint8_t>(message_id & 0xFFu);
    return 4u;
}

CoapStatus CoapCodec::decode(const uint8_t* data, size_t len, CoapMessage& out) noexcept
{
    out = CoapMessage{};
    if (!data || len < 4u) return CoapStatus::ProtocolError;

    const uint8_t ver = static_cast<uint8_t>(data[0] >> 6);
    if (ver != kCoapVersion) return CoapStatus::ProtocolError;

    out.type       = static_cast<CoapType>((data[0] >> 4) & 0x03u);
    out.token_len  = static_cast<uint8_t>(data[0] & 0x0Fu);
    if (out.token_len > kCoapMaxTokenLen) return CoapStatus::ProtocolError;

    out.code       = data[1];
    out.message_id = static_cast<uint16_t>((static_cast<uint16_t>(data[2]) << 8) | data[3]);

    size_t pos = 4u;
    if (pos + out.token_len > len) return CoapStatus::ProtocolError;
    if (out.token_len > 0) {
        std::memcpy(out.token, data + pos, out.token_len);
        pos += out.token_len;
    }

    uint16_t opt_num = 0;
    while (pos < len) {
        const uint8_t b = data[pos++];
        if (b == 0xFFu) {
            if (pos >= len) return CoapStatus::ProtocolError; // RFC 7252 §3: 0xFF must be followed by >=1 byte
            out.payload = etl::string_view(reinterpret_cast<const char*>(data + pos), len - pos);
            return CoapStatus::Ok;
        }

        uint16_t delta   = 0;
        uint16_t opt_len = 0;
        if (!read_ext(static_cast<uint8_t>(b >> 4), data, len, pos, delta)) {
            return CoapStatus::ProtocolError;
        }
        if (!read_ext(static_cast<uint8_t>(b & 0x0Fu), data, len, pos, opt_len)) {
            return CoapStatus::ProtocolError;
        }
        if (pos + opt_len > len) return CoapStatus::ProtocolError;

        opt_num = static_cast<uint16_t>(opt_num + delta);
        if (opt_num == CoapOption::Observe) {
            out.has_observe = true;
            out.observe     = read_uint(data + pos, opt_len);
        } else if (opt_num == CoapOption::ContentFormat) {
            out.content_format = static_cast<int32_t>(read_uint(data + pos, opt_len));
        } else if (opt_num == CoapOption::Block2) {
            out.has_block2 = true;
            out.block2     = CoapBlockOption::decode(read_uint(data + pos, opt_len));
        } else if (opt_num == CoapOption::Block1) {
            out.has_block1 = true;
            out.block1     = CoapBlockOption::decode(read_uint(data + pos, opt_len));
        }
        pos += opt_len;
    }

    return CoapStatus::Ok;
}
