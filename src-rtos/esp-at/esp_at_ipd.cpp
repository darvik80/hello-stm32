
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
    http_.first_len     = 0;
    http_.first_done    = false;
    http_.line_len      = 0;
    http_.headers_done  = false;
    http_.last_cr       = false;
    http_.host_len      = 0;
    http_.fwd_len       = 0;
    http_.ip_len        = 0;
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

    // Copies the value after "name:" (leading blanks skipped) into dst, truncated to kValueCap.
    const etl::string_view line(http_.line, http_.line_len);
    struct Field {
        const char* name;
        char*       dst;
        size_t*     len;
    };
    const Field fields[] = {
        {"host:",              http_.host, &http_.host_len},
        {"x-forwarded-host:",  http_.fwd,  &http_.fwd_len},
        {"x-real-ip:",         http_.ip,   &http_.ip_len},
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

void EspAtIpdParser::http_deliver() noexcept
{
    if (!http_sink_ || http_.first_len == 0) return;
    HttpHead head;
    head.first_line      = etl::string_view(http_.first, http_.first_len);
    head.host            = etl::string_view(http_.host, http_.host_len);
    head.forwarded_host  = etl::string_view(http_.fwd, http_.fwd_len);
    head.real_ip         = etl::string_view(http_.ip, http_.ip_len);
    http_sink_(ipd_conn_id_, head, http_ctx_);
}

void EspAtIpdParser::feed(uint8_t byte) noexcept
{
    if (state_ == State::IpdData) {
        push_payload(byte);
        if (--ipd_rem_ == 0) {
            state_ = State::Text;
        }
        return;
    }

    if (state_ == State::HttpData) {
        const char c = static_cast<char>(byte);
        if (c == '\r' || c == '\n') {
            const bool lf_of_crlf = (c == '\n' && http_.last_cr);
            http_.last_cr = (c == '\r');
            if (!lf_of_crlf) http_end_line();
        } else {
            http_.last_cr = false;
            http_put(c);
        }
        if (--ipd_rem_ == 0) {
            http_deliver();
            state_ = State::Text;
        }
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
            } else if (stream_conn_id_ < 0 || ipd_conn_id_ == stream_conn_id_) {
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
