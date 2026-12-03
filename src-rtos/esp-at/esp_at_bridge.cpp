#include "esp_at_bridge.h"

#include <cstdio>
#include <cstring>

#include "log.h"

namespace {

// Maximum body bytes handed to one AT+CIPSEND window. The ESP-AT module caps a
// single send well below the buffer sizes we serve, so responses are split.
constexpr uint16_t kSendChunk = 1024;

// Line rates. The fast ones are opt-in attempts at bring-up: AT+UART_CUR is
// volatile, so a module reset (or power cycle) restores the default
// automatically. 921600 sits at BRR 46 on a 42 MHz APB1 (about -0.9% error),
// which is inside the USART tolerance but the first place to look if flaky.
constexpr uint32_t kBaudDefault = 115200;
constexpr uint32_t kBaudFast    = 460800;
constexpr uint32_t kBaudUltra   = 921600;

} // namespace

EspAtBridge::EspAtBridge(EspUart& uart, OS::TEventFlag& rx_event)
    : uart_(uart), rx_event_(rx_event)
{
}

bool EspAtBridge::poll_byte(char& c)
{
    if (uart_.getc(c))
        return true;
    rx_event_.wait(1);          // sleep until the RX ISR signals a byte, ~1 ms
    return uart_.getc(c);
}

void EspAtBridge::queue_request(EspAt::Line line)
{
    if (EspAt::classify(line) != EspAt::Kind::Ipd)
        return;

    EspAt::Ipd pkt{};
    if (!EspAt::parse_ipd(line, pkt))
        return;
    if (static_cast<uint8_t>(pending_head_ - pending_tail_) >= kPendingSlots)
        return;

    Pending& p = pending_[pending_head_ % kPendingSlots];
    if (!EspAt::http_get_path(pkt.payload, pkt.payload_len, p.path, sizeof p.path))
        return;                 // not a GET request line we serve
    p.conn_id = pkt.conn_id;
    ++pending_head_;
}

bool EspAtBridge::take_queued_request(int& conn_id, char* path, uint16_t path_cap)
{
    if (pending_head_ == pending_tail_ || path_cap == 0)
        return false;

    const Pending& p = pending_[pending_tail_ % kPendingSlots];
    conn_id = p.conn_id;
    std::strncpy(path, p.path, path_cap - 1);
    path[path_cap - 1] = '\0';
    ++pending_tail_;
    return true;
}

bool EspAtBridge::at_transaction(const char* cmd, uint32_t timeout_ms)
{
    char framed[96];
    const uint16_t n = EspAt::frame(cmd, framed, sizeof framed);
    if (n == 0)
        return false;
    uart_.write(framed, n);

    EspAt asm_;
    asm_.reset();
    const tick_count_t deadline = OS::get_tick_count() + timeout_ms;

    EspAt::Line line;
    while (OS::get_tick_count() < deadline)
    {
        char c;
        if (!poll_byte(c))
            continue;
        if (!asm_.feed(c, line))
            continue;
        queue_request(line);
        switch (EspAt::classify(line))
        {
            case EspAt::Kind::Ok:    return true;
            case EspAt::Kind::Error:
            case EspAt::Kind::Fail:  return false;
            default:                  break;   // keep waiting for the result
        }
    }
    return false;                  // timed out
}

bool EspAtBridge::at_query(const char* cmd, uint32_t timeout_ms, const char* prefix,
                           char* out, uint16_t out_cap)
{
    out[0] = '\0';
    char framed[96];
    const uint16_t n = EspAt::frame(cmd, framed, sizeof framed);
    if (n == 0)
        return false;
    uart_.write(framed, n);

    const uint16_t plen = static_cast<uint16_t>(std::strlen(prefix));
    EspAt asm_;
    asm_.reset();
    EspAt::Line line;
    const tick_count_t deadline = OS::get_tick_count() + timeout_ms;
    bool matched = false;

    while (OS::get_tick_count() < deadline)
    {
        char c;
        if (!poll_byte(c))
            continue;
        if (!asm_.feed(c, line))
            continue;
        queue_request(line);
        const EspAt::Kind k = EspAt::classify(line);
        if (k == EspAt::Kind::Ok || k == EspAt::Kind::Error || k == EspAt::Kind::Fail)
            break;
        if (!matched && line.len >= plen && std::memcmp(line.data, prefix, plen) == 0) {
            const char* v = line.data + plen;
            uint16_t vl   = static_cast<uint16_t>(line.len - plen);
            if (vl && *v == '"') { ++v; --vl; }          // strip opening quote
            if (vl && v[vl - 1] == '"') --vl;            // strip closing quote
            if (vl >= out_cap) vl = static_cast<uint16_t>(out_cap - 1);
            std::memcpy(out, v, vl);
            out[vl] = '\0';
            matched = true;
        }
    }
    return matched;
}

