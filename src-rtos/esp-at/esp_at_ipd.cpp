
#include "esp_at_ipd.h"

#include <cstring>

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
    http_len_      = 0;
    http_done_     = false;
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
        if (!http_done_) {
            const char c = static_cast<char>(byte);
            if (c == '\r' || c == '\n') {
                http_done_ = true;
                if (http_sink_ && http_len_ > 0) {
                    http_sink_(ipd_conn_id_, etl::string_view(http_line_, http_len_), http_ctx_);
                }
            } else if (http_len_ < kLineCap) {
                http_line_[http_len_++] = c;
            }
        }
        if (--ipd_rem_ == 0) {
            if (!http_done_ && http_sink_ && http_len_ > 0) {
                http_sink_(ipd_conn_id_, etl::string_view(http_line_, http_len_), http_ctx_);
            }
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
                http_len_  = 0;
                http_done_ = false;
                state_     = State::HttpData;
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
