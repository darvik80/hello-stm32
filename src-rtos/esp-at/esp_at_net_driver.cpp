#include "esp-at/esp_at_net_driver.h"

#include <cstdio>
#include <cstring>

#include "esp-at/esp_at.h"
#include "log.h"
#include "stm32f4xx.h"

namespace {

constexpr uint32_t kKnownBauds[] = {115200u, 460800u, 921600u};
constexpr uint32_t kTargetBaud   = 460800u;

class IrqLock {
public:
    IrqLock() noexcept : pm_(__get_PRIMASK()) { __disable_irq(); }
    ~IrqLock() noexcept { __set_PRIMASK(pm_); }
private:
    uint32_t pm_;
};

uint32_t ticks_ms() noexcept
{
    return kernel::rtos::ticks_ms();
}

void parse_ip_line(const char* line, char* out, size_t cap) noexcept
{
    // Handles both +CIFSR:STAIP,"192.168.1.21" and +CIPSTA:ip:"192.168.1.21".
    const char* p = std::strstr(line, "STAIP,\"");
    if (p) {
        p += 7;
    } else {
        p = std::strstr(line, "ip:\"");
        if (!p) return;
        p += 4;
    }
    size_t n = 0;
    while (p[n] && p[n] != '"' && n + 1 < cap) {
        out[n] = p[n];
        ++n;
    }
    out[n] = '\0';
}

} // namespace

EspAtNetDriver::EspAtNetDriver(EspUart& uart, kernel::rtos::Event& esp_wake,
                               kernel::rtos::Event& app_wake) noexcept
    : uart_(uart), esp_wake_(esp_wake), app_wake_(app_wake)
{
}

void EspAtNetDriver::run()
{
    uart_.init();
    parser_.reset();

    kernel::NetIpdParser::Sink sink{};
    sink.on_line    = &EspAtNetDriver::s_on_line;
    sink.on_prompt  = &EspAtNetDriver::s_on_prompt;
    sink.on_connect = &EspAtNetDriver::s_on_connect;
    sink.on_close   = &EspAtNetDriver::s_on_close;
    sink.on_recv    = &EspAtNetDriver::s_on_recv;
    sink.on_ipd_end = &EspAtNetDriver::s_on_ipd_end;
    sink.ctx        = this;
    parser_.set_sink(sink);

    uint32_t last_try_ms = 0;
    bool     first_try   = true;

    for (;;) {
        if (!up_ && wifi_ssid_ && wifi_ssid_[0] != '\0') {
            const uint32_t now = ticks_ms();
            if (first_try || (now - last_try_ms >= 5000u)) {
                first_try   = false;
                last_try_ms = now;
                Cmd bc{};
                bc.kind = CmdKind::Bringup;
                bc.ssid = wifi_ssid_;
                bc.pass = wifi_pass_;
                exec_bringup(bc);
            }
        }
        esp_wake_.wait(10);
        pump_uart();
        if (pending_cmd_) {
            process_cmd();
        }
    }
}

void EspAtNetDriver::pump_uart() noexcept
{
    uart_.poll_rx();
    uint8_t buf[128];
    for (;;) {
        size_t n = 0;
        char c = 0;
        while (n < sizeof buf && uart_.getc(c)) {
            buf[n++] = static_cast<uint8_t>(c);
        }
        if (n == 0) break;
        parser_.feed(buf, n);
    }
}

void EspAtNetDriver::push_event(EvKind kind, uint8_t conn,
                                const uint8_t* data, uint16_t len) noexcept
{
    bool pushed = false;
    {
        IrqLock lk;
        if (ev_count_ < kEventCap) {
            RxEvent& e = events_[ev_tail_];
            e.kind = kind;
            e.conn = conn;
            e.len  = (len <= kChunkCap) ? len : kChunkCap;
            if (e.len > 0 && data) std::memcpy(e.data, data, e.len);
            ev_tail_ = static_cast<uint8_t>((ev_tail_ + 1u) % kEventCap);
            ++ev_count_;
            pushed = true;
        }
    }
    if (pushed) {
        app_wake_.signal();
    }
}

bool EspAtNetDriver::pop_event(RxEvent& out) noexcept
{
    IrqLock lk;
    if (ev_count_ == 0) return false;
    out = events_[ev_head_];
    ev_head_ = static_cast<uint8_t>((ev_head_ + 1u) % kEventCap);
    --ev_count_;
    return true;
}

