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
#include <string>

#include "web/web_router.h"

using Action = WebRouter::Action;

namespace {

constexpr const char kNet[] = "D15-03";
constexpr const char kIp[]  = "192.168.1.21";
constexpr const char kStatus[] =
    "{\"ssid\":\"D15-03\",\"ip\":\"192.168.1.21\",\"uart\":460800,\"led\":0,"
    "\"associated\":1,\"linkReady\":1,\"rssi\":-54,\"channel\":6,\"crcErrors\":0,"
    "\"uptime\":383,\"heapFree\":91000,\"cpuPercent\":1.2,\"appsTotal\":8,\"appsRunning\":7}";

WebRouter::Status make_status(bool led = false, const char* ssid = kNet,
                              const char* ip = kIp, uint32_t uart_baud = 460800)
{
    WebRouter::Status st{};
    st.ssid         = ssid;
    st.ip           = ip;
    st.uart_baud    = uart_baud;
    st.led          = led;
    st.associated   = true;
    st.link_ready   = true;
    st.rssi         = -54;
    st.channel      = 6;
    st.crc_errors   = 0;
    st.uptime_s     = 383;
    st.heap_free    = 91000;
    st.cpu_permille = 12;
    st.apps_total   = 8;
    st.apps_running = 7;
    return st;
}

// Route with a scratch buffer of the size the server carries.
WebRouter::Response route(const char* path, bool led_now = false,
                          const char* ssid = kNet, const char* ip = kIp,
                          uint32_t uart_baud = 460800)
{
    static char scratch[320];
    return WebRouter::dispatch(path, make_status(led_now, ssid, ip, uart_baud),
                               scratch, sizeof scratch);
}

bool has(const WebRouter::Response& r, const char* part)
{
    return std::strstr(r.body, part) != nullptr;
}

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

TEST_CASE("status route renders the gateway snapshot as JSON")
{
    const WebRouter::Response r = route("/api/status");
    CHECK(std::strcmp(r.status, "200 OK") == 0);
    CHECK(std::strcmp(r.ctype, "application/json") == 0);
    CHECK(r.action == Action::None);
    CHECK(std::strcmp(r.body, kStatus) == 0);
    CHECK(r.len == std::strlen(kStatus));

    const WebRouter::Response on = route("/api/status", true);
    CHECK(has(on, "\"led\":1,"));
}

TEST_CASE("status reports Wi-Fi, link and system fields as separate metrics")
{
    WebRouter::Status st = make_status();
    st.associated   = false;
    st.link_ready   = false;
    st.rssi         = 0;
    st.channel      = 0;
    st.crc_errors   = 42;
    st.uptime_s     = 3600;
    st.heap_free    = 1024;
    st.cpu_permille = 999;
    st.apps_total   = 8;
    st.apps_running = 3;

    char scratch[320];
    const WebRouter::Response r = WebRouter::dispatch("/api/status", st, scratch, sizeof scratch);
    CHECK(std::strcmp(r.status, "200 OK") == 0);
    CHECK(has(r, "\"associated\":0"));
    CHECK(has(r, "\"linkReady\":0"));
    CHECK(has(r, "\"rssi\":0"));
    CHECK(has(r, "\"channel\":0"));
    CHECK(has(r, "\"crcErrors\":42"));
    CHECK(has(r, "\"uptime\":3600"));
    CHECK(has(r, "\"heapFree\":1024"));
    CHECK(has(r, "\"cpuPercent\":99.9"));
    CHECK(has(r, "\"appsTotal\":8"));
    CHECK(has(r, "\"appsRunning\":3"));
    CHECK(has(r, "\"ssid\":\"D15-03\""));
}

TEST_CASE("the status JSON carries the current link rate")
{
    for (uint32_t baud : { 115200u, 460800u, 4666667u }) {
        CAPTURE(baud);
        char expect[32];
        std::snprintf(expect, sizeof expect, "\"uart\":%u,", static_cast<unsigned>(baud));
        CHECK(has(route("/api/status", false, kNet, kIp, baud), expect));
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
        CHECK(has(r, c.after ? "\"led\":1," : "\"led\":0,"));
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

    const WebRouter::Response none = route("/ip", false, kNet, "");
    CHECK(none.len == 0);
    CHECK(none.body != nullptr);
}

TEST_CASE("paths the router does not own serve plain 404 and never touch the indicator")
{
    // "/" and the site files are not routed here: HTML 404 is owned by the `site` applet.
    for (const char* path : { "", "/", "/nope", "/led", "/api/led", "/api", "/CAT", "/cat/",
                              "/cat.jpg", "/favicon.ico", "/favicon.ico?x=1", "/index.html",
                              "/led/toggle/", "//" }) {
        CAPTURE(path);
        const WebRouter::Response r = route(path, true);
        CHECK(std::strcmp(r.status, "404 Not Found") == 0);
        CHECK(std::strcmp(r.ctype, "text/plain; charset=utf-8") == 0);
        CHECK(r.content_encoding == nullptr);
        CHECK(r.len > 0);
        CHECK(r.action == Action::None);
        CHECK(WebRouter::apply(r.action, true) == true);
    }
}

TEST_CASE("the SSID cannot break out of its JSON field")
{
    const WebRouter::Response r = route("/api/status", false, "a\"b\\c", "1.1.1.1");
    CHECK(has(r, "\"ssid\":\"a\\\"b\\\\c\""));

    // Control bytes have no legal place in the name, so they are dropped.
    const WebRouter::Response ctl = route("/api/status", false, "up\nstairs\t2", "1.1.1.1");
    CHECK(has(ctl, "\"ssid\":\"upstairs2\""));

    // Printable UTF-8 is valid JSON content and survives untouched.
    const WebRouter::Response utf = route("/api/status", false, "ka\xc3\xa4" "fig", "1.1.1.1");
    CHECK(has(utf, "\"ssid\":\"ka\xc3\xa4" "fig\""));
}

TEST_CASE("an empty IP is still well-formed JSON")
{
    const WebRouter::Response r = route("/api/status", false, kNet, "");
    CHECK(std::strcmp(r.status, "200 OK") == 0);
    CHECK(has(r, "\"ip\":\"\","));
    CHECK(r.body[r.len - 1] == '}');
}

TEST_CASE("a body that does not fit is refused, never truncated")
{
    char wide[320];
    CHECK(std::strcmp(WebRouter::dispatch("/api/status", make_status(), wide, sizeof wide).status,
                      "200 OK") == 0);

    // A 32-byte SSID still fits the server scratch even when every byte is escaped.
    const std::string quotes(32, '"');
    WebRouter::Status quoted = make_status(false, quotes.c_str());
    CHECK(std::strcmp(WebRouter::dispatch("/api/status", quoted, wide, sizeof wide).status,
                      "200 OK") == 0);

    // A scratch too small for the full object yields an error, not half of an object.
    char tight[64];
    const WebRouter::Response small =
        WebRouter::dispatch("/api/led/on", make_status(), tight, sizeof tight);
    CHECK(std::strcmp(small.status, "500 Internal Server Error") == 0);
    CHECK(std::strcmp(small.ctype, "text/plain; charset=utf-8") == 0);
    CHECK(small.action == Action::LedOn);
    CHECK(std::strcmp(small.body, "status buffer too small") == 0);

    // A caller with no scratch at all gets the same answer without a write.
    const WebRouter::Response none =
        WebRouter::dispatch("/api/status", make_status(), nullptr, 0);
    CHECK(std::strcmp(none.status, "500 Internal Server Error") == 0);
}

TEST_CASE("routing is stable across repeated requests")
{
    char a[320];
    char b[320];
    const WebRouter::Status st = make_status();
    const WebRouter::Response first  = WebRouter::dispatch("/api/led/toggle", st, a, sizeof a);
    const WebRouter::Response second = WebRouter::dispatch("/api/led/toggle", st, b, sizeof b);
    CHECK(first.len == second.len);
    CHECK(std::strcmp(first.body, second.body) == 0);
}

} // TEST_SUITE
