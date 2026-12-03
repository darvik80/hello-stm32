#include "esp_at_stream.h"

#include <cstdio>
#include <cstring>

#include "esp_at.h"
#include "log.h"

namespace {

constexpr uint16_t kHttpChunk = 1024;

uint32_t now_ms() noexcept
{
    return static_cast<uint32_t>(OS::get_tick_count());
}

} // namespace

EspAtByteStream::EspAtByteStream(EspUart& uart, OS::TEventFlag& rx_event, bool use_tls) noexcept
    : uart_(uart), rx_event_(rx_event), use_tls_(use_tls)
{
}

void EspAtByteStream::on_http_line(int conn_id, etl::string_view first_line, void* ctx)
{
    static_cast<EspAtByteStream*>(ctx)->queue_http(conn_id, first_line);
}

void EspAtByteStream::queue_http(int conn_id, etl::string_view first_line)
{
    const uint8_t next = static_cast<uint8_t>((http_head_ + 1u) % kHttpPendingSlots);
    if (next == http_tail_) return; // queue full

    HttpPending& slot = http_q_[http_head_];
    if (!EspAt::http_get_path(first_line.data(), static_cast<uint16_t>(first_line.size()),
                              slot.path, sizeof slot.path)) {
        return;
    }
    slot.conn_id = conn_id;
    http_head_   = next;
}

bool EspAtByteStream::pump_uart(uint32_t wait_ticks)
{
    if (parser_.has_line() || parser_.prompt_seen()) return true;

    char c = 0;
    bool got = false;
    while (uart_.getc(c)) {
        parser_.feed(static_cast<uint8_t>(c));
        got = true;
        if (parser_.has_line() || parser_.prompt_seen()) return true;
    }
    if (got || wait_ticks == 0) return got;

    rx_event_.wait(static_cast<timeout_t>(wait_ticks > 100u ? 100u : wait_ticks));
    while (uart_.getc(c)) {
        parser_.feed(static_cast<uint8_t>(c));
        got = true;
        if (parser_.has_line() || parser_.prompt_seen()) return true;
    }
    return got;
}

bool EspAtByteStream::at_cmd(const char* cmd, uint32_t timeout_ms, const char* ok_extra)
{
    uart_.write(cmd, static_cast<uint16_t>(std::strlen(cmd)));
    uart_.write("\r\n", 2);

    const uint32_t start = now_ms();
    while (now_ms() - start < timeout_ms) {
        while (parser_.has_line()) {
            const etl::string_view line = parser_.take_line();
            if (line == "OK" || (ok_extra && line == etl::string_view(ok_extra))) {
                return true;
            }
            if (line == "ERROR" || line == "FAIL") {
                return false;
            }
        }
        pump_uart(10);
    }
    return false;
}

bool EspAtByteStream::at_query(const char* cmd, uint32_t timeout_ms, const char* prefix,
                               char* out, uint16_t out_cap)
{
    if (out_cap) out[0] = '\0';
    uart_.write(cmd, static_cast<uint16_t>(std::strlen(cmd)));
    uart_.write("\r\n", 2);

    const etl::string_view pfx(prefix);
    const uint32_t start = now_ms();
    while (now_ms() - start < timeout_ms) {
        while (parser_.has_line()) {
            const etl::string_view line = parser_.take_line();
            if (out[0] == '\0' && line.size() >= pfx.size() &&
                line.substr(0, pfx.size()) == pfx) {
                const size_t n = (line.size() < out_cap - 1u) ? line.size() : (out_cap - 1u);
                std::memcpy(out, line.data(), n);
                out[n] = '\0';
            }
            if (line == "OK") return true;
            if (line == "ERROR" || line == "FAIL") return false;
        }
        pump_uart(10);
    }
    return false;
}

bool EspAtByteStream::wait_prompt(uint32_t timeout_ms)
{
    const uint32_t start = now_ms();
    while (now_ms() - start < timeout_ms) {
        if (parser_.prompt_seen()) {
            parser_.clear_prompt();
            return true;
        }
        while (parser_.has_line()) {
            const etl::string_view line = parser_.take_line();
            if (line == "ERROR" || line == "FAIL") return false;
        }
        pump_uart(5);
    }
    return false;
}

bool EspAtByteStream::wait_send_ok(uint32_t timeout_ms)
{
    const uint32_t start = now_ms();
    while (now_ms() - start < timeout_ms) {
        while (parser_.has_line()) {
            const etl::string_view line = parser_.take_line();
            if (line == "SEND OK") return true;
            if (line == "SEND FAIL" || line == "ERROR") return false;
        }
        pump_uart(5);
    }
    return false;
}

