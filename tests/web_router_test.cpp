//------------------------------------------------------------------------------
/**
 * @file web_router_test.cpp
 * @brief Host tests for the hardware-free HTTP routing (web/web_router.*).
 *
 * The site itself (index page, images) is a file on the flash volume and is tested
 * with the static-file lookup. The router owns only the API, the LED routes, /ip,
 * and the built-in 404 page.
 */
#include <doctest.h>

#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "esp-at/esp_at.h"
#include "web/assets/not_found_page.h"
#include "web/web_router.h"

using Action = WebRouter::Action;

namespace {

// Pages are stored gzip-compressed (RFC 1952). The host tests cannot inflate
// them, so they check the header and the ISIZE trailer: the uncompressed size
// must be that of an HTML page, not of a stray buffer.
bool is_gzip_html(const char* body, uint32_t len)
{
    const auto* b = reinterpret_cast<const unsigned char*>(body);
    if (len < 18u || b[0] != 0x1fu || b[1] != 0x8bu || b[2] != 0x08u) return false;
    const uint32_t isize = static_cast<uint32_t>(b[len - 4]) |
                           (static_cast<uint32_t>(b[len - 3]) << 8) |
                           (static_cast<uint32_t>(b[len - 2]) << 16) |
                           (static_cast<uint32_t>(b[len - 1]) << 24);
    return isize >= 1024u && isize < 65536u;
}
constexpr const char kNet[] = "net";
constexpr const char kIp[]  = "192.168.1.21";

// Route with a scratch buffer of the size the server carries.
WebRouter::Response route(const char* path, bool led_now = false,
                          const char* ssid = kNet, const char* ip = kIp,
                          uint32_t uart_baud = 460800)
{
    static char scratch[96];
    return WebRouter::dispatch(path, led_now, ssid, ip, uart_baud, scratch, sizeof scratch);
}

const char* body_of(const WebRouter::Response& r) { return r.body; }

} // namespace

