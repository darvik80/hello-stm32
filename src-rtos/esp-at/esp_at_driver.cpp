#include "esp_at_driver.h"

#include <cstdio>
#include <cstring>

#include "esp_at.h"
#include "log.h"
#include "stm32f4xx.h"   // __get_PRIMASK / __set_PRIMASK

namespace {

constexpr uint32_t kTickMs          = 10;     ///< Idle wake-up when no USART event arrives.
constexpr uint32_t kSliceMs         = 20;     ///< Longest single wait a client makes on its event.
constexpr uint32_t kPromptTimeoutMs = 2000;   ///< AT+CIPSEND to '>' prompt.
constexpr uint32_t kSendOkTimeoutMs = 5000;   ///< Data sent to SEND OK.
constexpr uint32_t kProbeRetryMs    = 200;
constexpr uint32_t kIpRetryMs       = 1000;
constexpr uint32_t kAwaitLimitMs    = 90000;  ///< Safety net; the driver's own timers finish first.
constexpr uint8_t  kProbeTries      = 5;
constexpr uint8_t  kIpTries         = 10;

constexpr uint32_t kBaudDefault     = 115200;
constexpr uint32_t kBaudFast        = 460800;
constexpr uint32_t kBaudUltra       = 921600;
// Working link rate after bring-up. 921600 outruns the W25Q16 write path: uploads
// larger than ~10 KB overflowed the RX rings. The module is stepped down to this rate.
constexpr uint32_t kBaudLink        = kBaudFast;
constexpr uint32_t kKnownBauds[]    = { kBaudDefault, kBaudFast, kBaudUltra };
constexpr uint8_t  kKnownBaudCount  = static_cast<uint8_t>(sizeof kKnownBauds / sizeof kKnownBauds[0]);

// Bringup steps (kept in step_ while Kind::Bringup is active).
constexpr uint8_t kBProbe     = 0;
constexpr uint8_t kBEcho      = 1;
constexpr uint8_t kBMode      = 2;
constexpr uint8_t kBJoin      = 3;
constexpr uint8_t kBIp        = 4;
constexpr uint8_t kBBaudSet   = 5;
constexpr uint8_t kBBaudProbe = 6;
constexpr uint8_t kBMux       = 7;
constexpr uint8_t kBServer    = 8;

uint32_t now_ms() noexcept
{
    return static_cast<uint32_t>(OS::get_tick_count());
}

/// Interrupt lock around the parser and the queues shared with client processes.
class IrqLock {
public:
    IrqLock() noexcept : primask_(__get_PRIMASK()) { __disable_irq(); }
    ~IrqLock() noexcept { __set_PRIMASK(primask_); }
    IrqLock(const IrqLock&) = delete;
    IrqLock& operator=(const IrqLock&) = delete;

private:
    uint32_t primask_;
};

const char* kind_name(EspAtDriver::Kind k) noexcept
{
    switch (k) {
    case EspAtDriver::Kind::Bringup:  return "bringup";
    case EspAtDriver::Kind::MqttOpen: return "stream open";
    case EspAtDriver::Kind::Command:  return "command";
    case EspAtDriver::Kind::Send:     return "send";
    default:                          return "request";
    }
}

} // namespace

EspAtDriver::EspAtDriver(EspUart& uart, OS::TEventFlag& wake) noexcept
    : uart_(uart), wake_(wake)
{
}

void EspAtDriver::run()
{
    uart_.init();
    parser_.reset();
    parser_.set_stream_conn_id(kMqttConnId);
    parser_.set_http_sink(&EspAtDriver::on_http_head, this);

    for (;;) {
        wake_.wait(static_cast<timeout_t>(kTickMs));
        service(now_ms());
    }
}

//------------------------------------------------------------------------------
// Client API
//------------------------------------------------------------------------------