bool EspAtByteStream::init_wifi(const char* ssid, const char* pass)
{
    if (!inited_) {
        uart_.init();
        inited_ = true;
    }
    uart_.flush_rx();
    parser_.reset();
    mux_ = false;
    parser_.set_stream_conn_id(-1);
    parser_.set_http_sink(nullptr, nullptr);

    bool linked = false;
    for (int i = 0; i < 5 && !linked; ++i) {
        linked = at_cmd("AT", 500);
        if (!linked) OS::sleep(200);
    }
    if (!linked) {
        Log::printf("esp-stream: AT probe failed\r\n");
        return false;
    }

    at_cmd("ATE0", 500);
    if (!at_cmd("AT+CWMODE=1", 1000)) return false;
    if (!at_cmd("AT+CIPMUX=0", 1000)) return false;

    if (use_tls_) {
        at_cmd("AT+CIPSSLCCONF=0", 1000);
    }

    char cmd[160];
    std::snprintf(cmd, sizeof cmd, "AT+CWJAP=\"%s\",\"%s\"", ssid, pass);
    if (!at_cmd(cmd, 15000)) {
        Log::printf("esp-stream: CWJAP failed\r\n");
        return false;
    }
    Log::printf("esp-stream: WiFi connected\r\n");
    return true;
}

bool EspAtByteStream::open_wifi_and_http(const char* ssid, const char* pass, int http_port,
                                         char* ip, uint16_t ip_cap)
{
    if (!inited_) {
        uart_.init();
        inited_ = true;
    }
    uart_.flush_rx();
    parser_.reset();
    mux_       = true;
    http_head_ = 0;
    http_tail_ = 0;
    parser_.set_stream_conn_id(kMqttConnId);
    parser_.set_http_sink(&EspAtByteStream::on_http_line, this);

    bool linked = false;
    for (int i = 0; i < 5 && !linked; ++i) {
        linked = at_cmd("AT", 500);
        if (!linked) OS::sleep(200);
    }
    if (!linked) {
        Log::printf("esp-mux: AT probe failed\r\n");
        return false;
    }

    at_cmd("ATE0", 500);
    if (!at_cmd("AT+CWMODE=1", 1000)) return false;

    char cmd[160];
    std::snprintf(cmd, sizeof cmd, "AT+CWJAP=\"%s\",\"%s\"", ssid, pass);
    if (!at_cmd(cmd, 15000)) {
        Log::printf("esp-mux: CWJAP failed\r\n");
        return false;
    }

    ip[0] = '\0';
    for (int tries = 0; tries < 10 && !ip[0]; ++tries) {
        char cifsr[64]{};
        if (!at_query("AT+CIFSR", 3000, "+CIFSR:STAIP,", cifsr, sizeof cifsr) || !cifsr[0]) {
            at_query("AT+CIFSR", 3000, "+CIFSR:STA_IP,", cifsr, sizeof cifsr);
        }
        const char* q1 = std::strchr(cifsr, '"');
        const char* q2 = q1 ? std::strchr(q1 + 1, '"') : nullptr;
        if (q1 && q2 && q2 > q1 + 1) {
            const size_t n = static_cast<size_t>(q2 - (q1 + 1));
            const size_t m = (n < ip_cap - 1u) ? n : (ip_cap - 1u);
            std::memcpy(ip, q1 + 1, m);
            ip[m] = '\0';
            if (std::strcmp(ip, "0.0.0.0") == 0) ip[0] = '\0';
        }
        if (!ip[0]) OS::sleep(1000);
    }
    if (!ip[0]) {
        Log::printf("esp-mux: no DHCP IP\r\n");
        return false;
    }

    if (!at_cmd("AT+CIPMUX=1", 1000)) return false;

    std::snprintf(cmd, sizeof cmd, "AT+CIPSERVER=1,%d", http_port);
    if (!at_cmd(cmd, 2000)) {
        Log::printf("esp-mux: CIPSERVER failed\r\n");
        return false;
    }

    Log::printf("esp-mux: WiFi=%s HTTP=:%d MQTT_ID=%d\r\n", ip, http_port, kMqttConnId);
    return true;
}

bool EspAtByteStream::open(etl::string_view host, uint16_t port, uint32_t timeout_ms)
{
    if (open_) close();
    parser_.clear_closed();

    char cmd[160];
    if (use_tls_) {
        // Configure TLS (no client cert / no CA check) and SNI for the target host.
        if (mux_) {
            std::snprintf(cmd, sizeof cmd, "AT+CIPSSLCCONF=0,%d", static_cast<int>(kMqttConnId));
            at_cmd(cmd, 1000);
            std::snprintf(cmd, sizeof cmd, "AT+CIPSSLCSNI=%d,\"%.*s\"",
                          static_cast<int>(kMqttConnId),
                          static_cast<int>(host.size()), host.data());
            at_cmd(cmd, 1000);
        } else {
            at_cmd("AT+CIPSSLCCONF=0", 1000);
            std::snprintf(cmd, sizeof cmd, "AT+CIPSSLCSNI=\"%.*s\"",
                          static_cast<int>(host.size()), host.data());
            at_cmd(cmd, 1000);
        }
    }

    int n = 0;
    if (mux_) {
        n = std::snprintf(cmd, sizeof cmd, "AT+CIPSTART=%d,\"%s\",\"%.*s\",%u",
                          static_cast<int>(kMqttConnId),
                          use_tls_ ? "SSL" : "TCP",
                          static_cast<int>(host.size()), host.data(),
                          static_cast<unsigned>(port));
    } else {
        n = std::snprintf(cmd, sizeof cmd, "AT+CIPSTART=\"%s\",\"%.*s\",%u",
                          use_tls_ ? "SSL" : "TCP",
                          static_cast<int>(host.size()), host.data(),
                          static_cast<unsigned>(port));
    }
    if (n <= 0 || static_cast<size_t>(n) >= sizeof cmd) return false;

    if (!at_cmd(cmd, timeout_ms, "ALREADY CONNECTED")) {
        Log::printf("esp-mux: CIPSTART failed (%s)\r\n", cmd);
        return false;
    }
    open_ = true;
    return true;
}

