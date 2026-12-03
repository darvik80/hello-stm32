#include "coap/coap_client.h"

#include <cstring>

#include "coap/coap_codec.h"

namespace {

void encode_u32_be(uint32_t v, uint8_t out[4]) noexcept
{
    out[0] = static_cast<uint8_t>(v >> 24);
    out[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    out[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    out[3] = static_cast<uint8_t>(v & 0xFFu);
}

bool token_equals(const CoapMessage& msg, const uint8_t* tok, uint8_t tok_len) noexcept
{
    return msg.token_len == tok_len && (tok_len == 0 || std::memcmp(msg.token, tok, tok_len) == 0);
}

} // namespace

CoapClient::CoapClient(ByteStream& stream, ClockFn now_ms) noexcept
    : stream_(stream), now_ms_(now_ms)
{
}

bool CoapClient::open(etl::string_view host, uint16_t port, uint32_t timeout_ms)
{
    if (open_) close();
    open_ = stream_.open(host, port, timeout_ms);
    return open_;
}

void CoapClient::close() noexcept
{
    if (open_) {
        stream_.close();
        open_ = false;
    }
}

void CoapClient::send_ack(uint16_t message_id) noexcept
{
    uint8_t ack[4];
    const size_t n = CoapCodec::encode_ack(message_id, ack, sizeof ack);
    if (n > 0) {
        (void)stream_.write(ack, n, nullptr, 0);
    }
}

void CoapClient::handle_unsolicited(const CoapMessage& msg)
{
    if (msg.type == CoapType::Confirmable) {
        send_ack(msg.message_id);
    }
    if (msg.code != CoapCode::Empty && on_notify_.is_valid()) {
        on_notify_(msg);
    }
}

CoapStatus CoapClient::request(CoapType type,
                               uint8_t code,
                               etl::string_view path,
                               etl::string_view query,
                               int32_t content_format,
                               etl::string_view payload,
                               CoapMessage* out_resp,
                               uint32_t timeout_ms)
{
    if (!open_) return CoapStatus::NotConnected;

    uint8_t tok[4];
    encode_u32_be(next_token(), tok);

    CoapRequest req;
    req.type           = type;
    req.code           = code;
    req.message_id     = next_mid();
    req.token          = tok;
    req.token_len      = 4;
    req.path           = path;
    req.query          = query;
    req.observe        = -1;
    req.content_format = content_format;
    req.payload        = payload;

    const size_t n = CoapCodec::encode(req, tx_buf_, sizeof tx_buf_);
    if (n == 0) return CoapStatus::BufferTooSmall;
    if (!stream_.write(tx_buf_, n, nullptr, 0)) {
        close();
        return CoapStatus::IoError;
    }

    if (type == CoapType::NonConfirmable) {
        return CoapStatus::Ok;
    }

    const uint32_t start      = now_ms_();
    bool           retrans    = false;
    bool           acked_sep  = false;
    const uint32_t retrans_ms = (timeout_ms >= 2000u) ? 2000u : (timeout_ms / 2u);

    for (;;) {
        const uint32_t elapsed = now_ms_() - start;
        if (elapsed >= timeout_ms) return CoapStatus::Timeout;

        if (!retrans && !acked_sep && retrans_ms > 0 && elapsed >= retrans_ms) {
            retrans = true;
            if (!stream_.write(tx_buf_, n, nullptr, 0)) {
                close();
                return CoapStatus::IoError;
            }
        }

        const uint32_t left = timeout_ms - elapsed;
        const uint32_t wait = (left < 200u) ? left : 200u;
        const int      got  = stream_.read(rx_buf_, sizeof rx_buf_, wait);
        if (got < 0) {
            close();
            return CoapStatus::IoError;
        }
        if (got == 0) continue;

        CoapMessage msg;
        if (CoapCodec::decode(rx_buf_, static_cast<size_t>(got), msg) != CoapStatus::Ok) {
            continue;
        }

        // Empty ACK for our MID -> separate response will follow with matching Token.
        if (msg.type == CoapType::Acknowledgement && msg.code == CoapCode::Empty &&
            msg.message_id == req.message_id) {
            acked_sep = true;
            continue;
        }

        // RST for our MID -> server rejected.
        if (msg.type == CoapType::Reset && msg.message_id == req.message_id) {
            return CoapStatus::ServerError;
        }

        // Matching response (piggybacked ACK or separate CON/NON).
        if (token_equals(msg, tok, 4)) {
            if (msg.type == CoapType::Confirmable) {
                send_ack(msg.message_id);
            }
            if (out_resp) *out_resp = msg;
            return (coap_code_class(msg.code) == 2u) ? CoapStatus::Ok : CoapStatus::ServerError;
        }

        // Unrelated datagram (e.g. Observe notification) -> dispatch so it is not lost.
        handle_unsolicited(msg);
    }
}

CoapStatus CoapClient::observe(etl::string_view path,
                               etl::string_view query,
                               uint32_t& out_token,
                               CoapMessage* out_resp,
                               uint32_t timeout_ms)
{
    if (!open_) return CoapStatus::NotConnected;

    const uint32_t tok_val = next_token();
    uint8_t tok[4];
    encode_u32_be(tok_val, tok);

    CoapRequest req;
    req.type           = CoapType::Confirmable;
    req.code           = CoapCode::Get;
    req.message_id     = next_mid();
    req.token          = tok;
    req.token_len      = 4;
    req.path           = path;
    req.query          = query;
    req.observe        = 0; // Register Observe (RFC 7641)
    req.content_format = -1;

    const size_t n = CoapCodec::encode(req, tx_buf_, sizeof tx_buf_);
    if (n == 0) return CoapStatus::BufferTooSmall;
    if (!stream_.write(tx_buf_, n, nullptr, 0)) {
        close();
        return CoapStatus::IoError;
    }

    const uint32_t start = now_ms_();
    for (;;) {
        const uint32_t elapsed = now_ms_() - start;
        if (elapsed >= timeout_ms) return CoapStatus::Timeout;

        const uint32_t left = timeout_ms - elapsed;
        const uint32_t wait = (left < 200u) ? left : 200u;
        const int      got  = stream_.read(rx_buf_, sizeof rx_buf_, wait);
        if (got < 0) {
            close();
            return CoapStatus::IoError;
        }
        if (got == 0) continue;

        CoapMessage msg;
        if (CoapCodec::decode(rx_buf_, static_cast<size_t>(got), msg) != CoapStatus::Ok) {
            continue;
        }

        if (token_equals(msg, tok, 4)) {
            if (msg.type == CoapType::Confirmable) {
                send_ack(msg.message_id);
            }
            if (out_resp) *out_resp = msg;
            if (coap_code_class(msg.code) == 2u) {
                out_token = tok_val;
                return CoapStatus::Ok;
            }
            return CoapStatus::ServerError;
        }

        handle_unsolicited(msg);
    }
}

CoapStatus CoapClient::poll(uint32_t timeout_ms)
{
    if (!open_) return CoapStatus::NotConnected;

    const int got = stream_.read(rx_buf_, sizeof rx_buf_, timeout_ms);
    if (got < 0) {
        close();
        return CoapStatus::IoError;
    }
    if (got == 0) return CoapStatus::Ok;

    CoapMessage msg;
    if (CoapCodec::decode(rx_buf_, static_cast<size_t>(got), msg) == CoapStatus::Ok) {
        handle_unsolicited(msg);
    }
    return CoapStatus::Ok;
}
