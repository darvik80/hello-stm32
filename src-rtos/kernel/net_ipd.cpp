#include "kernel/net_ipd.h"

#include <cstring>

namespace kernel {

namespace {

constexpr char kIpdPrefix[] = "+IPD,";
constexpr size_t kIpdPrefixLen = sizeof(kIpdPrefix) - 1;

bool parse_ipd_header(const char* hdr, size_t len, uint8_t& conn_id, uint32_t& payload_len) noexcept
{
    // Format: "<id>,<len>" (CIPMUX=1). Ignore optional trailing ",<ip>,<port>".
    size_t i = 0;
    if (i >= len || hdr[i] < '0' || hdr[i] > '9') return false;
    uint32_t id = 0;
    while (i < len && hdr[i] >= '0' && hdr[i] <= '9') {
        id = id * 10u + static_cast<uint32_t>(hdr[i++] - '0');
        if (id > 15u) return false;
    }
    if (i >= len || hdr[i] != ',') return false;
    ++i;
    if (i >= len || hdr[i] < '0' || hdr[i] > '9') return false;
    uint32_t plen = 0;
    while (i < len && hdr[i] >= '0' && hdr[i] <= '9') {
        plen = plen * 10u + static_cast<uint32_t>(hdr[i++] - '0');
        if (plen > 65536u) return false;
    }
    conn_id     = static_cast<uint8_t>(id);
    payload_len = plen;
    return true;
}

bool parse_link_event(const char* line, size_t len, const char* suffix, uint8_t& conn_id) noexcept
{
    const size_t slen = std::strlen(suffix);
    if (len < 2 + slen) return false;
    if (line[0] < '0' || line[0] > '9' || line[1] != ',') return false;
    if (len - 2 != slen || std::memcmp(line + 2, suffix, slen) != 0) return false;
    conn_id = static_cast<uint8_t>(line[0] - '0');
    return true;
}

} // namespace

void NetIpdParser::reset() noexcept
{
    state_       = State::Line;
    line_len_    = 0;
    ipd_hdr_len_ = 0;
    ipd_conn_    = 0;
    ipd_rem_     = 0;
    chunk_len_   = 0;
}

void NetIpdParser::feed(const uint8_t* data, size_t len) noexcept
{
    for (size_t i = 0; i < len; ++i) {
        feed_byte(data[i]);
    }
    if (state_ == State::IpdPayload && chunk_len_ > 0) {
        flush_chunk();
    }
}

void NetIpdParser::flush_chunk() noexcept
{
    if (chunk_len_ == 0) return;
    if (sink_.on_recv) {
        sink_.on_recv(ipd_conn_, chunk_, static_cast<uint32_t>(chunk_len_), sink_.ctx);
    }
    chunk_len_ = 0;
}

void NetIpdParser::dispatch_line() noexcept
{
    // Strip trailing \r.
    while (line_len_ > 0 && line_[line_len_ - 1] == '\r') --line_len_;
    if (line_len_ == 0) return;
    line_[line_len_] = '\0';

    uint8_t id = 0;
    if (parse_link_event(line_, line_len_, "CONNECT", id)) {
        if (sink_.on_connect) sink_.on_connect(id, sink_.ctx);
    } else if (parse_link_event(line_, line_len_, "CLOSED", id)) {
        if (sink_.on_close) sink_.on_close(id, sink_.ctx);
    } else if (sink_.on_line) {
        sink_.on_line(line_, line_len_, sink_.ctx);
    }
    line_len_ = 0;
}

void NetIpdParser::feed_byte(uint8_t b) noexcept
{
    if (state_ == State::IpdPayload) {
        chunk_[chunk_len_++] = b;
        --ipd_rem_;
        if (chunk_len_ == kChunkCap || ipd_rem_ == 0) {
            flush_chunk();
        }
        if (ipd_rem_ == 0) {
            state_ = State::Line;
            if (sink_.on_ipd_end) sink_.on_ipd_end(ipd_conn_, sink_.ctx);
        }
        return;
    }

    if (state_ == State::IpdHeader) {
        if (b == ':') {
            uint8_t id = 0;
            uint32_t plen = 0;
            if (parse_ipd_header(ipd_hdr_, ipd_hdr_len_, id, plen) && plen > 0) {
                ipd_conn_  = id;
                ipd_rem_   = plen;
                chunk_len_ = 0;
                state_     = State::IpdPayload;
            } else {
                state_ = State::Line;
            }
            ipd_hdr_len_ = 0;
            return;
        }
        if (b == '\n' || ipd_hdr_len_ + 1 >= sizeof ipd_hdr_) {
            ipd_hdr_len_ = 0;
            state_ = State::Line;
            return;
        }
        ipd_hdr_[ipd_hdr_len_++] = static_cast<char>(b);
        return;
    }

    // State::Line
    if (b == '\n') {
        dispatch_line();
        return;
    }

    // CIPSEND prompt "> " arrives without a trailing newline.
    if (line_len_ == 0 && b == '>') {
        if (sink_.on_prompt) sink_.on_prompt(sink_.ctx);
        return;
    }

    if (line_len_ + 1 < kLineCap) {
        line_[line_len_++] = static_cast<char>(b);
    }

    // Detect "+IPD," as soon as it arrives (even without a leading newline).
    if (line_len_ >= kIpdPrefixLen &&
        std::memcmp(line_ + line_len_ - kIpdPrefixLen, kIpdPrefix, kIpdPrefixLen) == 0) {
        line_len_ -= kIpdPrefixLen;
        if (line_len_ > 0) dispatch_line();
        ipd_hdr_len_ = 0;
        state_ = State::IpdHeader;
    }
}

} // namespace kernel