bool EspAtDriver::bringup(const char* ssid, const char* pass, int http_port,
                          char* ip, uint16_t ip_cap)
{
    Request& r = req_bringup_;
    r.kind      = Kind::Bringup;
    r.ssid      = ssid;
    r.pass      = pass;
    r.http_port = http_port;
    r.ip        = ip;
    r.ip_cap    = ip_cap;
    if (ip && ip_cap) ip[0] = '\0';
    if (!submit(r)) return false;
    return await(r);
}

bool EspAtDriver::mqtt_open(etl::string_view host, uint16_t port, bool tls, uint32_t timeout_ms)
{
    Request& r = req_open_;
    r.kind = Kind::MqttOpen;
    const size_t n = (host.size() < kHostCap - 1u) ? host.size() : (kHostCap - 1u);
    std::memcpy(r.host, host.data(), n);
    r.host[n]    = '\0';
    r.port       = port;
    r.tls        = tls;
    r.udp        = false;
    r.timeout_ms = timeout_ms;
    {
        IrqLock lock;
        parser_.set_datagram_mode(false);
    }
    if (!submit(r)) return false;
    return await(r);
}

bool EspAtDriver::udp_open(etl::string_view host, uint16_t port, uint32_t timeout_ms)
{
    Request& r = req_open_;
    r.kind = Kind::MqttOpen;
    const size_t n = (host.size() < kHostCap - 1u) ? host.size() : (kHostCap - 1u);
    std::memcpy(r.host, host.data(), n);
    r.host[n]    = '\0';
    r.port       = port;
    r.tls        = false;
    r.udp        = true;
    r.timeout_ms = timeout_ms;
    {
        IrqLock lock;
        parser_.set_datagram_mode(true);
    }
    if (!submit(r)) return false;
    return await(r);
}

bool EspAtDriver::mqtt_close()
{
    Request& r = req_close_;
    r.kind       = Kind::Command;
    r.conn       = kMqttConnId;
    r.timeout_ms = 1000;
    r.ok_extra   = nullptr;
    std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPCLOSE=%d", static_cast<int>(kMqttConnId));
    if (!submit(r)) return false;
    return await(r);
}

bool EspAtDriver::mqtt_write(const uint8_t* head, size_t head_len,
                             const uint8_t* tail, size_t tail_len)
{
    Request& r = req_mqtt_send_;
    r.kind     = Kind::Send;
    r.conn     = kMqttConnId;
    r.head     = head;
    r.head_len = head_len;
    r.tail     = tail;
    r.tail_len = tail_len;
    if (!submit(r)) return false;
    return await(r);
}

bool EspAtDriver::http_send(int conn_id, const uint8_t* head, size_t head_len,
                            const uint8_t* tail, size_t tail_len)
{
    Request& r = req_http_send_;
    r.kind     = Kind::Send;
    r.conn     = conn_id;
    r.head     = head;
    r.head_len = head_len;
    r.tail     = tail;
    r.tail_len = tail_len;
    if (!submit(r)) return false;
    return await(r);
}

bool EspAtDriver::http_close(int conn_id)
{
    {
        // A reply ends the request: whatever body was held for this connection is dropped.
        IrqLock lock;
        parser_.abort_body(conn_id);
    }
    Request& r = req_http_close_;
    r.kind       = Kind::Command;
    r.conn       = conn_id;
    r.timeout_ms = 1000;
    r.ok_extra   = nullptr;
    std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPCLOSE=%d", conn_id);
    if (!submit(r)) return false;
    return await(r);
}

size_t EspAtDriver::mqtt_read(uint8_t* dst, size_t cap)
{
    IrqLock lock;
    return parser_.read_payload(dst, cap);
}

size_t EspAtDriver::udp_read(uint8_t* dst, size_t cap)
{
    IrqLock lock;
    return parser_.read_datagram(dst, cap);
}

