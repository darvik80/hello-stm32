//******************************************************************************
//*
//*     scmRTOS demo for STM32F4xx (STM32F407VG), ARM GCC.
//*
//*     Four processes cooperate through OS primitives, on top of the same
//*     startup / clock / UART code as the bare-metal hello_stm32f4 target:
//*
//*       pr0  TProcLed     - waits a 1 Hz event produced by the SysTick ISR
//*                            hook and blinks its timer LED (parked on PD14,
//*                            which has no LED on this two-LED board).
//*       pr1  TProcTick    - OS::sleep(500 ms), then signals the console
//*                            process through an event flag.
//*       pr2  TProcConsole - waits that event and blinks PD12.
//*       pr3  TProcEsp     - drives the ESP32-C3 AT link over USART3, brings up
//*                            WiFi, then runs a small HTTP server (AT+CIPSERVER)
//*                            that serves a status page and toggles the D2 LED
//*                            (PA1, sink). D1 (PD12) blinks as the heartbeat.
//*
//*     Demonstrated OS facilities: process priorities, OS::sleep(), event
//*     flags (process->process and ISR->process), a mutex serializing printf()
//*     from multiple processes, the system-timer hook, and an idle WFI hook.
//*
//*     NOTE: this target must never call board.cpp's delay_ms() - the RTOS owns
//*     SysTick. All waiting is done with OS::sleep() / event flags.
//*
//******************************************************************************

#include <cstdio>
#include <cstring>

#include "stm32f4xx.h"   // GPIOD, __WFI
#include "board.h"       // board_init(), uart retarget via _write()
#include <scmRTOS.h>

#include "esp_at.h"      // hardware-free AT line parser / framer
#include "esp_uart.h"    // USART3 (PC10/PC11) interrupt-driven transport to the ESP32-C3
#include "cat_image.h"   // plasticine-cat mascot JPEG served at GET /cat
#include "favicon_image.h"  // cogitor brand-mark ICO served at GET /favicon.ico

//------------------------------------------------------------------------------
// LED pins. board_init() configures PD12..PD15 as push-pull outputs plus PA1.
// On this board the web-controlled LED D2 is on PA1, wired in sink mode: it
// lights when the pin is pulled LOW, so it is driven inverted and separately
// from the GPIOD indicators. The D1 heartbeat stays on PD12; PD14/PD15 hold the
// decorative timer/link indicators.
// This ST device header splits the atomic set/reset register into BSRRL (set)
// and BSRRH (reset); each is a single write, so processes sharing a port never
// corrupt each other's bit.
namespace {
    constexpr uint32_t kLedHeartbeat = 1u << 12;  // PD12 (D1) - console process, ~2 Hz blink
    constexpr uint32_t kLedTimer     = 1u << 14;  // PD14 (no LED here) - timer blinker, parked
    constexpr uint32_t kLedEsp       = 1u << 15;  // PD15 (no LED here) - link state, console only

    /**
     * @brief Set or clear a single GPIOD LED pin.
     *
     * Uses the split set/reset register, so a write touches only @p pin and two
     * processes sharing GPIOD cannot corrupt each other's bits.
     *
     * @param[in] pin  Bit mask of the pin to drive.
     * @param[in] on   true sets the pin, false clears it.
     */
    inline void led_set(uint32_t pin, bool on)
    {
        if (on) GPIOD->BSRRL = static_cast<uint16_t>(pin);
        else    GPIOD->BSRRH = static_cast<uint16_t>(pin);
    }

    /**
     * @brief Drive the web LED D2 on PA1, which is wired in sink mode.
     *
     * The LED lights when the pin is pulled low, so an "on" request resets the
     * pin and an "off" request sets it. A single BSRRL/BSRRH write keeps it
     * atomic against the console process that shares no PA1 bit.
     *
     * @param[in] on   true lights the LED, false extinguishes it.
     */
    inline void web_led(bool on)
    {
        if (on) GPIOA->BSRRH = 1u << 1;   // sink: pull PA1 low to light
        else    GPIOA->BSRRL = 1u << 1;   // release high to turn off
    }
}