void EspAtNetDriver::drain_events(kernel::NetMux& mux) noexcept
{
    RxEvent ev{};
    while (pop_event(ev)) {
        switch (ev.kind) {
        case EvKind::Accept:
            mux.on_driver_accept(ev.conn);
            break;
        case EvKind::Recv:
            if (udp_mask_ & (1u << ev.conn)) {
                if (udp_conn_ != static_cast<int8_t>(ev.conn)) {
                    udp_conn_ = static_cast<int8_t>(ev.conn);
                    udp_len_  = 0;
                }
                const uint16_t space = static_cast<uint16_t>(kMaxUdpDgram - udp_len_);
                const uint16_t take  = ev.len < space ? ev.len : space;
                if (take > 0) {
                    std::memcpy(udp_buf_ + udp_len_, ev.data, take);
                    udp_len_ = static_cast<uint16_t>(udp_len_ + take);
                }
            } else {
                mux.on_driver_recv(ev.conn, ev.data, ev.len);
            }
            break;
        case EvKind::FrameEnd:
            if ((udp_mask_ & (1u << ev.conn)) &&
                udp_conn_ == static_cast<int8_t>(ev.conn) && udp_len_ > 0) {
                const uint16_t n = udp_len_;
                udp_len_  = 0;
                udp_conn_ = -1;
                mux.on_driver_recv(ev.conn, udp_buf_, n);
            }
            break;
        case EvKind::Close:
            if (udp_conn_ == static_cast<int8_t>(ev.conn)) {
                udp_len_  = 0;
                udp_conn_ = -1;
            }
            mux.on_driver_close(ev.conn, 0);
            break;
        }
    }
}

void EspAtNetDriver::s_on_line(const char* line, size_t, void* ctx)
{
    auto* d = static_cast<EspAtNetDriver*>(ctx);
    if (d->capture_ip_ &&
        (std::strncmp(line, "+CIFSR:STAIP", 12) == 0 ||
         std::strncmp(line, "+CIPSTA:", 8) == 0)) {
        parse_ip_line(line, d->ip_scratch_, sizeof d->ip_scratch_);
    }
    if (std::strcmp(line, "OK") == 0) {
        d->got_ok_ = true;
    } else if (std::strcmp(line, "SEND OK") == 0) {
        d->got_send_ok_ = true;
    } else if (std::strcmp(line, "ERROR") == 0 || std::strcmp(line, "FAIL") == 0 ||
               std::strcmp(line, "SEND FAIL") == 0) {
        d->got_err_ = true;
    } else if (d->active_ok_alt_ && std::strcmp(line, d->active_ok_alt_) == 0) {
        d->got_ok_ = true;
    }
}

void EspAtNetDriver::s_on_prompt(void* ctx)
{
    static_cast<EspAtNetDriver*>(ctx)->got_prompt_ = true;
}

void EspAtNetDriver::s_on_connect(uint8_t id, void* ctx)
{
    auto* d = static_cast<EspAtNetDriver*>(ctx);
    if (d->suppress_conn_ == static_cast<int8_t>(id)) return;
    d->push_event(EvKind::Accept, id, nullptr, 0);
}

void EspAtNetDriver::s_on_close(uint8_t id, void* ctx)
{
    auto* d = static_cast<EspAtNetDriver*>(ctx);
    if (d->suppress_conn_ == static_cast<int8_t>(id)) return;
    d->push_event(EvKind::Close, id, nullptr, 0);
}

void EspAtNetDriver::s_on_recv(uint8_t id, const uint8_t* data, uint32_t len, void* ctx)
{
    auto* d = static_cast<EspAtNetDriver*>(ctx);
    uint32_t off = 0;
    while (off < len) {
        const uint16_t n = (len - off > kChunkCap) ? kChunkCap : static_cast<uint16_t>(len - off);
        d->push_event(EvKind::Recv, id, data + off, n);
        off += n;
    }
}

void EspAtNetDriver::s_on_ipd_end(uint8_t id, void* ctx)
{
    auto* d = static_cast<EspAtNetDriver*>(ctx);
    if (d->udp_mask_ & (1u << id)) {
        d->push_event(EvKind::FrameEnd, id, nullptr, 0);
    }
}

bool EspAtNetDriver::exec_at_sync(const char* cmd, uint32_t timeout_ms,
                                  const char* ok_alt, bool capture_ip) noexcept
{
    got_ok_        = false;
    got_err_       = false;
    active_ok_alt_ = ok_alt;
    capture_ip_    = capture_ip;
    if (capture_ip) ip_scratch_[0] = '\0';

    char framed[200];
    const uint16_t flen = EspAt::frame(cmd, framed, sizeof framed);
    if (flen == 0) return false;
    uart_.write(framed, flen);

    const uint32_t start = ticks_ms();
    while (ticks_ms() - start < timeout_ms) {
        pump_uart();
        if (got_ok_) {
            active_ok_alt_ = nullptr;
            capture_ip_    = false;
            return true;
        }
        if (got_err_) break;
        esp_wake_.wait(10);
    }
    active_ok_alt_ = nullptr;
    capture_ip_    = false;
    return false;
}