bool EspAtDriver::mqtt_wait(uint32_t timeout_ms)
{
    {
        IrqLock lock;
        if (parser_.payload_available() || mqtt_closed_) return true;
    }
    if (timeout_ms == 0) return false;   // a zero timeout would mean "forever" to the kernel
    mqtt_ev_.wait(static_cast<timeout_t>(timeout_ms < kSliceMs ? timeout_ms : kSliceMs));
    IrqLock lock;
    return parser_.payload_available() || mqtt_closed_;
}

bool EspAtDriver::http_pop(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info,
                           uint32_t timeout_ms)
{
    const uint32_t start = now_ms();
    for (;;) {
        // Only the index is shared: the producer never writes the tail slot, so the copy
        // runs with interrupts enabled and the tail advances once it is done.
        bool        ready = false;
        uint8_t     idx   = 0;
        {
            IrqLock lock;
            if (http_tail_ != http_head_) {
                ready = true;
                idx   = http_tail_;
            }
        }
        if (ready) {
            const HttpPending& slot = http_q_[idx];
            conn_id = slot.conn_id;
            std::snprintf(path, path_cap, "%s", slot.path);
            if (info) {
                std::snprintf(info->method, sizeof info->method, "%s", slot.method);
                std::snprintf(info->forwarded_host, sizeof info->forwarded_host, "%s",
                              slot.forwarded_host);
                std::snprintf(info->real_ip, sizeof info->real_ip, "%s", slot.real_ip);
                std::snprintf(info->upload_token, sizeof info->upload_token, "%s",
                              slot.upload_token);
                info->content_length = slot.content_length;
                info->body_accepted  = slot.body_accepted;
            }
            IrqLock lock;
            http_tail_ = static_cast<uint8_t>((http_tail_ + 1u) % kHttpSlots);
            return true;
        }
        const uint32_t elapsed = now_ms() - start;
        if (elapsed >= timeout_ms) return false;
        const uint32_t left = timeout_ms - elapsed;
        http_ev_.wait(static_cast<timeout_t>(left < kSliceMs ? left : kSliceMs));
    }
}

int EspAtDriver::http_read_body(int conn_id, uint8_t* dst, size_t cap, uint32_t timeout_ms)
{
    const uint32_t start = now_ms();
    for (;;) {
        size_t   n       = 0;
        uint32_t pending = 0;
        int      owner   = -1;
        {
            IrqLock lock;
            n       = parser_.read_body(dst, cap);
            pending = parser_.body_pending();
            owner   = parser_.body_conn_id();
        }
        if (owner != conn_id) return -1;
        if (n > 0) return static_cast<int>(n);
        if (pending == 0) return 0;               // whole body consumed
        const uint32_t elapsed = now_ms() - start;
        if (elapsed >= timeout_ms) return -1;
        const uint32_t left = timeout_ms - elapsed;
        body_ev_.wait(static_cast<timeout_t>(left < kSliceMs ? left : kSliceMs));
    }
}

//------------------------------------------------------------------------------
// Request plumbing
//------------------------------------------------------------------------------

bool EspAtDriver::submit(Request& r)
{
    {
        IrqLock lock;
        const uint8_t next = static_cast<uint8_t>((q_tail_ + 1u) % kQueueSlots);
        if (next == q_head_) return false;   // queue full: the caller fails fast
        r.finished = false;
        r.ok       = false;
        queue_[q_tail_] = &r;
        q_tail_ = next;
    }
    wake_.signal();
    return true;
}

bool EspAtDriver::await(Request& r)
{
    const uint32_t start = now_ms();
    while (!r.finished) {
        if (now_ms() - start >= kAwaitLimitMs) return false;
        r.done.wait(static_cast<timeout_t>(kSliceMs));
    }
    return r.ok;
}

//------------------------------------------------------------------------------
// Driver service (runs in the driver process only)
//------------------------------------------------------------------------------

