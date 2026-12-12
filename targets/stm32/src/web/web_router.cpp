#include "web/web_router.h"

#include <cstring>

#include "web/assets/not_found_page.h"

namespace {

constexpr const char kOk[]        = "200 OK";
constexpr const char kError[]     = "500 Internal Server Error";
constexpr const char kNotFound[]  = "404 Not Found";
constexpr const char kHtmlType[]  = "text/html; charset=utf-8";
constexpr const char kGzip[]      = "gzip";
constexpr const char kJsonType[]  = "application/json";
constexpr const char kTextType[]  = "text/plain; charset=utf-8";
constexpr const char kTooSmall[]  = "status buffer too small";

/// Answer of the page-led routes. The page itself is a file on the flash volume now,
/// so the browser is sent back to it; the indicator has already changed.
constexpr const char kReloadPage[] =
    "<!doctype html><meta charset=utf-8><meta http-equiv=refresh content=\"0;url=/\">";

/**
 * @brief Appending byte cursor over a caller-provided buffer.
 *
 * Room for the terminating NUL is always reserved, so a full Sink reports failure
 * instead of writing past the end.
 */
struct Sink {
    char*    buf;
    uint16_t cap;
    uint16_t n   = 0;
    bool     ok  = true;

    void ch(char c)
    {
        if (n + 1 < cap)
            buf[n++] = c;
        else
            ok = false;
    }

    void str(const char* s)
    {
        for (; *s; ++s)
            ch(*s);
    }

    /** @brief Append the decimal digits of @p v. */
    void num(uint32_t v)
    {
        char    digits[10];
        uint8_t count = 0;
        do {
            digits[count++] = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v);
        while (count)
            ch(digits[--count]);
    }

    /** @brief Append a signed number. */
    void snum(int32_t v)
    {
        if (v < 0) {
            ch('-');
            num(static_cast<uint32_t>(-(v + 1)) + 1u);
        } else {
            num(static_cast<uint32_t>(v));
        }
    }

    /** @brief Append permille/1000 as a JSON number with one decimal, e.g. 12.3. */
    void fixed1(uint16_t permille)
    {
        num(permille / 10u);
        ch('.');
        ch(static_cast<char>('0' + permille % 10u));
    }

    /** @brief Close the string and return its length. */
    uint16_t term()
    {
        buf[n] = '\0';
        return n;
    }
};

/**
 * @brief Gateway state as a compact JSON object.
 *
 * The SSID arrives from the C3 and is treated as data: quotes, backslashes and
 * control bytes cannot be allowed to end their own field. UTF-8 names pass
 * through, which JSON allows verbatim.
 */
void write_status(Sink& s, const WebRouter::Status& st)
{
    s.str("{\"ssid\":\"");
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(st.ssid); p && *p; ++p) {
        if (*p == '"' || *p == '\\') {
            s.ch('\\');
            s.ch(static_cast<char>(*p));
        } else if (*p >= 0x20) {
            s.ch(static_cast<char>(*p));
        }
    }
    s.str("\",\"ip\":\"");
    s.str(st.ip ? st.ip : "");
    s.str("\",\"uart\":");
    s.num(st.uart_baud);
    s.str(",\"led\":");
    s.ch(st.led ? '1' : '0');
    s.str(",\"associated\":");
    s.ch(st.associated ? '1' : '0');
    s.str(",\"linkReady\":");
    s.ch(st.link_ready ? '1' : '0');
    s.str(",\"rssi\":");
    s.snum(st.rssi);
    s.str(",\"channel\":");
    s.num(st.channel);
    s.str(",\"crcErrors\":");
    s.num(st.crc_errors);
    s.str(",\"uptime\":");
    s.num(st.uptime_s);
    s.str(",\"heapFree\":");
    s.num(st.heap_free);
    s.str(",\"cpuPercent\":");
    s.fixed1(st.cpu_permille);
    s.str(",\"appsTotal\":");
    s.num(st.apps_total);
    s.str(",\"appsRunning\":");
    s.num(st.apps_running);
    s.ch('}');
}

WebRouter::Response json(WebRouter::Action action, const WebRouter::Status& st,
                         char* scratch, uint16_t scratch_cap)
{
    if (scratch_cap == 0)
        return { action, kError, kTextType, kTooSmall,
                 static_cast<uint32_t>(sizeof kTooSmall) - 1 };

    Sink s{scratch, scratch_cap};
    write_status(s, st);
    if (!s.ok)
        return { action, kError, kTextType, kTooSmall,
                 static_cast<uint32_t>(sizeof kTooSmall) - 1 };
    return { action, kOk, kJsonType, scratch, s.term() };
}

enum class Target : uint8_t { Json, Reload, Ip };

struct Route {
    const char*       path;
    Target            target;
    WebRouter::Action action;
};

constexpr Route kRoutes[] = {
    { "/api/status",     Target::Json,   WebRouter::Action::None       },
    { "/api/led/toggle", Target::Json,   WebRouter::Action::LedToggle },
    { "/api/led/on",     Target::Json,   WebRouter::Action::LedOn     },
    { "/api/led/off",    Target::Json,   WebRouter::Action::LedOff    },
    { "/led/toggle",     Target::Reload, WebRouter::Action::LedToggle },
    { "/led/on",         Target::Reload, WebRouter::Action::LedOn     },
    { "/led/off",        Target::Reload, WebRouter::Action::LedOff    },
    { "/ip",             Target::Ip,     WebRouter::Action::None      },
};

const Route* find_route(const char* path)
{
    for (const Route& r : kRoutes) {
        if (std::strcmp(path, r.path) == 0)
            return &r;
    }
    return nullptr;
}

} // namespace

bool WebRouter::apply(Action action, bool now)
{
    switch (action)
    {
        case Action::LedOn:     return true;
        case Action::LedOff:    return false;
        case Action::LedToggle: return !now;
        case Action::None:      break;
    }
    return now;
}

bool WebRouter::is_dynamic(const char* path)
{
    return find_route(path) != nullptr;
}

WebRouter::Response WebRouter::dispatch(const char* path, const Status& st,
                                        char* scratch, uint16_t scratch_cap)
{
    const Route* route = find_route(path);
    if (!route) {
        static constexpr char kPlain404[] = "404 Not Found\n";
        return { Action::None, kNotFound, kTextType, kPlain404,
                 static_cast<uint32_t>(sizeof kPlain404) - 1, nullptr };
    }

    switch (route->target)
    {
        case Target::Json: {
            Status after = st;
            after.led = apply(route->action, st.led);
            return json(route->action, after, scratch, scratch_cap);
        }
        case Target::Reload:
            return { route->action, kOk, kHtmlType, kReloadPage,
                     static_cast<uint32_t>(sizeof kReloadPage) - 1 };
        case Target::Ip:
            return { Action::None, kOk, kTextType, st.ip ? st.ip : "",
                     static_cast<uint32_t>(std::strlen(st.ip ? st.ip : "")) };
    }
    return { Action::None, kError, kTextType, kTooSmall,
             static_cast<uint32_t>(sizeof kTooSmall) - 1 };
}