bool EspAtNetDriver::exec_send_sync(uint8_t conn, const uint8_t* data, uint32_t len) noexcept
{
    uint32_t off = 0;
    while (off < len) {
        const uint32_t chunk = (len - off > kSendChunk) ? kSendChunk : (len - off);
        char cmd[32];
        std::snprintf(cmd, sizeof cmd, "AT+CIPSEND=%u,%lu\r\n",
                      static_cast<unsigned>(conn), static_cast<unsigned long>(chunk));

        got_prompt_  = false;
        got_err_     = false;
        got_send_ok_ = false;
        uart_.write(cmd, std::strlen(cmd));

        uint32_t start = ticks_ms();
        while (!got_prompt_ && !got_err_ && (ticks_ms() - start < 2000u)) {
            pump_uart();
            if (!got_prompt_ && !got_err_) esp_wake_.wait(5);
        }
        if (!got_prompt_ || got_err_) return false;

        uart_.write(reinterpret_cast<const char*>(data + off), chunk);

        start = ticks_ms();
        while (!got_send_ok_ && !got_err_ && (ticks_ms() - start < 5000u)) {
            pump_uart();
            if (!got_send_ok_ && !got_err_) esp_wake_.wait(5);
        }
        if (!got_send_ok_ || got_err_) return false;

        off += chunk;
    }
    return true;
}

void EspAtNetDriver::exec_bringup(Cmd& c) noexcept
{
    up_ = false;
    ip_[0] = '\0';

    // 1. Probe AT across known baud rates.
    bool alive = false;
    for (uint32_t b : kKnownBauds) {
        uart_.set_baud(b);
        baud_ = b;
        kernel::rtos::sleep_ms(20);
        for (int tries = 0; tries < 3 && !alive; ++tries) {
            if (exec_at_sync("AT", 300)) alive = true;
        }
        if (alive) break;
    }
    if (!alive) {
        LOG_WARN("esp", "AT probe failed");
        c.ok = false;
        return;
    }

    exec_at_sync("ATE0", 500);

    // 2. Step baud to kTargetBaud (460800).
    if (baud_ != kTargetBaud) {
        char bcmd[48];
        std::snprintf(bcmd, sizeof bcmd, "AT+UART_CUR=%lu,8,1,0,0",
                      static_cast<unsigned long>(kTargetBaud));
        if (exec_at_sync(bcmd, 500)) {
            kernel::rtos::sleep_ms(30);
            uart_.set_baud(kTargetBaud);
            baud_ = kTargetBaud;
            exec_at_sync("AT", 500);
        }
    }
    LOG_INFO("esp", "AT link up (%lu baud)", static_cast<unsigned long>(baud_));

    // 3. Join Wi-Fi AP.
    if (!exec_at_sync("AT+CWMODE=1", 1000)) {
        c.ok = false;
        return;
    }

    char jcmd[160];
    std::snprintf(jcmd, sizeof jcmd, "AT+CWJAP=\"%s\",\"%s\"",
                  c.ssid ? c.ssid : "", c.pass ? c.pass : "");
    if (!exec_at_sync(jcmd, 25000)) {
        LOG_WARN("esp", "WiFi join failed");
        c.ok = false;
        return;
    }

    // 4. Read station IP.
    for (int i = 0; i < 10; ++i) {
        if (exec_at_sync("AT+CIFSR", 2000, nullptr, true) &&
            ip_scratch_[0] != '\0' && std::strcmp(ip_scratch_, "0.0.0.0") != 0) {
            std::snprintf(ip_, sizeof ip_, "%s", ip_scratch_);
            break;
        }
        kernel::rtos::sleep_ms(500);
    }
    if (ip_[0] == '\0') {
        LOG_WARN("esp", "no station IP");
        c.ok = false;
        return;
    }

    // 5. Clear any server/links surviving an MCU reset, then enable multi-socket mode.
    exec_at_sync("AT+CIPSERVER=0", 1000);
    exec_at_sync("AT+CIPCLOSE=5", 1000);
    if (!exec_at_sync("AT+CIPMUX=1", 1000)) {
        c.ok = false;
        return;
    }
    exec_at_sync("AT+CIPDINFO=0", 500);

    up_ = true;
    LOG_INFO("esp", "WiFi joined, IP=%s", ip_);
    if (on_up_) on_up_(ip_, up_ctx_);
    c.ok = true;
}