void EspAtDriver::service(uint32_t now)
{
    drain(now);
    check_deadline(now);
    start_next(now);
    if (parser_.payload_available() || mqtt_closed_) mqtt_ev_.signal();
    if (http_head_ != http_tail_)                    http_ev_.signal();
    if (parser_.body_available() || parser_.body_pending() == 0) body_ev_.signal();
}

void EspAtDriver::drain(uint32_t now)
{
    uart_.poll_rx();
    char c = 0;
    for (;;) {
        {
            // Back-pressure: leave the bytes in the UART ring while the body ring is full.
            // The HTTP process frees room in read_body(); the next service() resumes here.
            IrqLock lock;
            if (parser_.body_full()) break;
        }
        if (!uart_.getc(c)) break;
        {
            IrqLock lock;
            parser_.feed(static_cast<uint8_t>(c));
        }
        // Handle lines and prompts byte by byte: the parser keeps one line at a time.
        if (parser_.has_line()) {
            const etl::string_view line = parser_.take_line();
            on_line(line, now);
        }
        if (parser_.prompt_seen()) {
            parser_.clear_prompt();
            on_prompt(now);
        }
        if (parser_.closed_seen()) {
            parser_.clear_closed();
            mqtt_closed_ = true;
        }
    }
}

void EspAtDriver::on_http_head(int conn_id, const HttpHead& head, void* ctx)
{
    EspAtDriver& d = *static_cast<EspAtDriver*>(ctx);
    // Runs inside the parser (interrupts locked). A body nobody will read must not stay held.
    if (!d.queue_http(conn_id, head) && head.body_accepted) d.parser_.abort_body(conn_id);
}

bool EspAtDriver::queue_http(int conn_id, const HttpHead& head)
{
    const uint8_t next = static_cast<uint8_t>((http_head_ + 1u) % kHttpSlots);
    if (next == http_tail_) return false;   // queue full: the client retries
    HttpPending& slot = http_q_[http_head_];
    if (!EspAt::http_request_target(head.first_line.data(),
                                    static_cast<uint16_t>(head.first_line.size()),
                                    slot.method, sizeof slot.method,
                                    slot.path, sizeof slot.path)) {
        return false;
    }
    // Header values are optional; an absent one becomes an empty string.
    std::snprintf(slot.forwarded_host, sizeof slot.forwarded_host, "%.*s",
                  static_cast<int>(head.forwarded_host.size()), head.forwarded_host.data());
    std::snprintf(slot.real_ip, sizeof slot.real_ip, "%.*s", static_cast<int>(head.real_ip.size()),
                  head.real_ip.data());
    std::snprintf(slot.upload_token, sizeof slot.upload_token, "%.*s",
                  static_cast<int>(head.upload_token.size()), head.upload_token.data());
    slot.conn_id        = conn_id;
    slot.content_length = head.content_length;
    slot.body_accepted  = head.body_accepted;
    http_head_          = next;
    return true;
}

void EspAtDriver::capture_ip(etl::string_view line) noexcept
{
    constexpr char kStaIp[]  = "+CIFSR:STAIP,\"";
    constexpr char kStaIp2[] = "+CIFSR:STA_IP,\"";
    size_t plen = 0;
    if (line.size() >= sizeof kStaIp - 1 && std::memcmp(line.data(), kStaIp, sizeof kStaIp - 1) == 0) {
        plen = sizeof kStaIp - 1;
    } else if (line.size() >= sizeof kStaIp2 - 1 &&
               std::memcmp(line.data(), kStaIp2, sizeof kStaIp2 - 1) == 0) {
        plen = sizeof kStaIp2 - 1;
    } else {
        return;
    }
    size_t n = 0;
    while (plen + n < line.size() && line[plen + n] != '"') ++n;
    if (n == 0 || n >= sizeof ip_) return;
    std::memcpy(ip_, line.data() + plen, n);
    ip_[n] = '\0';
    if (std::strcmp(ip_, "0.0.0.0") == 0) ip_[0] = '\0';
}