void EspAtByteStream::close()
{
    if (open_) {
        if (mux_) {
            char cmd[24];
            std::snprintf(cmd, sizeof cmd, "AT+CIPCLOSE=%d", static_cast<int>(kMqttConnId));
            at_cmd(cmd, 1000);
        } else {
            at_cmd("AT+CIPCLOSE", 1000);
        }
        open_ = false;
    }
    parser_.clear_closed();
}

int EspAtByteStream::read(uint8_t* dst, size_t cap, uint32_t timeout_ms)
{
    if (!open_) return -1;

    if (const size_t n = parser_.read_payload(dst, cap)) {
        return static_cast<int>(n);
    }
    if (parser_.closed_seen()) {
        open_ = false;
        return -1;
    }

    const uint32_t start = now_ms();
    for (;;) {
        const uint32_t elapsed = now_ms() - start;
        const uint32_t left    = (elapsed < timeout_ms) ? (timeout_ms - elapsed) : 0;
        pump_uart(left);

        if (const size_t n = parser_.read_payload(dst, cap)) {
            return static_cast<int>(n);
        }
        if (parser_.closed_seen()) {
            open_ = false;
            return -1;
        }
        if (elapsed >= timeout_ms) {
            return 0;
        }
    }
}

bool EspAtByteStream::cip_send(int conn_id, const uint8_t* head, size_t head_len,
                               const uint8_t* tail, size_t tail_len)
{
    const size_t total = head_len + tail_len;
    if (total == 0 || total > 2048u) return false;

    parser_.clear_prompt();
    char cmd[32];
    if (mux_) {
        std::snprintf(cmd, sizeof cmd, "AT+CIPSEND=%d,%u", conn_id, static_cast<unsigned>(total));
    } else {
        std::snprintf(cmd, sizeof cmd, "AT+CIPSEND=%u", static_cast<unsigned>(total));
    }
    uart_.write(cmd, static_cast<uint16_t>(std::strlen(cmd)));
    uart_.write("\r\n", 2);

    if (!wait_prompt(2000)) return false;

    if (head_len) uart_.write(reinterpret_cast<const char*>(head), static_cast<uint16_t>(head_len));
    if (tail_len) uart_.write(reinterpret_cast<const char*>(tail), static_cast<uint16_t>(tail_len));

    return wait_send_ok(5000);
}

bool EspAtByteStream::write(const uint8_t* head, size_t head_len,
                            const uint8_t* tail, size_t tail_len)
{
    if (!open_) return false;
    if (!cip_send(kMqttConnId, head, head_len, tail, tail_len)) {
        open_ = false;
        return false;
    }
    return true;
}

bool EspAtByteStream::http_receive(int& conn_id, char* path, uint16_t path_cap)
{
    pump_uart(0);
    if (http_tail_ == http_head_) return false;

    const HttpPending& slot = http_q_[http_tail_];
    conn_id = slot.conn_id;
    std::snprintf(path, path_cap, "%s", slot.path);
    http_tail_ = static_cast<uint8_t>((http_tail_ + 1u) % kHttpPendingSlots);
    return true;
}

bool EspAtByteStream::http_respond(int conn_id, const char* status, const char* ctype,
                                   const char* body, uint32_t len)
{
    char hdr[160];
    const uint16_t hlen = EspAt::http_head(status, ctype, len, hdr, sizeof hdr);

    const uint16_t first_body = (len > kHttpChunk) ? kHttpChunk : static_cast<uint16_t>(len);
    if (!cip_send(conn_id,
                  reinterpret_cast<const uint8_t*>(hdr), hlen,
                  reinterpret_cast<const uint8_t*>(body), first_body)) {
        return false;
    }

    uint32_t off = first_body;
    while (off < len) {
        const uint16_t chunk = (len - off > kHttpChunk) ? kHttpChunk : static_cast<uint16_t>(len - off);
        if (!cip_send(conn_id,
                      reinterpret_cast<const uint8_t*>(body + off), chunk,
                      nullptr, 0)) {
            return false;
        }
        off += chunk;
    }

    char close_cmd[24];
    std::snprintf(close_cmd, sizeof close_cmd, "AT+CIPCLOSE=%d", conn_id);
    at_cmd(close_cmd, 1000);
    return true;
}
