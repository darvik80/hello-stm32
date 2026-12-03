#include "esp_at.h"

#include <cstdio>
#include <cstring>

void EspAt::reset()
{
    n_ = 0;
}

uint16_t EspAt::pending() const
{
    return n_;
}

bool EspAt::feed(char c, Line& out)
{
    if (c == '\n') {
        uint16_t len = n_;
        if (len && buf_[len - 1] == '\r')
            --len;
        n_ = 0;
        if (len == 0)
            return false;              // blank separator line between responses
        out.data = buf_;
        out.len  = len;
        return true;
    }
    if (n_ < kCapacity)
        buf_[n_++] = c;
    else
        n_ = 0;                        // overflow: drop the partial line, resync
    return false;
}

namespace {

bool eq(const EspAt::Line& l, const char* s)
{
    const size_t n = std::strlen(s);
    return l.len == n && std::memcmp(l.data, s, n) == 0;
}

bool starts(const EspAt::Line& l, const char* s)
{
    const size_t n = std::strlen(s);
    return l.len >= n && std::memcmp(l.data, s, n) == 0;
}

int parse_int(const char* p, uint16_t n)
{
    int v = 0;
    bool neg = false;
    uint16_t i = 0;
    if (n && (p[0] == '-' || p[0] == '+')) {
        neg = (p[0] == '-');
        i = 1;
    }
    for (; i < n; ++i) {
        if (p[i] < '0' || p[i] > '9')
            break;
        v = v * 10 + (p[i] - '0');
    }
    return neg ? -v : v;
}

} // namespace

EspAt::Kind EspAt::classify(const Line& line, int* arg)
{
    if (arg)
        *arg = -1;

    if (eq(line, "OK"))
        return Kind::Ok;
    if (eq(line, "ERROR"))
        return Kind::Error;
    if (eq(line, "FAIL"))
        return Kind::Fail;
    if (eq(line, "WIFI CONNECTED"))
        return Kind::WifiConnected;
    if (eq(line, "WIFI GOT IP"))
        return Kind::WifiGotIP;
    if (line.len && line.data[0] == '>')
        return Kind::Prompt;
    if (starts(line, "+CWJAP:")) {
        if (arg)
            *arg = parse_int(line.data + 7, line.len - 7);
        return Kind::CwJap;
    }
    if (starts(line, "+CIPSTART:"))
        return Kind::CipStart;
    if (starts(line, "+IPD"))
        return Kind::Ipd;
    if (starts(line, "CONNECT,"))
        return Kind::Connect;
    if (starts(line, "CLOSED,"))
        return Kind::Closed;
    return Kind::Other;
}

uint16_t EspAt::frame(const char* cmd, char* dst, uint16_t dst_cap)
{
    uint16_t i = 0;
    while (cmd[i] && i + 2 < dst_cap) {   // reserve two bytes for CRLF
        dst[i] = cmd[i];
        ++i;
    }
    if (cmd[i])                           // command longer than dst allows
        return 0;
    dst[i++] = '\r';
    dst[i++] = '\n';
    return i;
}

bool EspAt::starts_with(const Line& line, const char* prefix)
{
    return starts(line, prefix);
}

bool EspAt::parse_ipd(const Line& line, Ipd& out)
{
    out = Ipd{};
    if (!starts(line, "+IPD,"))
        return false;

    uint16_t i = 5;                       // first byte past "+IPD,"
    if (i >= line.len)
        return false;

    int first = 0;
    bool any = false;
    while (i < line.len && line.data[i] >= '0' && line.data[i] <= '9') {
        first = first * 10 + (line.data[i] - '0');
        any = true;
        ++i;
    }
    if (!any)
        return false;

    int      conn_id = 0;
    uint16_t len     = 0;
    if (i < line.len && line.data[i] == ',') {          // mux form "+IPD,<id>,<len>"
        conn_id = first;
        ++i;
        any = false;
        while (i < line.len && line.data[i] >= '0' && line.data[i] <= '9') {
            len = static_cast<uint16_t>(len * 10 + (line.data[i] - '0'));
            any = true;
            ++i;
        }
        if (!any)
            return false;
    } else {                                            // single form "+IPD,<len>"
        len = static_cast<uint16_t>(first);
    }

    if (i >= line.len || line.data[i] != ':')           // payload follows the colon
        return false;
    ++i;

    out.conn_id     = conn_id;
    out.len         = len;
    out.payload     = line.data + i;
    out.payload_len = static_cast<uint16_t>(line.len - i);
    return true;
}

uint16_t EspAt::cip_send_cmd(int conn_id, uint16_t len, char* dst, uint16_t dst_cap)
{
    const int n = std::snprintf(dst, dst_cap, "AT+CIPSEND=%d,%u",
                                conn_id, static_cast<unsigned>(len));
    if (n < 0 || n >= (int)dst_cap)
        return 0;
    return static_cast<uint16_t>(n);
}

uint16_t EspAt::http_head(const char* status, const char* ctype, uint32_t body_len,
                          char* dst, uint16_t dst_cap, const char* content_encoding)
{
    char encoding[32] = "";
    if (content_encoding)
        std::snprintf(encoding, sizeof encoding, "Content-Encoding: %s\r\n", content_encoding);
    const int n = std::snprintf(dst, dst_cap,
        "HTTP/1.1 %s\r\nContent-Type: %s\r\n%sContent-Length: %u\r\n"
        "Connection: close\r\nCache-Control: no-store\r\n\r\n",
        status, ctype, encoding, static_cast<unsigned>(body_len));
    if (n < 0 || n >= (int)dst_cap)
        return 0;
    return static_cast<uint16_t>(n);
}

bool EspAt::http_request_target(const char* data, uint16_t len,
                                char* method, uint16_t method_cap,
                                char* out, uint16_t out_cap)
{
    if (method_cap < 5 || out_cap == 0)
        return false;                    // nowhere to write the method and the NUL
    method[0] = '\0';
    out[0]    = '\0';

    uint16_t sp = 0;                     // end of the method token
    while (sp < len && data[sp] != ' ')
        ++sp;
    if (sp != 3 && sp != 4)
        return false;
    const bool served = (sp == 3 && (std::memcmp(data, "GET", 3) == 0 ||
                                     std::memcmp(data, "PUT", 3) == 0)) ||
                        (sp == 4 && std::memcmp(data, "POST", 4) == 0);
    if (!served)                         // only GET, PUT and POST are served
        return false;
    std::memcpy(method, data, sp);
    method[sp] = '\0';

    const uint16_t start = static_cast<uint16_t>(sp + 1);   // first byte of the target
    if (start > len)
        return false;
    uint16_t i = start;
    while (i < len && data[i] != ' ' && data[i] != '\r' && data[i] != '\n')
        ++i;

    uint16_t path_len = static_cast<uint16_t>(i - start);
    if (path_len >= out_cap)
        path_len = static_cast<uint16_t>(out_cap - 1);
    if (path_len == 0)
        return false;                    // nothing left to route after the clamp

    std::memcpy(out, data + start, path_len);
    out[path_len] = '\0';
    return true;
}

bool EspAt::http_get_path(const char* data, uint16_t len, char* out, uint16_t out_cap)
{
    char method[8];
    if (!http_request_target(data, len, method, sizeof method, out, out_cap))
        return false;
    return std::strcmp(method, "GET") == 0;
}