void EspAtDriver::on_line(etl::string_view line, uint32_t now)
{
    if (!active_) return;
    switch (phase_) {
    case Phase::Reply:
        if (active_->kind == Kind::Bringup && step_ == kBIp) capture_ip(line);
        if (line == "OK" || (ok_extra_ && line == etl::string_view(ok_extra_))) {
            step_done(true, now);
        } else if (line == "ERROR" || line == "FAIL") {
            step_done(false, now);
        }
        break;
    case Phase::Prompt:
        if (line == "ERROR" || line == "FAIL") finish(false);
        break;
    case Phase::SendOk:
        if (line == "SEND OK") {
            finish(true);
        } else if (line == "SEND FAIL" || line == "ERROR") {
            finish(false);
        }
        break;
    default:
        break;
    }
}

void EspAtDriver::on_prompt(uint32_t now)
{
    if (!active_ || phase_ != Phase::Prompt) return;
    const Request& r = *active_;
    if (r.head_len) uart_.write(reinterpret_cast<const char*>(r.head), static_cast<uint16_t>(r.head_len));
    if (r.tail_len) uart_.write(reinterpret_cast<const char*>(r.tail), static_cast<uint16_t>(r.tail_len));
    phase_    = Phase::SendOk;
    deadline_ = now + kSendOkTimeoutMs;
}

void EspAtDriver::check_deadline(uint32_t now)
{
    if (!active_ || phase_ == Phase::Idle) return;
    if (static_cast<int32_t>(now - deadline_) < 0) return;   // wrap-safe compare
    switch (phase_) {
    case Phase::Retry:  issue_step(now); break;
    case Phase::Reply:  step_done(false, now); break;
    case Phase::Prompt:
    case Phase::SendOk: finish(false); break;
    default:            break;
    }
}

void EspAtDriver::start_next(uint32_t now)
{
    if (active_ || q_head_ == q_tail_) return;

    Request* r = nullptr;
    {
        IrqLock lock;
        r = queue_[q_head_];
        q_head_ = static_cast<uint8_t>((q_head_ + 1u) % kQueueSlots);
    }
    active_   = r;
    step_     = 0;
    tries_    = 0;
    ok_extra_ = nullptr;

    switch (r->kind) {
    case Kind::Bringup:
        ready_    = false;
        ip_[0]    = '\0';
        baud_idx_ = 0;
        uart_.flush_rx();
        parser_.reset();
        step_ = kBProbe;
        issue_step(now);
        break;
    case Kind::MqttOpen:
        mqtt_closed_ = false;
        issue_step(now);
        break;
    case Kind::Command:
        issue_step(now);
        break;
    case Kind::Send:
        std::snprintf(r->cmd, sizeof r->cmd, "AT+CIPSEND=%d,%u",
                      r->conn, static_cast<unsigned>(r->head_len + r->tail_len));
        write_cmd(r->cmd);
        phase_    = Phase::Prompt;
        deadline_ = now + kPromptTimeoutMs;
        break;
    default:
        finish(false);
        break;
    }
}

void EspAtDriver::issue_step(uint32_t now)
{
    prepare_step();
    write_cmd(active_->cmd);
    phase_    = Phase::Reply;
    deadline_ = now + step_timeout_;
}

void EspAtDriver::retry_later(uint32_t delay_ms, uint32_t now)
{
    phase_    = Phase::Retry;
    deadline_ = now + delay_ms;
}