bool EspAtBridge::cip_send(int id, uint16_t total, const char* a, uint16_t alen,
                           const char* b, uint16_t blen)
{
    char cmd[48];
    if (EspAt::cip_send_cmd(id, total, cmd, sizeof cmd) == 0)
        return false;
    char framed[64];
    const uint16_t n = EspAt::frame(cmd, framed, sizeof framed);
    if (n == 0)
        return false;
    uart_.write(framed, n);

    // The data prompt is "> " and is not CRLF-terminated, so scan raw bytes.
    // Lines completed on the way there are still +IPD requests and are kept.
    EspAt   prompt_rx;
    prompt_rx.reset();
    tick_count_t deadline = OS::get_tick_count() + 3000;
    bool prompt = false;
    while (OS::get_tick_count() < deadline)
    {
        char c;
        if (!poll_byte(c))
            continue;
        EspAt::Line line;
        if (prompt_rx.feed(c, line))
            queue_request(line);
        if (c == '>') { prompt = true; break; }
    }
    if (!prompt)
        return false;

    uart_.write(a, alen);
    if (blen)
        uart_.write(b, blen);

    deadline = OS::get_tick_count() + 8000;
    EspAt asm_;
    EspAt::Line line;
    while (OS::get_tick_count() < deadline)
    {
        char c;
        if (!poll_byte(c))
            continue;
        if (!asm_.feed(c, line))
            continue;
        queue_request(line);
        if (EspAt::starts_with(line, "SEND OK"))
            return true;
        if (EspAt::starts_with(line, "SEND FAIL"))
            return false;
        if (EspAt::classify(line) == EspAt::Kind::Error
            || EspAt::classify(line) == EspAt::Kind::Fail)
            return false;
    }
    return false;
}

bool EspAtBridge::serve_http(int id, const char* status, const char* ctype,
                             const char* body, uint32_t blen)
{
    char head[192];
    const uint16_t hlen = EspAt::http_head(status, ctype, blen, head, sizeof head);
    if (hlen == 0)
        return false;
    if (!cip_send(id, static_cast<uint16_t>(hlen), head,
                  static_cast<uint16_t>(hlen), nullptr, 0))
        return false;

    for (uint32_t off = 0; off < blen; )
    {
        const uint32_t remain = blen - off;
        const uint16_t n = (remain > kSendChunk) ? kSendChunk
                                                 : static_cast<uint16_t>(remain);
        if (!cip_send(id, n, body + off, n, nullptr, 0))
            return false;
        off += n;
    }
    return true;
}

void EspAtBridge::set_link_led(bool on)
{
    link_led_.write(on);
}

bool EspAtBridge::probe_link()
{
    for (int i = 0; i < 5; ++i) {
        if (at_transaction("AT", 500))
            return true;
        OS::sleep(50);
    }
    return false;
}

bool EspAtBridge::try_baud(uint32_t baud)
{
    const uint32_t prev = uart_.baud();

    char cmd[48];
    std::snprintf(cmd, sizeof cmd, "AT+UART_CUR=%u,8,1,0,0", static_cast<unsigned>(baud));
    at_transaction(cmd, 1000);          // module may OK before or after switching

    uart_.set_baud(baud);
    uart_.flush_rx();
    OS::sleep(50);                      // let the line settle
    if (probe_link())
        return true;

    // Revert. Either end may have applied the change, so probe both rates: the
    // previous one first (module ignored the command), then the new one (module
    // switched but the link was unusable at speed).
    uart_.set_baud(prev);
    uart_.flush_rx();
    OS::sleep(50);
    if (probe_link())
        return false;

    uart_.set_baud(baud);
    uart_.flush_rx();
    OS::sleep(50);
    if (probe_link())
    {
        char back[48];
        std::snprintf(back, sizeof back, "AT+UART_CUR=%u,8,1,0,0",
                      static_cast<unsigned>(prev));
        at_transaction(back, 1000);
        uart_.set_baud(prev);
        uart_.flush_rx();
        OS::sleep(50);
        probe_link();                   // best effort: resync at the previous rate
    }
    return false;
}

