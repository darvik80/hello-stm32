
#include "esp_at_ipd.h"

#include <cstring>

namespace {

/// Case-insensitive check that @p line starts with @p name (lower-case, ASCII).
bool has_header_name(etl::string_view line, const char* name) noexcept
{
    const size_t n = std::strlen(name);
    if (line.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = line[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != name[i]) return false;
    }
    return true;
}

} // namespace

void EspAtIpdParser::reset() noexcept
{
    state_         = State::Text;
    ipd_conn_id_   = -1;
    ipd_has_comma_ = false;
    ipd_rem_       = 0;
    ipd_num_       = 0;
    ipd_digits_    = false;
    head_          = 0;
    tail_          = 0;
    count_         = 0;
    dgram_drop_    = false;
    dgram_cur_len_ = 0;
    dgram_head_    = 0;
    dgram_tail_    = 0;
    dgram_count_   = 0;
    body_head_     = 0;
    body_tail_     = 0;
    body_count_    = 0;
    body_rem_      = 0;
    body_conn_id_  = -1;
    body_dropped_  = 0;
    drop_rem_      = 0;
    drop_conn_id_  = -1;
    cur_len_       = 0;
    line_len_      = 0;
    line_ready_    = false;
    http_reset();
    prompt_        = false;
    closed_        = false;
}

void EspAtIpdParser::push_payload(uint8_t b) noexcept
{
    if (count_ >= kPayloadCap) {
        ++dropped_;
        return;
    }
    ring_[head_] = b;
    head_ = (head_ + 1u) % kPayloadCap;
    ++count_;
}

size_t EspAtIpdParser::read_payload(uint8_t* dst, size_t cap) noexcept
{
    if (!dst || cap == 0 || count_ == 0) return 0;
    const size_t n = (cap < count_) ? cap : count_;
    for (size_t i = 0; i < n; ++i) {
        dst[i] = ring_[tail_];
        tail_  = (tail_ + 1u) % kPayloadCap;
    }
    count_ -= n;
    return n;
}

size_t EspAtIpdParser::read_datagram(uint8_t* dst, size_t cap) noexcept
{
    if (dgram_count_ == 0) return 0;
    const uint16_t dlen = dgram_lens_[dgram_tail_];
    dgram_tail_         = (dgram_tail_ + 1u) % kDgramCap;
    --dgram_count_;

    const size_t avail = (dlen <= count_) ? dlen : count_;
    const size_t copy  = (dst && cap > 0) ? ((cap < avail) ? cap : avail) : 0;
    for (size_t i = 0; i < avail; ++i) {
        const uint8_t b = ring_[tail_];
        tail_           = (tail_ + 1u) % kPayloadCap;
        if (i < copy) dst[i] = b;
    }
    count_ -= avail;
    return copy;
}

void EspAtIpdParser::accept_body_byte(uint8_t b) noexcept
{
    if (body_rem_ == 0) return;          // bytes past the declared Content-Length are ignored
    --body_rem_;
    if (body_count_ >= kBodyCap) {
        ++body_dropped_;
        return;
    }
    body_ring_[body_head_] = b;
    body_head_ = (body_head_ + 1u) % kBodyCap;
    ++body_count_;
}

size_t EspAtIpdParser::read_body(uint8_t* dst, size_t cap) noexcept
{
    if (!dst || cap == 0 || body_count_ == 0) return 0;
    const size_t n = (cap < body_count_) ? cap : body_count_;
    for (size_t i = 0; i < n; ++i) {
        dst[i]    = body_ring_[body_tail_];
        body_tail_ = (body_tail_ + 1u) % kBodyCap;
    }
    body_count_ -= n;
    return n;
}

void EspAtIpdParser::abort_body(int conn_id) noexcept
{
    if (body_conn_id_ == conn_id) {
        body_rem_     = 0;
        body_head_    = 0;
        body_tail_    = 0;
        body_count_   = 0;
        body_conn_id_ = -1;
    }
    if (drop_conn_id_ == conn_id) {
        drop_rem_     = 0;
        drop_conn_id_ = -1;
    }
}

