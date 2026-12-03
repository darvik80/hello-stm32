#include "web/web_server.h"

#include <scmRTOS.h>

#include "log.h"
#include "web/web_router.h"

WebServer::WebServer(WebTransport& transport, Led& led)
    : transport_(transport), led_(led)
{
}

namespace {

/// Empty header values are logged as "-" so every field stays visible.
const char* or_dash(const char* s) noexcept
{
    return s[0] ? s : "-";
}

} // namespace

bool WebServer::serve_once(const char* ip)
{
    int         id = 0;
    char        path[64];
    RequestInfo info;
    if (!transport_.receive(id, path, sizeof path, &info))
        return false;

    const WebRouter::Response r =
        WebRouter::dispatch(path, led_.on(), ssid_, ip, transport_.link_speed(),
                            json_, sizeof json_);
    if (r.action != WebRouter::Action::None)
        led_.set(WebRouter::apply(r.action, led_.on()));

    const bool served = transport_.respond(id, r.status, r.ctype, r.body, r.len);
    if (served) {
        LOG_INFO("http", "GET %s -> served (host=%s, fwd-host=%s, real-ip=%s)", path,
                 or_dash(info.host), or_dash(info.forwarded_host), or_dash(info.real_ip));
    } else {
        LOG_WARN("http", "GET %s -> send failed (host=%s, fwd-host=%s, real-ip=%s)", path,
                 or_dash(info.host), or_dash(info.forwarded_host), or_dash(info.real_ip));
    }
    return true;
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