TEST_SUITE("web_router") {

TEST_CASE("apply maps each action onto the indicator state")
{
    CHECK(WebRouter::apply(Action::None, true) == true);
    CHECK(WebRouter::apply(Action::None, false) == false);
    CHECK(WebRouter::apply(Action::LedOn, false) == true);
    CHECK(WebRouter::apply(Action::LedOn, true) == true);
    CHECK(WebRouter::apply(Action::LedOff, true) == false);
    CHECK(WebRouter::apply(Action::LedOff, false) == false);
    CHECK(WebRouter::apply(Action::LedToggle, false) == true);
    CHECK(WebRouter::apply(Action::LedToggle, true) == false);
}

TEST_CASE("the router owns the API, LED and IP routes and nothing else")
{
    for (const char* path : { "/api/status", "/api/led/on", "/api/led/off", "/api/led/toggle",
                              "/led/on", "/led/off", "/led/toggle", "/ip" }) {
        CAPTURE(path);
        CHECK(WebRouter::is_dynamic(path));
    }
    // The site and its files are answered from storage, never by the router.
    for (const char* path : { "/", "/cat.jpg", "/favicon.ico", "/index.html", "/api" }) {
        CAPTURE(path);
        CHECK_FALSE(WebRouter::is_dynamic(path));
    }
}

TEST_CASE("status route renders the gateway state as JSON")
{
    const WebRouter::Response r = route("/api/status");
    CHECK(std::strcmp(r.status, "200 OK") == 0);
    CHECK(std::strcmp(r.ctype, "application/json") == 0);
    CHECK(r.action == Action::None);
    CHECK(std::strcmp(body_of(r),
                      "{\"ssid\":\"net\",\"ip\":\"192.168.1.21\",\"uart\":460800,\"led\":0}") == 0);
    CHECK(r.len == std::strlen("{\"ssid\":\"net\",\"ip\":\"192.168.1.21\",\"uart\":460800,\"led\":0}"));

    const WebRouter::Response on = route("/api/status", true);
    CHECK(std::strcmp(body_of(on),
                      "{\"ssid\":\"net\",\"ip\":\"192.168.1.21\",\"uart\":460800,\"led\":1}") == 0);
}

TEST_CASE("the status JSON carries the current link rate")
{
    for (uint32_t baud : { 115200u, 460800u, 921600u }) {
        CAPTURE(baud);
        char expect[32];
        std::snprintf(expect, sizeof expect, "\"uart\":%u,", static_cast<unsigned>(baud));
        CHECK(std::strstr(route("/api/status", false, kNet, kIp, baud).body, expect) != nullptr);
    }
}

TEST_CASE("api led routes report the state they leave behind")
{
    struct Case {
        const char* path;
        bool        before;
        Action      action;
        bool        after;
    };
    const Case cases[] = {
        { "/api/led/on",     false, Action::LedOn,     true  },
        { "/api/led/on",     true,  Action::LedOn,     true  },
        { "/api/led/off",    true,  Action::LedOff,    false },
        { "/api/led/off",    false, Action::LedOff,    false },
        { "/api/led/toggle", false, Action::LedToggle, true  },
        { "/api/led/toggle", true,  Action::LedToggle, false },
    };

    for (const Case& c : cases) {
        CAPTURE(c.path);
        CAPTURE(c.before);
        const WebRouter::Response r = route(c.path, c.before);
        CHECK(r.action == c.action);
        CHECK(std::strcmp(r.ctype, "application/json") == 0);
        const char* expect = c.after ? "\"led\":1}" : "\"led\":0}";
        CHECK(std::strstr(r.body, expect) != nullptr);
        CHECK(WebRouter::apply(r.action, c.before) == c.after);
    }
}

TEST_CASE("page led routes blink the indicator and send the browser back to the site")
{
    const WebRouter::Response toggle = route("/led/toggle", false);
    CHECK(toggle.action == Action::LedToggle);
    CHECK(std::strcmp(toggle.status, "200 OK") == 0);
    CHECK(std::strcmp(toggle.ctype, "text/html; charset=utf-8") == 0);
    CHECK(toggle.content_encoding == nullptr);
    CHECK(std::strstr(toggle.body, "url=/") != nullptr);
    CHECK(toggle.len == std::strlen(toggle.body));

    CHECK(route("/led/on", false).action == Action::LedOn);
    CHECK(route("/led/off", true).action == Action::LedOff);
}

TEST_CASE("ip route answers plain text")
{
    const char* other_ip = "10.0.0.5";
    const WebRouter::Response r = route("/ip", false, kNet, other_ip);
    CHECK(std::strcmp(r.status, "200 OK") == 0);
    CHECK(std::strcmp(r.ctype, "text/plain; charset=utf-8") == 0);
    CHECK(r.action == Action::None);
    CHECK(r.body == other_ip);            // the caller's IP text is served verbatim
    CHECK(r.len == 8);
}

TEST_CASE("paths the router does not own serve the built-in 404 page and never touch the indicator")
{
    // "/" and the site files are not routed here: without storage they are 404 too.
    for (const char* path : { "", "/", "/nope", "/led", "/api/led", "/api", "/CAT", "/cat/",
                              "/cat.jpg", "/favicon.ico", "/favicon.ico?x=1", "/index.html",
                              "/led/toggle/", "//" }) {
        CAPTURE(path);
        const WebRouter::Response r = route(path, true);
        CHECK(std::strcmp(r.status, "404 Not Found") == 0);
        CHECK(std::strcmp(r.ctype, "text/html; charset=utf-8") == 0);
        CHECK(r.body == reinterpret_cast<const char*>(not_found_page::data));
        CHECK(r.len == not_found_page::size);
        CHECK(is_gzip_html(r.body, r.len));
        CHECK(std::strcmp(r.content_encoding, "gzip") == 0);
        CHECK(r.action == Action::None);
        CHECK(WebRouter::apply(r.action, true) == true);
    }
}

TEST_CASE("the SSID cannot break out of its JSON field")
{
    const WebRouter::Response r = route("/api/status", false, "a\"b\\c", "1.1.1.1");
    CHECK(std::strcmp(r.body,
                      "{\"ssid\":\"a\\\"b\\\\c\",\"ip\":\"1.1.1.1\",\"uart\":460800,\"led\":0}") == 0);

    // Control bytes have no legal place in the name, so they are dropped.
    const WebRouter::Response ctl = route("/api/status", false, "up\nstairs\t2", "1.1.1.1");
    CHECK(std::strcmp(ctl.body,
                      "{\"ssid\":\"upstairs2\",\"ip\":\"1.1.1.1\",\"uart\":460800,\"led\":0}") == 0);

    // Printable UTF-8 is valid JSON content and survives untouched.
    const WebRouter::Response utf = route("/api/status", false, "ka\xc3\xa4" "fig", "1.1.1.1");
    CHECK(std::strstr(utf.body, "\"ssid\":\"ka\xc3\xa4" "fig\"") != nullptr);
}

TEST_CASE("an empty IP is still well-formed JSON")
{
    const WebRouter::Response r = route("/api/status", false, kNet, "");
    CHECK(std::strcmp(r.body, "{\"ssid\":\"net\",\"ip\":\"\",\"uart\":460800,\"led\":0}") == 0);
    CHECK(r.len == 44);
}

TEST_CASE("a body that does not fit is refused, never truncated")
{
    char scratch[96];

    const char* short_ssid = "D15-03";
    CHECK(std::strcmp(WebRouter::dispatch("/api/status", false, short_ssid, kIp, 460800,
                                          scratch, sizeof scratch).status, "200 OK") == 0);

    // 40 extra SSID bytes still leave room in the 96-byte scratch the server uses.
    const char* forty = "0123456789012345678901234567890123456789";
    CHECK(WebRouter::dispatch("/api/status", false, forty, kIp, 460800,
                              scratch, sizeof scratch).len == 93);

    // One byte more and the request is refused instead of answered with half an object.
    const char* sixty = "012345678901234567890123456789012345678901234567890123456789";
    const WebRouter::Response tight =
        WebRouter::dispatch("/api/led/on", false, sixty, kIp, 460800, scratch, sizeof scratch);
    CHECK(std::strcmp(tight.status, "500 Internal Server Error") == 0);
    CHECK(std::strcmp(tight.ctype, "text/plain; charset=utf-8") == 0);
    CHECK(tight.action == Action::LedOn);
    CHECK(std::strcmp(tight.body, "status buffer too small") == 0);

    // A caller with no scratch at all gets the same answer without a write.
    const WebRouter::Response none =
        WebRouter::dispatch("/api/status", false, kNet, kIp, 460800, nullptr, 0);
    CHECK(std::strcmp(none.status, "500 Internal Server Error") == 0);
}

TEST_CASE("routing is stable across repeated requests")
{
    char a[96];
    char b[96];
    const WebRouter::Response first  = WebRouter::dispatch("/api/led/toggle", false, kNet, kIp,
                                                           460800, a, sizeof a);
    const WebRouter::Response second = WebRouter::dispatch("/api/led/toggle", false, kNet, kIp,
                                                           460800, b, sizeof b);
    CHECK(first.len == second.len);
    CHECK(std::strcmp(first.body, second.body) == 0);
}

} // TEST_SUITE