//------------------------------------------------------------------------------
// Process types. Template stack size is in BYTES. The two printing processes
// get 1 KiB each (newlib printf needs a few hundred bytes); the ticker is tiny.
// TProcEsp assembles +IPD packets and formats the status page (into a static
// buffer), so 4 KiB of stack is ample.
typedef OS::process<OS::pr0, 1024> TProcLed;
typedef OS::process<OS::pr1, 256>  TProcTick;
typedef OS::process<OS::pr2, 1024> TProcConsole;
typedef OS::process<OS::pr3, 4096> TProcEsp;

// Process objects (names are used because scmRTOS_DEBUG_ENABLE == 1).
TProcLed     ProcLed("led-1hz");
TProcTick    ProcTick("tick-500ms");
TProcConsole ProcConsole("console");
TProcEsp     ProcEsp("esp-at");

//------------------------------------------------------------------------------
// Synchronization objects.
OS::TEventFlag timer_event;  // signaled from the SysTick ISR hook at 1 Hz
OS::TEventFlag tick_event;   // signaled by ProcTick every 500 ms
OS::TMutex     uart_mutex;   // serializes printf() between the printing processes
OS::TEventFlag esp_rx_event; // signaled by the USART3 RX ISR when a byte is buffered

namespace {

// Access point to join. The real SSID/password are injected at build time from
// out-of-band config (see CMakeLists.txt: CMakeUserPresets.json / .env / -D),
// so they never reach the repository. Left undefined they fall back to the
// placeholders below and the gateway will not associate. 2.4 GHz only.
#ifndef WIFI_SSID_STRING
#define WIFI_SSID_STRING "YOUR_WIFI_SSID"
#endif
#ifndef WIFI_PASS_STRING
#define WIFI_PASS_STRING "YOUR_WIFI_PASSWORD"
#endif
constexpr const char* kWifiSsid = WIFI_SSID_STRING;
constexpr const char* kWifiPass = WIFI_PASS_STRING;

// TCP port the ESP-AT server listens on.
constexpr int kServerPort = 80;

// Maximum body bytes handed to one AT+CIPSEND window. The ESP-AT module caps a
// single send well below the buffer sizes we serve, so responses are split.
constexpr uint16_t kSendChunk = 1024;

/**
 * @brief Fetch one received byte from the interrupt-fed ESP UART buffer.
 *
 * Reads the byte the USART3 RX ISR stored in esp_uart's ring, blocking at most
 * one scheduler tick. A caller bounds the total wait with its own deadline loop,
 * so an inbound burst is captured by the ISR even while this process sleeps.
 *
 * @param[out] c  Receives the byte when one is available.
 * @return true when a byte was read, false when none arrived within the tick.
 */
bool poll_byte(char& c)
{
    if (esp_uart::getc(c))
        return true;
    esp_rx_event.wait(1);          // sleep until the RX ISR signals a byte, ~1 ms
    return esp_uart::getc(c);
}

/**
 * @brief Send an AT command and wait for its final result line.
 *
 * Blocks until the reply's terminal OK or ERROR, or until @p timeout_ms passes.
 * Intermediate and unsolicited lines (WIFI ..., +CWJAP:, echoes) are consumed
 * and ignored here; higher-level flows classify them separately.
 *
 * @param[in] cmd         Command text, without the trailing CRLF.
 * @param[in] timeout_ms  Maximum time to wait for the result line.
 * @return true on OK; false on ERROR or timeout.
 */
bool at_transaction(const char* cmd, uint32_t timeout_ms)
{
    char framed[96];
    const uint16_t n = esp_at::frame(cmd, framed, sizeof framed);
    if (n == 0)
        return false;
    esp_uart::write(framed, n);

    esp_at::Assembler asm_;
    asm_.reset();
    const tick_count_t deadline = OS::get_tick_count() + timeout_ms;

    esp_at::Line line;
    while (OS::get_tick_count() < deadline)
    {
        char c;
        if (!poll_byte(c))
            continue;
        if (!asm_.feed(c, line))
            continue;
        switch (esp_at::classify(line))
        {
            case esp_at::Kind::Ok:    return true;
            case esp_at::Kind::Error: return false;
            default:                  break;   // keep waiting for the result
        }
    }
    return false;                  // timed out
}

/**
 * @brief Send an AT command and capture a data-bearing reply line.
 *
 * Copies the first reply line starting with @p prefix into @p out, with the
 * prefix removed and surrounding quotes trimmed. Stops at the terminal OK/ERROR
 * or on timeout, so it also works for commands whose payload (+CIFSR:STAIP,
 * +HTTPACTION:, an HTTP body) arrives before the OK rather than being it.
 *
 * @param[in]  cmd         Command text, without the trailing CRLF.
 * @param[in]  timeout_ms  Maximum time to wait.
 * @param[in]  prefix      Line prefix to match; "" captures the first reply line.
 * @param[out] out         Destination buffer; always NUL-terminated.
 * @param[in]  out_cap     Capacity of @p out.
 * @return true when a matching line was captured.
 */
bool at_query(const char* cmd, uint32_t timeout_ms, const char* prefix,
              char* out, uint16_t out_cap)
{
    out[0] = '\0';
    char framed[96];
    const uint16_t n = esp_at::frame(cmd, framed, sizeof framed);
    if (n == 0)
        return false;
    esp_uart::write(framed, n);

    const uint16_t plen = static_cast<uint16_t>(std::strlen(prefix));
    esp_at::Assembler asm_;
    asm_.reset();
    esp_at::Line line;
    const tick_count_t deadline = OS::get_tick_count() + timeout_ms;
    bool matched = false;

    while (OS::get_tick_count() < deadline)
    {
        char c;
        if (!poll_byte(c))
            continue;
        if (!asm_.feed(c, line))
            continue;
        const esp_at::Kind k = esp_at::classify(line);
        if (k == esp_at::Kind::Ok || k == esp_at::Kind::Error)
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

/**
 * @brief Send raw bytes over an open server connection through AT+CIPSEND.
 *
 * Opens a send window of @p total bytes for connection @p id, waits for the '>'
 * data prompt, streams @p a then @p b, and waits for the terminal SEND OK. The
 * payload is written in two parts so a large HTML body need not be concatenated
 * with its headers in a single buffer.
 *
 * @param[in] id     Connection id from the +IPD header.
 * @param[in] total  Total bytes the module should transmit.
 * @param[in] a      First payload segment.
 * @param[in] alen   Length of @p a.
 * @param[in] b      Second payload segment (may be empty).
 * @param[in] blen   Length of @p b.
 * @return true when the module reported SEND OK.
 */
bool cip_send(int id, uint16_t total, const char* a, uint16_t alen,
              const char* b, uint16_t blen)
{
    char cmd[48];
    std::snprintf(cmd, sizeof cmd, "AT+CIPSEND=%d,%u", id, static_cast<unsigned>(total));
    char framed[64];
    const uint16_t n = esp_at::frame(cmd, framed, sizeof framed);
    if (n == 0)
        return false;
    esp_uart::write(framed, n);

    // The data prompt is "> " and is not CRLF-terminated, so scan raw bytes.
    tick_count_t deadline = OS::get_tick_count() + 3000;
    bool prompt = false;
    while (OS::get_tick_count() < deadline)
    {
        char c;
        if (poll_byte(c) && c == '>') { prompt = true; break; }
    }
    if (!prompt)
        return false;

    esp_uart::write(a, alen);
    if (blen)
        esp_uart::write(b, blen);

    deadline = OS::get_tick_count() + 8000;
    esp_at::Assembler asm_;
    esp_at::Line line;
    while (OS::get_tick_count() < deadline)
    {
        char c;
        if (!poll_byte(c))
            continue;
        if (!asm_.feed(c, line))
            continue;
        if (esp_at::starts_with(line, "SEND OK"))
            return true;
        if (esp_at::classify(line) == esp_at::Kind::Error)
            return false;
    }
    return false;
}

/**
 * @brief Reply to an HTTP request on connection @p id, streaming the body in chunks.
 *
 * Wraps @p body in an HTTP/1.1 response carrying @p status and @p ctype. The
 * headers go in one AT+CIPSEND window and the payload in successive windows of
 * at most kSendChunk bytes, because the module caps the bytes accepted per
 * CIPSEND. The declared Content-Length is the full body size, so the browser
 * reassembles the stream regardless of how it was split. This serves both the
 * generated HTML page and the FLASH-resident mascot JPEG through one path.
 *
 * @param[in] id     Connection id.
 * @param[in] status HTTP status line, e.g. "200 OK".
 * @param[in] ctype  Content-Type value, e.g. "image/jpeg".
 * @param[in] body   Response body bytes.
 * @param[in] blen   Body length.
 * @return true when every chunk reported SEND OK.
 */
bool serve_http(int id, const char* status, const char* ctype,
                const char* body, uint32_t blen)
{
    char head[192];
    const int hlen = std::snprintf(head, sizeof head,
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
        "Connection: close\r\nCache-Control: no-store\r\n\r\n",
        status, ctype, static_cast<unsigned>(blen));
    if (hlen <= 0 || hlen >= (int)sizeof head)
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

/**
 * @brief The gateway status page as a static FLASH template in the cogitor style.
 *
 * Near-black field, serif display heading with an amber italic accent, mint
 * links, a radial-glow "stage" framing the mascot, and mono uppercase status
 * rows. Served verbatim (no per-request formatting): the SSID, IP and D2 state
 * are filled client-side from GET /api/status and the buttons call /api/led,
 * so nothing reloads. Fonts come from Google Fonts but fall back to the local
 * serif / system / mono stacks offline. Kept as a plain string, not a printf
 * format, so the CSS '%' literals need no doubling.
 */
static const char kIndexPage[] =
    "<!doctype html><html lang=en><head><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>cogitor · STM32 gateway</title>"
    "<link rel=icon type=image/svg+xml href=\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='-12 -12 124 124'%3E%3Crect x='-12' y='-12' width='124' height='124' rx='24' fill='%230B0E11'/%3E%3Cpath d='M93.3 33V25L50 0 6.7 25v50L50 100l43.3-25v-8H75.1L50 81.5 22.7 65.75v-31.5L50 18.5 75.1 33z' fill='%23EDEFF2'/%3E%3Cpath d='M50 30l17.3 10v20L50 70 32.7 60V40z' fill='%236E8BFF'/%3E%3C/svg%3E\">"
    "<link rel=icon type=image/x-icon href=/favicon.ico>"
    "<link href=\"https://fonts.googleapis.com/css2?family=Source+Serif+4:ital,wght@0,600;1,600&family=Manrope&family=JetBrains+Mono:wght@400;500&display=swap\" rel=stylesheet>"
    "<style>"
    ":root{--bg:#0B0E11;--fg:#E9EDEF;--sf:#12171C;--logic:#E8A33D;--assoc:#7EE0C0;--r:4px;"
    "--ink2:color-mix(in srgb,var(--fg) 74%,transparent);--ink3:color-mix(in srgb,var(--fg) 56%,transparent);--ink4:color-mix(in srgb,var(--fg) 40%,transparent);"
    "--line:color-mix(in srgb,var(--fg) 11%,transparent);--line2:color-mix(in srgb,var(--fg) 20%,transparent);--lw:color-mix(in srgb,var(--logic) 13%,transparent);--aw:color-mix(in srgb,var(--assoc) 11%,transparent);"
    "--fd:\"Source Serif 4\",Georgia,serif;--fb:\"Manrope\",system-ui,sans-serif;--fm:\"JetBrains Mono\",ui-monospace,monospace}"
    "*{box-sizing:border-box}"
    "body{margin:0;background:var(--bg);color:var(--fg);font:400 clamp(15.5px,1.12vw,17px)/1.6 var(--fb);-webkit-font-smoothing:antialiased}"
    "body::before{content:\"\";position:fixed;inset:0;z-index:0;pointer-events:none;background-image:linear-gradient(to right,var(--line) 1px,transparent 1px),linear-gradient(to bottom,var(--line) 1px,transparent 1px);background-size:72px 72px;opacity:.3;-webkit-mask-image:radial-gradient(110% 80% at 50% 0,#000,transparent 72%);mask-image:radial-gradient(110% 80% at 50% 0,#000,transparent 72%)}"
    "main{position:relative;z-index:1;max-width:720px;margin:0 auto;padding:clamp(28px,6vw,64px) 22px}"
    ".eyebrow{display:flex;align-items:center;gap:10px;color:var(--ink3);font:500 11px/1 var(--fm);letter-spacing:.14em;text-transform:uppercase;margin-bottom:18px;flex-wrap:wrap}"
    ".tick{width:6px;height:6px;border-radius:50%;background:var(--assoc);box-shadow:0 0 0 4px var(--aw)}"
    ".sep{width:18px;height:1px;background:var(--line2)}"
    "h1{font-family:var(--fd);font-size:clamp(34px,6vw,56px);line-height:1.05;letter-spacing:-.025em;margin:0;font-weight:600}"
    "h1 em{font-style:italic;color:color-mix(in oklab,var(--logic),var(--fg) 36%)}"
    ".sub{font:400 12.5px/1.5 var(--fm);letter-spacing:.11em;text-transform:uppercase;color:color-mix(in oklab,var(--assoc),var(--fg) 32%);margin-top:16px}"
    ".stage{position:relative;margin:28px 0;border:1px solid var(--line);border-radius:calc(var(--r)*2);background:radial-gradient(105% 70% at 50% 4%,var(--lw),transparent 58%),radial-gradient(80% 60% at 50% 108%,var(--aw),transparent 62%),linear-gradient(to bottom,color-mix(in oklab,var(--sf),var(--fg) 3%),color-mix(in oklab,var(--sf),var(--bg) 45%));box-shadow:0 18px 40px -18px rgba(0,0,0,.8);overflow:hidden;padding:clamp(16px,4vw,34px);display:grid;place-items:center}"
    ".stage::after{content:\"\";position:absolute;inset:0;pointer-events:none;background-image:linear-gradient(to right,var(--line) 1px,transparent 1px),linear-gradient(to bottom,var(--line) 1px,transparent 1px);background-size:36px 36px;opacity:.5;-webkit-mask-image:radial-gradient(75% 65% at 50% 46%,transparent 34%,#000 82%);mask-image:radial-gradient(75% 65% at 50% 46%,transparent 34%,#000 82%)}"
    ".stage img{position:relative;z-index:1;width:min(82%,320px);height:auto;border-radius:calc(var(--r)*2);border:1px solid var(--line2);box-shadow:0 18px 40px -18px rgba(0,0,0,.9)}"
    ".card{background:linear-gradient(to bottom,color-mix(in oklab,var(--sf),var(--fg) 7%),color-mix(in oklab,var(--sf),var(--fg) 3%));border:1px solid var(--line);border-radius:calc(var(--r)*2);padding:16px 18px;margin:14px 0}"
    ".row{display:flex;justify-content:space-between;align-items:center;gap:1rem;padding:6px 0}"
    ".k{font:400 10px/1 var(--fm);letter-spacing:.14em;text-transform:uppercase;color:var(--ink4)}"
    ".v{color:var(--ink2)}code{font-family:var(--fm);color:var(--assoc)}"
    ".dot{display:inline-block;width:.6rem;height:.6rem;border-radius:50%;margin-right:.45rem;vertical-align:middle}"
    ".on{background:var(--assoc);box-shadow:0 0 0 4px var(--aw)}.off{background:var(--ink4)}"
    ".acts{display:flex;flex-wrap:wrap;gap:12px;margin-top:6px}"
    "a{display:inline-flex;align-items:center;font:500 12px/1 var(--fm);letter-spacing:.09em;text-transform:uppercase;padding:14px 18px;border-radius:var(--r);text-decoration:none;transition:transform .16s,background .2s,border-color .2s}"
    ".pri{background:var(--logic);color:color-mix(in oklab,var(--logic),black 80%);box-shadow:0 2px 4px -2px rgba(0,0,0,.6)}"
    ".pri:hover{background:color-mix(in oklab,var(--logic),white 10%);transform:translateY(-1px)}"
    ".gh{border:1px solid var(--line2);color:var(--fg);background:color-mix(in srgb,var(--fg) 4%,transparent)}"
    ".gh:hover{border-color:var(--ink3);background:color-mix(in srgb,var(--fg) 8%,transparent)}"
    ".foot{margin-top:26px;color:var(--ink4);font-size:13px;line-height:1.55}"
    "</style></head><body><main>"
    "<div class=eyebrow><span class=tick></span>cogitor<span class=sep></span>stm32f4 · esp32-c3</div>"
    "<h1>Clay cat, <em>silicon</em> gateway</h1>"
    "<div class=sub>scmRTOS · AT+CIPSERVER</div>"
    "<div class=stage><img src=/cat alt=\"plasticine cat holding an STM32 board\"></div>"
    "<div class=card>"
    "<div class=row><span class=k>WiFi</span><span class=v id=wifi>&hellip;</span></div>"
    "<div class=row><span class=k>Station IP</span><span class=v><code id=ip>&hellip;</code></span></div>"
    "<div class=row><span class=k>LED D2 · PA1</span><span class=v><span id=led class=\"dot off\"></span><span id=ledtext>OFF</span></span></div>"
    "</div>"
    "<div class=card><div class=acts>"
    "<a class=pri href=/led/toggle data-act=toggle>Toggle LED</a>"
    "<a class=gh href=/led/on data-act=on>On</a><a class=gh href=/led/off data-act=off>Off</a>"
    "<a class=gh href=/ id=refresh>Refresh</a>"
    "</div></div>"
    "<p class=foot>The best code is the code that was never written. Live status over /api, no page reloads.</p>"
    "<script>"
    "function $(i){return document.getElementById(i)}"
    "function paint(d){$(\"wifi\").textContent=d.ssid;$(\"ip\").textContent=d.ip;var l=$(\"led\");l.className=\"dot \"+(d.led?\"on\":\"off\");$(\"ledtext\").textContent=d.led?\"ON\":\"OFF\"}"
    "async function api(u){try{var r=await fetch(u);if(r.ok)paint(await r.json())}catch(e){$(\"wifi\").textContent=\"offline\"}}"
    "document.querySelectorAll(\"[data-act]\").forEach(function(b){b.addEventListener(\"click\",function(e){e.preventDefault();api(\"/api/led/\"+b.dataset.act)})});"
    "$(\"refresh\").addEventListener(\"click\",function(e){e.preventDefault();api(\"/api/status\")});"
    "api(\"/api/status\");"
    "</script>"
    "</main></body></html>";

/**
 * @brief Render the gateway state as a compact JSON object for the /api routes.
 *
 * @param[out] buf     Destination buffer.
 * @param[in]  cap     Capacity of @p buf.
 * @param[in]  ip      Station IP text.
 * @param[in]  led_on  Current D2 state.
 * @return Body length in bytes, or 0 when it does not fit.
 */
uint16_t build_status(char* buf, uint16_t cap, const char* ip, bool led_on)
{
    const int n = std::snprintf(buf, cap,
        "{\"ssid\":\"%s\",\"ip\":\"%s\",\"led\":%d}", kWifiSsid, ip, led_on ? 1 : 0);
    if (n < 0 || n >= (int)cap)
        return 0;
    return static_cast<uint16_t>(n);
}

/**
 * @brief Accept ESP-AT server connections and serve HTTP until power-on ends.
 *
 * Assembles the interrupt-buffered bytes into AT lines and routes +IPD packets.
 * "/" returns the static page; the /api routes return JSON so the browser
 * updates in place without a reload, while the /led routes still re-serve the
 * page as a no-JavaScript fallback. The D2 state is tracked here and drives both
 * the LED pin and the JSON status. Runs indefinitely, the intent for a resident
 * server; no request handling returns from this loop.
 *
 * @param[in] ip  Station IP reported by the /api and /ip routes.
 */
void serve_loop(const char* ip)
{
    esp_at::Assembler asm_;
    esp_at::Line line;
    bool   led_on = false;
    char   json[96];

    auto page = [&](int id) -> bool {
        return serve_http(id, "200 OK", "text/html; charset=utf-8",
                          kIndexPage, static_cast<uint32_t>(sizeof kIndexPage) - 1);
    };
    auto status = [&](int id) -> bool {
        const uint16_t blen = build_status(json, sizeof json, ip, led_on);
        return blen != 0
            && serve_http(id, "200 OK", "application/json", json, blen);
    };

    for (;;)
    {
        char c;
        if (!poll_byte(c))
            continue;
        if (!asm_.feed(c, line) || esp_at::classify(line) != esp_at::Kind::Ipd)
            continue;

        esp_at::Ipd pkt{};
        if (!esp_at::parse_ipd(line, pkt))
            continue;

        char path[64];
        if (!esp_at::http_get_path(pkt.payload, pkt.payload_len, path, sizeof path))
            continue;   // not a GET request line we serve

        const int id = pkt.conn_id;
        bool served;
        if (std::strcmp(path, "/") == 0)
            served = page(id);
        else if (std::strcmp(path, "/api/status") == 0)
            served = status(id);
        else if (std::strcmp(path, "/api/led/toggle") == 0)
            { led_on = !led_on; web_led(led_on); served = status(id); }
        else if (std::strcmp(path, "/api/led/on") == 0)
            { led_on = true;  web_led(led_on); served = status(id); }
        else if (std::strcmp(path, "/api/led/off") == 0)
            { led_on = false; web_led(led_on); served = status(id); }
        else if (std::strcmp(path, "/led/toggle") == 0)
            { led_on = !led_on; web_led(led_on); served = page(id); }
        else if (std::strcmp(path, "/led/on") == 0)
            { led_on = true;  web_led(led_on); served = page(id); }
        else if (std::strcmp(path, "/led/off") == 0)
            { led_on = false; web_led(led_on); served = page(id); }
        else if (std::strcmp(path, "/ip") == 0)
            served = serve_http(id, "200 OK", "text/plain; charset=utf-8",
                                ip, static_cast<uint16_t>(std::strlen(ip)));
        else if (std::strcmp(path, "/cat") == 0 || std::strcmp(path, "/cat.jpg") == 0)
            served = serve_http(id, "200 OK", "image/jpeg",
                                reinterpret_cast<const char*>(cat_image::data),
                                cat_image::size);
        else if (std::strcmp(path, "/favicon.ico") == 0 || std::strcmp(path, "/favicon.png") == 0)
            served = serve_http(id, "200 OK", "image/x-icon",
                                reinterpret_cast<const char*>(favicon_image::data),
                                favicon_image::size);
        else
            served = serve_http(id, "404 Not Found",
                                "text/plain; charset=utf-8", "not found", 9);

        OS::TMutexLocker lock(uart_mutex);
        std::printf("[esp ] GET %s -> %s\r\n", path, served ? "served" : "send failed");
    }
}

} // namespace

int main()
{
    board_init();
    setvbuf(stdout, nullptr, _IONBF, 0);

    // Single-threaded banner before the scheduler starts.
    std::printf("\r\nscmRTOS demo on STM32F407VG @ 168 MHz\r\n");
    std::printf("pr0=timer LED, pr1=ticker, pr2=heartbeat LED, pr3=esp-at\r\n");

    OS::run();   // never returns
}

//------------------------------------------------------------------------------
namespace OS {

    /**
     * @brief pr0: blink the timer LED once per 1 Hz system-timer event.
     */
    template <>
    OS_PROCESS void TProcLed::exec()
    {
        bool on = false;
        for (;;)
        {
            timer_event.wait();
            on = !on;
            led_set(kLedTimer, on);
        }
    }

    /**
     * @brief pr1: every 500 ms, signal the console process through an event flag.
     */
    template <>
    OS_PROCESS void TProcTick::exec()
    {
        for (;;)
        {
            sleep(500);            // 500 ms
            tick_event.signal();   // process -> process notification
        }
    }

    /**
     * @brief pr2: blink the heartbeat LED once per tick event.
     */
    template <>
    OS_PROCESS void TProcConsole::exec()
    {
        bool on = false;
        for (;;)
        {
            tick_event.wait();
            on = !on;
            led_set(kLedHeartbeat, on);
        }
    }

    /**
     * @brief pr3: the ESP32-C3 AT gateway process running a mini HTTP server.
     *
     * Establishes the serial link, brings the module into station mode, joins the
     * access point and resolves its IP, then opens a multi-connection TCP server
     * (AT+CIPMUX + AT+CIPSERVER) and hands control to the request loop, which
     * drives the D2 web LED; the AT link state is reported on the console and the
     * whole sequence retries until the link is up.
     */
    template <>
    OS_PROCESS void TProcEsp::exec()
    {
        esp_uart::init();

        OS::sleep(500);                 // give the module time after its reset

        for (;;)
        {
            // A marginal link may need a few attempts before a clean OK lands.
            bool link = false;
            int attempts = 0;
            for (; attempts < 5; ++attempts)
            {
                if (at_transaction("AT", 500)) { link = true; break; }
                OS::sleep(50);
            }
            led_set(kLedEsp, link);

            {
                TMutexLocker lock(uart_mutex);
                if (link)
                    std::printf("[esp ] AT -> OK (link up, %d tries)\r\n", attempts + 1);
                else
                    std::printf("[esp ] AT -> NO OK (link down)\r\n");
            }
            if (!link)
            {
                OS::sleep(3000);
                continue;
            }

            // Station mode + join once; CWJAP takes seconds (scan + auth).
            at_transaction("ATE0", 1000);          // stop command echo
            at_transaction("AT+CWMODE=1", 1000);   // station mode
            char cwjap[128];
            std::snprintf(cwjap, sizeof cwjap, "AT+CWJAP=\"%s\",\"%s\"",
                          kWifiSsid, kWifiPass);
            const bool joined = at_transaction(cwjap, 20000);
            if (!joined)
            {
                OS::TMutexLocker lock(uart_mutex);
                std::printf("[esp ] WIFI join failed\r\n");
                OS::sleep(3000);
                continue;
            }

            // The station IP only appears after DHCP completes, which can lag the
            // CWJAP OK, so keep asking until it is filled in. The field is
            // "+CIFSR:STAIP," on older AT builds and "+CIFSR:STA_IP," on newer.
            char ip[40] = {};
            for (int tries = 0; tries < 10 && !ip[0]; ++tries)
            {
                if (!at_query("AT+CIFSR", 3000, "+CIFSR:STAIP,", ip, sizeof ip))
                    at_query("AT+CIFSR", 3000, "+CIFSR:STA_IP,", ip, sizeof ip);
                if (!ip[0])
                    OS::sleep(1000);
            }

            {
                TMutexLocker lock(uart_mutex);
                std::printf("[esp ] WIFI joined \"%s\"  IP=%s\r\n",
                            kWifiSsid, ip[0] ? ip : "(no STAIP)");
            }
            if (!ip[0])
            {
                OS::sleep(3000);
                continue;
            }

            // Open the multi-connection TCP server, then serve. serve_loop never
            // returns, so the device becomes a resident web endpoint.
            at_transaction("AT+CIPMUX=1", 1000);
            char srv[32];
            std::snprintf(srv, sizeof srv, "AT+CIPSERVER=1,%d", kServerPort);
            at_transaction(srv, 3000);

            {
                TMutexLocker lock(uart_mutex);
                std::printf("[esp ] HTTP server on http://%s/ (port %d)\r\n",
                            ip, kServerPort);
            }

            serve_loop(ip);
        }
    }

} // namespace OS

//------------------------------------------------------------------------------
/**
 * @brief System-timer ISR hook (1 kHz): divide down to 1 Hz and notify ProcLed.
 */
void OS::system_timer_user_hook()
{
    static const int reload_value = 1000;   // 1000 Hz / 1000 = 1 Hz
    static int counter = reload_value;
    if (!--counter)
    {
        counter = reload_value;
        timer_event.signal_isr();           // ISR -> process notification
    }
}

//------------------------------------------------------------------------------
/**
 * @brief Idle-process hook: enter low-power sleep until the next interrupt.
 */
#if scmRTOS_IDLE_HOOK_ENABLE
void OS::idle_process_user_hook()
{
    __WFI();
}
#endif

//------------------------------------------------------------------------------
/**
 * @brief USART3 receive interrupt: buffer the byte and wake the ESP process.
 *
 * Wraps the body in the ISR-aware scheduler so a context switch is deferred to
 * ISR exit, moves the received byte into esp_uart's ring, then signals ProcEsp
 * if it was blocked waiting for data.
 */
extern "C" void USART3_IRQHandler()
{
    OS::TISRW isr;
    esp_uart::rx_isr();
    esp_rx_event.signal_isr();
}
