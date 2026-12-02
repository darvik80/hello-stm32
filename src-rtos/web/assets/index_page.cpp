//------------------------------------------------------------------------------
/**
 * @file index_page.cpp
 * @brief Cogitor-styled gateway status page, kept as one FLASH string.
 *
 * Near-black field, serif display heading with an amber italic accent, mint
 * links, a radial-glow "stage" framing the mascot, and mono uppercase status
 * rows. Live values come from GET /api/status and the buttons call /api/led, so
 * nothing reloads. Fonts come from Google Fonts but fall back to the local serif
 * / system / mono stacks offline. Plain string, not a printf format, so the CSS
 * '%' literals need no doubling.
 */
#include "web/assets/index_page.h"

namespace index_page {

const char data[] =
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
    "<div class=row><span class=k>UART · ESP32-C3</span><span class=v><code id=uart>&hellip;</code></span></div>"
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
    "function speed(v){return v>=1000?(v/1000).toFixed(1)+\" kbit/s\":v+\" bit/s\"}"
    "function paint(d){$(\"wifi\").textContent=d.ssid;$(\"ip\").textContent=d.ip;$(\"uart\").textContent=speed(d.uart);var l=$(\"led\");l.className=\"dot \"+(d.led?\"on\":\"off\");$(\"ledtext\").textContent=d.led?\"ON\":\"OFF\"}"
    "async function api(u){try{var r=await fetch(u);if(r.ok)paint(await r.json())}catch(e){$(\"wifi\").textContent=\"offline\"}}"
    "document.querySelectorAll(\"[data-act]\").forEach(function(b){b.addEventListener(\"click\",function(e){e.preventDefault();api(\"/api/led/\"+b.dataset.act)})});"
    "$(\"refresh\").addEventListener(\"click\",function(e){e.preventDefault();api(\"/api/status\")});"
    "api(\"/api/status\");"
    "</script>"
    "</main></body></html>";

const unsigned int size = sizeof(data) - 1;

} // namespace index_page