void EspAtIpdParser::finish_line() noexcept
{
    while (cur_len_ > 0 && (cur_[cur_len_ - 1] == '\r' || cur_[cur_len_ - 1] == '\n')) {
        --cur_len_;
    }
    if (cur_len_ == 0) return;

    line_len_ = cur_len_;
    std::memcpy(line_, cur_, line_len_);
    line_ready_ = true;
    cur_len_    = 0;

    const etl::string_view lv(line_, line_len_);
    if (stream_conn_id_ < 0) {
        if (lv == "CLOSED" || (lv.size() >= 7 && lv.substr(lv.size() - 7) == ",CLOSED")) {
            closed_ = true;
        }
    } else {
        // Match "<stream_conn_id_>,CLOSED"
        if (lv.size() == 8 && lv[0] == static_cast<char>('0' + stream_conn_id_) &&
            lv.substr(1) == ",CLOSED") {
            closed_ = true;
        }
    }
}

etl::string_view EspAtIpdParser::take_line() noexcept
{
    if (!line_ready_) return {};
    line_ready_ = false;
    return etl::string_view(line_, line_len_);
}

void EspAtIpdParser::http_reset() noexcept
{
    http_.first_len         = 0;
    http_.first_done        = false;
    http_.line_len          = 0;
    http_.headers_done      = false;
    http_.last_cr           = false;
    http_.blank_lf_pending  = false;
    http_.fwd_len           = 0;
    http_.ip_len            = 0;
    http_.tok_len           = 0;
    http_.content_length    = 0;
    http_.delivered         = false;
    http_.body_accepted     = false;
}

void EspAtIpdParser::http_put(char c) noexcept
{
    if (!http_.first_done) {
        if (http_.first_len < kLineCap) http_.first[http_.first_len++] = c;
    } else if (!http_.headers_done) {
        if (http_.line_len < kLineCap) http_.line[http_.line_len++] = c;
    }
}

void EspAtIpdParser::http_end_line() noexcept
{
    if (!http_.first_done) {
        http_.first_done = true;
        return;
    }
    if (http_.headers_done) return;
    if (http_.line_len == 0) {
        http_.headers_done = true;   // blank line ends the header block
        return;
    }

    const etl::string_view line(http_.line, http_.line_len);

    // Content-Length: decimal digits. Values beyond the ring are kept large so the server refuses them.
    if (has_header_name(line, "content-length:")) {
        size_t i = std::strlen("content-length:");
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        uint32_t v = 0;
        for (; i < line.size() && line[i] >= '0' && line[i] <= '9'; ++i) {
            if (v < 100000000u) v = v * 10u + static_cast<uint32_t>(line[i] - '0');
        }
        http_.content_length = v;
        http_.line_len = 0;
        return;
    }

    // Copies the value after "name:" (leading blanks skipped) into dst, truncated to kValueCap.
    struct Field {
        const char* name;
        char*       dst;
        size_t*     len;
    };
    const Field fields[] = {
        {"x-forwarded-host:",  http_.fwd,  &http_.fwd_len},
        {"x-real-ip:",         http_.ip,   &http_.ip_len},
        {"x-upload-token:",    http_.tok,  &http_.tok_len},
    };
    for (const Field& f : fields) {
        if (!has_header_name(line, f.name)) continue;
        size_t i = std::strlen(f.name);
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        size_t n = 0;
        for (; i < line.size() && n < kValueCap - 1u; ++i, ++n) f.dst[n] = line[i];
        f.dst[n] = '\0';
        *f.len   = n;
    }
    http_.line_len = 0;
}

void EspAtIpdParser::http_deliver(bool complete) noexcept
{
    if (http_.delivered) return;
    http_.delivered = true;

    // A head cut short by the end of its frame cannot be framed: its body is not kept.
    if (!complete) http_.content_length = 0;
    if (http_.content_length > 0) {
        if (body_rem_ == 0) {
            body_head_     = 0;
            body_tail_     = 0;
            body_count_    = 0;
            body_rem_      = http_.content_length;
            body_conn_id_  = ipd_conn_id_;
            http_.body_accepted = true;
        } else {
            // Another body is still held: refuse this one and discard its bytes.
            drop_rem_     = http_.content_length;
            drop_conn_id_ = ipd_conn_id_;
            http_.body_accepted = false;
        }
    }

    if (!http_sink_ || http_.first_len == 0) {
        if (http_.body_accepted) abort_body(ipd_conn_id_);
        return;
    }
    HttpHead head;
    head.first_line      = etl::string_view(http_.first, http_.first_len);
    head.forwarded_host  = etl::string_view(http_.fwd, http_.fwd_len);
    head.real_ip         = etl::string_view(http_.ip, http_.ip_len);
    head.upload_token    = etl::string_view(http_.tok, http_.tok_len);
    head.content_length  = http_.content_length;
    head.body_accepted   = http_.body_accepted;
    http_sink_(ipd_conn_id_, head, http_ctx_);
}