void EspAtNetDriver::process_cmd() noexcept
{
    Cmd* c = pending_cmd_;
    if (!c) return;
    pending_cmd_ = nullptr;

    switch (c->kind) {
    case CmdKind::Bringup:
        exec_bringup(*c);
        break;
    case CmdKind::AtCmd:
        c->ok = exec_at_sync(c->text, c->timeout_ms, c->ok_alt, false);
        break;
    case CmdKind::Send:
        c->ok = exec_send_sync(c->conn, c->tx_data, c->tx_len);
        break;
    case CmdKind::None:
        c->ok = false;
        break;
    }

    c->done = true;
    cmd_done_.signal();
}

bool EspAtNetDriver::run_cmd(Cmd& c) noexcept
{
    cmd_mutex_.lock();
    c.done = false;
    c.ok   = false;
    cmd_done_.clear();
    pending_cmd_ = &c;
    esp_wake_.signal();

    while (!c.done) {
        cmd_done_.wait(50);
    }
    const bool ok = c.ok;
    cmd_mutex_.unlock();
    return ok;
}

bool EspAtNetDriver::bringup(const char* ssid, const char* pass) noexcept
{
    Cmd c{};
    c.kind = CmdKind::Bringup;
    c.ssid = ssid;
    c.pass = pass;
    return run_cmd(c);
}

bool EspAtNetDriver::start_server(uint16_t port) noexcept
{
    Cmd c{};
    c.kind       = CmdKind::AtCmd;
    c.timeout_ms = 2000;
    std::snprintf(c.text, sizeof c.text, "AT+CIPSERVER=1,%u", static_cast<unsigned>(port));
    return run_cmd(c);
}

void EspAtNetDriver::stop_server() noexcept
{
    Cmd c{};
    c.kind       = CmdKind::AtCmd;
    c.timeout_ms = 2000;
    std::snprintf(c.text, sizeof c.text, "AT+CIPSERVER=0");
    run_cmd(c);
}

bool EspAtNetDriver::open_client(uint8_t id, KernelSockProto proto,
                                 const char* host, uint16_t port) noexcept
{
    suppress_conn_ = static_cast<int8_t>(id);

    // Clear any stale link left on this slot from before an MCU reset.
    {
        Cmd cl{};
        cl.kind       = CmdKind::AtCmd;
        cl.timeout_ms = 1000;
        std::snprintf(cl.text, sizeof cl.text, "AT+CIPCLOSE=%u", static_cast<unsigned>(id));
        run_cmd(cl);
    }

    Cmd c{};
    c.kind       = CmdKind::AtCmd;
    c.timeout_ms = 10000;
    c.ok_alt     = "ALREADY CONNECTED";
    if (proto == KERNEL_PROTO_UDP) {
        udp_mask_ = static_cast<uint8_t>(udp_mask_ | (1u << id));
        const uint16_t local_port = static_cast<uint16_t>(50000u + ((ticks_ms() + id * 131u) & 0x1FFFu));
        std::snprintf(c.text, sizeof c.text, "AT+CIPSTART=%u,\"UDP\",\"%s\",%u,%u,0",
                      static_cast<unsigned>(id), host, static_cast<unsigned>(port),
                      static_cast<unsigned>(local_port));
    } else {
        udp_mask_ = static_cast<uint8_t>(udp_mask_ & ~(1u << id));
        std::snprintf(c.text, sizeof c.text, "AT+CIPSTART=%u,\"TCP\",\"%s\",%u",
                      static_cast<unsigned>(id), host, static_cast<unsigned>(port));
    }
    const bool ok = run_cmd(c);
    if (!ok) udp_mask_ = static_cast<uint8_t>(udp_mask_ & ~(1u << id));
    suppress_conn_ = -1;
    return ok;
}

int32_t EspAtNetDriver::send(uint8_t id, const uint8_t* data, uint32_t len) noexcept
{
    Cmd c{};
    c.kind    = CmdKind::Send;
    c.conn    = id;
    c.tx_data = data;
    c.tx_len  = len;
    return run_cmd(c) ? static_cast<int32_t>(len) : -1;
}

void EspAtNetDriver::close(uint8_t id) noexcept
{
    udp_mask_ = static_cast<uint8_t>(udp_mask_ & ~(1u << id));
    Cmd c{};
    c.kind       = CmdKind::AtCmd;
    c.timeout_ms = 1000;
    std::snprintf(c.text, sizeof c.text, "AT+CIPCLOSE=%u", static_cast<unsigned>(id));
    run_cmd(c);
}
