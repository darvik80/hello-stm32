#include "web/web_server.h"

#include <cstdio>
#include <cstring>

#include <scmRTOS.h>

#include "log.h"
#include "web/web_router.h"

namespace {

constexpr size_t kPathCap = 64;             ///< Request path buffer, NUL included.

/// Empty header values are logged as "-" so every field stays visible.
const char* or_dash(const char* s) noexcept
{
    return s[0] ? s : "-";
}

} // namespace

WebServer::WebServer(WebTransport& transport, Led& led)
    : transport_(transport), led_(led)
{
}

void WebServer::set_dispatch(applet::Dispatch* dispatch) noexcept
{
    dispatch_ = dispatch;
}

bool WebServer::serve_once(const char* ip)
{
    int  id = 0;
    char path[kPathCap];
    if (!transport_.receive(id, path, sizeof path, &info_))
        return false;

    const bool is_get = std::strcmp(info_.method, "GET") == 0;

    // Applets get every request the router does not own. The router owns its own GET
    // routes (API, LED, IP), so those are never looked up as applet content.
    if (dispatch_ && (!is_get || !WebRouter::is_dynamic(path))) {
        AppletRequest req{};
        req.conn_id        = id;
        req.method         = info_.method;
        req.path           = path;
        req.content_length = info_.content_length;
        req.body_accepted  = info_.body_accepted ? 1 : 0;
        req.upload_token   = info_.upload_token;
        req.forwarded_host = info_.forwarded_host;
        req.real_ip        = info_.real_ip;

        if (dispatch_->dispatch(req)) {
            if (is_get) {
                LOG_INFO("http", "GET %s -> served by applet (fwd-host=%s, real-ip=%s)", path,
                         or_dash(info_.forwarded_host), or_dash(info_.real_ip));
            }
            return true;
        }
    }

    if (!is_get) {
        answer_unhandled(id, info_.method, path);
        return true;
    }

    const WebRouter::Response r =
        WebRouter::dispatch(path, led_.on(), ssid_, ip, transport_.link_speed(),
                            json_, sizeof json_);
    if (r.action != WebRouter::Action::None)
        led_.set(WebRouter::apply(r.action, led_.on()));

    const bool served = transport_.respond(id, r.status, r.ctype, r.content_encoding, r.body, r.len);
    if (served) {
        LOG_INFO("http", "GET %s -> served (fwd-host=%s, real-ip=%s)", path,
                 or_dash(info_.forwarded_host), or_dash(info_.real_ip));
    } else {
        LOG_WARN("http", "GET %s -> send failed (fwd-host=%s, real-ip=%s)", path,
                 or_dash(info_.forwarded_host), or_dash(info_.real_ip));
    }
    return true;
}

void WebServer::answer_unhandled(int id, const char* method, const char* path)
{
    char text[96];
    std::snprintf(text, sizeof text, "no applet serves %s %s\n", method, path);
    const bool sent = transport_.respond(id, "404 Not Found", "text/plain; charset=utf-8",
                                         nullptr, text, static_cast<uint32_t>(std::strlen(text)));
    LOG_WARN("http", "%s %s -> 404 (no applet)%s", method, path, sent ? "" : " (send failed)");
}

void WebServer::serve_loop(const char* ip)
{
    for (;;)
        serve_once(ip);
}

[[noreturn]] void WebServer::run(const char* ssid, const char* pass, int port)
{
    ssid_ = ssid;

    for (;;)
    {
        char ip[40] = {};
        if (!transport_.open(ssid, pass, port, ip, sizeof ip))
        {
            OS::sleep(3000);
            continue;
        }

        LOG_INFO("http", "HTTP server on http://%s/ (port %d)", ip, port);
        led_.set(false);

        serve_loop(ip);   // never returns on a live link
    }
}