void EspAtIpdParser::http_byte(uint8_t byte) noexcept
{
    const char c = static_cast<char>(byte);

    if (http_.headers_done) {
        // Bytes after the blank line are body. The LF of the CRLF that ends the blank line is not.
        if (http_.blank_lf_pending) {
            http_.blank_lf_pending = false;
            if (c == '\n') return;
        }
        if (http_.body_accepted) {
            accept_body_byte(byte);
        } else if (drop_rem_ > 0 && ipd_conn_id_ == drop_conn_id_) {
            --drop_rem_;
        }
        return;
    }

    if (c == '\r' || c == '\n') {
        const bool lf_of_crlf = (c == '\n' && http_.last_cr);
        http_.last_cr = (c == '\r');
        if (lf_of_crlf) return;
        http_end_line();
        if (http_.headers_done) {
            http_.blank_lf_pending = (c == '\r');
            http_deliver(true);
        }
        return;
    }

    http_.last_cr = false;
    http_put(c);
}

void EspAtIpdParser::feed(uint8_t byte) noexcept
{
    if (state_ == State::IpdData) {
        if (!dgram_mode_) {
            push_payload(byte);
        } else if (!dgram_drop_) {
            push_payload(byte);
        } else {
            ++dropped_;
        }
        if (--ipd_rem_ == 0) {
            if (dgram_mode_ && !dgram_drop_) {
                dgram_lens_[dgram_head_] = dgram_cur_len_;
                dgram_head_              = (dgram_head_ + 1u) % kDgramCap;
                ++dgram_count_;
            }
            state_ = State::Text;
        }
        return;
    }

    if (state_ == State::HttpData) {
        http_byte(byte);
        if (--ipd_rem_ == 0) {
            http_deliver(false);     // no-op when the head was already delivered
            state_ = State::Text;
        }
        return;
    }

    if (state_ == State::BodyStore) {
        accept_body_byte(byte);
        if (--ipd_rem_ == 0) state_ = State::Text;
        return;
    }

    if (state_ == State::BodyDiscard) {
        if (drop_rem_ > 0) --drop_rem_;
        if (--ipd_rem_ == 0) state_ = State::Text;
        return;
    }

    if (state_ == State::IpdHeader) {
        if (byte >= '0' && byte <= '9') {
            ipd_num_    = ipd_num_ * 10u + static_cast<uint32_t>(byte - '0');
            ipd_digits_ = true;
            return;
        }
        if (byte == ',' && ipd_digits_ && !ipd_has_comma_) {
            ipd_conn_id_   = static_cast<int>(ipd_num_);
            ipd_has_comma_ = true;
            ipd_num_       = 0;
            ipd_digits_    = false;
            return;
        }
        if (byte == ':' && ipd_digits_) {
            ipd_rem_ = ipd_num_;
            if (ipd_rem_ == 0) {
                state_ = State::Text;
            } else if (body_rem_ > 0 && ipd_conn_id_ == body_conn_id_) {
                state_ = State::BodyStore;
            } else if (drop_rem_ > 0 && ipd_conn_id_ == drop_conn_id_) {
                state_ = State::BodyDiscard;
            } else if (stream_conn_id_ < 0 || ipd_conn_id_ == stream_conn_id_) {
                if (dgram_mode_) {
                    const bool fits = (ipd_rem_ <= (kPayloadCap - count_)) &&
                                      (dgram_count_ < kDgramCap) &&
                                      (ipd_rem_ <= 0xFFFFu);
                    dgram_drop_    = !fits;
                    dgram_cur_len_ = fits ? static_cast<uint16_t>(ipd_rem_) : 0;
                }
                state_ = State::IpdData;
            } else {
                http_reset();
                state_ = State::HttpData;
            }
            return;
        }
        state_ = State::Text;
        return;
    }

    // State::Text
    const char c = static_cast<char>(byte);

    if (c == '\n') {
        finish_line();
        return;
    }
    if (c == '\r') {
        return;
    }

    if (cur_len_ == 0 && c == '>') {
        prompt_ = true;
        return;
    }

    if (cur_len_ < kLineCap) {
        cur_[cur_len_++] = c;
    }

    if (cur_len_ >= 5 && std::memcmp(cur_ + cur_len_ - 5, "+IPD,", 5) == 0) {
        cur_len_ -= 5;
        if (cur_len_ > 0) {
            finish_line();
        }
        state_         = State::IpdHeader;
        ipd_conn_id_   = -1;
        ipd_has_comma_ = false;
        ipd_num_       = 0;
        ipd_digits_    = false;
    }
}
