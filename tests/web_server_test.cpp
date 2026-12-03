//------------------------------------------------------------------------------
/**
 * @file web_server_test.cpp
 * @brief Host tests for the WebServer request cycle over a scripted transport.
 *
 * WebTransport and Led are the two seams the server depends on, so a fake of each
 * drives a full request/response cycle - including the LED side effect - without
 * a radio, a board or the RTOS.
 */
#include <doctest.h>

#include <cstring>

#include "led.h"
#include "log_stub.h"
#include "web/assets/index_page.h"
#include "web/assets/not_found_page.h"
#include "web/web_server.h"
#include "web_transport.h"

namespace {

constexpr int kScripted = 8;   ///< Requests a fake transport will queue.
constexpr int kLogged   = 8;   ///< Replies a fake transport will remember.

/// Transport with scripted inbound paths and recorded outbound replies.
class FakeTransport final : public WebTransport {
public:
    struct Reply {
        int         id;
        const char* status;
        const char* ctype;
        const char* content_encoding;
        uint32_t    len;
        char        snippet[64];   ///< Head of the body, for generated payloads.
    };

    bool open_result    = true;
    bool respond_result = true;
    uint32_t speed      = 460800;

    /// Queue one request that the next receive() hands out on @p conn_id.
    void expect(const char* path, int conn_id, const RequestInfo& info = RequestInfo{})
    {
        REQUIRE(scripted_ < kScripted);
        paths_[scripted_] = path;
        ids_[scripted_]   = conn_id;
        infos_[scripted_] = info;
        ++scripted_;
    }

    int reply_count() const { return logged_; }
    const Reply& reply(int i) const { REQUIRE(i < logged_); return replies_[i]; }

    bool open(const char*, const char*, int, char* ip, uint16_t ip_cap) override
    {
        ++opens_;
        std::strncpy(ip, "192.168.1.21", ip_cap);
        ip[ip_cap - 1] = '\0';
        return open_result;
    }

    bool receive(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info) override
    {
        if (popped_ == scripted_)
            return false;
        conn_id = ids_[popped_];
        std::strncpy(path, paths_[popped_], path_cap);
        path[path_cap - 1] = '\0';
        if (info) *info = infos_[popped_];
        ++popped_;
        return true;
    }

    bool respond(int conn_id, const char* status, const char* ctype,
                 const char* content_encoding, const char* body, uint32_t len) override
    {
        REQUIRE(logged_ < kLogged);
        Reply& r        = replies_[logged_++];
        r.id            = conn_id;
        r.status        = status;
        r.ctype         = ctype;
        r.content_encoding = content_encoding;
        r.len           = len;
        const uint32_t  n = (len < sizeof r.snippet) ? len : sizeof r.snippet - 1;
        std::memcpy(r.snippet, body, n);
        r.snippet[n] = '\0';
        return respond_result;
    }

    uint32_t link_speed() const override { return speed; }

private:
    const char* paths_[kScripted] = {};
    int         ids_[kScripted]   = {};
    RequestInfo infos_[kScripted] = {};
    Reply       replies_[kLogged] = {};
    int         scripted_ = 0;
    int         popped_   = 0;
    int         logged_   = 0;
    int         opens_    = 0;
};

/// Indicator that only remembers its state.
class FakeLed final : public Led {
public:
    void set(bool on) override
    {
        on_  = on;
        ++sets_;
    }

    bool on() const override { return on_; }

    int set_calls() const { return sets_; }

private:
    bool on_  = false;
    int  sets_ = 0;
};

} // namespace

TEST_SUITE("web_server") {

TEST_CASE("an idle transport leaves the server with nothing to do")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);

    CHECK_FALSE(server.serve_once("192.168.1.21"));
    CHECK(t.reply_count() == 0);
    CHECK(led.set_calls() == 0);
}

TEST_CASE("GET / serves the static page on its own connection")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    t.expect("/", 7);

    REQUIRE(server.serve_once("192.168.1.21"));
    REQUIRE(t.reply_count() == 1);
    const FakeTransport::Reply& r = t.reply(0);
    CHECK(r.id == 7);
    CHECK(std::strcmp(r.status, "200 OK") == 0);
    CHECK(std::strcmp(r.ctype, "text/html; charset=utf-8") == 0);
    CHECK(r.len == index_page::size);
    CHECK(static_cast<unsigned char>(r.snippet[0]) == 0x1fu);
    CHECK(static_cast<unsigned char>(r.snippet[1]) == 0x8bu);
    CHECK(std::strcmp(r.content_encoding, "gzip") == 0);
    CHECK(led.set_calls() == 0);              // a read-only route never touches the pin
}