void EspAtDriver::step_done(bool ok, uint32_t now)
{
    const Request& r = *active_;
    switch (r.kind) {
    case Kind::Bringup:
        switch (step_) {
        case kBProbe:
            if (ok) {
                LOG_INFO("esp", "AT link up (%lu baud)", static_cast<unsigned long>(uart_.baud()));
                step_  = kBEcho;
                tries_ = 0;
                issue_step(now);
            } else if (++tries_ < kProbeTries) {
                retry_later(kProbeRetryMs, now);
            } else if (baud_idx_ < kKnownBaudCount) {
                // Module may still be at a fast baud after an MCU-only reset.
                uart_.set_baud(kKnownBauds[baud_idx_++]);
                uart_.flush_rx();
                parser_.reset();
                tries_ = 0;
                retry_later(50, now);
            } else {
                uart_.set_baud(kBaudDefault);
                uart_.flush_rx();
                finish(false);
            }
            break;
        case kBEcho:   // ATE0 result is not needed
            step_ = kBMode;
            issue_step(now);
            break;
        case kBMode:
            if (ok) { step_ = kBJoin; issue_step(now); }
            else    finish(false);
            break;
        case kBJoin:
            if (ok) { step_ = kBIp; tries_ = 0; issue_step(now); }
            else    finish(false);
            break;
        case kBIp:
            if (ok && ip_[0] != '\0') {
                LOG_INFO("esp", "WiFi joined, IP=%s", ip_);
                if (uart_.baud() == kBaudLink) {
                    step_ = kBMux;
                } else {
                    // From 115200 or from a left-over 921600: step down to the link rate.
                    prev_baud_   = uart_.baud();
                    target_baud_ = kBaudLink;
                    step_        = kBBaudSet;
                }
                issue_step(now);
            } else if (++tries_ < kIpTries) {
                ip_[0] = '\0';
                retry_later(kIpRetryMs, now);
            } else {
                finish(false);
            }
            break;
        case kBBaudSet:
            // Module may reply OK before or after switching; switch our side and probe.
            uart_.set_baud(target_baud_);
            uart_.flush_rx();
            parser_.reset();
            step_  = kBBaudProbe;
            tries_ = 0;
            retry_later(50, now);
            break;
        case kBBaudProbe:
            if (ok) {
                LOG_INFO("esp", "UART switched to %lu baud", static_cast<unsigned long>(uart_.baud()));
                step_ = kBMux;
                issue_step(now);
            } else if (++tries_ < kProbeTries) {
                retry_later(50, now);
            } else {
                LOG_WARN("esp", "UART %lu probe failed, reverting to %lu",
                         static_cast<unsigned long>(target_baud_),
                         static_cast<unsigned long>(prev_baud_));
                uart_.set_baud(prev_baud_);
                uart_.flush_rx();
                parser_.reset();
                step_ = kBMux;
                retry_later(50, now);
            }
            break;
        case kBMux:
            if (ok) { step_ = kBServer; issue_step(now); }
            else    finish(false);
            break;
        case kBServer:
            finish(ok);
            break;
        default:
            finish(false);
            break;
        }
        break;

    case Kind::MqttOpen: {
        // TLS: SSLCCONF, SNI, CIPSTART. UDP: CIPCLOSE (clears a stale link 4), CIPSTART.
        const uint8_t cipstart_step = r.tls ? 2 : (r.udp ? 1 : 0);
        if (step_ == cipstart_step) {
            // The CIPCLOSE above (UDP) makes the module print "4,CLOSED" for the old link;
            // that line can arrive after start_next() cleared the flag. The link is new
            // once CIPSTART is accepted, so the stale close is dropped here.
            if (ok) mqtt_closed_ = false;
            finish(ok);
        } else {
            ++step_;                          // SSLCCONF / SNI replies are not checked
            issue_step(now);
        }
        break;
    }

    default:
        finish(ok);
        break;
    }
}

