#include "esp_at_stream.h"

#include <scmRTOS.h>

#include "esp_at.h"

namespace {

constexpr uint16_t kHttpChunk  = 1024;  ///< Largest body piece per CIPSEND.
constexpr uint32_t kHttpWaitMs = 100;   ///< One receive() call waits at most this long.

uint32_t now_ms() noexcept
{
    return OS::get_tick_count();
}

} // namespace

//------------------------------------------------------------------------------
// EspAtMqttStream
//------------------------------------------------------------------------------

EspAtMqttStream::EspAtMqttStream(EspAtDriver& driver, bool use_tls) noexcept
    : driver_(driver), use_tls_(use_tls)
{
}

bool EspAtMqttStream::open(etl::string_view host, uint16_t port, uint32_t timeout_ms)
{
    if (open_) close();
    open_ = driver_.mqtt_open(host, port, use_tls_, timeout_ms);
    return open_;
}

void EspAtMqttStream::close()
{
    if (open_) driver_.mqtt_close();
    open_ = false;
}

int EspAtMqttStream::read(uint8_t* dst, size_t cap, uint32_t timeout_ms)
{
    if (!open_) return -1;

    const uint32_t start = now_ms();
    for (;;) {
        if (const size_t n = driver_.mqtt_read(dst, cap)) {
            return static_cast<int>(n);
        }
        if (driver_.mqtt_closed()) {
            open_ = false;
            return -1;
        }
        const uint32_t elapsed = now_ms() - start;
        if (elapsed >= timeout_ms) return 0;
        driver_.mqtt_wait(timeout_ms - elapsed);
    }
}

bool EspAtMqttStream::write(const uint8_t* head, size_t head_len,
                            const uint8_t* tail, size_t tail_len)
{
    if (!open_) return false;
    if (!driver_.mqtt_write(head, head_len, tail, tail_len)) {
        open_ = false;
        return false;
    }
    return true;
}

//------------------------------------------------------------------------------
// EspAtUdpStream
//------------------------------------------------------------------------------

EspAtUdpStream::EspAtUdpStream(EspAtDriver& driver) noexcept
    : driver_(driver)
{
}

bool EspAtUdpStream::open(etl::string_view host, uint16_t port, uint32_t timeout_ms)
{
    if (open_) close();
    open_ = driver_.udp_open(host, port, timeout_ms);
    return open_;
}

void EspAtUdpStream::close()
{
    if (open_) driver_.mqtt_close();
    open_ = false;
}

int EspAtUdpStream::read(uint8_t* dst, size_t cap, uint32_t timeout_ms)
{
    if (!open_) return -1;

    const uint32_t start = now_ms();
    for (;;) {
        if (const size_t n = driver_.udp_read(dst, cap)) {
            return static_cast<int>(n);
        }
        if (driver_.mqtt_closed()) {
            open_ = false;
            return -1;
        }
        const uint32_t elapsed = now_ms() - start;
        if (elapsed >= timeout_ms) return 0;
        driver_.mqtt_wait(timeout_ms - elapsed);
    }
}

bool EspAtUdpStream::write(const uint8_t* head, size_t head_len,
                           const uint8_t* tail, size_t tail_len)
{
    if (!open_) return false;
    if (!driver_.mqtt_write(head, head_len, tail, tail_len)) {
        open_ = false;
        return false;
    }
    return true;
}

//------------------------------------------------------------------------------
// EspAtHttpTransport
//------------------------------------------------------------------------------

EspAtHttpTransport::EspAtHttpTransport(EspAtDriver& driver) noexcept
    : driver_(driver)
{
}

bool EspAtHttpTransport::open(const char* ssid, const char* pass, int port,
                              char* ip, uint16_t ip_cap)
{
    return driver_.bringup(ssid, pass, port, ip, ip_cap);
}

bool EspAtHttpTransport::receive(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info)
{
    return driver_.http_pop(conn_id, path, path_cap, info, kHttpWaitMs);
}

int EspAtHttpTransport::read_body(int conn_id, uint8_t* dst, size_t cap, uint32_t timeout_ms)
{
    return driver_.http_read_body(conn_id, dst, cap, timeout_ms);
}

bool EspAtHttpTransport::respond(int conn_id, const char* status, const char* ctype,
                                 const char* content_encoding, const char* body, uint32_t len)
{
    char hdr[192];
    const uint16_t hlen = EspAt::http_head(status, ctype, len, hdr, sizeof hdr, content_encoding);
    if (hlen == 0) return false;

    const uint16_t first = (len > kHttpChunk) ? kHttpChunk : static_cast<uint16_t>(len);
    bool ok = driver_.http_send(conn_id,
                                reinterpret_cast<const uint8_t*>(hdr), hlen,
                                reinterpret_cast<const uint8_t*>(body), first);

    uint32_t off = first;
    while (ok && off < len) {
        const uint16_t chunk = (len - off > kHttpChunk) ? kHttpChunk : static_cast<uint16_t>(len - off);
        ok = driver_.http_send(conn_id,
                               reinterpret_cast<const uint8_t*>(body + off), chunk,
                               nullptr, 0);
        off += chunk;
    }

    driver_.http_close(conn_id);
    return ok;
}

bool EspAtHttpTransport::respond_stream(int conn_id, const char* status, const char* ctype,
                                        const char* content_encoding, uint32_t len,
                                        BodyReader& body)
{
    static_assert(sizeof stream_buf_ == kHttpChunk, "stream chunk must match the CIPSEND limit");

    char hdr[192];
    const uint16_t hlen = EspAt::http_head(status, ctype, len, hdr, sizeof hdr, content_encoding);
    if (hlen == 0) {
        driver_.http_close(conn_id);
        return false;
    }

    // The head leaves with the first chunk, as in respond(): one CIPSEND, not two.
    // An empty body still sends the head on its own, once.
    bool     ok     = true;
    bool     headed = false;
    uint32_t off    = 0;
    while (ok && (off < len || !headed)) {
        const uint32_t want = (len - off > kHttpChunk) ? kHttpChunk : len - off;
        int n = 0;
        if (want > 0) {
            n = body.read(off, stream_buf_, want);
            if (n <= 0) {                // the flash read failed or the file ended early
                ok = false;
                break;
            }
        }
        if (!headed) {
            ok = driver_.http_send(conn_id, reinterpret_cast<const uint8_t*>(hdr), hlen,
                                   stream_buf_, static_cast<size_t>(n));
            headed = true;
        } else {
            ok = driver_.http_send(conn_id, stream_buf_, static_cast<size_t>(n), nullptr, 0);
        }
        off += static_cast<uint32_t>(n);
    }

    driver_.http_close(conn_id);
    return ok;
}
