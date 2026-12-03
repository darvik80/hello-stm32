/**
 * @file http_applet.cpp
 * @brief Applet "http": takes HTTP requests off the transport and answers them.
 *
 * The firmware opens the link and calls serve() in a loop. Each call takes at most one
 * request, in this order:
 *   1. GET of a path the router owns (API, LED, IP): the router answers.
 *   2. Otherwise the running applets are offered the request (dispatch, table order):
 *      the site, uploads, volume format.
 *   3. Still unanswered: GET goes to the router (its 404 page); other methods get a 404.
 *
 * The applet keeps no state between requests beyond its static buffers, so it can be
 * reloaded without losing anything but the request in flight.
 */
#include <cstdint>
#include <cstring>

#include "applet/applet_abi.h"
#include "applet_util.h"
#include "web/web_router.h"

namespace {

constexpr size_t kPathCap = 64;   ///< Request path buffer, NUL included.
constexpr size_t kJsonCap = 96;   ///< Scratch for generated bodies; sized for the longest status.

// Static, not stack: the applet runs on the HTTP process stack.
AppletRequestInfo g_info{};
char              g_path[kPathCap];
char              g_body[kJsonCap];

/// Empty header values are logged as "-" so every field stays visible.
const char* or_dash(const char* s) noexcept
{
    return s[0] ? s : "-";
}

/// "GET /x -> <outcome> (fwd-host=..., real-ip=...)". Logs the proxy headers too.
void log_outcome(const AppletHost* host, const char* method, const char* path,
                 const char* outcome)
{
    char msg[192];
    applet_util::Text t(msg, sizeof msg);
    t.add(method).add(" ").add(path).add(" -> ").add(outcome)
     .add(" (fwd-host=").add(or_dash(g_info.forwarded_host))
     .add(", real-ip=").add(or_dash(g_info.real_ip)).add(")");
    host->log(msg);
}

/// A request no applet and no route took, other than GET: 404 with the request named.
void answer_unhandled(const AppletHost* host, int id, const char* method, const char* path)
{
    char text[96];
    applet_util::Text t(text, sizeof text);
    t.add("no applet serves ").add(method).add(" ").add(path).add("\n");
    const int sent = host->respond(id, "404 Not Found", "text/plain; charset=utf-8",
                                   nullptr, text, static_cast<uint32_t>(t.size()));

    char msg[160];
    applet_util::Text m(msg, sizeof msg);
    m.add(method).add(" ").add(path).add(" -> 404 (no applet)").add(sent ? "" : " (send failed)");
    host->log(msg);
}

/// Take one request off the transport and answer it.
int serve(const AppletHost* host)
{
    int id = 0;
    if (!host->receive(&id, g_path, sizeof g_path, &g_info))
        return 0;

    const bool is_get = std::strcmp(g_info.method, "GET") == 0;

    // Applets get every request the router does not own. The router owns its own GET
    // routes (API, LED, IP), so those are never looked up as applet content.
    if (!is_get || !WebRouter::is_dynamic(g_path)) {
        AppletRequest req{};
        req.conn_id        = id;
        req.method         = g_info.method;
        req.path           = g_path;
        req.content_length = g_info.content_length;
        req.body_accepted  = g_info.body_accepted;
        req.upload_token   = g_info.upload_token;
        req.forwarded_host = g_info.forwarded_host;
        req.real_ip        = g_info.real_ip;

        if (host->dispatch(&req)) {
            if (is_get)
                log_outcome(host, "GET", g_path, "served by applet");
            return 1;
        }
    }

    if (!is_get) {
        answer_unhandled(host, id, g_info.method, g_path);
        return 1;
    }

    const bool led_now = host->led_get() != 0;
    const WebRouter::Response r =
        WebRouter::dispatch(g_path, led_now, host->ssid(), host->ip(), host->link_speed(),
                            g_body, sizeof g_body);
    if (r.action != WebRouter::Action::None)
        host->led_set(WebRouter::apply(r.action, led_now) ? 1 : 0);

    const int sent = host->respond(id, r.status, r.ctype, r.content_encoding, r.body, r.len);
    log_outcome(host, "GET", g_path, sent ? "served" : "send failed");
    return 1;
}

} // namespace

// The core finds the entry table at the start of the image (section .applet_info).
__attribute__((used, section(".applet_info")))
const AppletInfo applet_info = {APPLET_ABI, "http", nullptr, nullptr, nullptr, 0, nullptr, 0, serve};