TEST_CASE("an api LED route drives the indicator and answers with the new state")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    t.expect("/api/led/on", 0);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(led.on() == true);
    CHECK(led.set_calls() == 1);

    const FakeTransport::Reply& r = t.reply(0);
    CHECK(std::strcmp(r.ctype, "application/json") == 0);
    CHECK(r.len == std::strlen(r.snippet));
    CHECK(std::strcmp(r.snippet,
                      "{\"ssid\":\"\",\"ip\":\"10.0.0.5\",\"uart\":460800,\"led\":1}") == 0);
}

TEST_CASE("toggle walks the indicator through both states")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    t.expect("/api/led/toggle", 1);
    t.expect("/api/led/toggle", 1);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(led.on() == true);
    CHECK(std::strstr(t.reply(0).snippet, "\"led\":1") != nullptr);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(led.on() == false);
    CHECK(std::strstr(t.reply(1).snippet, "\"led\":0") != nullptr);
    CHECK(t.reply(0).id == 1);
    CHECK(t.reply(1).id == 1);
}

TEST_CASE("the reload-free page routes drive the LED too")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    t.expect("/led/toggle", 3);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(led.on() == true);
    CHECK(std::strcmp(t.reply(0).ctype, "text/html; charset=utf-8") == 0);
    CHECK(t.reply(0).len == index_page::size);
}

TEST_CASE("an unknown path is refused without disturbing the indicator")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    led.set(true);
    t.expect("/ghost", 0);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(led.on() == true);
    CHECK(std::strcmp(t.reply(0).status, "404 Not Found") == 0);
    CHECK(std::strcmp(t.reply(0).ctype, "text/html; charset=utf-8") == 0);
    CHECK(static_cast<unsigned char>(t.reply(0).snippet[0]) == 0x1fu);
    CHECK(static_cast<unsigned char>(t.reply(0).snippet[1]) == 0x8bu);
    CHECK(std::strcmp(t.reply(0).content_encoding, "gzip") == 0);
    CHECK(t.reply(0).len == not_found_page::size);
}

TEST_CASE("routes are case sensitive")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    t.expect("/API/status", 0);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(std::strcmp(t.reply(0).status, "404 Not Found") == 0);
    CHECK(led.on() == false);
}

TEST_CASE("each request is served on the connection it arrived on")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    t.expect("/ip", 2);
    t.expect("/cat", 5);
    t.expect("/favicon.ico", 0);

    for (int i = 0; i < 3; ++i)
        REQUIRE(server.serve_once("192.168.1.21"));

    CHECK(t.reply(0).id == 2);
    CHECK(std::strcmp(t.reply(0).ctype, "text/plain; charset=utf-8") == 0);
    CHECK(std::strcmp(t.reply(0).snippet, "192.168.1.21") == 0);
    CHECK(t.reply(1).id == 5);
    CHECK(std::strcmp(t.reply(1).ctype, "image/jpeg") == 0);
    CHECK(t.reply(2).id == 0);
    CHECK(std::strcmp(t.reply(2).ctype, "image/x-icon") == 0);
}

TEST_CASE("the served path is logged with its outcome")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    log_stub::reset();
    t.expect("/cat", 1);

    REQUIRE(server.serve_once("192.168.1.21"));
    CHECK(log_stub::count() == 1);
    CHECK(std::strstr(log_stub::last(), "GET /cat -> served") != nullptr);
    CHECK(std::strstr(log_stub::last(), "(fwd-host=-, real-ip=-)") != nullptr);
}

TEST_CASE("the log names the original client from proxy headers")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    log_stub::reset();

    RequestInfo info;
    std::strcpy(info.forwarded_host, "public.example.com");
    std::strcpy(info.real_ip, "203.0.113.7");
    t.expect("/ip", 3, info);

    REQUIRE(server.serve_once("192.168.1.21"));
    CHECK(std::strstr(log_stub::last(),
                      "GET /ip -> served (fwd-host=public.example.com, "
                      "real-ip=203.0.113.7)") != nullptr);
}

TEST_CASE("a transport that cannot send is reported, not hidden")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    log_stub::reset();
    t.respond_result = false;
    t.expect("/", 4);

    CHECK(server.serve_once("192.168.1.21"));      // the request was still handled
    CHECK(std::strstr(log_stub::last(), "GET / -> send failed") != nullptr);
}

} // TEST_SUITE