bool EspAtBridge::open(const char* ssid, const char* pass, int port,
                       char* ip, uint16_t ip_cap)
{
    ip[0] = '\0';

    if (!inited_)
    {
        uart_.init();
        OS::sleep(500);             // give the module time after its reset
        inited_ = true;
    }

    // The module keeps its line rate across an MCU reset, so probe the rate we
    // last set first, then every known rate, and recover to the default if all
    // fail. A marginal link may need a few attempts before a clean OK lands.
    bool link = probe_link();
    if (!link)
    {
        const uint32_t rates[] = { kBaudDefault, kBaudFast, kBaudUltra };
        for (uint32_t rate : rates)
        {
            if (rate == uart_.baud())
                continue;
            uart_.set_baud(rate);
            uart_.flush_rx();
            OS::sleep(50);
            if ((link = probe_link()))
                break;
        }
        if (!link)
        {
            uart_.set_baud(kBaudDefault);
            uart_.flush_rx();
        }
    }
    set_link_led(link);

    if (link)
        Log::printf("[esp ] AT -> OK (link up, UART %u)\r\n",
                    static_cast<unsigned>(uart_.baud()));
    else
        Log::printf("[esp ] AT -> NO OK (link down)\r\n");
    if (!link)
        return false;

    at_transaction("ATE0", 1000);          // stop command echo

    // Station mode + join once; CWJAP takes seconds (scan + auth).
    at_transaction("AT+CWMODE=1", 1000);   // station mode
    char cwjap[128];
    std::snprintf(cwjap, sizeof cwjap, "AT+CWJAP=\"%s\",\"%s\"", ssid, pass);
    if (!at_transaction(cwjap, 20000))
    {
        Log::printf("[esp ] WIFI join failed\r\n");
        return false;
    }

    // The station IP only appears after DHCP completes, which can lag the CWJAP
    // OK, so keep asking until it is filled in. The field is "+CIFSR:STAIP," on
    // older AT builds and "+CIFSR:STA_IP," on newer.
    for (int tries = 0; tries < 10 && !ip[0]; ++tries)
    {
        if (!at_query("AT+CIFSR", 3000, "+CIFSR:STAIP,", ip, ip_cap))
            at_query("AT+CIFSR", 3000, "+CIFSR:STA_IP,", ip, ip_cap);
        if (!ip[0])
            OS::sleep(1000);
    }

    Log::printf("[esp ] WIFI joined \"%s\"  IP=%s\r\n",
                ssid, ip[0] ? ip : "(no STAIP)");
    if (!ip[0])
        return false;

    // Join stays on whatever rate the link came up at; only now try the faster
    // ones, since the long CWJAP exchange is the least forgiving traffic.
    // UART_CUR is volatile: if anything goes wrong (or on a module reset) the
    // link returns to 115200, so this can never strand the board, and the next
    // retry joins on the proven rate again.
    if (uart_.baud() == kBaudDefault)
    {
        const bool fast = try_baud(kBaudFast);
        Log::printf("[esp ] UART %u%s\r\n",
                    static_cast<unsigned>(uart_.baud()),
                    fast ? " (4x, volatile)" : " (speed bump failed)");
        if (!fast && !probe_link())
            return false;               // desynced: run() retries the bring-up
    }
    if (uart_.baud() == kBaudFast)
    {
        const bool ultra = try_baud(kBaudUltra);
        Log::printf("[esp ] UART %u%s\r\n",
                    static_cast<unsigned>(uart_.baud()),
                    ultra ? " (8x, volatile)" : " (921600 failed)");
        if (!ultra && !probe_link())
            return false;               // desynced: run() retries the bring-up
    }

    // Open the multi-connection TCP server.
    at_transaction("AT+CIPMUX=1", 1000);
    char srv[32];
    std::snprintf(srv, sizeof srv, "AT+CIPSERVER=1,%d", port);
    at_transaction(srv, 3000);
    return true;
}

bool EspAtBridge::receive(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info)
{
    if (info) *info = RequestInfo{};   // legacy bridge does not parse request headers
    if (take_queued_request(conn_id, path, path_cap))
        return true;

    EspAt::Line line;
    for (;;)
    {
        char c;
        if (!poll_byte(c))
            continue;
        if (!codec_.feed(c, line))
            continue;
        if (EspAt::classify(line) != EspAt::Kind::Ipd)
            continue;

        EspAt::Ipd pkt{};
        if (!EspAt::parse_ipd(line, pkt))
            continue;
        if (!EspAt::http_get_path(pkt.payload, pkt.payload_len, path, path_cap))
            continue;   // not a GET request line we serve

        conn_id = pkt.conn_id;
        return true;
    }
}

bool EspAtBridge::respond(int conn_id, const char* status, const char* ctype,
                          const char* body, uint32_t len)
{
    return serve_http(conn_id, status, ctype, body, len);
}
