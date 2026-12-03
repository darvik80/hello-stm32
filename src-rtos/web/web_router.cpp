#include "web/web_router.h"

#include <cstring>

#include "web/assets/cat_broken_image.h"
#include "web/assets/cat_image.h"
#include "web/assets/favicon_image.h"
#include "web/assets/index_page.h"
#include "web/assets/not_found_page.h"

namespace {

constexpr const char kOk[]      = "200 OK";
constexpr const char kError[]   = "500 Internal Server Error";
constexpr const char kNotFound[] = "404 Not Found";
constexpr const char kHtmlType[] = "text/html; charset=utf-8";
constexpr const char kGzip[] = "gzip";
constexpr const char kJsonType[] = "application/json";
constexpr const char kTextType[] = "text/plain; charset=utf-8";
constexpr const char kTooSmall[] = "status buffer too small";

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
 * The SSID arrives from build configuration and is treated as data: quotes,
 * backslashes and control bytes cannot be allowed to end their own field. UTF-8
 * names pass through, which JSON allows verbatim.
 */
void write_status(Sink& s, const char* ssid, const char* ip, uint32_t uart_baud, bool led)
{
    s.str("{\"ssid\":\"");
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(ssid); *p; ++p) {
        if (*p == '"' || *p == '\\') {
            s.ch('\\');
            s.ch(static_cast<char>(*p));
        } else if (*p >= 0x20) {
            s.ch(static_cast<char>(*p));
        }
    }
    s.str("\",\"ip\":\"");
    s.str(ip);
    s.str("\",\"uart\":");
    s.num(uart_baud);
    s.str(",\"led\":");
    s.ch(led ? '1' : '0');
    s.ch('}');
}

WebRouter::Response page(WebRouter::Action action)
{
    return { action, kOk, kHtmlType, reinterpret_cast<const char*>(index_page::data),
             static_cast<uint32_t>(index_page::size), kGzip };
}

WebRouter::Response json(WebRouter::Action action, bool led, const char* ssid, const char* ip,
                         uint32_t uart_baud, char* scratch, uint16_t scratch_cap)
{
    if (scratch_cap == 0)
        return { action, kError, kTextType, kTooSmall,
                 static_cast<uint32_t>(sizeof kTooSmall) - 1 };

    Sink s{scratch, scratch_cap};
    write_status(s, ssid, ip, uart_baud, led);
    if (!s.ok)
        return { action, kError, kTextType, kTooSmall,
                 static_cast<uint32_t>(sizeof kTooSmall) - 1 };
    return { action, kOk, kJsonType, scratch, s.term() };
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

WebRouter::Response WebRouter::dispatch(const char* path, bool led_now, const char* ssid,
                                        const char* ip, uint32_t uart_baud,
                                        char* scratch, uint16_t scratch_cap)
{
    Action action = Action::None;
    enum class Target : uint8_t { Page, Json, Ip, Cat, CatBroken, Icon } target = Target::Page;

    if (std::strcmp(path, "/") == 0)
        target = Target::Page;
    else if (std::strcmp(path, "/api/status") == 0)
        target = Target::Json;
    else if (std::strcmp(path, "/api/led/toggle") == 0)
        { action = Action::LedToggle; target = Target::Json; }
    else if (std::strcmp(path, "/api/led/on") == 0)
        { action = Action::LedOn;     target = Target::Json; }
    else if (std::strcmp(path, "/api/led/off") == 0)
        { action = Action::LedOff;    target = Target::Json; }
    else if (std::strcmp(path, "/led/toggle") == 0)
        { action = Action::LedToggle; target = Target::Page; }
    else if (std::strcmp(path, "/led/on") == 0)
        { action = Action::LedOn;     target = Target::Page; }
    else if (std::strcmp(path, "/led/off") == 0)
        { action = Action::LedOff;    target = Target::Page; }
    else if (std::strcmp(path, "/ip") == 0)
        target = Target::Ip;
    else if (std::strcmp(path, "/cat") == 0 || std::strcmp(path, "/cat.jpg") == 0)
        target = Target::Cat;
    else if (std::strcmp(path, "/cat-broken") == 0)
        target = Target::CatBroken;
    else if (std::strcmp(path, "/favicon.ico") == 0 || std::strcmp(path, "/favicon.png") == 0)
        target = Target::Icon;
    else
        return { Action::None, kNotFound, kHtmlType,
                 reinterpret_cast<const char*>(not_found_page::data),
                 static_cast<uint32_t>(not_found_page::size), kGzip };

    if (target == Target::Json)
        return json(action, apply(action, led_now), ssid, ip, uart_baud,
                    scratch, scratch_cap);
    if (target == Target::Page)
        return page(action);

    // Static or read-only routes never change the indicator.
    if (target == Target::Ip)
        return { Action::None, kOk, kTextType, ip,
                 static_cast<uint32_t>(std::strlen(ip)) };
    if (target == Target::Cat)
        return { Action::None, kOk, "image/jpeg",
                 reinterpret_cast<const char*>(cat_image::data),
                 static_cast<uint32_t>(cat_image::size) };
    if (target == Target::CatBroken)
        return { Action::None, kOk, "image/jpeg",
                 reinterpret_cast<const char*>(cat_broken_image::data),
                 static_cast<uint32_t>(cat_broken_image::size) };
    return { Action::None, kOk, "image/x-icon",
             reinterpret_cast<const char*>(favicon_image::data),
             static_cast<uint32_t>(favicon_image::size) };
}