void EspAtDriver::finish(bool ok)
{
    Request& r = *active_;
    if (!ok) {
        if (r.kind == Kind::Command && std::strncmp(r.cmd, "AT+CIPCLOSE", 11) == 0) {
            LOG_DEBUG("esp", "%s: already closed", r.cmd);
        } else {
            LOG_WARN("esp", "%s failed (step %u, cmd=%s)",
                     kind_name(r.kind), static_cast<unsigned>(step_), r.cmd);
        }
    }
    if (r.kind == Kind::Bringup) {
        if (ok) {
            if (r.ip && r.ip_cap) {
                const size_t n = (std::strlen(ip_) < r.ip_cap - 1u) ? std::strlen(ip_) : (r.ip_cap - 1u);
                std::memcpy(r.ip, ip_, n);
                r.ip[n] = '\0';
            }
            ready_ = true;
        } else {
            ip_[0] = '\0';
        }
    }
    r.ok       = ok;
    phase_     = Phase::Idle;
    active_    = nullptr;
    r.finished = true;
    r.done.signal();
}

void EspAtDriver::prepare_step()
{
    Request& r = *active_;
    ok_extra_    = nullptr;
    step_timeout_ = 1000;

    switch (r.kind) {
    case Kind::Bringup:
        switch (step_) {
        case kBProbe:
            std::snprintf(r.cmd, sizeof r.cmd, "AT");
            step_timeout_ = 500;
            break;
        case kBEcho:
            std::snprintf(r.cmd, sizeof r.cmd, "ATE0");
            step_timeout_ = 500;
            break;
        case kBMode:
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CWMODE=1");
            break;
        case kBJoin:
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CWJAP=\"%s\",\"%s\"", r.ssid, r.pass);
            step_timeout_ = 15000;
            break;
        case kBIp:
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CIFSR");
            step_timeout_ = 3000;
            break;
        case kBBaudSet:
            std::snprintf(r.cmd, sizeof r.cmd, "AT+UART_CUR=%lu,8,1,0,0",
                          static_cast<unsigned long>(target_baud_));
            step_timeout_ = 1000;
            break;
        case kBBaudProbe:
            std::snprintf(r.cmd, sizeof r.cmd, "AT");
            step_timeout_ = 500;
            break;
        case kBMux:
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPMUX=1");
            break;
        case kBServer:
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPSERVER=1,%d", r.http_port);
            step_timeout_ = 2000;
            break;
        default:
            r.cmd[0] = '\0';
            break;
        }
        break;

    case Kind::MqttOpen:
        if (r.tls && step_ == 0) {
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPSSLCCONF=0,%d", static_cast<int>(kMqttConnId));
        } else if (r.tls && step_ == 1) {
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPSSLCSNI=%d,\"%s\"",
                          static_cast<int>(kMqttConnId), r.host);
        } else if (r.udp && step_ == 0) {
            // Link 4 can still hold a session from before an MCU reset (the ESP32 keeps
            // running and would answer CIPSTART with ERROR). Reply is not checked.
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPCLOSE=%d", static_cast<int>(kMqttConnId));
        } else if (r.udp) {
            // ESP-AT requires <local port> (1..65535) and <UDP mode> (0 = fixed remote peer).
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPSTART=%d,\"UDP\",\"%s\",%u,56830,0",
                          static_cast<int>(kMqttConnId), r.host, static_cast<unsigned>(r.port));
            step_timeout_ = r.timeout_ms;
            ok_extra_     = "ALREADY CONNECTED";
        } else {
            std::snprintf(r.cmd, sizeof r.cmd, "AT+CIPSTART=%d,\"%s\",\"%s\",%u",
                          static_cast<int>(kMqttConnId), r.tls ? "SSL" : "TCP",
                          r.host, static_cast<unsigned>(r.port));
            step_timeout_ = r.timeout_ms;
            ok_extra_     = "ALREADY CONNECTED";
        }
        break;

    case Kind::Command:
        step_timeout_ = r.timeout_ms;
        ok_extra_     = r.ok_extra;
        break;

    default:
        break;
    }
}

void EspAtDriver::write_cmd(const char* text)
{
    uart_.write(text, static_cast<uint16_t>(std::strlen(text)));
    uart_.write("\r\n", 2);
}
